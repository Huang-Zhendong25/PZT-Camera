#ifndef IPC_GIMBAL_KEYS_H
#define IPC_GIMBAL_KEYS_H

#include <stdint.h>
#include <termios.h>
#include <sys/types.h>

enum direction { STOP, UP, DOWN, LEFT, RIGHT };
enum input_mode { BURST, TERMINAL, LOCAL_WINDOW, CONTROL_PIPE };

struct keys {
    int fd;
    enum input_mode mode;
    int stop_first, need_release;
    pid_t child;
    enum direction dir;
    int64_t expires, probe, notice, repeat_by;
    struct termios saved;
    int enhanced, unfocused, pasting;
    char seq[48];
    size_t used;
};

int64_t gimbal_ms(void);
int keys_start(struct keys *k, enum input_mode mode, int dry);
// 根据当前输入更新 dir。0 继续，1 正常退出，-1 输入中断。
int keys_update(struct keys *k, short revents);
void keys_close(struct keys *k);
int gimbal_window(int channel, int dry);
#endif
