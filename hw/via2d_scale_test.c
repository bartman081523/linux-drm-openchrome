/* via2d_scale_test.c — can the 2D engine scale, or only copy?
 *
 * WHY THIS IS THE LAST QUESTION
 * =============================
 * mb_soft renders at a reduced resolution (320x200) and bilinearly upscales to
 * the window (900x560) on the CPU. That scaling is exactly what a 2D engine with
 * a stretch blit would do in hardware. If the engine can scale, present() can
 * be handed over; if it cannot, the CPU keeps that job.
 *
 * register 0x034 is documented in via_regs.h as BOTH:
 *
 *     #define VIA_REG_SCALEFACTOR   0x034
 *     #define VIA_REG_DSTBASE       0x034
 *
 * which is a contradiction in the header itself. The working fill path uses
 * 0x034 as DSTBASE. So this test decides empirically which meaning the silicon
 * honours, and whether any scaling happens at all.
 *
 * METHOD
 * ======
 * Source block 64x64 solid red. Destination request 128x128 at a different
 * offset. If the engine scales, the destination shows a 128x128 area of red.
 * If it only copies, it shows 64x64. If 0x034 is really DSTBASE, writing a
 * scale factor there moves the destination and nothing appears where expected.
 *
 * Every case reports the bounding box of red, which distinguishes all three.
 *
 * SAFETY: 2D only, registers below 0x400.
 *
 *   gcc -O2 -Wall via2d_scale_test.c via2d.c -o via2d_scale_test
 *   sudo ./via2d_scale_test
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

/* Draw with an explicit scale-factor word written to 0x034 after the base. */
static void draw(const vbuf *v, uint32_t pitch, uint32_t src, uint32_t dst,
                 int sw, int sh, int dw, int dh, uint32_t scalefactor) {
    memset(v->buf, 0, (size_t)v->size);
    __sync_synchronize();

    /* Source content, via the proven fill path. */
    via2d_fill(g, src, pitch, 0, 0, sw, sh, 0x00FF0000u);

    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_SRCBASE, src >> 3);
    via2d_write32(g, R_SRCPOS, 0);
    via2d_write32(g, R_DSTBASE, dst >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16) | ((pitch >> 3) & 0x7FFu));
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_DIMENSION, (((uint32_t)dh - 1u) << 16) | ((uint32_t)dw - 1u));
    if (scalefactor != 0xFFFFFFFFu)
        via2d_write32(g, 0x034, scalefactor);   /* the disputed register */
    via2d_write32(g, R_GECMD, GEC_BLT | (0xCCu << 24));
    via2d_sync(g);
}

static void report(const char *name, const vbuf *v, uint32_t pitch, int W, int H,
                   uint32_t dst_off) {
    int x0 = 9999, y0 = 9999, x1 = -1, y1 = -1;
    long n = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (px(v, pitch, x, y) == 0x00FF0000u) {
                ++n;
                if (x < x0) x0 = x; if (y < y0) y0 = y;
                if (x > x1) x1 = x; if (y > y1) y1 = y;
            }
    char d[240];
    if (x1 < 0) snprintf(d, sizeof(d), "nothing red anywhere");
    else snprintf(d, sizeof(d), "red box (%d,%d)-(%d,%d) = %dx%d, %ld px",
                  x0, y0, x1, y1, x1 - x0 + 1, y1 - y0 + 1, n);
    printf("  %-34s %s\n", name, d);
    (void)dst_off;
}

int main(void) {
    int err = 0;
    g = via2d_open(&err);
    if (!g) { printf("RESULT no-engine err=%d\n", err); return 78; }

    const int W = 512, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;
    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 78; }

    printf("buffer %dx%d pitch %u at vram 0x%x\n\n", W, H, pitch, v.off);

    printf("source 64x64, destination request 128x128 (2x):\n");
    draw(&v, pitch, v.off, v.off + 65536, 64, 64, 128, 128, 0xFFFFFFFFu);
    report("plain copy, no scale word", &v, pitch, W, H, v.off + 65536);

    draw(&v, pitch, v.off, v.off + 65536, 64, 64, 128, 128, 2u);
    report("scale word = 2", &v, pitch, W, H, v.off + 65536);

    draw(&v, pitch, v.off, v.off + 65536, 64, 64, 128, 128, (2u << 16) | 2u);
    report("scale word = 2|2<<16", &v, pitch, W, H, v.off + 65536);

    draw(&v, pitch, v.off, v.off + 65536, 64, 64, 128, 128, 0x00020001u);
    report("scale word = 0x00020001", &v, pitch, W, H, v.off + 65536);

    printf("\nwrites refused past 0x400: %lu\n", via2d_refused_3d(g));
    via2d_close(g);
    return 0;
}
