#include "gimbal_keys.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int64_t gimbal_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

// 终端支持 Kitty 键盘协议时，启用明确的按下、重复和松开事件。
// 启用失焦和带边界的粘贴报告，避免切换窗口后仍运动，或粘贴内容驱动云台。
#define TTY_START "\033[?1004h\033[?2004h\033[>3u\033[?u"
#define TTY_END   "\033[<u\033[?2004l\033[?1004l"

enum { INPUT_TIMEOUT = 450, REPEAT_GRACE = 1200, LEGACY_TIMEOUT = 120 };

static int window_start(struct keys *k, int dry)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair)) return -1;
    // 窗口独立运行，父进程独占串口。X11 意外断开时父进程仍能发停止帧。
    pid_t child = fork();
    if (child < 0) {
        close(pair[0]);
        close(pair[1]);
        return -1;
    }
    if (!child) {
        close(pair[0]);
        signal(SIGINT, SIG_IGN);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        _exit(gimbal_window(pair[1], dry));
    }
    close(pair[1]);
    k->fd = pair[0];
    k->child = child;
    return 0;
}

int keys_start(struct keys *k, enum input_mode mode, int dry)
{
    *k = (struct keys){.fd = STDIN_FILENO, .mode = mode};
    if (mode == CONTROL_PIPE) {
        struct stat st;
        if (fstat(k->fd, &st)) return -1;
        if (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)) return 0;
        fprintf(stderr, "--pipe 仅接受上位机控制管道。\n");
        errno = EINVAL;
        return -1;
    }
    if (mode == LOCAL_WINDOW) return window_start(k, dry);
    if (tcgetattr(k->fd, &k->saved)) {
        fprintf(stderr, "请在交互终端运行，或使用 --local 通过主机桌面控制。\n");
        return -1;
    }
    struct termios t = k->saved;
    cfmakeraw(&t);
    t.c_oflag = k->saved.c_oflag;
    if (tcsetattr(k->fd, TCSAFLUSH, &t)) return -1;
    k->notice = gimbal_ms() + INPUT_TIMEOUT;
    fputs(TTY_START, stdout);
    fflush(stdout);
    return 0;
}

void keys_close(struct keys *k)
{
    if (k->mode == CONTROL_PIPE) return;
    if (k->child) {
        close(k->fd);
        // X11 失去响应也不能让退出一直等待。
        kill(k->child, SIGTERM);
        while (waitpid(k->child, NULL, 0) < 0 && errno == EINTR) {}
    } else {
        fputs(TTY_END, stdout);
        fflush(stdout);
        if (tcsetattr(k->fd, TCSAFLUSH, &k->saved) && errno != EIO)
            perror("恢复终端");
    }
}

static enum direction arrow(char c)
{
    switch (c) {
    case 'A': return UP;
    case 'B': return DOWN;
    case 'C': return RIGHT;
    case 'D': return LEFT;
    default: return STOP;
    }
}

// 解析 CSI A、CSI 1;1:2A、CSI 1;1:3A 和 CSI 99;5u 等。
// 严格限制数值范围，未知序列不产生运动。重复键不得在失焦、停止后自行重启。
static int sequence(struct keys *k, int64_t now)
{
    char *s = k->seq + 2;
    if (!strcmp(s, "201~")) { k->pasting = 0; return 0; }
    if (k->pasting) return 0;
    if (!strcmp(s, "200~")) { k->pasting = 1; k->dir = STOP; return 0; }
    if (!strcmp(s, "O")) { k->unfocused = 1; k->dir = STOP; return 0; }
    if (!strcmp(s, "I")) { k->unfocused = 0; return 0; }
    if (!strcmp(s, "?3u")) {
        if (!k->enhanced) {
            puts("终端已启用松键事件。");
            fflush(stdout);
        }
        k->enhanced = 1;
        // 终端有响应并不能证明方向键仍然按着。只在等待首次自动重复时
        // 接受终端响应续期，且不得晚于 repeat_by。此后只接受真实重复事件。
        if (k->dir != STOP && now < k->expires && now < k->repeat_by) {
            k->expires = now + INPUT_TIMEOUT;
            if (k->expires > k->repeat_by) k->expires = k->repeat_by;
        }
        return 0;
    }
    if (k->unfocused) return 0;
    size_t len = strlen(s);
    char end = s[len - 1];
    s[len - 1] = 0;
    if (strspn(s,"0123456789:;") != len-1) return 0;
    int key = 1, mods = 1, type = 1, used = 0;
    if (*s && !(sscanf(s,"%5d;%3d:%1d%n",&key,&mods,&type,&used) == 3 && !s[used])
           && !(sscanf(s,"%5d;%3d%n",&key,&mods,&used) == 2 && !s[used])
           && !(sscanf(s,"%5d%n",&key,&used) == 1 && !s[used])) return 0;
    if (mods < 1 || type < 1 || type > 3) return 0;
    int modifiers = (mods - 1) & 63; // 忽略 NumLock 和 CapsLock
    if (end == 'u') {
        if (type != 3 && (key == 99 || key == 67) && (modifiers & 4)) return 1;
        if (type != 3 && (key == 32 || key == 27)) k->dir = STOP;
        return 0;
    }
    enum direction d = arrow(end);
    if (d == STOP || key != 1) return 0;
    if (type == 3) {
        if (d == k->dir) k->dir = STOP;
    } else if (!modifiers && (type == 1 || d == k->dir)) {
        k->dir = d;
        k->expires = now + (k->enhanced ? INPUT_TIMEOUT : LEGACY_TIMEOUT);
        k->repeat_by = type == 1 ? now + REPEAT_GRACE : 0;
    }
    return 0;
}

// 一个 read 可能分割或合并多个转义序列。只使用处理完这一批后的方向。
static int consume(struct keys *k, unsigned char c, int64_t now)
{
    if (c == 3) return 1;
    if (c == 27) { k->seq[0] = 27; k->used = 1; return 0; }
    if (c < 32 || c > 126) { k->used = 0; return 0; }
    if (!k->used) {
        if (c == ' ' && !k->pasting) k->dir = STOP;
        return 0;
    }
    if (k->used == 1 && c != '[' && c != 'O') { k->used = 0; return 0; }
    if (k->used >= sizeof k->seq - 1) { k->used = 0; return 0; }
    k->seq[k->used++] = (char)c;
    if (k->used < 3 || c < 64 || c > 126) return 0;
    k->seq[k->used] = 0;
    k->used = 0;
    return sequence(k, now);
}

static int window_update(struct keys *k, int64_t now)
{
    for (;;) {
        unsigned char state;
        ssize_t n = recv(k->fd, &state, 1, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return 0;
        if (n != 1) return -1;
        if (state == 'Q') return 1;
        if (state > RIGHT) return -1;
        k->dir = (enum direction)state;
        k->expires = now + 220;
    }
}

// QProcess 写入单字节方向作为心跳。失联先停车，等松键 S 后才允许恢复。
// 一次读取只保留最新方向，但 S 必须生效，防止同一方向重新按下时跳过停止。
static int pipe_update(struct keys *k, short revents, int64_t now)
{
    k->stop_first = 0;
    if (k->dir != STOP && now >= k->expires) {
        k->dir = STOP;
        k->need_release = 1;
        k->stop_first = 1;
    }
    if (revents & (POLLERR | POLLNVAL)) return -1;
    if (!(revents & POLLIN)) return (revents & POLLHUP) ? 1 : 0;
    unsigned char buf[64];
    ssize_t n = read(k->fd, buf, sizeof buf);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return 0;
    if (!n) return 1;
    if (n < 0 || (size_t)n == sizeof buf) return -1;
    for (ssize_t i = 0; i < n; ++i) {
        enum direction d;
        switch (buf[i]) {
        case 'Q': return 1;
        case 'S':
            k->dir = STOP;
            k->stop_first = 1;
            k->need_release = 0;
            continue;
        case 'U': d = UP; break;
        case 'D': d = DOWN; break;
        case 'L': d = LEFT; break;
        case 'R': d = RIGHT; break;
        default: return -1;
        }
        if (k->need_release) continue;
        k->dir = d;
        k->expires = now + 220;
    }
    return (revents & POLLHUP) ? 1 : 0;
}

int keys_update(struct keys *k, short revents)
{
    int64_t now = gimbal_ms();
    if (k->mode == CONTROL_PIPE) return pipe_update(k, revents, now);
    if (k->dir != STOP && now >= k->expires) k->dir = STOP;
    if (revents & POLLIN) {
        if (k->child) {
            int rc = window_update(k,now);
            if (rc) return rc;
        } else {
            unsigned char buf[512];
            ssize_t n = read(k->fd, buf, sizeof buf);
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
            if (n <= 0) return -1;
            for (ssize_t i = 0; i < n; ++i)
                if (consume(k, buf[i], now)) return 1;
        }
    }
    if (revents & (POLLHUP | POLLERR | POLLNVAL)) return -1;
    if (k->child) return 0;
    if (!k->enhanced && k->notice && now >= k->notice) {
        k->notice = 0;
        puts("终端未确认松键协议，按键连发中断约 120 ms 后停止。可改用 --local。");
        fflush(stdout);
    }
    // 首次自动重复前探测连接。重复开始后无需额外流量。
    if (k->enhanced && k->dir != STOP && k->repeat_by && now >= k->probe) {
        fputs("\033[?u", stdout);
        fflush(stdout);
        k->probe = now + 120;
    }
    return 0;
}
