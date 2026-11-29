/* via2d_smear_test.c — does an overlapping copy feed back on itself?
 *
 * A TEST I GOT WRONG, AND HOW
 * ===========================
 * The first overlap test used a SOLID RED block. A solid block cannot reveal a
 * smear: every pixel the copy might corrupt is already the same colour, so
 * feedback is invisible and the result looks correct either way. I reported
 * "no smear" from that run, which the test could not possibly have shown.
 *
 * In via2d_scale_test a 64x64 solid block copied 32 rows down produced a
 * 160-row tall red area - far more than the 96-row union - so feedback does
 * happen there. But that run also had a wider source request than the filled
 * area, so it cannot be attributed cleanly either.
 *
 * THE TEST THAT CAN SEE IT
 * ========================
 * A vertical gradient: row y carries colour 0x010000*y, so every row is
 * distinct. Copy a block 32 rows down into itself. With no feedback, rows 0..95
 * hold the original ramp from 0..63 in the top part and 0..63 again in the copy.
 * With feedback, rows below the copy inherit values from rows already written,
 * and the ramp changes - visible as a row whose colour does not correspond to
 * its own index.
 *
 * The check: after the copy, row (32 + i) must carry the colour that row i had
 * originally. Any row failing that is a feedback artefact, and the first failing
 * row names where it starts.
 *
 * SAFETY: 2D only, registers below 0x400.
 *
 *   gcc -O2 -Wall via2d_smear_test.c via2d.c -o via2d_smear_test
 *   sudo ./via2d_smear_test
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
#define R_SRCBASE    0x030
#define R_DSTBASE    0x034
#define R_PITCH      0x038

#define GEC_BLT      0x00000001u
#define GEC_DECY     0x00004000u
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

/* Write a horizontal band of one colour, one row at a time, through the engine's
 * proven fill path - so the ramp itself is engine-written, not CPU-written. */
static void ramp(via2d_ctx *c, uint32_t off, uint32_t pitch, int W, int rows) {
    for (int y = 0; y < rows; ++y) {
        uint32_t col = 0x010000u * (uint32_t)y;      /* row y -> colour y<<16 */
        via2d_fill(c, off, pitch, 0, y, W, 1, col & 0x00FFFFFFu);
    }
}

static int run_case(const vbuf *v, uint32_t pitch, int W, int rows,
                    uint32_t dirbits, const char *name) {
    memset(v->buf, 0, (size_t)v->size);
    __sync_synchronize();
    ramp(g, v->off, pitch, 64, rows);

    const uint32_t src = v->off;
    const uint32_t dst = v->off + pitch * 32u;

    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_SRCBASE, src >> 3);
    via2d_write32(g, R_SRCPOS, 0);
    via2d_write32(g, R_DSTBASE, dst >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16) | ((pitch >> 3) & 0x7FFu));
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_DIMENSION, (((uint32_t)rows - 1u) << 16) | 63u);
    via2d_write32(g, R_GECMD, GEC_BLT | dirbits | (0xCCu << 24));
    via2d_sync(g);

    /* Expectation: row (32+i) == row i's original colour. */
    int bad = 0, first_bad = -1;
    for (int i = 0; i < rows; ++i) {
        uint32_t want = (0x010000u * (uint32_t)i) & 0x00FFFF00u;
        /* Colour as stored: fill wrote col & 0xFFFFFF, so row i = i<<16. */
        want = ((uint32_t)i << 16) & 0x00FFFFFFu;
        uint32_t got = px(v, pitch, 8, 32 + i);
        if (got != want) {
            if (first_bad < 0) first_bad = i;
            ++bad;
        }
    }

    char d[240];
    if (bad == 0) snprintf(d, sizeof(d), "all %d copied rows correct", rows);
    else snprintf(d, sizeof(d), "%d/%d rows wrong, first at i=%d",
                  bad, rows, first_bad);
    if (bad == 0) printf("  ok   %-30s %s\n", name, d);
    else          printf("  FAIL %-30s %s\n", name, d);
    return bad;
}

int main(void) {
    int err = 0;
    g = via2d_open(&err);
    if (!g) { printf("RESULT no-engine err=%d\n", err); return 78; }

    const int W = 256, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;
    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 78; }

    printf("buffer %dx%d pitch %u at 0x%x\n", W, H, pitch, v.off);
    printf("64 px wide ramp, copied 32 rows down into itself\n\n");

    /* Sanity: the ramp itself must read back correctly, or nothing below means
       anything. */
    memset(v.buf, 0, (size_t)v.size);
    ramp(g, v.off, pitch, 64, 64);
    int ramp_bad = 0;
    for (int i = 0; i < 64; ++i)
        if (px(&v, pitch, 8, i) != (((uint32_t)i << 16) & 0x00FFFFFFu)) ++ramp_bad;
    printf("  ramp sanity: %d/64 rows wrong %s\n\n", ramp_bad,
           ramp_bad ? "(RAMP BROKEN - results unreliable)" : "(ramp valid)");

    int a = run_case(&v, pitch, W, 64, 0u,        "no direction bits");
    int b = run_case(&v, pitch, W, 64, GEC_DECY,  "DECY bottom-up");

    printf("\nverdict:\n");
    if (a == 0 && b == 0)
        printf("  both orders copy correctly - overlap is safe on this engine\n");
    else if (a > 0)
        printf("  forward copy feeds back on itself (%d wrong rows) - "
               "overlapping copies must be avoided or split\n", a);
    else if (b == 0)
        printf("  forward copy smears, DECY fixes it - use DECY for downward overlap\n");

    via2d_close(g);
    return 0;
}
