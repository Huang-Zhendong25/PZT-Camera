#ifndef IPC_PTZ_H
#define IPC_PTZ_H

#include "camera.h"
#include <signal.h>
#include <stdio.h>

struct ptz_request {
    int cmd;
    int speed_h;
    int speed_v;  // 设置、调用预置位时表示编号 1～255
    int ms;       // 只对持续动作计时
};

void ptz_help(FILE *out);

// 传入程序完整的 argc、argv。解析阶段不访问网络。
bool ptz_parse(int argc, char **argv, struct ptz_request *req);
bool ptz_run(struct session *s, const struct ptz_request *req,
             const volatile sig_atomic_t *interrupted);

#endif
