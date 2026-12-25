#include "auth.h"
#include <errno.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

// RTSP 鉴权需要原始密码。文件独立于源码，固定在程序旁。
static bool location(char path[PATH_MAX])
{
    ssize_t n = readlink("/proc/self/exe", path, PATH_MAX - 1);
    if (n < 0 || n >= PATH_MAX - 1) return false;
    path[n] = 0;
    char *slash = strrchr(path, '/');
    if (!slash || slash - path + sizeof "/.ipc-secret.XXXXXX" > PATH_MAX) return false;
    strcpy(slash, "/.ipc-secret");
    return true;
}

static bool read_secret(FILE *f, char *buf, size_t cap, const char *label)
{
    int fd = fileno(f);
    bool tty = isatty(fd);
    struct termios saved;
    if (tty) {
        if (tcgetattr(fd, &saved)) return false;
        struct termios hidden = saved;
        hidden.c_lflag &= ~ECHO;
        if (tcsetattr(fd, TCSAFLUSH, &hidden)) return false;
        fprintf(stderr, "%s (%s) > ", label, camera.user);
    }
    bool got = fgets(buf, (int)cap, f) != NULL;
    if (tty) {
        if (tcsetattr(fd, TCSANOW, &saved)) perror("恢复终端回显");
        fputc('\n', stderr);
    }
    if (!got) return false;
    size_t n = strcspn(buf, "\r\n");
    if (!n || n == cap - 1) return false;
    buf[n] = 0;
    return true;
}

static bool prepare(struct session *s)
{
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    uint32_t seed;
    if (getrandom(&seed, sizeof seed, 0) != sizeof seed) return false;
    s->next_id = seed % 1000000000U;
    if (!EVP_Digest(s->password, strlen(s->password), md, &n, EVP_md5(), NULL) || n != 16)
        return false;
    for (unsigned i = 0; i < n; ++i)
        snprintf(s->digest + 2 * i, 3, "%02x", (unsigned)md[i]);
    OPENSSL_cleanse(md, sizeof md);
    return true;
}

static bool load_secret(struct session *s, bool prompt, bool require_file)
{
    FILE *f = stdin;
    char path[PATH_MAX];
    if (!location(path)) return false;
    if (!prompt) {
        int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd >= 0) {
            struct stat st;
            if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid()
                || (st.st_mode & 077) || !(f = fdopen(fd, "r"))) {
                close(fd);
                fprintf(stderr, "请检查 .ipc-secret 所有者和权限（应为 600）。\n");
                return false;
            }
        } else if (errno != ENOENT) {
            perror("读取 .ipc-secret");
            return false;
        }
    }
    // A hold worker reserves stdin for heartbeats, never for a password.
    if (require_file && f == stdin) {
        fprintf(stderr, "请先运行 ./ipc passwd save 保存相机凭据。\n");
        return false;
    }
    bool ok = read_secret(f, s->password, sizeof s->password, "相机 Web 密码");
    if (f != stdin) fclose(f);
    if (!ok) fprintf(stderr, "未读取有效密码，可用 ./ipc passwd save 重新保存。\n");
    return ok && prepare(s);
}

bool auth_load(struct session *s, bool prompt)
{
    return load_secret(s, prompt, false);
}

bool auth_saved_only(struct session *s)
{
    return load_secret(s, false, true);
}

bool auth_save(struct session *s)
{
    json_object *j = camera_json(s, "getDevTime", NULL);
    if (!j) return false;
    json_object_put(j);
    char path[PATH_MAX], tmp[PATH_MAX];
    if (!location(path)) return false;
    strcpy(tmp, path);
    strcat(tmp, ".XXXXXX");
    int fd = mkstemp(tmp);
    if (fd < 0) { perror("创建凭据文件"); return false; }
    size_t n = strlen(s->password);
    bool ok = !fchmod(fd, 0600) && write(fd, s->password, n) == (ssize_t)n
              && write(fd, "\n", 1) == 1 && !fsync(fd);
    if (close(fd)) ok = false;
    if (!ok || rename(tmp, path)) {
        unlink(tmp);
        fprintf(stderr, "本地凭据写入失败，请检查磁盘和目录权限。\n");
        return false;
    }
    puts("已验证并保存登录凭据，文件权限 600。");
    return true;
}

// libavformat 58 对 RTSP URL 中的用户名与密码做百分号解码，认证字段含结尾最多 128 字节。
bool auth_rtsp(const struct session *s, char out[128])
{
    CURL *c = curl_easy_init();
    if (!c) return false;
    char *user = curl_easy_escape(c, camera.user, 0);
    char *pass = curl_easy_escape(c, s->password, 0);
    bool ok = user && pass && strlen(user) + 1 + strlen(pass) < 128;
    if (ok) snprintf(out, 128, "%s:%s", user, pass);
    else fprintf(stderr, "RTSP 凭据编码后过长，请使用更短的密码。\n");
    if (pass) OPENSSL_cleanse(pass, strlen(pass));
    curl_free(pass);
    curl_free(user);
    curl_easy_cleanup(c);
    return ok;
}

bool auth_change(struct session *s)
{
    struct session next = {0};
    char check[sizeof next.password] = {0};
    bool ok = false;
    fputs("将修改相机密码，厂商 HTTP 接口明文传输新密码。\n", stderr);
    if (!read_secret(stdin, next.password, sizeof next.password, "新密码")
        || !read_secret(stdin, check, sizeof check, "重复新密码")
        || strcmp(check, next.password) || !strcmp(check, s->password)
        || strlen(check) < 6 || strlen(check) > 63) {
        fprintf(stderr, "新密码需输入两次且一致，长度 6～63，不能与当前密码相同。\n");
        goto done;
    }
    for (const unsigned char *p = (const unsigned char *)check; *p; ++p) {
        if (*p < 33 || *p > 126) {
            fprintf(stderr, "请使用可见 ASCII 字符，不含空格。\n");
            goto done;
        }
    }
    char encoded[128] = {0};
    if (!prepare(&next) || !auth_rtsp(&next, encoded)) goto done;
    OPENSSL_cleanse(encoded, sizeof encoded);
    json_object *params = json_object_new_object();
    json_object_object_add(params, "old_password", json_object_new_string(s->digest));
    json_object_object_add(params, "new_password", json_object_new_string(next.password));
    json_object *reply = camera_json(s, "setPassword", params);
    json_object_put(params);
    if (!reply) {
        fprintf(stderr, "未确认改密结果，请先在网页核实，再用 ./ipc passwd save 更新本地密码。\n");
        goto done;
    }
    json_object_put(reply);
    ok = auth_save(&next);
    if (!ok) fprintf(stderr, "相机已应答改密，本地未同步。请确认后运行 ./ipc passwd save。\n");
done:
    OPENSSL_cleanse(&next, sizeof next);
    OPENSSL_cleanse(check, sizeof check);
    return ok;
}
