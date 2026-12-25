#ifndef IPC_AUTH_H
#define IPC_AUTH_H
#include "camera.h"
bool auth_rtsp(const struct session *s, char out[128]);
bool auth_load(struct session *s, bool prompt);
bool auth_saved_only(struct session *s);
bool auth_save(struct session *s);
bool auth_change(struct session *s);
#endif
