#ifndef IPC_MPP_PREVIEW_H
#define IPC_MPP_PREVIEW_H

#include <libavcodec/avcodec.h>

struct mpp_preview;
struct mpp_preview *mpp_preview_open(const AVCodecParameters *cp, int w, int h);
struct mpp_preview *mpp_luma_open(const AVCodecParameters *cp);
/* 1 = packed BGRx or native Y plane (luma mode), valid until the next call.
 * 0 = decoder buffering, -1 = failed. */
int mpp_preview_decode(struct mpp_preview *mp, const AVPacket *pkt,
                       const uint8_t **pixels, int *pitch);
void mpp_preview_close(struct mpp_preview *mp);
#endif
