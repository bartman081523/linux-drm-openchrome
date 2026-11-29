/* via2d_line_rotate.c — the two capabilities that did not work yet.
 *
 * WHAT IS MEASURED AND SETTLED
 * ============================
 *   clipping           works; CLIPBR is INCLUSIVE (exactly 101x41 = 4141 px)
 *   colour pattern     works; 8x8 tile, period 8 on both axes
 *   line, horizontal   works; DIMENSION low 16 bits = LENGTH along X
 *                      (200 -> 201 px, 190 -> 191 px, 0 -> 191 px from the high field)
 *                      the high 16 bits had NO effect: every draw came out 1 px tall
 *   rotate             drew nothing with the setup tried so far
 *   alpha              opaque overwrite: GEC_ALPHA + FIXCOLOR ignores blending
 *
 * So the line command works but only horizontally, and rotation copies nothing.
 * Both have an obvious unset input: register 0x02C, which the DDX header names
 * twice -
 *
 *     #define VIA_REG_OFFSET_M1      0x02C
 *     #define VIA_REG_LINE_ERROR_M1  0x02C
 *
 * The same register is the line's error term and the rotate command's offset.
 * Neither was ever written. That is the gap this program closes.
 *
 * METHOD: SWEEP, DO NOT GUESS
 * ===========================
 * The arithmetic of a hardware Bresenham line is not documented in anything in
 * this repo, and the only manual is for a different chip. So the error term is
 * swept over plausible encodings and the result is measured as a bounding box:
 * a diagonal shows up as a box wider than 1 px in both axes, and its slope says
 * which encoding was right.
 *
 * For rotation the offset is swept over 0, 90, 180, 270 degree forms, and the
 * destination is checked for any pixels at all.
 *
 * SAFETY: registers below 0x400 only. via2d_write32 refuses anything above.
 *
 *   gcc -O2 -Wall via2d_line_rotate.c via2d.c -o via2d_line_rotate
 *   sudo ./via2d_line_rotate
 */

#define _GNU_SOURCE
#include "via2d.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <drm/drm.h>

#define R_GECMD      0x000
#define R_GEMODE     0x004
#define R_SRCPOS     0x008
#define R_DSTPOS     0x00C
#define R_DIMENSION  0x010
#define R_FGCOLOR    0x018
#define R_CLIPTL     0x020
#define R_CLIPBR     0x024
#define R_ERROR      0x02C      /* LINE_ERROR / OFFSET / KEYCONTROL alias region */
#define R_SRCBASE    0x030
#define R_DSTBASE    0x034
#define R_PITCH      0x038

#define GEC_LINE      0x00000005u
#define GEC_ROT       0x00000008u
#define GEC_BLT_ROT   0x00000009u
#define GEC_Y_MAJOR   0x00200000u
#define GEC_CLIP_EN   0x00001000u
#define GEC_FIXCOLOR  0x00002000u
#define PITCH_EN      0x80000000u

#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21
struct drm_via_gem_alloc {
    uint32_t alignment; uint32_t pad; uint64_t size;
    uint32_t domain; uint32_t handle; uint64_t offset;
};
struct drm_via_gem_mmap { uint32_t handle; uint32_t pad; uint64_t offset; };
#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP  DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP,  struct drm_via_gem_mmap)

static via2d_ctx *g;
static int g_ok, g_bad;

static void say(int c, const char *n, const char *d) {
    if (c) { printf("  ok   %-34s %s\n", n, d); ++g_ok; }
    else   { printf("  FAIL %-34s %s\n", n, d); ++g_bad; }
}
static void info(const char *n, const char *d) { printf("       %-34s %s\n", n, d); }

typedef struct { int fd; uint32_t handle; uint64_t size; uint32_t off; uint8_t *buf; } vbuf;

static int alloc_vram(vbuf *b, uint64_t size) {
    memset(b, 0, sizeof(*b));
    b->fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (b->fd < 0) return -1;
    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = size; al.alignment = 4096; al.domain = 2;
    if (ioctl(b->fd, IOCTL_ALLOC, &al)) return -2;
    struct drm_via_gem_mmap mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = al.handle;
    if (ioctl(b->fd, IOCTL_MMAP, &mm)) return -3;
    b->buf = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                  b->fd, (off_t)mm.offset);
    if (b->buf == MAP_FAILED) return -4;
    b->handle = al.handle; b->size = al.size; b->off = (uint32_t)al.offset;
    return 0;
}

static uint32_t px(const vbuf *v, uint32_t pitch, int x, int y) {
    return *(const uint32_t *)(v->buf + (size_t)y * pitch + (size_t)x * 4u) & 0xFFFFFFu;
}

typedef struct { int x0, y0, x1, y1; long n; } bbox;

static bbox measure(const vbuf *v, uint32_t pitch, int W, int H, uint32_t c) {
    bbox b = { 9999, 9999, -1, -1, 0 };
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (px(v, pitch, x, y) == c) {
                ++b.n;
                if (x < b.x0) b.x0 = x; if (y < b.y0) b.y0 = y;
                if (x > b.x1) b.x1 = x; if (y > b.y1) b.y1 = y;
            }
    return b;
}

/* ---- 1. line error-term sweep ----------------------------------------- */
static void t_line_error(const vbuf *v, uint32_t pitch, int W, int H) {
    printf("\n=== 1. line error term at 0x02C ===\n");
    const uint32_t C = 0x00FFFF00u;
    const int dx = 190, dy = 190;
    char d[240];

    /* Plausible encodings of a Bresenham setup for a 45-degree line over 190 px.
     * 2*dy - dx = 190 puts the error in the middle; dx<<16 and dy<<16 test the
     * common packed forms. 0 is the control that produced the horizontal line. */
    static const uint32_t errs[] = {
        0x00000000u,
        190u,                 /* 2*dy - dx */
        95u,                  /* dy */
        (190u << 16) | 190u,  /* packed dx|dy */
        (0u << 16) | 190u,
        0x00010000u,
    };

    for (unsigned i = 0; i < sizeof(errs) / sizeof(errs[0]); ++i) {
        memset(v->buf, 0, (size_t)pitch * (size_t)H);
        __sync_synchronize();

        via2d_write32(g, 0x02C, 0);                    /* clear, then set below */
        via2d_write32(g, R_GEMODE, 0x00000300u);
        via2d_write32(g, R_DSTBASE, v->off >> 3);
        via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
        via2d_write32(g, R_DSTPOS, (10u << 16) | 10u);
        via2d_write32(g, R_DIMENSION, ((uint32_t)dy << 16) | (uint32_t)dx);
        via2d_write32(g, R_FGCOLOR, C);
        via2d_write32(g, R_ERROR, errs[i]);
        via2d_write32(g, R_GECMD, GEC_LINE | (0xF0u << 24));
        int rc = via2d_sync(g);

        bbox b = measure(v, pitch, W, H, C);
        if (b.n == 0) snprintf(d, sizeof(d), "err=0x%06x rc=%d nothing", errs[i], rc);
        else snprintf(d, sizeof(d), "err=0x%06x rc=%d n=%ld %dx%d",
                      errs[i], rc, b.n, b.x1 - b.x0 + 1, b.y1 - b.y0 + 1);
        info("line", d);

        if (b.n > 0 && (b.y1 - b.y0) > 1) {
            snprintf(d, sizeof(d), "err=0x%06x gives %dx%d",
                     errs[i], b.x1 - b.x0 + 1, b.y1 - b.y0 + 1);
            say(1, "diagonal line", d);
        }
    }

    /* Y-major: draw the same line with the axis bit set. */
    memset(v->buf, 0, (size_t)pitch * (size_t)H);
    __sync_synchronize();
    via2d_write32(g, 0x02C, 0);
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_DSTBASE, v->off >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
    via2d_write32(g, R_DSTPOS, (10u << 16) | 10u);
    via2d_write32(g, R_DIMENSION, ((uint32_t)dy << 16) | (uint32_t)dx);
    via2d_write32(g, R_FGCOLOR, C);
    via2d_write32(g, R_GECMD, GEC_LINE | GEC_Y_MAJOR | (0xF0u << 24));
    via2d_sync(g);
    bbox b = measure(v, pitch, W, H, C);
    if (b.n == 0) snprintf(d, sizeof(d), "nothing");
    else snprintf(d, sizeof(d), "n=%ld %dx%d at (%d,%d)", b.n,
                  b.x1 - b.x0 + 1, b.y1 - b.y0 + 1, b.x0, b.y0);
    info("line with Y_MAJOR", d);
}

/* ---- 2. rotate with the offset register -------------------------------- */
static void t_rotate(const vbuf *v, uint32_t pitch, int W, int H) {
    printf("\n=== 2. rotation: offset at 0x02C and ROP variants ===\n");
    const uint32_t C = 0x00FF00FFu;
    const int BW = 128, BH = 16;
    char d[240];

    struct { const char *name; uint32_t cmd; uint32_t off; } tries[] = {
        { "ROT, off=0, rop CC",        GEC_ROT,                 0u },
        { "ROT, off=90d",              GEC_ROT,                 90u },
        { "ROT, off=180d",             GEC_ROT,                 180u },
        { "BLT_ROT, off=0",            GEC_BLT_ROT,             0u },
        { "BLT_ROT, off=90d",          GEC_BLT_ROT,             90u },
        { "ROT, off=0, rop F0",        GEC_ROT,                 0u },
    };

    for (unsigned i = 0; i < sizeof(tries) / sizeof(tries[0]); ++i) {
        memset(v->buf, 0, (size_t)pitch * (size_t)H);
        __sync_synchronize();

        /* source block, placed with the proven fill path */
        via2d_fill(g, v->off, pitch, 0, 0, BW, BH, C);
        uint32_t src = v->off;
        uint32_t dst = v->off + pitch * 32u;

        via2d_write32(g, 0x02C, 0);
        via2d_write32(g, R_GEMODE, 0x00000300u);
        via2d_write32(g, R_SRCBASE, src >> 3);
        via2d_write32(g, R_SRCPOS, 0);
        via2d_write32(g, R_DSTBASE, dst >> 3);
        via2d_write32(g, R_DSTPOS, 0);
        via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16) | ((pitch >> 3) & 0x7FFu));
        via2d_write32(g, R_DIMENSION, (((uint32_t)BH - 1u) << 16) | ((uint32_t)BW - 1u));
        via2d_write32(g, R_ERROR, tries[i].off);
        via2d_write32(g, R_GECMD, tries[i].cmd | (i == 5 ? (0xF0u << 24) : (0xCCu << 24)));
        int rc = via2d_sync(g);

        /* Anything in the destination region (rows 32..) ? */
        int x0 = 9999, y0 = 9999, x1 = -1, y1 = -1; long n = 0;
        for (int y = 32; y < H; ++y)
            for (int x = 0; x < W; ++x)
                if (px(v, pitch, x, y) == C) {
                    ++n;
                    if (x < x0) x0 = x; if (y < y0) y0 = y;
                    if (x > x1) x1 = x; if (y > y1) y1 = y;
                }
        if (x1 < 0) snprintf(d, sizeof(d), "rc=%d nothing copied", rc);
        else snprintf(d, sizeof(d), "rc=%d n=%ld box %dx%d",
                      rc, n, x1 - x0 + 1, y1 - y0 + 1);
        info(tries[i].name, d);

        if (x1 >= 0 && (y1 - y0 + 1) > (x1 - x0 + 1)) {
            snprintf(d, sizeof(d), "%dx%d - taller than wide", x1 - x0 + 1, y1 - y0 + 1);
            say(1, "rotated 90 degrees", d);
        }
    }
}

int main(void) {
    int err = 0;
    g = via2d_open(&err);
    if (!g) { printf("RESULT no-engine err=%d\n", err); return 78; }

    const int W = 512, H = 256;
    const uint32_t pitch = (uint32_t)W * 4u;
    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 78; }

    printf("buffer %.1f MiB at 0x%x, %dx%d pitch %u\n",
           (double)v.size / 1048576.0, v.off, W, H, pitch);

    t_line_error(&v, pitch, W, H);
    t_rotate(&v, pitch, W, H);

    printf("\nwrites refused past 0x400: %lu\n", via2d_refused_3d(g));
    printf("TOTAL ok=%d FAIL=%d\n", g_ok, g_bad);
    via2d_close(g);
    return 0;
}
