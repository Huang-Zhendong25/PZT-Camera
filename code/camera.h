#ifndef CAMERA_H
#define CAMERA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <json-c/json.h>

struct device {
    const char *iface;
    const char *ip;
    unsigned port;
    const char *mac;  // 小写，冒号分隔
    const char *user;
};
extern const struct device camera;

// 会话只在进程生命周期内存在。
struct session {
    char digest[33];
    char password[128];
    uint32_t next_id;
    bool no_http_reply;
};

struct bytes {
    unsigned char *data;
    size_t len;
    size_t capacity;
    size_t limit;
};

json_object *camera_json(struct session *s, const char *name, json_object *params);
bool camera_ptz(struct session *s, int cmd, int speed_h, int speed_v, long timeout_ms);
bool camera_check(bool verbose);
bool camera_info(struct session *s);
bool camera_unlocked(struct session *s);
bool camera_snapshot(struct bytes *frame); // 成功时调用方释放 frame->data
bool take_photo(const char *file);
bool focus_sample(unsigned x, unsigned y);

#endif
