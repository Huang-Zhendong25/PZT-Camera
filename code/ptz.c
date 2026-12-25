#include "ptz.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

// 《JSON 对接文档 v118》setPtzControl。CLI 不接收任意数字指令。
enum kind { MOVE, LENS, ONCE, SAVE, RECALL, RESET_POSITION, STOP };
struct action {
    const char *name;
    int code;
    enum kind kind;
};

enum { STOP_CODE = 21, DEFAULT_SPEED = 50 };
static const struct action actions[] = {
    {"up",           1, MOVE},   {"down",          2, MOVE},
    {"left",         3, MOVE},   {"right",         4, MOVE},
    {"up-left",     71, MOVE},   {"down-left",    72, MOVE},
    {"up-right",    73, MOVE},   {"down-right",   74, MOVE},
    {"focus-in",     5, LENS},   {"focus-out",     6, LENS},
    {"iris-open",    7, LENS},   {"iris-close",    8, LENS},
    {"zoom-in",      9, LENS},   {"zoom-out",     10, LENS},
    {"digital-in", 115, LENS},   {"digital-out", 116, LENS},
    {"autofocus",   11, ONCE},   {"light",        13, ONCE},
    {"preset-set",  19, SAVE},   {"preset-go",    20, RECALL},
    {"reset",       69, RESET_POSITION},
    {"stop", STOP_CODE, STOP}
};
#define ACTION_COUNT (sizeof actions / sizeof actions[0])

void ptz_help(FILE *out)
{
    fputs("  ./ipc ptz <动作> <毫秒> [速度]\n"
          "    方向  up down left right up-left down-left up-right down-right\n"
          "    变倍  zoom-in zoom-out digital-in digital-out\n"
          "    聚焦  focus-in (+) focus-out (-)    光圈  iris-open iris-close\n"
          "    150～1000 毫秒后发停止指令。速度 1～100，默认 50。\n"
          "    方向可分别指定水平、垂直速度，例如 ./ipc ptz up-right 250 20 30\n"
          "  ./ipc ptz hold zoom-in|zoom-out|focus-in|focus-out\n"
          "    上位机管道控制：每 100 毫秒写 +，松开写 -。400 毫秒无心跳或断开即停。\n"
          "  ./ipc ptz stop                    停止控制\n"
          "  ./ipc ptz autofocus               辅助聚焦\n"
          "  ./ipc ptz light                   灯光\n"
          "  ./ipc ptz preset-set N --apply    保存当前位置到预置位 N（会覆盖）\n"
          "  ./ipc ptz preset-go N             调用预置位 N（1～255）\n"
          "  ./ipc ptz reset --apply           重置位置\n"
          "  兼容 ./ipc zoom in|out 毫秒，./ipc stop。\n"
          "  方向和速度需要球机机构。数字变倍取决于固件。\n"
          "  手册注明光圈、灯光、辅助聚焦可能无效果。断网时可能延迟停止。\n", out);
}

static bool number(const char *p, int min, int max, int *out)
{
    if (!*p || p[strspn(p, "0123456789")]) return false;
    long n = strtol(p, NULL, 10);
    if (n < min || n > max) return false;
    *out = (int)n;
    return true;
}

static int64_t monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

bool ptz_parse(int argc, char **argv, struct ptz_request *req)
{
    const char *name;
    bool hold = false;
    if (argc == 2 && !strcmp(argv[1], "stop")) {
        name = "stop";
    } else if (argc == 4 && !strcmp(argv[1], "zoom")) {
        if (!strcmp(argv[2], "in")) name = "zoom-in";
        else if (!strcmp(argv[2], "out")) name = "zoom-out";
        else return false;
    } else if (argc >= 3 && !strcmp(argv[1], "ptz")) {
        hold = argc == 4 && !strcmp(argv[2], "hold");
        name = hold ? argv[3] : argv[2];
    } else return false;

    const struct action *a = NULL;
    for (size_t i = 0; i < ACTION_COUNT; ++i) {
        if (!strcmp(actions[i].name, name)) {
            a = &actions[i];
            break;
        }
    }
    if (!a) return false;
    *req = (struct ptz_request){
        .cmd = a->code, .speed_h = DEFAULT_SPEED, .speed_v = DEFAULT_SPEED, .hold = hold
    };
    if (hold) {
        req->hold_since = monotonic_ms();
        if (req->hold_since < 0) return false;
        return !strcmp(name, "zoom-in") || !strcmp(name, "zoom-out")
            || !strcmp(name, "focus-in") || !strcmp(name, "focus-out");
    }
    switch (a->kind) {
    case STOP:
        return argc == 2 || argc == 3;
    case ONCE:
        return argc == 3;
    case RESET_POSITION:
        return argc == 4 && !strcmp(argv[3], "--apply");
    case SAVE:
        return argc == 5 && !strcmp(argv[4], "--apply")
               && number(argv[3], 1, 255, &req->speed_v);
    case RECALL:
        return argc == 4 && number(argv[3], 1, 255, &req->speed_v);
    case MOVE:
    case LENS:
        if (argc < 4 || argc > (a->kind == MOVE ? 6 : 5)) return false;
        if (!number(argv[3], 150, 1000, &req->ms)) return false;
        if (argc >= 5 && !number(argv[4], 1, 100, &req->speed_h)) return false;
        req->speed_v = req->speed_h;
        return argc < 6 || number(argv[5], 1, 100, &req->speed_v);
    }
    return false;
}

// 只有停止指令允许重试。断链时给网口重新协商留出时间。
static bool stop_ptz(struct session *s)
{
    int rejected = 0;
    for (int i = 0; i < 8; ++i) {
        if (camera_ptz(s, STOP_CODE, DEFAULT_SPEED, DEFAULT_SPEED, 900)) return true;
        if (i == 7) break;
        if (s->no_http_reply) {
            fprintf(stderr, "停止未确认，正在等待网络恢复并重试…\n");
            sleep(1);
        } else {
            if (++rejected == 3) break;
            usleep(50000);
        }
    }
    fprintf(stderr, "警告：未收到停止确认！请立即检查网线，用 ./ipc ptz stop 或 Web 端停止。\n");
    return false;
}

// stdin 为 GUI 的单向控制管道。心跳只延长许可，不重复发送启动动作。
enum control { PRESSED, RELEASED, PIPE_CLOSED, EXPIRED, BAD_INPUT };
enum { HEARTBEAT_MS = 400, START_ACK_MS = 180 };

static enum control hold_event(int timeout_ms, const volatile sig_atomic_t *interrupted)
{
    struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
    // 先把缓冲区读完。快速点击的 "+-"、已关闭的管道都不能误启动镜头。
    for (int i = 0; i < 8 && !*interrupted; ++i) {
        int n = poll(&input, 1, i ? 0 : timeout_ms);
        if (n == 0) return i ? PRESSED : EXPIRED;
        if (n < 0 || (input.revents & (POLLERR | POLLNVAL))) return BAD_INPUT;
        char buf[64];
        ssize_t size = read(STDIN_FILENO, buf, sizeof buf);
        if (size == 0) return PIPE_CLOSED;
        if (size < 0) return BAD_INPUT;
        for (ssize_t j = 0; j < size; ++j) {
            if (buf[j] == '-') return RELEASED;
            if (buf[j] != '+') return BAD_INPUT;
        }
    }
    return BAD_INPUT;
}

static bool hold_lens(struct session *s, const struct ptz_request *req,
                      const volatile sig_atomic_t *interrupted)
{
    struct stat st;
    if (fstat(STDIN_FILENO, &st) || !(S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode))) {
        fputs("长按模式需要上位机控制管道。\n", stderr);
        return false;
    }
    // 长时间网络预检可能积压过时的按下信号，必须等待新的心跳才能启动。
    int64_t ready = monotonic_ms();
    if (ready < 0) return false;
    enum control event = hold_event(HEARTBEAT_MS, interrupted);
    if (event == PRESSED && ready - req->hold_since >= HEARTBEAT_MS)
        event = hold_event(HEARTBEAT_MS, interrupted);
    if (event == RELEASED || event == PIPE_CLOSED) {
        puts("LENS_SKIPPED");
        return true;
    }
    if (event != PRESSED || *interrupted) {
        fputs("未收到有效按住信号，镜头未启动。\n", stderr);
        return false;
    }

    // 启动等待也计入首个心跳周期。无论该次应答是否收到，都必须尝试停止。
    int64_t start = monotonic_ms();
    if (start < 0) return false;
    bool started = camera_ptz(s, req->cmd, req->speed_h, req->speed_v, START_ACK_MS);
    if (started) {
        puts("LENS_STARTED");
        fflush(stdout);
    }
    event = EXPIRED;
    if (started) {
        int64_t elapsed = monotonic_ms() - start;
        if (elapsed >= 0 && elapsed < HEARTBEAT_MS) {
            event = hold_event(HEARTBEAT_MS - (int)elapsed, interrupted);
            while (event == PRESSED && !*interrupted)
                event = hold_event(HEARTBEAT_MS, interrupted);
        }
    }
    if (!stop_ptz(s)) return false;
    if (!started || *interrupted || event != RELEASED) {
        fputs(started && event == EXPIRED ? "镜头心跳超时，已收到停止确认。\n"
                                         : "镜头控制中断或启动未确认，已收到停止确认。\n", stderr);
        return false;
    }
    puts("LENS_STOPPED");
    return true;
}

static bool pulse(struct session *s, const struct ptz_request *req, const char *name,
                  const volatile sig_atomic_t *interrupted)
{
    struct timespec end;
    if (clock_gettime(CLOCK_MONOTONIC, &end)) return false;
    end.tv_nsec += req->ms * 1000000L;
    end.tv_sec += end.tv_nsec / 1000000000L;
    end.tv_nsec %= 1000000000L;
    if (*interrupted) return false;

    // 启动应答也计入时间。启动回包丢失不代表设备未动作，仍必须发停止。
    bool started = camera_ptz(s, req->cmd, req->speed_h, req->speed_v, req->ms);
    int wait_rc = 0;
    if (started && !*interrupted)
        wait_rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &end, NULL);
    if (!stop_ptz(s)) return false;
    if (!started || *interrupted || wait_rc) {
        fprintf(stderr, "动作中断或未确认启动，已收到停止确认。\n");
        return false;
    }
    printf("%s 指令已确认，设定间隔 %d 毫秒，已收到停止确认。\n", name, req->ms);
    return true;
}

bool ptz_run(struct session *s, const struct ptz_request *req,
             const volatile sig_atomic_t *interrupted)
{
    const struct action *a = NULL;
    for (size_t i = 0; i < ACTION_COUNT; ++i) {
        if (actions[i].code == req->cmd) {
            a = &actions[i];
            break;
        }
    }
    if (!a) return false;
    if (a->kind == STOP) {
        // 即使 PTZ 被锁定或另一个进程正在变焦，也必须允许手动停止。
        if (!stop_ptz(s)) return false;
        puts("已收到停止确认。");
        return true;
    }
    int lock = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
        fprintf(stderr, "无法独占 PTZ 控制，请确认没有其他动作正在执行。\n");
        if (lock >= 0) close(lock);
        return false;
    }
    bool ok = false;
    if (!*interrupted && camera_unlocked(s) && !*interrupted) {
        if (a->kind == MOVE || a->kind == LENS) {
            if (req->hold)
                ok = hold_lens(s, req, interrupted);
            else if (req->ms >= 150 && req->ms <= 1000)
                ok = pulse(s, req, a->name, interrupted);
        } else {
            // 预置位、复位等是单次操作。调用预置位可能发起自动定位。
            ok = camera_ptz(s, req->cmd, req->speed_h, req->speed_v, 2000);
            if ((!ok || *interrupted) && (a->kind == RECALL || a->kind == RESET_POSITION)) {
                stop_ptz(s);
                ok = false;
            }
            if (ok) printf("设备已应答 %s，请核对实际效果。\n", a->name);
        }
    }
    close(lock);
    return ok;
}
