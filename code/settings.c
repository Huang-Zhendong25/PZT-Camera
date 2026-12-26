#include "settings.h"
#include "image_fields.h"
#include <limits.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int number(json_object *j, const char *key)
{
    json_object *v = json_object_object_get(j, key);
    return json_object_is_type(v, json_type_int) ? json_object_get_int(v) : INT_MIN;
}

static void add(json_object *obj, const char *name, int n)
{
    json_object_object_add(obj, name, json_object_new_int(n));
}

bool camera_temperature(struct session *s)
{
    json_object *j = camera_json(s, "get_DeviceInfo_Temperature", NULL);
    if (!j) return false;
    json_object *v = json_object_object_get(j, "temp");
    bool valid = json_object_is_type(v, json_type_double) || json_object_is_type(v, json_type_int);
    if (valid) printf("相机设备温度  temp=%g（按摄氏度显示）\n", json_object_get_double(v));
    else fprintf(stderr, "设备未返回数值型 temp。\n");
    json_object_put(j);
    return valid;
}

#define BEIJING (8 * 3600)

static bool parse_time(const char *value, time_t *result)
{
    if (!strcmp(value, "sync")) {
        *result = time(NULL);
        return *result > 0;
    }
    struct tm date = {0};
    char normalized[40];
    const char *fmt = "%Y-%m-%d %H:%M:%S";
    const char *end = strptime(value, fmt, &date);
    if (!end || *end) return false;
    time_t local = timegm(&date);
    if (!strftime(normalized, sizeof normalized, "%Y-%m-%d %H:%M:%S", &date)
        || strcmp(normalized, value)) return false;
    *result = local - BEIJING;
    return *result >= 0 && *result <= UINT32_MAX;
}

bool camera_clock(struct session *s, const char *value)
{
    time_t desired = 0;
    if (value) {
        if (!parse_time(value, &desired)) {
            fprintf(stderr, "请输入有效的北京时间，格式为 YYYY-MM-DD HH:MM:SS。\n");
            return false;
        }
        fprintf(stderr, "setDevTime 会切换至手动校时模式。\n");
        json_object *obj = json_object_new_object();
        json_object_object_add(obj, "time_stamp", json_object_new_int64(desired));
        json_object *ack = camera_json(s, "setDevTime", obj);
        json_object_put(obj);
        if (!ack) return false;
        json_object_put(ack);
    }
    json_object *j = camera_json(s, "getDevTime", NULL);
    if (!j) return false;
    json_object *stamp = json_object_object_get(j, "deviceTime");
    time_t utc = json_object_get_int64(stamp);
    struct tm date;
    char buf[48];
    bool ok = json_object_is_type(stamp, json_type_int) && utc >= 0 && utc <= UINT32_MAX;
    if (ok) {
        time_t local = utc + BEIJING;
        ok = gmtime_r(&local, &date) && strftime(buf, sizeof buf, "%F %T", &date);
    }
    if (ok) {
        printf("相机时间  %s UTC+8，和主机相差 %+.0f 秒\n", buf, difftime(utc, time(NULL)));
        printf("timeZone=%d  timeZoneMode=%d  ntp_enable=%d\n",
               number(j,"timeZone"), number(j,"timeZoneMode"), number(j,"ntp_enable"));
        if (value && (utc < desired - 2 || utc > desired + 10)) {
            fprintf(stderr, "设备已应答，但时间回读与目标不符，请复核。\n");
            ok = false;
        }
    } else fprintf(stderr, "未取得有效 deviceTime。\n");
    json_object_put(j);
    return ok;
}

enum { MAIN = 0, SUB = 1, PHOTO = 255, IMAGE = -1, ADVANCED = -2 };

static json_object *get_settings(struct session *s, int channel)
{
    if (channel == ADVANCED) return camera_json(s, "getImageAdjustmentEx", NULL);
    if (channel == IMAGE) return camera_json(s, "getImageAdjustment", NULL);
    json_object *req = json_object_new_object();
    add(req, "channel", channel);
    json_object *j = camera_json(s, "getVencConf", req);
    json_object_put(req);
    if (j && number(j, "channel") != channel) {
        fprintf(stderr, "设备返回的通道与请求不符，不写配置。\n");
        json_object_put(j);
        return NULL;
    }
    return j;
}

static bool resolutions(json_object *j, const char *want, json_object *dst)
{
    json_object *list = json_object_object_get(j, "pixel_list");
    if (!json_object_is_type(list, json_type_array)) return false;
    for (size_t i = 0; i < json_object_array_length(list); i++) {
        json_object *item = json_object_array_get_idx(list, i);
        int w = number(item, "width"), h = number(item, "height");
        if (w <= 0 || h <= 0) continue;
        char key[48];
        snprintf(key, sizeof key, "%dx%d", w, h);
        if (!want) printf(" %s", key);
        else if (!strcmp(want, key)) {
            add(dst,"pic_width",w);
            add(dst,"pic_height",h);
            return true;
        }
    }
    return false;
}

static int frame_limit(json_object *j)
{
    json_object *field = json_object_object_get(j, "max_framerate");
    if (!json_object_is_type(field, json_type_int)) return 0;
    int64_t n = json_object_get_int64(field);
    return n > 0 && n <= INT_MAX ? (int)n : 0;
}

static void show(json_object *j, int ch, const struct param *table)
{
    if (ch >= 0) {
        printf("channel=%d  size=%dx%d  可选分辨率", ch, number(j,"pic_width"), number(j,"pic_height"));
        resolutions(j, NULL, NULL);
        putchar('\n');
        if (ch != PHOTO) {
            int limit = frame_limit(j);
            if (limit) printf("max_fps=%d  ",limit);
            else printf("max_fps=unknown  ");
        }
    }
    for (const struct param *p = table; p->arg; ++p)
        if (number(j,p->field) != INT_MIN) printf("%s=%d  ",p->arg,number(j,p->field));
    putchar('\n');
}

static bool parse_option(json_object *current, json_object *dst, const struct param *table,
                         const char *text)
{
    if ((table == video || table == photo) && !strncmp(text, "size=", 5))
        return !json_object_object_get(dst, "pic_width") && resolutions(current, text+5, dst);
    for (const struct param *p = table; p->arg; ++p) {
        size_t len = strlen(p->arg);
        if (strncmp(text,p->arg,len) || text[len] != '=') continue;
        const char *v = text + len + 1;
        const int old = number(current,p->field);
        if (old < p->low || old > p->high || json_object_object_get(dst,p->field)) return false;
        const char *digits = v + (*v == '-' && p->low < 0);
        if (!*digits || digits[strspn(digits,"0123456789")]) return false;
        errno = 0;
        long n = strtol(v, NULL, 10);
        if (errno || n < p->low || n > p->high) return false;
        if (!strcmp(p->arg,"codec") && n != 1 && n != 3 && n != 5 && n != 6) return false;
        if (!strcmp(p->arg,"fps")) {
            int limit = frame_limit(current);
            if (!limit || old > limit) {
                fprintf(stderr, "设备未返回有效的帧率上限，帧率暂不可修改。\n");
                return false;
            }
            if (n > limit) {
                fprintf(stderr, "当前通道上报的帧率上限为 %d 帧/秒，请核对相机当前设置。\n", limit);
                return false;
            }
        }
        if (!strcmp(p->arg,"exposure") || !strcmp(p->arg,"max_exposure")) {
            const int *step = shutter_steps;
            while (*step && *step != n) ++step;
            if (!*step) return false;
        }
        add(dst,p->field,(int)n);
        return true;
    }
    return false;
}

bool camera_settings(struct session *s, int count, char **args)
{
    int ch;
    if (!strcmp(args[0],"photo")) ch = PHOTO;
    else if (!strcmp(args[0],"main")) ch = MAIN;
    else if (!strcmp(args[0],"sub")) ch = SUB;
    else if (!strcmp(args[0],"image")) ch = IMAGE;
    else if (!strcmp(args[0],"advanced")) ch = ADVANCED;
    else { fprintf(stderr, "可选 photo、main、sub、image、advanced。\n"); return false; }
    const struct param *table = ch == ADVANCED ? advanced : ch == IMAGE ? image : ch == PHOTO ? photo : video;
    json_object *cur = get_settings(s,ch);
    if (!cur) return false;
    show(cur,ch,table);
    if (count == 1) { json_object_put(cur); return true; }
    bool ok = false;
    json_object *req = json_object_new_object();
    if (count < 3 || strcmp(args[count-1],"--apply")) {
        fprintf(stderr, "写入参数须以 --apply 结尾。\n");
        goto done;
    }
    for (int i = 1; i < count - 1; ++i) {
        if (!parse_option(cur,req,table,args[i])) {
            fprintf(stderr, "第 %d 个参数不支持、超限或重复，未写入。\n",i);
            goto done;
        }
    }
    if (ch == IMAGE) {
        // 基础接口要求 antiDIS，用户主动切换电子防抖时不能用原值覆盖。
        if (!json_object_object_get(req, "antiDIS")) {
            int dis = number(cur,"antiDIS");
            if (dis < 0 || dis > 1) {
                fprintf(stderr,"缺少有效的电子防抖状态，未写入图像参数。\n");
                goto done;
            }
            add(req,"antiDIS",dis);
        }
    } else if (ch == ADVANCED) {
        // v118 指定 ai_isp 必填。部分固件仅在基础页返回它，高级页按设备网页只传变动项。
        int isp = number(cur,"ai_isp");
        if (isp == 0 || isp == 1) add(req,"ai_isp",isp);
    } else {
        add(req,"channel",ch);
        // Web 抓拍页使用 channel=255 和质量 0..5，不能套用主码流的 profile 范围。
        if (number(cur,"encode_type") < 0) goto done;
        if (!json_object_object_get(req,"encode_type")) add(req,"encode_type",number(cur,"encode_type"));
        fprintf(stderr,"部分编码设置可能导致设备重启或需重启后生效。\n");
    }
    const char *method = ch == IMAGE ? "setImageAdjustment" :
                         ch == ADVANCED ? "setImageAdjustmentEx" : "setVencConf";
    json_object *reply = camera_json(s,method,req);
    if (!reply) goto done;
    json_object_put(reply);
    puts("设备已应答，正在回读参数。");
    json_object *after = get_settings(s,ch);
    if (!after) goto done;
    show(after,ch,table);
    ok = true;
    json_object_object_foreach(req, key, val) {
        if (number(after,key) != json_object_get_int(val)) {
            fprintf(stderr,"%s 回读不一致，请检查固件支持情况或是否需要重启。\n",key);
            ok = false;
        }
    }
    json_object_put(after);
done:
    json_object_put(cur);
    json_object_put(req);
    return ok;
}
