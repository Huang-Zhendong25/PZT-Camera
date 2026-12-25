#include "camera.h"

#include <curl/curl.h>
#include <json-c/json.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MAX_REPLY (128U * 1024U)
#define MAX_PHOTO (32U * 1024U * 1024U)

static size_t receive(char *p, size_t size, size_t count, void *user)
{
    struct bytes *b = user;
    if (size && count > (b->limit - b->len) / size) return 0;
    size_t n = size * count;
    if (!n) return 0;
    size_t need = b->len + n + 1;
    if (need > b->capacity) {
        size_t cap = b->capacity ? b->capacity : 4096;
        while (cap < need) cap *= 2;
        if (cap > b->limit + 1) cap = b->limit + 1;
        unsigned char *data = realloc(b->data, cap);
        if (!data) return 0;
        b->data = data;
        b->capacity = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
    return n;
}

// 禁用环境代理、跳转和连接复用。含认证信息的 URL 不能写入日志。
static bool http_get(CURL *c, const char *path, long timeout, struct bytes *b)
{
    char url[6144], iface[64];
    int n = snprintf(url, sizeof url, "http://%s:%u%s", camera.ip, camera.port, path);
    if (n < 0 || (size_t)n >= sizeof url) return false;
    snprintf(iface, sizeof iface, "if!%s", camera.iface);
    CURLcode rc;
#define SET(opt, value) do { rc = curl_easy_setopt(c, opt, value); if (rc) goto done; } while (0)
    SET(CURLOPT_PROXY, "");
    SET(CURLOPT_FOLLOWLOCATION, 0L);
    SET(CURLOPT_INTERFACE, iface);
    SET(CURLOPT_NOSIGNAL, 1L);
    SET(CURLOPT_CONNECTTIMEOUT_MS, timeout < 3000 ? timeout : 3000L);
    SET(CURLOPT_TIMEOUT_MS, timeout);
    SET(CURLOPT_WRITEFUNCTION, receive);
    SET(CURLOPT_WRITEDATA, b);
    SET(CURLOPT_URL, url);
#undef SET
    rc = curl_easy_perform(c);
done:
    OPENSSL_cleanse(url, sizeof url);
    if (rc != CURLE_OK) {
        fprintf(stderr, "%s 访问 %s:%u 失败 (%s)\n", camera.iface, camera.ip,
                camera.port, curl_easy_strerror(rc));
        return false;
    }
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (status != 200 && !(strcmp(path, "/") == 0 && status >= 300 && status < 400)) {
        fprintf(stderr, "相机返回 HTTP %ld\n", status);
        return false;
    }
    return true;
}

// 与直连网口上的邻居表核对，避免将密码摘要发给误接的设备。
static bool neighbor_matches(void)
{
    if (!strcmp(camera.iface, "lo") && !strcmp(camera.ip, "127.0.0.1")) return true;
    FILE *f = fopen("/proc/net/arp", "r");
    if (!f) {
        perror("/proc/net/arp");
        return false;
    }
    char line[256], ip[64], mac[64], iface[64];
    unsigned flags;
    bool ok = false;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%63s %*s %x %63s %*s %63s", ip, &flags, mac, iface) == 4
            && !strcmp(ip, camera.ip) && !strcmp(iface, camera.iface) && (flags & 2)) {
            ok = !strcasecmp(mac, camera.mac);
            break;
        }
    }
    fclose(f);
    if (!ok) fprintf(stderr, "未在 %s 确认目标 MAC %s，已取消操作。\n",
                     camera.iface, camera.mac);
    return ok;
}

static void show_link_count(void)
{
    char path[128];
    snprintf(path, sizeof path, "/sys/class/net/%s/carrier_down_count", camera.iface);
    FILE *f = fopen(path, "r");
    if (!f) return;
    unsigned long count;
    if (fscanf(f, "%lu", &count) == 1)
        printf("%s 本次启动以来累计断链 %lu 次（含正常拔线）\n", camera.iface, count);
    fclose(f);
}

bool camera_check(bool verbose)
{
    if (verbose) show_link_count();
    // 仅对不含凭据的首页探测重试，兼容网口短时掉线重连。
    for (int i = 0; i < 3; ++i) {
        if (i) {
            fprintf(stderr, "重新检查 %s 上的相机 (%d/3)…\n", camera.iface, i + 1);
            sleep(1);
        }
        CURL *c = curl_easy_init();
        if (!c) return false;
        struct bytes b = {.limit = MAX_REPLY};
        bool online = http_get(c, "/", 2200, &b);
        bool ok = online && neighbor_matches();
        if (ok && verbose) {
            char *local = NULL;
            curl_easy_getinfo(c, CURLINFO_LOCAL_IP, &local);
            printf("在线  %s (%s) -> %s:%u  MAC %s\n", camera.iface,
                   local ? local : "?", camera.ip, camera.port, camera.mac);
        }
        free(b.data);
        curl_easy_cleanup(c);
        if (online) return ok;  // MAC 不匹配直接退出
    }
    return false;
}

static const char *str_field(json_object *obj, const char *key)
{
    json_object *v = json_object_object_get(obj, key);
    if (!json_object_is_type(v, json_type_string)) return "?";
    const char *p = json_object_get_string(v);
    for (const unsigned char *q = (const unsigned char *)p; *q; ++q)
        if (*q < 32 || *q == 127) return "?";
    return p;
}

static int int_field(json_object *obj, const char *key)
{
    json_object *v = json_object_object_get(obj, key);
    return json_object_is_type(v, json_type_int) ? json_object_get_int(v) : -1;
}

static bool valid_reply(json_object *j, const char *name, int id)
{
    if (!json_object_is_type(j, json_type_object)) {
        fprintf(stderr, "%s 返回的 JSON 不是对象。\n", name);
        return false;
    }
    if (int_field(j, "code") != 0) {
        fprintf(stderr, "%s 失败，设备码 %d，请检查 Web 账号、密码和接口支持情况。\n",
                name, int_field(j, "code"));
        return false;
    }
    // 此固件不一定回传 resp_type。getSysConfig 不携带 request_id。
    if ((id && int_field(j, "request_id") != id) ||
        (json_object_object_get(j, "resp_type") && strcmp(str_field(j, "resp_type"), name))) {
        fprintf(stderr, "%s 回包与请求不符。\n", name);
        return false;
    }
    char mac[18];
    const char *raw = str_field(j, "device_mac");
    if (strlen(raw) != 17) {
        fprintf(stderr, "%s 回包缺少有效的设备 MAC。\n", name);
        return false;
    }
    for (int i = 0; i <= 17; ++i) mac[i] = raw[i] == '-' ? ':' : raw[i];
    if (strcasecmp(mac, camera.mac)) {
        fprintf(stderr, "%s 回包中的设备 MAC 不符。\n", name);
        return false;
    }
    return true;
}

// extra 为程序构造的固定 JSON 字段或纯数字。NULL 表示该接口不带 json 参数。
static json_object *action(struct session *s, const char *name, const char *extra, long ms)
{
    s->no_http_reply = false;
    CURL *c = curl_easy_init();
    if (!c) return NULL;
    struct bytes b = {.limit = MAX_REPLY};
    json_object *result = NULL;
    char path[5120], json[1536];
    char *encoded = NULL, *user = curl_easy_escape(c, camera.user, 0);
    int id = 0;
    if (!user) goto out;
    if (extra) {
        id = (int)++s->next_id;
        int n = snprintf(json, sizeof json, "{\"request_id\":%d%s}", id, extra);
        if (n < 0 || (size_t)n >= sizeof json) goto out;
        encoded = curl_easy_escape(c, json, n);
        if (!encoded) goto out;
    }
    int n = snprintf(path, sizeof path, "/action/cgi_action?user=%s&pwd=%s&action=%s%s%s",
                     user, s->digest, name, encoded ? "&json=" : "", encoded ? encoded : "");
    if (n < 0 || (size_t)n >= sizeof path) goto out;
    if (!http_get(c, path, ms, &b)) {
        long status = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        s->no_http_reply = status == 0;
        goto out;
    }
    struct json_tokener *tok = json_tokener_new();
    if (!tok) goto out;
    json_tokener_set_flags(tok, JSON_TOKENER_STRICT);
    if (b.len) result = json_tokener_parse_ex(tok, (char *)b.data, (int)b.len);
    json_tokener_free(tok);
    if (!result) {
        fprintf(stderr, "%s 未收到有效 JSON，请检查 Web 密码和接口。\n", name);
    } else if (!valid_reply(result, name, id)) {
        json_object_put(result);
        result = NULL;
    }
out:
    OPENSSL_cleanse(path, sizeof path);
    curl_free(user);
    if (encoded) OPENSSL_cleanse(encoded, strlen(encoded));
    OPENSSL_cleanse(json, sizeof json);
    if (b.data) OPENSSL_cleanse(b.data, b.len);
    curl_free(encoded);
    free(b.data);
    curl_easy_cleanup(c);
    return result;
}

bool camera_info(struct session *s)
{
    json_object *j = action(s, "getSysConfig", NULL, 3500);
    if (!j) return false;
    printf("设备  %s    固件  %s\nIP    %s:%d    MAC  %s\n",
           str_field(j, "dev_name"), str_field(j, "version"), str_field(j, "device_ip"),
           int_field(j, "webPort"), str_field(j, "device_mac"));
    json_object_put(j);
    j = action(s, "get_DeviceInfo", "", 3500);
    if (!j) return false;
    printf("视频输入  vi_status=%d\n", int_field(j, "vi_status"));
    json_object_put(j);
    j = action(s, "getVencConf", ",\"channel\":0", 3500);
    if (!j) return false;
    printf("主码流  %d × %d，%d 帧/秒\n", int_field(j, "pic_width"),
           int_field(j, "pic_height"), int_field(j, "frame_rate"));
    json_object_put(j);
    j = action(s, "getPeripheralConf", "", 3500);
    if (!j) return false;
    printf("外设  PTZ_Lock=%d  DZoomEnable=%d  AF_AutoMode=%d\n",
           int_field(j, "PTZ_Lock"), int_field(j, "DZoomEnable"), int_field(j, "AF_AutoMode"));
    json_object_put(j);
    return true;
}

bool camera_unlocked(struct session *s)
{
    json_object *j = action(s, "getPeripheralConf", "", 3500);
    if (!j) return false;
    int lock = int_field(j, "PTZ_Lock");
    json_object_put(j);
    if (lock == 0) return true;
    fprintf(stderr, "未确认 PTZ 可控 (PTZ_Lock=%d)，不启动 PTZ 动作。\n", lock);
    return false;
}

// 参数来自受限的子命令，通过 json-c 对字符串（包括密码）进行转义。
// params 由调用方释放，返回对象须由调用方 json_object_put。
json_object *camera_json(struct session *s, const char *name, json_object *params)
{
    if (!params || !json_object_object_length(params))
        return action(s, name, "", 4500);
    const char *text = json_object_to_json_string_ext(params, JSON_C_TO_STRING_PLAIN);
    if (!text) return NULL;
    char fields[1300];
    size_t n = strlen(text);
    if (n < 3 || n > sizeof fields) return NULL;
    memcpy(fields, text, n - 1);
    fields[0] = ',';
    fields[n - 1] = 0;
    json_object *reply = action(s, name, fields, 5000);
    OPENSSL_cleanse(fields, sizeof fields);
    return reply;
}

bool camera_ptz(struct session *s, int cmd, int speed_h, int speed_v, long timeout_ms)
{
    char params[128];
    snprintf(params, sizeof params,
             ",\"channel\":0,\"speed_h\":%d,\"speed_v\":%d,\"ptz_cmd\":%d", speed_h, speed_v, cmd);
    json_object *j = action(s, "setPtzControl", params, timeout_ms);
    if (!j) return false;
    json_object_put(j);
    return true;
}

bool camera_snapshot(struct bytes *frame)
{
    CURL *c = curl_easy_init();
    if (!c) return false;
    *frame = (struct bytes){.limit = MAX_PHOTO};
    bool ok = http_get(c, "/action/cgi_images?fmt=jpg", 12000, frame);
    curl_easy_cleanup(c);
    if (!ok) {
        free(frame->data);
        frame->data = NULL;
    }
    return ok;
}
