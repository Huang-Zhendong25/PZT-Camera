#ifndef IPC_IMAGE_FIELDS_H
#define IPC_IMAGE_FIELDS_H

#include <limits.h>

// CLI 和 Qt 共用取值范围。choices 为空时可连续调节，非空时按 low 开始编号。
// 固件未返回的字段不参与写入。曝光时间使用单独的离散快门档位。
struct param {
    const char *arg, *field;
    int low, high;
    const char *title, *choices;
};

static const struct param video[] = {
    // 由当前通道的 max_framerate 决定上限，不能对高帧率固件再套固定值。
    {"fps","frame_rate",1,INT_MAX,"帧率（帧/秒）",""},
    {"bitrate","bitrate",1,1000000,"码率（kbps）",""},
    {"gop","gop",1,65535,"关键帧间隔（帧）",""},
    {"rc","rc_mode",0,1,"码率控制","可变码率|固定码率"},
    {"profile","encode_profile",0,2,"编码档次","Baseline|Main|High"},
    {"codec","encode_type",1,6,"视频编码","H.264||MJPEG||H.265|H.265+"},
    {0,0,0,0,0,0}
};
static const struct param photo[] = {
    {"quality","encode_profile",0,5,"质量等级",""},
    {0,0,0,0,0,0}
};

static const int shutter_steps[] = {
    1,2,3,6,12,25,30,50,60,100,150,200,250,300,350,400,600,800,1000,2000,4000,8000,10000,0
};
static const struct param image[] = {
    {"brightness","brightness",0,255,"亮度",""},
    {"contrast","contrast",0,255,"对比度",""},
    {"sharpness","sharpness",0,255,"锐度",""},
    {"saturation","saturation",0,255,"饱和度",""},
    {"hue","hue",0,255,"色调",""},
    {"gamma","gamma",0,255,"伽马",""},
    {"blc","blc_level",0,255,"背光补偿",""},
    {"ae","auto_exposureEx",0,1,"曝光模式","自动|手动"},
    {"ae_priority","AE_strategy_mode",0,1,"曝光策略","高亮优先|弱光优先"},
    {"max_exposure","max_exposure",1,10000,"最长曝光时间",""},
    {"exposure","exposure_time",1,10000,"手动曝光时间",""},
    {"awb","auto_awb",0,1,"白平衡","自动|手动"},
    {"awb_scene","awb_auto_mode",0,5,"白平衡场景","场景 1|场景 2|场景 3|场景 4|场景 5|场景 6"},
    {"red","awb_red",0,255,"红色增益",""},
    {"green","awb_green",0,255,"绿色增益",""},
    {"blue","awb_blue",0,255,"蓝色增益",""},
    {"gain","auto_gain_mode",0,1,"增益模式","自动|手动"},
    {"max_again","auto_AGain_max",0,255,"模拟增益上限",""},
    {"max_dgain","auto_DGain_max",0,255,"数字增益上限",""},
    {"max_gain","max_sys_gain",0,255,"系统增益上限",""},
    {"again_en","manual_AGain_enable",0,1,"手动模拟增益","关闭|开启"},
    {"again","manual_AGain",0,255,"模拟增益值",""},
    {"dgain_en","manual_DGain_enable",0,1,"手动数字增益","关闭|开启"},
    {"dgain","manual_DGain",0,255,"数字增益值",""},
    {"defog","antiFog",0,1,"去雾","关闭|开启"},
    {"stabilize","antiDIS",0,1,"电子防抖","关闭|开启"},
    {0,0,0,0,0,0}
};

static const struct param advanced[] = {
    {"wdr","wdr_level",0,255,"数字宽动态",""},
    {"hlc","hlc_enable",0,5,"强光抑制","关闭|高|中|低|中高|中低"},
    {"denoise2","_2DNR_level",0,2,"2D 降噪","低|中|高"},
    {"denoise3","noiseReduction",0,3,"3D 降噪","关闭|低|中|高"},
    {"flicker","anti_flicker",0,3,"防闪烁","关闭|自动|50 Hz|60 Hz"},
    {"lowlight","low_farme_rate",0,1,"低照增强（慢快门）","关闭|开启"},
    {"color","color_black",0,2,"日夜色彩","彩色|自动|黑白"},
    {"mirror","mirror",0,1,"水平镜像","关闭|开启"},
    {"flip","flip",0,1,"垂直翻转","关闭|开启"},
    {"ldc","lens_correction",0,1,"镜头畸变校正","关闭|开启"},
    {"ldc_ratio","byLDC_Ratio",-300,300,"校正强度",""},
    {"ldc_x","byLDC_XOffset",0,128,"水平偏移",""},
    {"ldc_y","byLDC_YOffset",0,128,"垂直偏移",""},
    {0,0,0,0,0,0}
};
#endif
