#ifndef IPC_VIDEO_H
#define IPC_VIDEO_H

#include <stdbool.h>
#include <signal.h>

/* Supply record_url, preview_url or both. Zero seconds runs until stop.
 * URL strings stay in memory. outputs: 1=Browser, 2=HDMI, 3=both, 4=GUI.
 * GUI: IPC_GUI_SOCKET names a same-user AF_UNIX stream. Frame header =
 * "BGRX" + LE32 width + LE32 height, then packed 4-byte pixels, <= 1280x800.
 * Null path selects videos/<UTC>.mkv beside the executable. */
bool video_run(const char *record_url, const char *preview_url, const char *file,
               unsigned seconds, unsigned outputs, volatile sig_atomic_t *interrupted);
bool video_stop(void);

#endif
