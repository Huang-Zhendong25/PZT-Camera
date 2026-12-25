#include "video.h"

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
    int len = snprintf(addr->sun_path+1, sizeof addr->sun_path-1, "ipc.video.%u",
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
    if (avformat_write_header(out,NULL)<0) goto done;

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
    if (fsync(fd)) ok = false;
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

static bool show_video(struct job *j, const char *url, unsigned seconds, unsigned outputs)
{
    struct client clients[CLIENTS];
    for (int i=0;i<CLIENTS;i++) clients[i]=(struct client){.fd=-1};
    int listener = (outputs&1) ? browser_listen() : -1;
    if (outputs&2) check_hdmi();
    Display *d = (outputs&2) ? XOpenDisplay(":0") : NULL;
    if ((outputs&2) && !d) fprintf(stderr,"无法打开主机桌面 :0。\n");
    if (listener<0 && !d) return false;
    Window win=0;
    Atom wmclose=0;
    bool ok=false;
    AVFormatContext *in=NULL;
    AVCodecContext *decoder=NULL;
    AVPacket *pkt=av_packet_alloc();
    AVFrame *frame=av_frame_alloc();
    struct SwsContext *scale=NULL;
    XImage img={0};
    int idx=input_open(j,url,&in);
    if (idx<0 || !pkt || !frame) goto end;
    AVCodecParameters *cp=in->streams[idx]->codecpar;
    const AVCodec *codec=avcodec_find_decoder(cp->codec_id);
    if (!codec || !(decoder=avcodec_alloc_context3(codec)) ||
        avcodec_parameters_to_context(decoder,cp)<0) goto end;
    decoder->thread_count=2;
    decoder->flags|=AV_CODEC_FLAG_LOW_DELAY;
    if (avcodec_open2(decoder,codec,NULL)<0) goto end;

    int frames=0;
    for (;;) {
        if (stopping(j)) { ok=frames>0; break; }
        j->timeout=av_gettime_relative()+7*SEC;
        av_packet_unref(pkt);
        if (av_read_frame(in,pkt)<0) { ok=frames>0 && stopping(j); break; }
        if (pkt->stream_index!=idx || avcodec_send_packet(decoder,pkt)<0) continue;
        while (avcodec_receive_frame(decoder,frame)==0) {
            if (!img.data) {
                int w=frame->width, h=frame->height;
                if (w<1 || h<1) goto end;
                if (w>1280) { h=h*1280/w; w=1280; }
                if (h>800) { w=w*800/h; h=800; }
                if (w<1 || h<1) goto end;
                img.width=w; img.height=h;
                img.data=calloc((size_t)(h+1),w*4);
                if (!img.data) goto end;
                img.bytes_per_line=w*4;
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
            scale=sws_getCachedContext(scale,frame->width,frame->height,frame->format,
                     img.width,img.height,AV_PIX_FMT_BGR0,SWS_FAST_BILINEAR,NULL,NULL,NULL);
            if (!scale) goto end;
            uint8_t *pixels[4]={(uint8_t *)img.data};
            int stride[4]={img.bytes_per_line};
            if (sws_scale(scale,(const uint8_t * const *)frame->data,frame->linesize,
                          0,frame->height,pixels,stride)<=0) goto end;
            frames++;
            while (d && XPending(d)) {
                XEvent e;
                XNextEvent(d,&e);
                if ((e.type==ClientMessage && (Atom)e.xclient.data.l[0]==wmclose) ||
                    (e.type==KeyPress && XLookupKeysym(&e.xkey,0)==XK_Escape)) {
                    XDestroyWindow(d,win); XCloseDisplay(d); d=NULL;
                    if (listener<0) { ok=true; goto end; }
                }
            }
            if (d) {
                XPutImage(d,win,DefaultGC(d,DefaultScreen(d)),&img,0,0,0,0,img.width,img.height);
                XFlush(d);
            }
            if (listener>=0) web_frame(listener,clients,&img);
        }
    }
end:
    for (int i=0;i<CLIENTS;i++) drop(clients+i);
    if (listener>=0) close(listener);
    if (d) XCloseDisplay(d);
    free(img.data);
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

bool video_run(const char *record_url, const char *preview_url, const char *file,
               unsigned seconds, unsigned outputs, volatile sig_atomic_t *interrupted)
{
    if ((!preview_url && !record_url) || !interrupted || (preview_url && !(outputs&3)))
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
        if (child>0) {
            int status=0;
            if (!waitpid(child,&status,WNOHANG)) {
                kill(child,SIGINT);
                while (waitpid(child,&status,0)<0 && errno==EINTR) {}
            }
            if (!WIFEXITED(status) || WEXITSTATUS(status))
                fprintf(stderr,"预览意外结束，录像结果请单独核对。\n");
        }
    }
    close(ctrl);
    avformat_network_deinit();
    av_log_set_level(loglevel);
    return ok;
}
