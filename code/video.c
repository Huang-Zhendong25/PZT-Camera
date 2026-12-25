#include "video.h"
#ifdef IPC_GSTREAMER
#include "mpp_preview.h"
#endif

#include <endian.h>
#include <pthread.h>

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <jpeglib.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>

#define SEC 1000000LL
#define CLIENTS 4
#define WEB_PORT 8088

/* One foreground video job per OS user. An abstract datagram socket disappears
 * with the process. Check kernel credentials instead of acting on a PID file. */
struct job {
    int control;
    pid_t parent;
    volatile sig_atomic_t *signal;
    int64_t end, timeout;
    bool stopped;
};

static socklen_t endpoint(struct sockaddr_un *addr)
{
    addr->sun_family = AF_UNIX;
#ifdef IPC_TEST_LOOPBACK
#define VIDEO_ENDPOINT "ipc.test.video.%u"
#else
#define VIDEO_ENDPOINT "ipc.video.%u"
#endif
    int len = snprintf(addr->sun_path+1, sizeof addr->sun_path-1, VIDEO_ENDPOINT,
                       (unsigned)getuid());
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path)+1+len);
}

bool video_stop(void)
{
    struct sockaddr_un addr = {0};
    socklen_t len = endpoint(&addr);
    int fd = socket(AF_UNIX, SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK, 0);
    if (fd < 0) return false;
    bool sent = sendto(fd, "stop", 4, 0, (struct sockaddr *)&addr, len) == 4;
    close(fd);
    if (sent) puts("已发送停止请求，请在原终端查看结束状态和文件路径。");
    else fprintf(stderr, "当前用户没有活动的录像或预览任务，或发送停止请求失败。\n");
    return sent;
}

static bool stop_received(int fd)
{
    char msg[8];
    union { struct cmsghdr align; char data[CMSG_SPACE(sizeof(struct ucred))]; } aux;
    struct iovec vec = {msg, sizeof msg};
    struct msghdr hdr = {.msg_iov=&vec, .msg_iovlen=1, .msg_control=aux.data,
                         .msg_controllen=sizeof aux.data};
    if (recvmsg(fd, &hdr, MSG_DONTWAIT) != 4 || memcmp(msg, "stop", 4)) return false;
    struct cmsghdr *h = CMSG_FIRSTHDR(&hdr);
    if (!h || h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_CREDENTIALS ||
        h->cmsg_len < CMSG_LEN(sizeof(struct ucred))) return false;
    struct ucred cred;
    memcpy(&cred, CMSG_DATA(h), sizeof cred);
    return cred.uid == getuid();
}

static bool stopping(struct job *j)
{
    if (j->stopped) return true;
    j->stopped = *j->signal || (j->end && av_gettime_relative() >= j->end) ||
        (j->parent ? getppid() != j->parent : stop_received(j->control));
    return j->stopped;
}

static int interrupt_io(void *p)
{
    struct job *j = p;
    return stopping(j) || (j->timeout && av_gettime_relative() >= j->timeout);
}

static int input_open(struct job *j, const char *url, AVFormatContext **in)
{
    *in = avformat_alloc_context();
    if (!*in) return -1;
    (*in)->interrupt_callback = (AVIOInterruptCB){interrupt_io, j};
    j->timeout = av_gettime_relative() + 12*SEC;
    AVDictionary *options = NULL;
    av_dict_set(&options, "rtsp_transport", "tcp", 0);
    av_dict_set(&options, "analyzeduration", "250000", 0);
    av_dict_set(&options, "probesize", "2000000", 0);
    int rc = avformat_open_input(in, url, NULL, &options);
    av_dict_free(&options);
    if (rc >= 0) rc = avformat_find_stream_info(*in, NULL);
    if (rc >= 0) rc = av_find_best_stream(*in, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (rc < 0 && !stopping(j))
        fprintf(stderr, "打开视频流失败 (%s)，请检查相机连接与 RTSP 认证。\n",
                av_err2str(rc));
    return rc;
}

#ifdef IPC_GSTREAMER
static unsigned focus_origin(unsigned coord, unsigned total)
{
    unsigned span = total / 4;
    unsigned center = (coord * total + 5000U) / 10000U;
    unsigned start = center > span / 2 ? center - span / 2 : 0;
    return start > total - span ? total - span : start;
}

/* Never queue focus frames behind a stalled reader. A partially written
 * frame cannot be dropped in a byte stream, so terminate on backpressure. */
static bool focus_write(struct job *j, int fd, const uint8_t *buf, size_t len)
{
    int64_t end = av_gettime_relative() + 150000;
    while (len && !stopping(j) && av_gettime_relative() < end) {
        ssize_t n = write(fd, buf, len);
        if (n > 0) {
            buf += n;
            len -= (size_t)n;
        } else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            struct pollfd p = {.fd = fd, .events = POLLOUT};
            if (poll(&p, 1, 20) < 0 && errno != EINTR) break;
        } else break;
    }
    return !len;
}

static bool focus_frames(struct job *j, const char *url, unsigned x, unsigned y, int fd)
{
    AVFormatContext *in = NULL;
    AVPacket *pkt = av_packet_alloc();
    struct mpp_preview *mp = NULL;
    uint8_t *frame = NULL;
    int64_t next = 0;
    int idx = input_open(j, url, &in);
    if (idx < 0 || !pkt) goto done;
    AVCodecParameters *cp = in->streams[idx]->codecpar;
    if (cp->width < 64 || cp->height < 64 || cp->width > 8000 || cp->height > 8000) goto done;
    mp = mpp_luma_open(cp);
    if (!mp) goto done;
    unsigned w = cp->width / 4, h = cp->height / 4;
    unsigned left = focus_origin(x, cp->width), top = focus_origin(y, cp->height);
    size_t len = 20 + (size_t)w*h;
    frame = malloc(len);
    if (!frame) goto done;
    uint32_t shape[2] = {htole32(w), htole32(h)};
    memcpy(frame, "AFY1", 4);
    memcpy(frame + 4, shape, 8);

    j->timeout = av_gettime_relative() + 5*SEC;
    while (!interrupt_io(j)) {
        av_packet_unref(pkt);
        if (av_read_frame(in, pkt) < 0) break;
        if (pkt->stream_index != idx) continue;
        const uint8_t *luma = NULL;
        int pitch = 0;
        int rc = mpp_preview_decode(mp, pkt, &luma, &pitch);
        if (rc < 0) break;
        if (!rc) continue;
        struct timespec ts;
        if (clock_gettime(CLOCK_MONOTONIC, &ts)) break;
        int64_t now = ts.tv_sec * SEC + ts.tv_nsec / 1000;
        j->timeout = av_gettime_relative() + 2*SEC;
        if (now < next) continue;
        next = now + SEC/20;
        uint64_t stamp = htole64(now / 1000);
        memcpy(frame + 12, &stamp, 8);
        for (unsigned row = 0; row < h; ++row)
            memcpy(frame + 20 + row*w, luma + (size_t)(top+row)*pitch + left, w);
        if (!focus_write(j, fd, frame, len)) break;
    }
done:
    free(frame);
    mpp_preview_close(mp);
    av_packet_free(&pkt);
    avformat_close_input(&in);
    return next && stopping(j);
}
#endif

bool video_focus_stream(const char *url, unsigned x, unsigned y, volatile sig_atomic_t *interrupted)
{
    if (!url || !interrupted || x > 10000 || y > 10000) return false;
#ifdef IPC_GSTREAMER
    /* This worker belongs to the GUI, never bind the record/preview stop
     * socket. Keep stray decoder diagnostics out of its private data pipe. */
    int fd = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    if (fd < 0) return false;
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
        dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        close(fd);
        return false;
    }
    struct job j = {.control = -1, .parent = getppid(), .signal = interrupted,
                    .end = av_gettime_relative() + 25*SEC};
    int level = av_log_get_level();
    av_log_set_level(AV_LOG_QUIET);
    avformat_network_init();
    bool ok = focus_frames(&j, url, x, y, fd);
    avformat_network_deinit();
    av_log_set_level(level);
    close(fd);
    return ok;
#else
    return false;
#endif
}

static bool default_recording(char *path, size_t cap)
{
    char dir[PATH_MAX], stamp[48];
    ssize_t n = readlink("/proc/self/exe", dir, sizeof dir - 1);
    if (n <= 0 || n >= (ssize_t)sizeof dir - 1) return false;
    dir[n] = 0;
    char *slash = strrchr(dir, '/');
    if (!slash || slash-dir + sizeof "/videos" > sizeof dir) return false;
    strcpy(slash, "/videos");
    if (mkdir(dir, 0700) && errno != EEXIST) return false;
    struct timespec ts;
    struct tm utc;
    if (clock_gettime(CLOCK_REALTIME,&ts) || !gmtime_r(&ts.tv_sec,&utc) ||
        !strftime(stamp,sizeof stamp,"%Y%m%dT%H%M%S",&utc)) return false;
    int count = snprintf(path, cap, "%s/%s_%06ldZ.mkv", dir, stamp, ts.tv_nsec/1000);
    return count > 0 && (size_t)count < cap;
}

/* The muxer writes only through the file descriptor obtained via mkstemp. */
static int file_write(void *opaque, uint8_t *buf, int len)
{
    int fd = *(int *)opaque;
    for (int off=0; off<len;) {
        ssize_t n = write(fd, buf+off, (size_t)(len-off));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return AVERROR(n ? errno : EIO);
        off += (int)n;
    }
    return len;
}

static int64_t file_seek(void *opaque, int64_t offset, int whence)
{
    int fd = *(int *)opaque;
    if (whence == AVSEEK_SIZE) {
        struct stat st;
        return fstat(fd, &st) ? AVERROR(errno) : st.st_size;
    }
    off_t pos = lseek(fd, offset, whence & ~AVSEEK_FORCE);
    return pos < 0 ? AVERROR(errno) : pos;
}

static bool record_video(struct job *j, const char *url, const char *file, unsigned seconds)
{
    char path[PATH_MAX], temp[PATH_MAX];
    if (!file) {
        if (!default_recording(path, sizeof path)) {
            perror("videos");
            return false;
        }
        file = path;
    }
    const char *ext = strrchr(file, '.');
    if (!ext || strcasecmp(ext, ".mkv") || strlen(file)+sizeof ".part-XXXXXX" > sizeof temp) {
        fprintf(stderr, "请指定有效的 .mkv 文件。\n");
        return false;
    }
    struct stat st;
    if (!lstat(file, &st) || errno != ENOENT) {
        fprintf(stderr, "目标已存在或不可访问 %s\n", file);
        return false;
    }
    snprintf(temp, sizeof temp, "%s.part-XXXXXX", file);
    int fd = mkstemp(temp);
    if (fd < 0) { perror(file); return false; }

    AVFormatContext *in = NULL, *out = NULL;
    AVIOContext *io = NULL;
    AVPacket *pkt = av_packet_alloc();
    int idx = input_open(j, url, &in);
    bool ok = false;
    int64_t count = 0;
    if (idx < 0 || !pkt || avformat_alloc_output_context2(&out,NULL,"matroska",NULL)<0)
        goto done;
    AVStream *src = in->streams[idx], *dst = avformat_new_stream(out,NULL);
    if (!dst || avcodec_parameters_copy(dst->codecpar,src->codecpar)<0) goto done;
    dst->codecpar->codec_tag = 0;
    dst->time_base = src->time_base;
    dst->avg_frame_rate = av_guess_frame_rate(in,src,NULL);
    uint8_t *buffer = av_malloc(65536);
    if (!buffer) goto done;
    io = avio_alloc_context(buffer,65536,1,&fd,NULL,file_write,file_seek);
    if (!io) { av_free(buffer); goto done; }
    out->pb = io;
    out->flags |= AVFMT_FLAG_CUSTOM_IO;
    if (avformat_write_header(out,NULL)<0 || io->error<0) goto done;

    int64_t initial = AV_NOPTS_VALUE, last = AV_NOPTS_VALUE;
    int64_t step = dst->avg_frame_rate.num > 0
        ? av_rescale_q(1,av_inv_q(dst->avg_frame_rate),src->time_base) : 1;
    if (step < 1) step = 1;
    // 这台 IPC 刚连 RTSP 时会突发推送旧 GOP，其末尾到实时 IDR 有时间跳变。
    // 先排空探测阶段的缓存，再从新到的关键帧开始，避免录像开头冻结。
    int64_t start = av_gettime_relative();
    int64_t fresh = start + (!strncmp(url, "rtsp://", 7) ? 200000 : 0);
    j->timeout = start+15*SEC;
    int64_t first_written = 0;
    int gaps = 0;
    printf("视频原码流 %dx%d，正在等待新关键帧…\n",
           src->codecpar->width,src->codecpar->height);
    fflush(stdout);
    for (;;) {
        if (stopping(j)) { ok = count > 0; break; }
        av_packet_unref(pkt);
        int rc = av_read_frame(in,pkt);
        if (rc == AVERROR(EAGAIN) && av_gettime_relative() < j->timeout) continue;
        if (rc < 0 || av_gettime_relative() > j->timeout) {
            ok = count && stopping(j);
            if (!ok) fprintf(stderr,"视频流中断或未等到关键帧，已收 %" PRId64 " 帧 (%d %s, timeout=%d)\n",
                count,rc,rc < 0 ? av_err2str(rc) : "-",av_gettime_relative() >= j->timeout);
            break;
        }
        if (pkt->stream_index != idx) continue;
        if (!count && (!(pkt->flags & AV_PKT_FLAG_KEY) || av_gettime_relative() < fresh)) continue;
        j->timeout = av_gettime_relative()+7*SEC;
        if (pkt->flags & AV_PKT_FLAG_CORRUPT) {
            fprintf(stderr,"收到损坏的视频包，已中断录像。\n");
            break;
        }
        if (!count) {
            first_written = av_gettime_relative();
            printf("开始录制 %s\n",file);
            fflush(stdout);
        }
        /* Some RTSP cameras omit the first timestamp. Keep subsequent relative
         * timestamps and preserve presentation order when DTS is available. */
        if (pkt->dts == AV_NOPTS_VALUE) pkt->dts = pkt->pts;
        if (pkt->pts == AV_NOPTS_VALUE) pkt->pts = pkt->dts;
        if (pkt->dts == AV_NOPTS_VALUE) {
            pkt->pts = pkt->dts = count ? last+step : 0;
        } else {
            if (initial == AV_NOPTS_VALUE) initial = pkt->dts - (count ? last+step : 0);
            pkt->dts -= initial;
            pkt->pts -= initial;
        }
        if (count && pkt->dts <= last) {
            pkt->pts += last + step - pkt->dts;
            pkt->dts = last + step;
        }
        if (count && pkt->dts - last > step*2 && step > 1) {
            if (++gaps <= 3) fprintf(stderr,"视频时间戳存在间隔 %.3f 秒，请核对码流。\n",
                                     (pkt->dts-last)*av_q2d(src->time_base));
        }
        last = pkt->dts;
        if (seconds && av_compare_ts(last + step/2,src->time_base,seconds,(AVRational){1,1})>=0) {
            ok = count > 0;
            break;
        }
        if (pkt->duration <= 0) pkt->duration = step;
        av_packet_rescale_ts(pkt,src->time_base,dst->time_base);
        pkt->pos = -1;
        pkt->stream_index = dst->index;
        if (av_interleaved_write_frame(out,pkt)<0 || io->error<0) break;
        ++count;
    }
    if (count) printf("接收耗时 %.2f 秒，时间戳间隔异常 %d 次\n",
                       (av_gettime_relative() - first_written)/1e6, gaps);
    if (av_write_trailer(out)<0) ok = false;
    avio_flush(io);
    if (io->error<0) ok = false;
done:
    av_packet_free(&pkt);
    avformat_free_context(out);
    if (io) av_freep(&io->buffer);
    avio_context_free(&io);
    avformat_close_input(&in);
    // A second stop signal during finalization must not break a durable save.
    while (fsync(fd)) {
        if (errno == EINTR) continue;
        perror("同步录像文件失败");
        ok = false;
    }
    if (close(fd)) ok = false;
    if (ok && renameat2(AT_FDCWD,temp,AT_FDCWD,file,RENAME_NOREPLACE)) {
        perror(file);
        ok = false;
    }
    if (ok) printf("已保存 %" PRId64 " 个视频包到 %s\n",count,file);
    else if (count) fprintf(stderr,"录像不完整，已保留片段 %s\n",temp);
    else { unlink(temp); fprintf(stderr,"没有录到有效视频。\n"); }
    return ok;
}


struct client {
    int fd;
    bool ready;
    unsigned char *pending;
    size_t used, sent;
    int64_t since;
};

static void drop(struct client *c)
{
    if (c->fd>=0) close(c->fd);
    free(c->pending);
    *c = (struct client){.fd = -1};
}

static int browser_listen(void)
{
    int fd = socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    if (fd < 0) return -1;
    int one=1;
    setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof one);
    struct sockaddr_in addr = {.sin_family=AF_INET,.sin_port=htons(WEB_PORT),
                               .sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    if (bind(fd,(void *)&addr,sizeof addr)<0 || listen(fd,8)<0) {
        perror("Preview port 8088");
        close(fd);
        return -1;
    }
    printf("浏览器预览 http://127.0.0.1:%d/ （SSH 转发端口 %d）\n",WEB_PORT,WEB_PORT);
    fflush(stdout);
    return fd;
}

static bool accept_http(struct client *c)
{
    static const char head[] =
        "HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=ipcframe\r\n"
        "Cache-Control: no-store\r\nCross-Origin-Resource-Policy: same-origin\r\n"
        "X-Frame-Options: DENY\r\nConnection: close\r\n\r\n";
    char buf[4096];
    int n = recv(c->fd,buf,sizeof buf-1,MSG_PEEK);
    if (n > 0) {
        buf[n] = 0;
        if (!strstr(buf,"\r\n\r\n")) return n < (int)sizeof buf-1;
        if (strncmp(buf,"GET / HTTP/1.",13)) return false;
        char *host = strcasestr(buf,"\r\nHost: ");
        if (!host) return false;
        host += 8;
        if (strncmp(host,"127.0.0.1:",10) && strncmp(host,"localhost:",10) &&
            strncmp(host,"[::1]:",6)) return false;
        if (recv(c->fd,buf,n,0)!=n ||
            send(c->fd,head,sizeof head-1,MSG_NOSIGNAL)!=sizeof head-1) return false;
        c->ready = true;
        return true;
    }
    return n<0 && errno==EAGAIN && av_gettime_relative()-c->since<3*SEC;
}

/* Browser clients never block the recorder. At most one unfinished frame per
 * viewer, skip superseded frames when the SSH tunnel is slower than the camera. */
static void web_frame(int listener, struct client *clients, XImage *img)
{
    int fd = accept4(listener,NULL,NULL,SOCK_NONBLOCK|SOCK_CLOEXEC);
    bool wanted = false;
    for (int i=0;i<CLIENTS;i++) {
        struct client *c = clients+i;
        if (c->fd<0 && fd>=0) {
            int limit = 65536;
            setsockopt(fd,SOL_SOCKET,SO_SNDBUF,&limit,sizeof limit);
            c->fd=fd; fd=-1; c->since=av_gettime_relative();
        }
        if (c->fd<0) continue;
        if (!c->ready && !accept_http(c)) drop(c);
        if (c->ready && !c->pending) wanted=true;
    }
    if (fd>=0) close(fd);

    unsigned char *jpeg = NULL;
    unsigned long size=0;
    if (wanted) {
        struct jpeg_compress_struct enc;
        struct jpeg_error_mgr err;
        enc.err = jpeg_std_error(&err);
        jpeg_create_compress(&enc);
        jpeg_mem_dest(&enc,&jpeg,&size);
        enc.image_width = img->width;
        enc.image_height = img->height;
        enc.input_components = 4;
        enc.in_color_space = JCS_EXT_BGRX;
        jpeg_set_defaults(&enc);
        jpeg_set_quality(&enc,72,TRUE);
        jpeg_start_compress(&enc,TRUE);
        while (enc.next_scanline<enc.image_height) {
            JSAMPROW row=(unsigned char *)img->data+enc.next_scanline*img->bytes_per_line;
            jpeg_write_scanlines(&enc,&row,1);
        }
        jpeg_finish_compress(&enc);
        jpeg_destroy_compress(&enc);
    }
    for (int i=0;i<CLIENTS;i++) {
        struct client *c=clients+i;
        if (!c->ready) continue;
        if (!c->pending && jpeg) {
            c->pending=malloc(size+160);
            if (!c->pending) { drop(c); continue; }
            int h=snprintf((char *)c->pending,156,
                "--ipcframe\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\n\r\n", size);
            memcpy(c->pending+h,jpeg,size);
            memcpy(c->pending+h+size,"\r\n",2);
            c->used=h+size+2;
            c->sent=0;
            c->since=av_gettime_relative();
        }
        if (!c->pending) continue;
        ssize_t n=send(c->fd,c->pending+c->sent,c->used-c->sent,MSG_NOSIGNAL);
        if (n<0 && errno==EAGAIN && av_gettime_relative()-c->since<2*SEC) continue;
        if (n<=0) { drop(c); continue; }
        c->sent+=(size_t)n;
        if (c->sent==c->used) { free(c->pending); c->pending=NULL; }
    }
    free(jpeg);
}


#include <X11/keysym.h>

static void check_hdmi(void)
{
    const char *paths[] = {"/sys/class/drm/card0-HDMI-A-1/status",
                           "/sys/class/drm/card0-HDMI-A-2/status"};
    int disconnected = 0;
    for (size_t i=0; i<2; ++i) {
        char status[32];
        FILE *f = fopen(paths[i],"r");
        if (!f) continue;
        if (fgets(status,sizeof status,f) && !strncmp(status,"disconnected",12)) ++disconnected;
        fclose(f);
    }
    if (disconnected == 2)
        fprintf(stderr,"未检测到 HDMI 显示器，预览窗口仍会在主机桌面 :0 打开。\n");
}

/* The GUI uses a private socket instead of decoding its own browser MJPEG.
 * One frame in flight, one replaceable pending frame, no unbounded queue.
 * The sender thread may wait on its socket, but neither RTSP nor the recording
 * process ever waits for Qt to repaint/consume a frame. */
struct gui_sender {
    int fd;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    bool stopped, ready;
    uint8_t *pending;
    size_t size;
};

static void *gui_write(void *arg)
{
    struct gui_sender *g = arg;
    uint8_t *current = NULL;
    pthread_mutex_lock(&g->lock);
    while (!g->stopped) {
        while (!g->ready && !g->stopped) pthread_cond_wait(&g->wake, &g->lock);
        if (g->stopped) break;
        uint8_t *swap = current;
        current = g->pending;
        g->pending = swap;
        size_t length = g->size;
        g->ready = false;
        pthread_mutex_unlock(&g->lock);
        size_t off = 0;
        while (off < length) {
            ssize_t n = send(g->fd,current+off,length-off,MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            off += (size_t)n;
        }
        pthread_mutex_lock(&g->lock);
        if (off != length) g->stopped = true;
    }
    pthread_mutex_unlock(&g->lock);
    free(current);
    return NULL;
}

static bool gui_start(struct gui_sender *g)
{
    struct sockaddr_un a = {.sun_family=AF_UNIX};
    const char *s = getenv("IPC_GUI_SOCKET");
    if (!s || *s != '/' || strlen(s) >= sizeof a.sun_path) return false;
    strcpy(a.sun_path,s);
    int fd = socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    if (fd < 0) return false;
    struct ucred peer;
    socklen_t n = sizeof peer;
    if (connect(fd,(struct sockaddr *)&a,sizeof a) ||
        getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&n) || peer.uid!=getuid() ||
        fcntl(fd,F_SETFL,0)<0) {
        close(fd);
        return false;
    }
    g->fd=fd;
    if (pthread_create(&g->thread,NULL,gui_write,g)) {
        close(fd);
        g->fd=-1;
        return false;
    }
    return true;
}

static bool gui_push(struct gui_sender *g, const XImage *img)
{
    const size_t line = img->width*4;
    const size_t size = 12 + line*img->height;
    pthread_mutex_lock(&g->lock);
    if (g->stopped || (g->size && g->size != size)) {
        pthread_mutex_unlock(&g->lock);
        return false;
    }
    if (!g->pending) {
        g->pending = malloc(size);
        if (!g->pending) { pthread_mutex_unlock(&g->lock); return false; }
        g->size = size;
        uint32_t shape[2] = {htole32(img->width),htole32(img->height)};
        memcpy(g->pending,"BGRX",4);
        memcpy(g->pending+4,shape,8);
    }
    if (line == (size_t)img->bytes_per_line)
        memcpy(g->pending+12,img->data,size-12);
    else for (int y=0;y<img->height;y++)
        memcpy(g->pending+12+y*line,img->data+(size_t)y*img->bytes_per_line,line);
    g->ready=true;
    pthread_cond_signal(&g->wake);
    pthread_mutex_unlock(&g->lock);
    return true;
}

static void gui_close(struct gui_sender *g)
{
    if (g->fd >= 0) {
        pthread_mutex_lock(&g->lock);
        g->stopped=true;
        pthread_cond_signal(&g->wake);
        pthread_mutex_unlock(&g->lock);
        shutdown(g->fd,SHUT_RDWR);
        pthread_join(g->thread,NULL);
        close(g->fd);
        free(g->pending);
    }
    pthread_cond_destroy(&g->wake);
    pthread_mutex_destroy(&g->lock);
}

static bool preview_size(int w, int h, XImage *img)
{
    if (w<1 || h<1 || w>16384 || h>16384) return false;
    if (w>1280) { h=h*1280/w; w=1280; }
    if (h>800) { w=w*800/h; h=800; }
    if (w<1 || h<1) return false;
    img->width=w;
    img->height=h;
    return true;
}

static bool show_video(struct job *j, const char *url, unsigned seconds, unsigned outputs)
{
    struct client clients[CLIENTS];
    for (int i=0;i<CLIENTS;i++) clients[i]=(struct client){.fd=-1};
    int listener = (outputs&1) ? browser_listen() : -1;
    if (outputs&2) check_hdmi();
    Display *d = (outputs&2) ? XOpenDisplay(":0") : NULL;
    if ((outputs&2) && !d) fprintf(stderr,"无法打开主机桌面 :0。\n");
    struct gui_sender sender = {.fd=-1, .lock=PTHREAD_MUTEX_INITIALIZER,
                                .wake=PTHREAD_COND_INITIALIZER};
    bool gui = (outputs&4) && gui_start(&sender);
    if ((outputs&4) && !gui) fprintf(stderr,"无法连接上位机，请通过图形界面启动。\n");
    Window win=0;
    Atom wmclose=0;
    bool ok=false;
    AVFormatContext *in=NULL;
    AVCodecContext *decoder=NULL;
    AVPacket *pkt=av_packet_alloc();
    AVFrame *frame=av_frame_alloc();
    struct SwsContext *scale=NULL;
    uint8_t *sw_pixels=NULL;
    XImage img={0};
#ifdef IPC_GSTREAMER
    struct mpp_preview *mp=NULL;
#endif
    if (listener<0 && !d && !gui) goto end;
    int idx=input_open(j,url,&in);
    if (idx<0 || !pkt || !frame) goto end;
    AVCodecParameters *cp=in->streams[idx]->codecpar;
#ifdef IPC_GSTREAMER
    if (preview_size(cp->width,cp->height,&img))
        mp=mpp_preview_open(cp,img.width,img.height);
#endif
    int64_t frames=0;
    // A stream can keep delivering packets while producing no usable images.
    // Bound the software fallback as well as the wait for the next keyframe.
    int64_t frame_deadline=av_gettime_relative()+15*SEC;
    for (;;) {
        if (stopping(j)) { ok=frames>0; break; }
        int64_t now=av_gettime_relative();
        if (now>=frame_deadline) {
            fprintf(stderr,"预览长时间未收到有效画面。\n");
            break;
        }
        j->timeout=now+7*SEC;
        if (frame_deadline<j->timeout) j->timeout=frame_deadline;
        av_packet_unref(pkt);
        if (av_read_frame(in,pkt)<0) { ok=frames>0 && stopping(j); break; }
        if (pkt->stream_index!=idx) continue;
        const uint8_t *hw_pixels=NULL;
        int hw_pitch=0;
#ifdef IPC_GSTREAMER
        if (mp) {
            int rc=mpp_preview_decode(mp,pkt,&hw_pixels,&hw_pitch);
            if (!rc) continue;
            if (rc<0) {
                fprintf(stderr,"MPP 预览不可用，切换到软件解码。\n");
                mpp_preview_close(mp);
                mp=NULL;
                hw_pixels=NULL;
                frame_deadline=av_gettime_relative()+15*SEC;
            } else if (!frames) puts("预览解码 MPP");
        }
#endif
        if (!hw_pixels) {
            if (!decoder) {
                const AVCodec *codec=avcodec_find_decoder(cp->codec_id);
                if (!codec || !(decoder=avcodec_alloc_context3(codec)) ||
                    avcodec_parameters_to_context(decoder,cp)<0) goto end;
                decoder->thread_count=2;
                decoder->flags|=AV_CODEC_FLAG_LOW_DELAY;
                if (avcodec_open2(decoder,codec,NULL)<0) goto end;
                puts("预览解码 FFmpeg");
                fflush(stdout);
            }
            if (avcodec_send_packet(decoder,pkt)<0) continue;
        }
        while (hw_pixels || avcodec_receive_frame(decoder,frame)==0) {
            if (!frames && !hw_pixels && !preview_size(frame->width,frame->height,&img)) goto end;
            int w=img.width, h=img.height;
            if (hw_pixels) {
                // The GStreamer buffer remains mapped until the next decode.
                img.data=(char *)hw_pixels;
                img.bytes_per_line=hw_pitch;
            } else {
                if (!sw_pixels && !(sw_pixels=calloc((size_t)(h+1),w*4))) goto end;
                img.data=(char *)sw_pixels;
                img.bytes_per_line=w*4;
                scale=sws_getCachedContext(scale,frame->width,frame->height,frame->format,
                         w,h,AV_PIX_FMT_BGR0,SWS_FAST_BILINEAR,NULL,NULL,NULL);
                if (!scale) goto end;
                uint8_t *pixels[4]={sw_pixels};
                int stride[4]={img.bytes_per_line};
                if (sws_scale(scale,(const uint8_t * const *)frame->data,frame->linesize,
                              0,frame->height,pixels,stride)<=0) goto end;
            }
            if (!frames) {
                if (d) {
                    int sc=DefaultScreen(d);
                    img.depth=DefaultDepth(d,sc);
                    img.bits_per_pixel=32;
                    img.byte_order=LSBFirst;
                    img.format=ZPixmap;
                    img.bitmap_unit=img.bitmap_pad=32;
                    if (!XInitImage(&img)) goto end;
                    win=XCreateSimpleWindow(d,RootWindow(d,sc),0,0,w,h,0,0,0);
                    wmclose=XInternAtom(d,"WM_DELETE_WINDOW",False);
                    XSetWMProtocols(d,win,&wmclose,1);
                    XStoreName(d,win,"IPC live preview");
                    XSelectInput(d,win,KeyPressMask);
                    XMapRaised(d,win);
                }
                if (seconds) j->end=av_gettime_relative()+seconds*SEC;
                printf("正在预览 %d × %d\n",w,h);
                fflush(stdout);
            }
            frames++;
            frame_deadline=av_gettime_relative()+15*SEC;
            while (d && XPending(d)) {
                XEvent e;
                XNextEvent(d,&e);
                if ((e.type==ClientMessage && (Atom)e.xclient.data.l[0]==wmclose) ||
                    (e.type==KeyPress && XLookupKeysym(&e.xkey,0)==XK_Escape)) {
                    XDestroyWindow(d,win); XCloseDisplay(d); d=NULL;
                    if (listener<0 && !gui) { ok=true; goto end; }
                }
            }
            if (d) {
                XPutImage(d,win,DefaultGC(d,DefaultScreen(d)),&img,0,0,0,0,img.width,img.height);
                XFlush(d);
            }
            if (listener>=0) web_frame(listener,clients,&img);
            if (gui && !gui_push(&sender,&img)) {
                gui=false;
                if (listener<0 && !d) { ok=true; goto end; }
            }
            if (hw_pixels) break;
        }
    }
end:
    for (int i=0;i<CLIENTS;i++) drop(clients+i);
    if (listener>=0) close(listener);
    if (d) XCloseDisplay(d);
    gui_close(&sender);
#ifdef IPC_GSTREAMER
    mpp_preview_close(mp);
#endif
    free(sw_pixels);
    sws_freeContext(scale);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&decoder);
    avformat_close_input(&in);
    if (!ok) fprintf(stderr,"预览不可用或码流中断。\n");
    else printf("预览已结束。\n");
    fflush(stdout);
    return ok;
}

/* Only the recorder's own preview child may be stopped here. Its frame sink
 * or a stalled display driver must not hold the finished recording open. */
static bool finish_preview(pid_t child)
{
    int status=0;
    int64_t deadline=av_gettime_relative()+2*SEC;
    bool requested=false, forced=false;
    for (;;) {
        pid_t result=waitpid(child,&status,WNOHANG);
        if (result==child) return WIFEXITED(status) && WEXITSTATUS(status)==0;
        if (result<0) {
            if (errno==EINTR) continue;
            return false;
        }
        if (!requested) {
            kill(child,SIGINT);
            requested=true;
        }
        if (av_gettime_relative()>=deadline) {
            if (forced) return false;
            kill(child,SIGKILL);
            forced=true;
            deadline=av_gettime_relative()+500000;
        }
        av_usleep(10000);
    }
}

bool video_run(const char *record_url, const char *preview_url, const char *file,
               unsigned seconds, unsigned outputs, volatile sig_atomic_t *interrupted)
{
    if ((!preview_url && !record_url) || !interrupted || (preview_url && !(outputs&7)))
        return false;
    struct sockaddr_un addr={0};
    socklen_t len=endpoint(&addr);
    int ctrl=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0), one=1;
    if (ctrl<0 || setsockopt(ctrl,SOL_SOCKET,SO_PASSCRED,&one,sizeof one) ||
        bind(ctrl,(struct sockaddr *)&addr,len)) {
        perror("视频控制失败，请检查是否已运行录像或预览任务");
        if (ctrl>=0) close(ctrl);
        return false;
    }
    int loglevel=av_log_get_level();
    av_log_set_level(AV_LOG_QUIET); // library diagnostics may contain the RTSP URL
    avformat_network_init();
    struct job j={.control=ctrl,.signal=interrupted};
    bool ok;
    if (!record_url) ok=show_video(&j,preview_url,seconds,outputs);
    else {
        pid_t child=-1;
        if (preview_url) {
            pid_t owner=getpid();
            fflush(NULL);
            child=fork();
            if (child==0) {
                close(ctrl);
                j.parent=owner;
                _exit(show_video(&j,preview_url,0,outputs) ? 0 : 1);
            }
            if (child<0) perror("Preview fork");
        }
        ok=record_video(&j,record_url,file,seconds);
        if (child>0 && !finish_preview(child))
            fprintf(stderr,"预览意外结束，录像结果请单独核对。\n");
    }
    close(ctrl);
    avformat_network_deinit();
    av_log_set_level(loglevel);
    return ok;
}
