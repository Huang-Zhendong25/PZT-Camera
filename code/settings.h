#ifndef IPC_SETTINGS_H
#define IPC_SETTINGS_H
#include "camera.h"
bool camera_temperature(struct session *s);
bool camera_clock(struct session *s, const char *value);
bool camera_settings(struct session *s, int count, char **args);
#endif
