#include "camera.h"
#include "auth.h"
#include "settings.h"
#include "ptz.h"
#include "gimbal.h"
#include "video.h"

#include <curl/curl.h>
#include <openssl/crypto.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>

static volatile sig_atomic_t interrupted;
static void cancel(int sig) { interrupted = sig; }

static void usage(FILE *out)
{
    fputs("EC-I3588J 相机控制\n"
          "  ./ipc check | info | temp | time\n"
          "  ./ipc time sync --apply                 按主机时钟同步，切换手动校时\n"
          "  ./ipc time set 'YYYY-MM-DD HH:MM:SS' --apply  北京时间\n"
          "  ./ipc passwd save                      验证并记住现有密码\n"
          "  ./ipc passwd change --apply            修改设备密码并同步本地\n"
          "  ./ipc photo [文件.jpg]                 保存完整 JPEG\n"
          "  ./ipc record [--seconds 秒] [--file 路径.mkv] [--stream main|sub]\n"
          "               [--view hdmi|web|both]    录制原始视频流，默认不预览\n"
          "  ./ipc record stop                      另一终端通知结束录像\n"
          "  ./ipc preview [hdmi|web|both]          辅码流预览，默认 hdmi\n"
          "  ./ipc config photo|main|sub|image|advanced  读取当前参数\n"
          "  ./ipc config photo size=2160x2160 quality=3 --apply\n"
          "  ./ipc config main fps=15 bitrate=6144 gop=50 --apply\n"
          "  ./ipc config image contrast=128 --apply\n"
          "  修改部分编码设置可能导致重启。先读取当前设备支持的选项。\n",out);
    ptz_help(out);
    fputs("\n  ./ipc gimbal --help     独立 USB 转 485 云台（不经过相机）\n"
          "  ./ipc gimbal keys       当前终端方向键控制，Ctrl+C 退出\n"
          "  ./ipc gimbal keys --local  主机桌面方向键控制\n"
          "  ./ipc gimbal list       列出可选串口\n"
          "  ./ipc gimbal up --count 5 --interval 100 --dry-run  预览指令\n", out);
}

struct media {
    unsigned seconds, outputs;
    bool focus;
    unsigned x, y;
    int channel;
    const char *file;
};

static int display(const char *arg)
{
    if (getenv("IPC_GUI_SOCKET") && !strcmp(arg, "gui")) return 4;
    if (getenv("IPC_GUI_SOCKET") && !strcmp(arg, "gui+web")) return 5;
    if (!strcmp(arg, "web")) return 1;
    if (!strcmp(arg, "hdmi")) return 2;
    if (!strcmp(arg, "both")) return 3;
    return 0;
}

static bool media_args(struct media *m, int argc, char **argv)
{
    if (!strcmp(argv[1], "preview")) {
        m->channel = -1;
        m->outputs = argc == 2 ? 2 : display(argv[2]);
        return argc <= 3 && m->outputs;
    }
    bool stream = false;
    for (int i = 2; i < argc; i += 2) {
        if (i + 1 >= argc) return false;
        const char *k = argv[i], *v = argv[i+1];
        if (!strcmp(k, "--seconds") && !m->seconds) {
            if (!*v || v[strspn(v,"0123456789")]) return false;
            long n = strtol(v, NULL, 10);
            if (n < 1 || n > 604800) return false;
            m->seconds = (unsigned)n;
        } else if (!strcmp(k, "--view") && !m->outputs) {
            m->outputs = display(v);
            if (!m->outputs) return false;
        } else if (!strcmp(k, "--file") && !m->file) {
            size_t n = strlen(v);
            if (*v == '-' || n <= 4 || strcmp(v+n-4, ".mkv")) return false;
            m->file = v;
        } else if (!strcmp(k, "--stream") && !stream) {
            if (strcmp(v, "main") && strcmp(v, "sub")) return false;
            m->channel = !strcmp(v,"sub");
            stream = true;
        } else return false;
    }
    return true;
}

static bool run_media(struct session *s, const struct media *m)
{
    json_object *j = camera_json(s, "getRtspConf", NULL);
    if (!j) return false;
    json_object *auth = json_object_object_get(j, "enable");
    int port = json_object_get_int(json_object_object_get(j, "rtsp_port"));
    int enabled = auth ? json_object_get_int(auth) : -1;
    json_object_put(j);
    if (port < 1 || port > 65535 || (enabled != 0 && enabled != 1)) {
        fprintf(stderr,"设备未返回有效 RTSP 参数。\n");
        return false;
    }
    char urls[2][512], encoded[128] = {0};
    if (enabled && !auth_rtsp(s, encoded)) return false;
    for (int i = 0; i < 2; i++) {
        if (enabled)
            snprintf(urls[i], sizeof urls[i], "rtsp://%s@%s:%d/stream_%d",
                     encoded, camera.ip, port, i);
        else
            snprintf(urls[i], sizeof urls[i], "rtsp://%s:%d/stream_%d", camera.ip, port, i);
    }
    bool ok = false;
    if (!interrupted && m->focus)
        ok = video_focus_stream(urls[0], m->x, m->y, &interrupted);
    else if (!interrupted)
        ok = video_run(m->channel < 0 ? NULL : urls[m->channel],
                       m->outputs ? urls[1] : NULL, m->file, m->seconds, m->outputs, &interrupted);
    OPENSSL_cleanse(urls, sizeof urls);
    OPENSSL_cleanse(encoded, sizeof encoded);
    return ok;
}

static bool focus_coord(const char *arg, unsigned *out)
{
    if (!*arg || arg[strspn(arg, "0123456789")]) return false;
    unsigned long n = strtoul(arg, NULL, 10);
    if (n > 10000) return false;
    *out = (unsigned)n;
    return true;
}

int main(int argc, char **argv)
{
    enum { CHECK, INFO, PHOTO, SAMPLE, PTZ, CLOCK, TEMP, SAVE, CHANGE, CONFIG, MEDIA } op;
    struct media media = {0};
    struct ptz_request req;
    unsigned x = 0, y = 0;
    const char *clock_arg = NULL;
    if (argc < 2) goto invalid;
    const char *cmd = argv[1];
    if (!strcmp(cmd, "gimbal")) return gimbal_main(argc, argv);
    if (!strcmp(cmd, "--help") || !strcmp(cmd, "-h")) { usage(stdout); return 0; }
    if (!strcmp(cmd, "ptz") && (argc == 2 || (argc == 3 && !strcmp(argv[2],"--help")))) {
        ptz_help(stdout);
        return 0;
    }
    if (argc == 3 && !strcmp(cmd, "record") && !strcmp(argv[2], "stop"))
        return video_stop() ? 0 : 1;
    if (argc == 2 && !strcmp(cmd,"check")) op = CHECK;
    else if (argc == 2 && !strcmp(cmd,"info")) op = INFO;
    else if (argc == 2 && !strcmp(cmd,"temp")) op = TEMP;
    else if (!strcmp(cmd,"time")) {
        op = CLOCK;
        if (argc == 4 && !strcmp(argv[2],"sync") && !strcmp(argv[3],"--apply"))
            clock_arg = "sync";
        else if (argc == 5 && !strcmp(argv[2],"set") && !strcmp(argv[4],"--apply")
                 && strlen(argv[3]) == 19) clock_arg = argv[3];
        else if (argc != 2) goto invalid;
    } else if (argc == 3 && !strcmp(cmd,"passwd") && !strcmp(argv[2],"save")) op = SAVE;
    else if (argc == 4 && !strcmp(cmd,"passwd") && !strcmp(argv[2],"change")
             && !strcmp(argv[3],"--apply")) op = CHANGE;
    else if ((argc == 2 || argc == 3) && !strcmp(cmd,"photo")) {
        if (argc == 3 && (!*argv[2] || *argv[2] == '-')) goto invalid;
        op = PHOTO;
    } else if (argc == 4 && !strcmp(cmd, "focus-sample")) {
        if (!focus_coord(argv[2], &x) || !focus_coord(argv[3], &y)) goto invalid;
        op = SAMPLE;
    } else if (argc == 4 && !strcmp(cmd, "focus-stream")) {
        if (!focus_coord(argv[2], &media.x) || !focus_coord(argv[3], &media.y)) goto invalid;
        media.focus = true;
        op = MEDIA;
    } else if (argc >= 3 && !strcmp(cmd,"config")) op = CONFIG;
    else if (!strcmp(cmd,"record") || !strcmp(cmd,"preview")) {
        if (!media_args(&media,argc,argv)) goto invalid;
        op = MEDIA;
    } else if (ptz_parse(argc,argv,&req)) op = PTZ;
    else goto invalid;

    umask(0077);
    struct rlimit core = {0,0};
    setrlimit(RLIMIT_CORE,&core);
    struct sigaction sa = {.sa_handler = cancel};
    sigemptyset(&sa.sa_mask);
    const int signals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGTSTP};
    for (size_t i = 0; i < sizeof signals / sizeof signals[0]; i++)
        if (sigaction(signals[i], &sa, NULL)) return 1;
    signal(SIGPIPE, SIG_IGN);
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return 1;
    struct session s = {0};
    bool ok = false;
    if (op == PTZ && req.hold) {
        if (!auth_saved_only(&s)) goto done;
    } else if (op != CHECK && op != PHOTO && op != SAMPLE && !auth_load(&s, op == SAVE)) goto done;
    if (interrupted || !camera_check(op == CHECK) || interrupted) goto done;
    switch (op) {
    case CHECK: ok = true; break;
    case INFO: ok = camera_info(&s); break;
    case PHOTO: ok = take_photo(argc == 3 ? argv[2] : NULL); break;
    case SAMPLE: ok = focus_sample(x, y); break;
    case PTZ: ok = ptz_run(&s, &req, &interrupted); break;
    case CLOCK: ok = camera_clock(&s, clock_arg); break;
    case TEMP: ok = camera_temperature(&s); break;
    case SAVE: ok = auth_save(&s); break;
    case CHANGE: ok = auth_change(&s); break;
    case CONFIG: ok = camera_settings(&s,argc-2,argv+2); break;
    case MEDIA: ok = run_media(&s,&media); break;
    }
done:
    OPENSSL_cleanse(&s, sizeof s);
    curl_global_cleanup();
    if (interrupted && !(op == MEDIA && ok)) return 128 + interrupted;
    return ok ? 0 : 1;
invalid:
    usage(stderr);
    return 2;
}
