#include "ptz.h"

#include <fcntl.h>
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

bool ptz_parse(int argc, char **argv, struct ptz_request *req)
{
    const char *name;
    if (argc == 2 && !strcmp(argv[1], "stop")) {
        name = "stop";
    } else if (argc == 4 && !strcmp(argv[1], "zoom")) {
        if (!strcmp(argv[2], "in")) name = "zoom-in";
        else if (!strcmp(argv[2], "out")) name = "zoom-out";
        else return false;
    } else if (argc >= 3 && !strcmp(argv[1], "ptz")) {
        name = argv[2];
    } else return false;

    const struct action *a = NULL;
    for (size_t i = 0; i < ACTION_COUNT; ++i) {
        if (!strcmp(actions[i].name, name)) {
            a = &actions[i];
            break;
        }
    }
    if (!a) return false;
    *req = (struct ptz_request){a->code, DEFAULT_SPEED, DEFAULT_SPEED, 0};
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
            if (req->ms >= 150 && req->ms <= 1000)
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
