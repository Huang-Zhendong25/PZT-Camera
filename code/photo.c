#include "camera.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <jpeglib.h>

struct jpeg_check {
    struct jpeg_error_mgr err;
    jmp_buf fail;
};

static void invalid_jpeg(j_common_ptr c)
{
    struct jpeg_check *check = (struct jpeg_check *)c->err;
    longjmp(check->fail, 1);
}

static void reject_warning(j_common_ptr c, int level)
{
    if (level < 0) invalid_jpeg(c);
}

struct focus_crop {
    unsigned x, y, w, h;
    unsigned char *pixels; // Owned by the caller, even after a libjpeg longjmp.
};

static unsigned crop_origin(unsigned normalized, unsigned total, unsigned span)
{
    unsigned center = (normalized * total + 5000U) / 10000U;
    unsigned start = center > span / 2 ? center - span / 2 : 0;
    return start > total - span ? total - span : start;
}

// 完整解码所有行。仅测焦时保留灰度选区，任何告警（包括截断后自动补齐）都拒绝输出。
static bool verify_jpeg(const struct bytes *frame, unsigned *width, unsigned *height,
                        struct focus_crop *crop)
{
    const unsigned char *p = frame->data;
    if (frame->len < 4 || p[0] != 0xff || p[1] != 0xd8 ||
        p[frame->len - 2] != 0xff || p[frame->len - 1] != 0xd9) return false;

    struct jpeg_decompress_struct *c = calloc(1, sizeof *c);
    if (!c) return false;
    struct jpeg_check check;
    c->err = jpeg_std_error(&check.err);
    check.err.error_exit = invalid_jpeg;
    check.err.emit_message = reject_warning;
    if (setjmp(check.fail)) {
        jpeg_destroy_decompress(c);
        free(c);
        return false;
    }

    jpeg_create_decompress(c);
    jpeg_mem_src(c, p, frame->len);
    if (jpeg_read_header(c, TRUE) != JPEG_HEADER_OK ||
        (uint64_t)c->image_width * c->image_height > 64000000ULL)
        goto bad;
    if (crop) {
        if (c->image_width > 8192 || c->image_height > 8192 ||
            c->image_width < 4 || c->image_height < 4) goto bad;
        c->out_color_space = JCS_GRAYSCALE;
    }
    if (!jpeg_start_decompress(c)) goto bad;
    *width = c->output_width;
    *height = c->output_height;
    unsigned left = 0, top = 0;
    if (crop) {
        if (c->output_components != 1) goto bad;
        crop->w = *width / 4;
        crop->h = *height / 4;
        left = crop_origin(crop->x, *width, crop->w);
        top = crop_origin(crop->y, *height, crop->h);
        crop->pixels = malloc((size_t)crop->w * crop->h);
        if (!crop->pixels) goto bad;
    }
    JSAMPARRAY row = (*c->mem->alloc_sarray)((j_common_ptr)c, JPOOL_IMAGE,
                            c->output_width * c->output_components, 1);
    while (c->output_scanline < c->output_height) {
        unsigned y = c->output_scanline;
        if (jpeg_read_scanlines(c, row, 1) != 1) goto bad;
        if (crop && y >= top && y < top + crop->h)
            memcpy(crop->pixels + (size_t)(y - top) * crop->w, row[0] + left, crop->w);
    }
    if (!jpeg_finish_decompress(c)) goto bad;
    jpeg_destroy_decompress(c);
    free(c);
    return true;
bad:
    jpeg_destroy_decompress(c);
    free(c);
    return false;
}

// Internal stdout protocol for the Qt focus worker. No photo files are created.
bool focus_sample(unsigned x, unsigned y)
{
    if (x > 10000 || y > 10000) return false;
    struct bytes frame = {0};
    struct focus_crop crop = {.x = x, .y = y};
    unsigned width, height;
    if (!camera_snapshot(&frame)) return false;
    bool ok = verify_jpeg(&frame, &width, &height, &crop);
    free(frame.data);
    if (!ok) {
        fprintf(stderr, "无法取得完整有效的聚焦采样图像。\n");
    } else {
        size_t bytes = (size_t)crop.w * crop.h;
        ok = printf("P5\n%u %u\n255\n", crop.w, crop.h) > 0 &&
             fwrite(crop.pixels, 1, bytes, stdout) == bytes && fflush(stdout) == 0;
    }
    free(crop.pixels);
    return ok;
}

static bool default_path(char *path, size_t size)
{
    char dir[PATH_MAX], stamp[40];
    ssize_t n = readlink("/proc/self/exe", dir, sizeof dir - 1);
    if (n < 0 || n >= (ssize_t)sizeof dir - 1) return false;
    dir[n] = 0;
    char *slash = strrchr(dir, '/');
    if (!slash || (size_t)(slash - dir) + sizeof "/photos" > sizeof dir) return false;
    strcpy(slash, "/photos");
    if (mkdir(dir, 0700) && errno != EEXIST) {
        perror(dir);
        return false;
    }
    struct timespec ts;
    struct tm utc;
    if (clock_gettime(CLOCK_REALTIME, &ts) || !gmtime_r(&ts.tv_sec, &utc) ||
        !strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%S", &utc)) return false;
    int len = snprintf(path, size, "%s/%s_%06ldZ.jpg", dir, stamp, ts.tv_nsec / 1000);
    return len > 0 && (size_t)len < size;
}

static bool write_all(int fd, const struct bytes *b)
{
    for (size_t pos = 0; pos < b->len; ) {
        ssize_t size = write(fd, b->data + pos, b->len - pos);
        if (size < 0 && errno == EINTR) continue;
        if (size <= 0) return false;
        pos += (size_t)size;
    }
    return fsync(fd) == 0;
}

// 与目标同目录写临时文件，落盘成功后一次性发布，不覆盖已有图像。
static bool save_jpeg(const char *path, const struct bytes *b)
{
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof tmp, "%s.part-XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof tmp) {
        fprintf(stderr, "图片路径过长。\n");
        return false;
    }
    int fd = mkstemp(tmp);
    if (fd < 0) {
        perror(path);
        return false;
    }
    bool ok = write_all(fd, b);
    if (!ok) perror("写入 JPEG");
    if (close(fd)) {
        perror("关闭 JPEG");
        ok = false;
    }
    if (ok && renameat2(AT_FDCWD, tmp, AT_FDCWD, path, RENAME_NOREPLACE)) {
        if (errno == EEXIST) fprintf(stderr, "文件已存在，未覆盖 %s\n", path);
        else perror(path);
        ok = false;
    }
    if (!ok) {
        unlink(tmp);
        return false;
    }
    char *slash = strrchr(tmp, '/');
    if (slash) *slash = 0;
    const char *parent = !slash ? "." : (*tmp ? tmp : "/");
    int dir = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0 || fsync(dir))
        fprintf(stderr, "警告：已保存，但未确认目录同步到磁盘。\n");
    if (dir >= 0) close(dir);
    return true;
}

bool take_photo(const char *file)
{
    char path[PATH_MAX];
    if (!file) {
        if (!default_path(path, sizeof path)) return false;
        file = path;
    }
    struct bytes frame = {0};
    unsigned width, height;
    if (!camera_snapshot(&frame)) return false;
    bool valid = verify_jpeg(&frame, &width, &height, NULL);
    if (!valid)
        fprintf(stderr, "相机未返回完整、可解码的 JPEG，未保存。\n");
    bool saved = valid && save_jpeg(file, &frame);
    if (saved) printf("JPEG  %u × %u，%zu 字节\n已保存 %s\n", width, height, frame.len, file);
    free(frame.data);
    return saved;
}
