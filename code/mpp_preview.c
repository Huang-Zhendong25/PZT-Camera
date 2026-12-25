#include "mpp_preview.h"
#ifdef IPC_GSTREAMER

#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <libavutil/time.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* Feed only compressed video into GStreamer. RTSP authentication and the single
 * TCP connection for preview stay in FFmpeg; the pipeline never gets a URL. */
struct mpp_preview {
    GstElement *pipeline, *src, *sink;
    GstBus *bus;
    GstSample *sample;
    GstVideoFrame map;
    const AVCodecParameters *cp;
    bool annex_b, mapped, started, luma;
    int w, h;
    int64_t last_output;
};

static void release_frame(struct mpp_preview *mp)
{
    if (mp->mapped) gst_video_frame_unmap(&mp->map);
    mp->mapped = false;
    if (mp->sample) gst_sample_unref(mp->sample);
    mp->sample = NULL;
}

void mpp_preview_close(struct mpp_preview *mp)
{
    if (!mp) return;
    release_frame(mp);
    // Let the Rockchip decoder drain queued device buffers before teardown.
    // Keep the timeout bounded even when a plugin has stopped producing frames.
    if (mp->started && mp->bus &&
        gst_app_src_end_of_stream(GST_APP_SRC(mp->src)) == GST_FLOW_OK) {
        GstMessage *end = gst_bus_timed_pop_filtered(mp->bus, 350 * GST_MSECOND,
                                                    GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        if (end) gst_message_unref(end);
    }
    if (mp->pipeline) gst_element_set_state(mp->pipeline, GST_STATE_NULL);
    if (mp->bus) gst_object_unref(mp->bus);
    if (mp->src) gst_object_unref(mp->src);
    if (mp->sink) gst_object_unref(mp->sink);
    if (mp->pipeline) gst_object_unref(mp->pipeline);
    free(mp);
}

static bool configure_source(struct mpp_preview *mp, bool avc)
{
    const AVCodecParameters *cp = mp->cp;
    mp->annex_b = !cp->extradata_size || cp->extradata[0] != 1;
    GstCaps *caps = gst_caps_new_simple(avc ? "video/x-h264" : "video/x-h265",
        "alignment", G_TYPE_STRING, "au",
        "stream-format", G_TYPE_STRING, mp->annex_b ? "byte-stream" : (avc ? "avc" : "hvc1"),
        NULL);
    if (!caps) return false;
    if (!mp->annex_b) {
        GstBuffer *extra = gst_buffer_new_allocate(NULL, cp->extradata_size, NULL);
        if (!extra) { gst_caps_unref(caps); return false; }
        gst_buffer_fill(extra, 0, cp->extradata, cp->extradata_size);
        gst_caps_set_simple(caps, "codec_data", GST_TYPE_BUFFER, extra, NULL);
        gst_buffer_unref(extra);
    }
    gst_app_src_set_caps(GST_APP_SRC(mp->src), caps);
    gst_caps_unref(caps);
    return true;
}

static struct mpp_preview *open_decoder(const AVCodecParameters *cp, int w, int h, bool luma)
{
    bool avc = cp->codec_id == AV_CODEC_ID_H264;
    const char *sw = getenv("IPC_PREVIEW_SOFTWARE");
    if ((sw && !strcmp(sw, "1")) || (!avc && cp->codec_id != AV_CODEC_ID_HEVC) ||
        w < 2 || h < 2 || cp->extradata_size < 0 || cp->extradata_size > 1024*1024 ||
        (cp->extradata_size && !cp->extradata) || !gst_init_check(NULL, NULL, NULL))
        return NULL;
    struct mpp_preview *mp = calloc(1, sizeof *mp);
    if (!mp) return NULL;
    mp->cp = cp;
    mp->luma = luma;
    mp->last_output = av_gettime_relative();
    mp->w = w;
    mp->h = h;
    /* Hardware plugin does colour conversion/resize. Bound both queues.
     * Drop decoded frames only; arbitrary compressed drops corrupt a GOP. */
    char desc[512], output[128];
    if (luma)
        strcpy(output, "format=NV12 ! video/x-raw,format=NV12");
    else
        snprintf(output, sizeof output, "format=BGRx width=%d height=%d ! video/x-raw,format=BGRx", w, h);
    snprintf(desc, sizeof desc,
        "appsrc name=source is-live=true do-timestamp=true format=time block=false ! "
        "%s config-interval=-1 ! mppvideodec %s ! appsink name=sink max-buffers=1 drop=true "
        "sync=false enable-last-sample=false wait-on-eos=false", avc ? "h264parse" : "h265parse", output);
    GError *err = NULL;
    mp->pipeline = gst_parse_launch(desc, &err);
    if (err) { g_error_free(err); goto fail; }
    if (!mp->pipeline || !GST_IS_BIN(mp->pipeline)) goto fail;
    mp->src = gst_bin_get_by_name(GST_BIN(mp->pipeline), "source");
    mp->sink = gst_bin_get_by_name(GST_BIN(mp->pipeline), "sink");
    mp->bus = gst_element_get_bus(mp->pipeline);
    if (!mp->src || !mp->sink || !mp->bus || !configure_source(mp, avc) ||
        gst_element_set_state(mp->pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        goto fail;
    return mp;
fail:
    mpp_preview_close(mp);
    return NULL;
}

struct mpp_preview *mpp_preview_open(const AVCodecParameters *cp, int w, int h)
{
    return open_decoder(cp, w, h, false);
}

struct mpp_preview *mpp_luma_open(const AVCodecParameters *cp)
{
    return open_decoder(cp, cp->width, cp->height, true);
}

int mpp_preview_decode(struct mpp_preview *mp, const AVPacket *pkt,
                       const uint8_t **pixels, int *pitch)
{
    release_frame(mp);
    bool key = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
    if (!mp->started) {
        // A malformed video stream may carry no random-access frames at all.
        if (!key) return av_gettime_relative() - mp->last_output < 8000000 ? 0 : -1;
        mp->started = true;
        mp->last_output = av_gettime_relative();
    }
    GstAppSrc *src = GST_APP_SRC(mp->src);
    if (pkt->size <= 0 || pkt->size > 16*1024*1024 ||
        gst_app_src_get_current_level_bytes(src) > 4*1024*1024) return -1;

    /* RTSP can deliver SPS, PPS and VPS exclusively via SDP. In that case the
     * FFmpeg stream extradata holds the Annex B parameter sets. */
    size_t extra = mp->annex_b && key ? (size_t)mp->cp->extradata_size : 0;
    GstBuffer *b = gst_buffer_new_allocate(NULL, extra + pkt->size, NULL);
    if (!b) return -1;
    if (extra) gst_buffer_fill(b, 0, mp->cp->extradata, extra);
    gst_buffer_fill(b, extra, pkt->data, pkt->size);
    if (!key) GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
    if (gst_app_src_push_buffer(src, b) != GST_FLOW_OK) return -1;
    mp->sample = gst_app_sink_try_pull_sample(GST_APP_SINK(mp->sink), 5 * GST_MSECOND);
    GstMessage *msg = gst_bus_pop_filtered(mp->bus, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    if (msg) { gst_message_unref(msg); return -1; }
    if (!mp->sample)
        return av_gettime_relative() - mp->last_output < 3000000 ? 0 : -1;

    GstVideoInfo info;
    if (!gst_video_info_from_caps(&info, gst_sample_get_caps(mp->sample)) ||
        GST_VIDEO_INFO_FORMAT(&info) != (mp->luma ? GST_VIDEO_FORMAT_NV12 : GST_VIDEO_FORMAT_BGRx) ||
        GST_VIDEO_INFO_WIDTH(&info) != mp->w || GST_VIDEO_INFO_HEIGHT(&info) != mp->h)
        return -1;
    if (!gst_video_frame_map(&mp->map, &info, gst_sample_get_buffer(mp->sample), GST_MAP_READ))
        return -1;
    mp->mapped = true;
    *pixels = GST_VIDEO_FRAME_PLANE_DATA(&mp->map, 0);
    *pitch = GST_VIDEO_FRAME_PLANE_STRIDE(&mp->map, 0);
    if (!*pixels || *pitch < mp->w * (mp->luma ? 1 : 4)) return -1;
    mp->last_output = av_gettime_relative();
    return 1;
}
#endif
