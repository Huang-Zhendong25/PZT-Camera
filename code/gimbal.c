#include "gimbal.h"
#include "gimbal_keys.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

// 来自独立云台“上位机/指令.jpg”。地址 01，速度 20 (十六进制)。
// 仅允许文档中的五帧，不向相机 Web PTZ 发送任何命令。
enum { FRAME_SIZE = 7, MAX_BURST_MS = 60000 };
#define SERIAL_SPEED B9600  // 独立云台固定 9600 8N1
static const struct {
    const char *name;
    uint8_t bytes[FRAME_SIZE];
} frames[] = {
    [STOP]  = { "stop",  {0xff, 1, 0, 0x00, 0x00, 0x00, 0x01} },
    [UP]    = { "up",    {0xff, 1, 0, 0x08, 0x00, 0x20, 0x29} },
    [DOWN]  = { "down",  {0xff, 1, 0, 0x10, 0x00, 0x20, 0x31} },
    [LEFT]  = { "left",  {0xff, 1, 0, 0x04, 0x20, 0x00, 0x25} },
    [RIGHT] = { "right", {0xff, 1, 0, 0x02, 0x20, 0x00, 0x23} },
};

struct options {
    enum direction dir;
    enum input_mode mode;
    const char *port;
    unsigned count;
    unsigned interval;
    int dry;
};

static volatile sig_atomic_t interrupted;

static void cancel(int sig)
{
    interrupted = sig;
}

static void help(FILE *out)
{
    fputs("独立云台  USB-RS485 / 9600 波特 / 8N1 / 地址 01\n"
          "  ./ipc gimbal list\n"
          "  ./ipc gimbal keys [--local|--pipe] [--interval 毫秒] [--port 设备] [--dry-run]\n"
          "    默认使用当前终端，--local 使用主机桌面键盘。方向键按住连发，默认 50 毫秒。\n"
          "    松键停止，空格停止，Ctrl+C 退出。无松键事件的终端采用 120 毫秒超时。\n"
          "    --pipe 供上位机使用。READY 后输入 U/D/L/R 心跳，S 停止，Q 退出。\n"
          "    管道 220 毫秒未续期自动停止，需先松键发 S，再重新按方向键。\n"
          "  ./ipc gimbal up|down|left|right [--count N] [--interval 毫秒] [--port 设备] [--dry-run]\n"
          "  ./ipc gimbal stop [--port 设备] [--dry-run]\n"
          "定次模式默认 1 帧、100 毫秒。第 N 帧后再等一个间隔，自动发送一帧停止。\n"
          "间隔 30～1000 毫秒，N × 间隔不超过 60000 毫秒。Ctrl+C 可提前停止。\n"
          "省略 --port 时仅自动选择唯一的 USB 串口。--dry-run 仅预览字节，不打开端口。\n"
          "本命令控制独立云台。相机模组的 PTZ 仍使用 ./ipc ptz。\n", out);
}

static int positive(const char *s, unsigned max, unsigned *value)
{
    if (!*s || s[strspn(s, "0123456789")]) return 0;
    unsigned long n = strtoul(s, NULL, 10);
    if (!n || n > max) return 0;
    *value = (unsigned)n;
    return 1;
}

static int parse(int argc, char **argv, struct options *o)
{
    int count = 0, interval = 0;
    *o = (struct options){.count = 1, .interval = 100};
    if (!strcmp(argv[2], "keys") || !strcmp(argv[2], "keyboard")) {
        o->mode = TERMINAL;
        o->interval = 50;
    } else {
        size_t i;
        for (i = 0; i < sizeof frames / sizeof frames[0]; ++i)
            if (!strcmp(frames[i].name, argv[2])) break;
        if (i == sizeof frames / sizeof frames[0]) return 0;
        o->dir = (enum direction)i;
    }
    for (int a = 3; a < argc; ++a) {
        const char *key = argv[a];
        if (!strcmp(key, "--dry-run") && !o->dry) { o->dry = 1; continue; }
        if (!strcmp(key, "--local") && o->mode == TERMINAL) { o->mode = LOCAL_WINDOW; continue; }
        if (!strcmp(key, "--pipe") && o->mode == TERMINAL) { o->mode = CONTROL_PIPE; continue; }
        if (++a == argc) return 0;
        const char *v = argv[a];
        if (!strcmp(key, "--port") && !o->port && v[0] == '/') {
            o->port = v;
        } else if (!strcmp(key, "--count") && !count && o->dir != STOP) {
            if (!positive(v, MAX_BURST_MS / 30, &o->count)) return 0;
            count = 1;
        } else if ((!strcmp(key, "--interval") || !strcmp(key, "--interval-ms"))
                   && !interval && (o->mode != BURST || o->dir != STOP)) {
            if (!positive(v, 1000, &o->interval)) return 0;
            interval = 1;
        } else return 0;
    }
    return o->interval >= 30 && o->count * o->interval <= MAX_BURST_MS;
}

static void dump_frame(enum direction dir, unsigned count)
{
    printf("%-5s x%u ", frames[dir].name, count);
    for (int i = 0; i < FRAME_SIZE; ++i) printf(" %02X", frames[dir].bytes[i]);
    putchar('\n');
}

static void preview(const struct options *o)
{
    printf("仅预览，不访问串口。9600 8N1，%s\n", o->port ? o->port : "自动选口");
    if (o->dir != STOP) {
        printf("帧起点间隔 %u ms，计划在开始后 %u ms 发送停止帧。\n",
               o->interval, o->interval * o->count);
        dump_frame(o->dir, o->count);
    }
    dump_frame(STOP, 1);
}

static int numbered(const char *s, const char *prefix)
{
    size_t n = strlen(prefix);
    return !strncmp(s, prefix, n) && s[n] && !s[n + strspn(s+n, "0123456789")];
}

// 模拟构建只允许伪终端，正式构建只允许 USB 串口或其稳定别名。
static int allowed(const char *path)
{
#ifdef GIMBAL_PTY_ONLY
    return numbered(path, "/dev/pts/");
#else
    return numbered(path, "/dev/ttyUSB") || numbered(path, "/dev/ttyACM");
#endif
}

static int enumerate(char path[PATH_MAX], int list)
{
    int count = 0;
#ifndef GIMBAL_PTY_ONLY
    const char *patterns[] = {"/dev/ttyUSB[0-9]*", "/dev/ttyACM[0-9]*"};
    for (size_t i = 0; i < sizeof patterns/sizeof patterns[0]; ++i) {
        glob_t found = {0};
        int r = glob(patterns[i], 0, NULL, &found);
        if (r && r != GLOB_NOMATCH) { globfree(&found); return -1; }
        for (size_t k = 0; k < found.gl_pathc; ++k) {
            const char *p = found.gl_pathv[k];
            struct stat st;
            if (!allowed(p) || lstat(p,&st) || !S_ISCHR(st.st_mode)) continue;
            if (!count) snprintf(path, PATH_MAX, "%s", p);
            ++count;
            if (list) printf("%s  %s\n", p, access(p,R_OK|W_OK) ? "无读写权限" : "可读写");
        }
        globfree(&found);
    }
#else
    (void)path;
    (void)list;
#endif
    if (!count) fprintf(stderr, "没有检测到 USB 串口，请检查 USB 转 485 连接。\n");
    if (count > 1) fprintf(stderr, "有多个 USB 串口，请用 --port 指定云台所接端口。\n");
    return count;
}

static int configure(int fd, struct termios *saved)
{
    if (tcgetattr(fd, saved)) return -1;
    struct termios t = *saved;
    cfmakeraw(&t);
    t.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
    t.c_cflag |= CS8 | CLOCAL | CREAD;
    t.c_iflag &= ~(tcflag_t)(IXON | IXOFF | IXANY);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (cfsetispeed(&t,SERIAL_SPEED) || cfsetospeed(&t,SERIAL_SPEED)) return -1;
    if (tcsetattr(fd, TCSANOW, &t)) return -1;
    // 某些驱动对不支持的参数仍报告设置成功，首次发送前回读。
    if (tcgetattr(fd, &t) || cfgetispeed(&t) != SERIAL_SPEED || cfgetospeed(&t) != SERIAL_SPEED
        || (t.c_cflag & (CSIZE | PARENB | CSTOPB | CRTSCTS)) != CS8
        || (t.c_iflag & (IXON | IXOFF | IXANY)) || (t.c_oflag & OPOST)) {
        (void)tcsetattr(fd, TCSANOW, saved);
        errno = EIO;
        return -1;
    }
    return 0;
}

// 处理短写和 EINTR。只补齐当前帧，避免将已经下发的运动帧重发。
static int send_frame(int fd, enum direction dir)
{
    size_t sent = 0;
    int64_t deadline = gimbal_ms() + 250;
    while (sent < FRAME_SIZE) {
        if (gimbal_ms() >= deadline) { errno = ETIMEDOUT; return -1; }
        ssize_t n = write(fd, frames[dir].bytes + sent, FRAME_SIZE - sent);
        if (n > 0) { sent += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd p = {fd, POLLOUT, 0};
            if (poll(&p, 1, 10) < 0 && errno != EINTR) return -1;
            continue;
        }
        if (!n) errno = EIO;
        return -1;
    }
    return 0;
}

// 以 Linux 设备号区分云台，by-id 别名与 ttyUSB 编号共享同一停止通道。
// 连接该本地抽象套接字就表示请求停止，只有同用户可用。
static socklen_t endpoint(struct sockaddr_un *addr, dev_t dev)
{
    addr->sun_family = AF_UNIX;
    int n = snprintf(addr->sun_path+1, sizeof addr->sun_path-1, "ipc.gimbal.%u.%u.%u",
                     (unsigned)geteuid(), major(dev), minor(dev));
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)n);
}

static int same_user(int fd)
{
    struct ucred cred;
    socklen_t length = sizeof cred;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &length) == 0 &&
           cred.uid == geteuid();
}

// 1 = 由正在连发的进程执行了停止，0 = 无连发进程，-1 = 结果未确认。
static int request_stop(dev_t dev)
{
    struct sockaddr_un addr = {0};
    socklen_t n = endpoint(&addr, dev);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&addr, n)) {
        int error = errno;
        close(fd);
        return error == ECONNREFUSED || error == ENOENT ? 0 : -1;
    }
    struct pollfd p = {fd, POLLIN, 0};
    char ack = 0;
    int ok = same_user(fd) && poll(&p, 1, 2000) > 0 && recv(fd, &ack, 1, 0) == 1 && ack == 'K';
    close(fd);
    return ok ? 1 : -1;
}

static int listen_stop(dev_t dev)
{
    struct sockaddr_un addr = {0};
    socklen_t n = endpoint(&addr, dev);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    if (bind(fd, (struct sockaddr *)&addr, n) || listen(fd, 4)) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

static int check_stop(struct pollfd *p, int *peer)
{
    if ((p[0].revents | p[1].revents) & (POLLERR | POLLHUP | POLLNVAL)) {
        errno = EIO;
        return -1;
    }
    if (p[0].revents & POLLIN) {
        int client = accept4(p[0].fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (client < 0) return errno == EAGAIN || errno == EINTR ? 0 : -1;
        if (same_user(client)) { *peer = client; return 1; }
        close(client);
    }
    return 0;
}

// 等待下一帧时也处理停止请求和拔线。单调时钟不受系统校时影响。
// 每次都以实际发送时刻为基准，CPU 忙时不追赶补发。
static int interval_wait(int fd, int listener, unsigned ms, int *peer)
{
    int64_t deadline = gimbal_ms() + ms;
    struct pollfd p[2] = {{listener, POLLIN, 0}, {fd, 0, 0}};
    while (!interrupted) {
        int64_t left = deadline - gimbal_ms();
        int wait = left <= 0 ? 0 : left > 20 ? 20 : (int)left;
        int rc = poll(p, 2, wait);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0) return -1;
        int stop = check_stop(p, peer);
        if (stop) return stop;
        if (left <= 0) return 0;
    }
    return 1;
}

static int stop_and_drain(int fd)
{
    if (send_frame(fd, STOP)) return -1;
    while (tcdrain(fd)) {
        if (errno != EINTR) return -1;
    }
    // 某些 USB 桥在主机队列清空时仍有数据在发送。恢复原串口参数前让最后一帧发完。
    struct timespec tail = {.tv_nsec = 12000000};
    while (nanosleep(&tail, &tail) && errno == EINTR) {}
    return 0;
}

static int finish_stop(int fd, int peer)
{
    int stopped = stop_and_drain(fd) == 0;
    if (peer >= 0) {
        (void)send(peer, stopped ? "K" : "E", 1, MSG_NOSIGNAL);
        close(peer);
    }
    return stopped;
}

static int transmit(int fd, int listener, const struct options *o)
{
    int peer = -1, error = 0;
    unsigned sent = 0;
    if (o->dir != STOP) {
        // 启动阶段若已有停止请求排队，直接发停止，不再发第一帧运动。
        int pending = interval_wait(fd, listener, 0, &peer);
        if (pending < 0) error = errno;
        for (unsigned i = 0; !pending && i < o->count && !interrupted; ++i) {
            if (send_frame(fd, o->dir)) { error = errno; break; }
            ++sent;
            int result = interval_wait(fd, listener, o->interval, &peer);
            if (result < 0) error = errno;
            if (result) break;
        }
    }
    // 无论正常结束、被中断，还是运动帧下发失败，都先尝试停止。
    int stopped = finish_stop(fd, peer);
    if (error) fprintf(stderr, "串口通信异常 (%s)。\n", strerror(error));
    if (!stopped) {
        fprintf(stderr, "警告：停止帧未确认发出，请立即检查云台并按现场方式停机！\n");
        return 1;
    }
    if (o->dir != STOP)
        printf("%s 已发送 %u/%u 帧，间隔 %u ms。%s\n", frames[o->dir].name,
               sent, o->count, o->interval, peer >= 0 ? "收到另一终端的停止请求。" : "");
    puts("已发送停止帧。请目视确认实际状态。");
    return error ? 1 : interrupted ? 128 + interrupted : 0;
}

// 定时发送由主进程调度，与操作系统键盘重复速率无关。松键/失焦/退出
// 立即进入停止路径，不等下一个运动帧的发送时刻。dry-run 时 fd 为 -1。
static int drive_keys(int fd, int listener, struct keys *keys, unsigned interval)
{
    struct pollfd p[] = {{listener, POLLIN, 0}, {fd, 0, 0}, {keys->fd, POLLIN, 0}};
    int peer = -1, failed = 0;
    enum direction active = STOP;
    int64_t next = 0;
    unsigned sent = 0;
    // 到达这里时串口已配置并上锁，外部 stop 通道也已建立。
    if (keys->mode == CONTROL_PIPE && (puts("READY") == EOF || fflush(stdout))) failed = 1;
    while (!failed && !interrupted) {
        int64_t left = next - gimbal_ms();
        int wait = active == STOP || left > 10 ? 10 : left > 0 ? (int)left : 0;
        if (poll(p, 3, wait) < 0) {
            if (errno == EINTR) continue;
            failed = 1;
            break;
        }
        int result = check_stop(p,&peer);
        if (!result) result = keys_update(keys,p[2].revents);
        if (result || interrupted) {
            failed = result < 0;
            break;
        }
        if (active != STOP && (keys->dir != active || keys->stop_first)) {
            if (fd >= 0 && send_frame(fd,STOP)) { failed = 1; break; }
            if (fd < 0) {
                printf("本次 %u 帧，松键或换向停止\n",sent);
                dump_frame(STOP,1);
                fflush(stdout);
            }
            active = STOP;
        }
        if (keys->dir == STOP || (active != STOP && gimbal_ms() < next)) continue;
        if (active == STOP) {
            sent = 0;
            active = keys->dir;
            if (fd < 0) { dump_frame(active,1); fflush(stdout); }
        }
        if (fd >= 0 && send_frame(fd,active)) { failed = 1; break; }
        ++sent;
        next = gimbal_ms() + interval;
    }
    if (fd >= 0 && !finish_stop(fd,peer)) {
        fprintf(stderr,"停止帧发送失败，请立即检查实物并按现场方式停机！\n");
        return 1;
    }
    if (fd < 0 && active != STOP) dump_frame(STOP,1);
    if (failed) fprintf(stderr,"键盘或串口连接中断，退出控制。\n");
    if (fd >= 0) puts("已发送停止帧，请确认实际状态。");
    return failed ? 1 : interrupted ? 128 + interrupted : 0;
}

static int run_port(const char *path, dev_t dev, const struct options *o, struct keys *keys)
{
    if (!keys && o->dir == STOP) {
        int rc = request_stop(dev);
        if (rc > 0) { puts("已取消剩余连发，原进程已发送停止帧。"); return 0; }
        if (rc < 0) {
            fprintf(stderr,"未确认连发进程发出停止帧，请立刻检查实际状态。\n");
            return 1;
        }
    }
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) { perror(path); return 1; }
    struct stat st;
    struct termios saved;
    int listener = -1, rc = 1;
    if (fstat(fd, &st) || !S_ISCHR(st.st_mode) || st.st_rdev != dev || !isatty(fd)) {
        fprintf(stderr,"串口设备已变化或不可用，已取消。\n");
        goto done;
    }
    if (flock(fd, LOCK_EX | LOCK_NB)) {
        fprintf(stderr,"串口正被占用，不能叠加动作。可用 ./ipc gimbal stop 提前结束。\n");
        goto done;
    }
    if (keys || o->dir != STOP) {
        listener = listen_stop(dev);
        if (listener < 0) { perror("无法建立停止通道"); goto done; }
    }
    if (configure(fd, &saved)) { perror("无法配置串口 9600 8N1"); goto done; }
    rc = keys ? drive_keys(fd,listener,keys,o->interval) : transmit(fd, listener, o);
    if (tcsetattr(fd, TCSANOW, &saved)) {
        perror("未恢复原串口参数");
        rc = 1;
    }
done:
    close(fd);
    if (listener >= 0) close(listener);
    return rc;
}

int gimbal_main(int argc, char **argv)
{
    char path[PATH_MAX];
    if (argc == 2 || (argc == 3 && (!strcmp(argv[2], "-h") || !strcmp(argv[2], "--help")))) {
        help(stdout);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[2], "list")) return enumerate(path, 1) < 0;
    struct options o;
    if (!parse(argc, argv, &o)) { help(stderr); return 2; }
    if (o.dry && o.mode == BURST) { preview(&o); return 0; }
    struct stat st = {0};
    if (!o.dry) {
        if (o.port) {
            if (!realpath(o.port, path)) { perror(o.port); return 1; }
        } else if (enumerate(path, 0) != 1) return 1;
        if (!allowed(path) || lstat(path, &st) || !S_ISCHR(st.st_mode)) {
            fprintf(stderr,"无效的 USB 串口。请使用 ./ipc gimbal list 核对。\n");
            return 1;
        }
    }
    struct sigaction sa = {.sa_handler = cancel};
    sigemptyset(&sa.sa_mask);
    const int signals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGTSTP};
    for (size_t i = 0; i < sizeof signals/sizeof signals[0]; ++i)
        if (sigaction(signals[i], &sa, NULL)) return 1;
    signal(SIGPIPE, SIG_IGN);
    if (o.mode != CONTROL_PIPE) {
        printf("独立云台  %s  9600 8N1\n", o.dry ? "仅演练，不打开串口" : path);
        fflush(stdout);
        if (o.mode == BURST) return run_port(path, st.st_rdev, &o, NULL);
        printf("%s键盘控制，间隔 %u ms。方向键按住运动，空格停止，Ctrl+C 退出。\n",
               o.mode == LOCAL_WINDOW ? "主机桌面窗口" : "当前终端", o.interval);
        fflush(stdout);
    }
    struct keys keys;
    if (keys_start(&keys, o.mode, o.dry)) { perror("键盘初始化失败"); return 1; }
    int rc = o.dry ? drive_keys(-1,-1,&keys,o.interval) : run_port(path,st.st_rdev,&o,&keys);
    keys_close(&keys);
    puts("已退出键盘控制。");
    return rc;
}
