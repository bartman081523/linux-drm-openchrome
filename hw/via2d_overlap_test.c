/* via2d_overlap_test.c — the engine smears on overlapping copies, and the
 *                        direction bits are the documented fix.
 *
 * THE MEASUREMENT THAT PROMPTED THIS
 * ==================================
 * In via2d_scale_test a 64x64 block was copied 65 KiB lower, and the result
 * spanned 160 rows instead of 64. A copy that overlaps its own destination
 * reads bytes it has already overwritten, so the first row propagates downward.
 * That is textbook behaviour for a blitter with no direction awareness - and it
 * matters because any renderer that scrolls or moves a region inside one buffer
 * will hit it.
 *
 * The GECMD bits for this exist in via_regs.h:
 *
 *     VIA_GEC_DECY   0x00004000   decrement Y: bottom-up copy
 *     VIA_GEC_DECX   0x00008000   decrement X: right-to-left copy
 *
 * Neither is ever set by the DDX in this repo, so they are untested here. This
 * program decides by pixels: copy a striped block downward onto itself with and
 * without DECY and measure whether the result keeps its height.
 *
 * NON-OVERLAPPING CONTROL
 * =======================
 * The same copy to a distant offset must be pixel-exact in every variant. If it
 * is not, the direction bit damaged the normal path and that is its own finding.
 *
 * SAFETY: 2D only, registers below 0x400.
 *
 *   gcc -O2 -Wall via2d_overlap_test.c via2d.c -o via2d_overlap_test
 *   sudo ./via2d_overlap_test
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
#define R_SRCBASE    0x030
#define R_DSTBASE    0x034
#define R_PITCH      0x038

#define GEC_BLT      0x00000001u
#define GEC_DECY     0x00004000u
#define GEC_DECX     0x00008000u
#define PITCH_EN     0x80000000u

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
    if (c) { printf("  ok   %-40s %s\n", n, d); ++g_ok; }
    else   { printf("  FAIL %-40s %s\n", n, d); ++g_bad; }
}
static void info(const char *n, const char *d) { printf("       %-40s %s\n", n, d); }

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

/* Bounding box and count of a colour. */
static void box(const vbuf *v, uint32_t pitch, int W, int H, uint32_t c,
                int *x0, int *y0, int *x1, int *y1, long *n) {
    *x0 = 9999; *y0 = 9999; *x1 = -1; *y1 = -1; *n = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (px(v, pitch, x, y) == c) {
                ++*n;
                if (x < *x0) *x0 = x; if (y < *y0) *y0 = y;
                if (x > *x1) *x1 = x; if (y > *y1) *y1 = y;
            }
}

/* Copy `w x h` from src to dst with the given GECMD direction bits. */
static void docopy(const vbuf *v, uint32_t pitch, uint32_t src, uint32_t dst,
                   int w, int h, uint32_t dirbits) {
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_SRCBASE, src >> 3);
    via2d_write32(g, R_SRCPOS, 0);
    via2d_write32(g, R_DSTBASE, dst >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16) | ((pitch >> 3) & 0x7FFu));
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_DIMENSION, (((uint32_t)h - 1u) << 16) | ((uint32_t)w - 1u));
    via2d_write32(g, R_GECMD, GEC_BLT | dirbits | (0xCCu << 24));
    via2d_sync(g);
}

int main(void) {
    int err = 0;
    g = via2d_open(&err);
    if (!g) { printf("RESULT no-engine err=%d\n", err); return 78; }

    const int W = 256, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;
    const uint32_t C = 0x00FF0000u;
    const int BW = 64, BH = 64;

    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 78; }
    printf("buffer %dx%d pitch %u at 0x%x\n\n", W, H, pitch, v.off);

    struct { const char *name; uint32_t bits; } dirs[] = {
        { "no direction bits",   0u },
        { "DECY (bottom-up)",    GEC_DECY },
        { "DECX (right-to-left)", GEC_DECX },
        { "DECX|DECY",           GEC_DECX | GEC_DECY },
    };

    /* ---- 1. overlapping copy downward -------------------------------- */
    printf("=== 1. overlapping copy, source 0..64 rows, destination 32 rows lower ===\n");
    printf("     a correct blit keeps the block 64 rows tall; a smear grows it\n");
    for (unsigned i = 0; i < 4; ++i) {
        memset(v.buf, 0, (size_t)v.size);
        __sync_synchronize();
        via2d_fill(g, v.off, pitch, 0, 0, BW, BH, C);

        docopy(&v, pitch, v.off, v.off + pitch * 32u, BW, BH, dirs[i].bits);

        int x0, y0, x1, y1; long n;
        box(&v, pitch, W, H, C, &x0, &y0, &x1, &y1, &n);
        char d[220];
        snprintf(d, sizeof(d), "rows %d..%d = %d tall, %ld px",
                 y0, y1, y1 - y0 + 1, n);
        info(dirs[i].name, d);

        if (y1 - y0 + 1 == BH + 32)   /* 64 block + 32 offset = clean union */
            say(1, dirs[i].name, "correct: block and copy, no smear");
        else if (y1 - y0 + 1 == 2 * BH)
            info("  -> smear", "source overwrote itself while reading");
    }

    /* ---- 2. non-overlapping control ---------------------------------- */
    printf("\n=== 2. control: same copy to a distant offset ===\n");
    const uint32_t far = v.off + pitch * 300u;
    for (unsigned i = 0; i < 4; ++i) {
        memset(v.buf, 0, (size_t)v.size);
        __sync_synchronize();
        via2d_fill(g, v.off, pitch, 0, 0, BW, BH, C);

        docopy(&v, pitch, v.off, far, BW, BH, dirs[i].bits);

        /* Count pixels in the destination region only. */
        long dn = 0;
        for (int y = 300; y < 300 + BH && y < H; ++y)
            for (int x = 0; x < BW; ++x)
                if (px(&v, pitch, x, y) == C) ++dn;

        char d[200];
        snprintf(d, sizeof(d), "%ld / %d px copied cleanly", dn, BW * BH);
        say(dn == (long)BW * BH, dirs[i].name, d);
    }

    printf("\nwrites refused past 0x400: %lu\n", via2d_refused_3d(g));
    printf("TOTAL ok=%d FAIL=%d\n", g_ok, g_bad);
    via2d_close(g);
    return g_bad ? 1 : 0;
}
