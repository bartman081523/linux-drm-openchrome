/* via2d_exact.c — pin down the two features that worked, exactly.
 *
 * WHAT THE PREVIOUS RUN SHOWED
 * ============================
 *   fill            ok   32768/32768
 *   clip            inside 4000/4000, outside 141
 *   alpha           opaque overwrite, blend ignored
 *   colour pattern  A=8192 B=8192 other=0        <- works
 *   line            195 pixels, not on the expected diagonal, maxerr=200
 *   rotate          nothing copied
 *
 * The clip line is not a failure, it is my arithmetic being wrong. For a box
 * CLIPTL=(100,20) CLIPBR=(200,60) I expected 100x40 pixels. I got 4000 correct
 * inside and 141 outside. 141 = 100 (the row y=60) + 40 (the column x=200) + 1
 * (the corner). That is exactly one extra row and one extra column, which means
 * CLIPBR is INCLUSIVE, not exclusive. So clipping works and my expectation was
 * off by one in both axes.
 *
 * This program settles three things by measurement:
 *
 *   1. CLIPBR semantics. If inclusive, a box (100,20)-(200,60) paints exactly
 *      101x41 = 4141 pixels and nothing else. If exclusive, 4000.
 *
 *   2. Colour-pattern phase. The pattern filled a checkerboard over 512x32 and
 *      produced exactly half of each colour. That is consistent with an 8x8
 *      tile, but the PHASE matters for using it: whether bit 0 of the pattern
 *      word is the leftmost pixel. Measured by reading back the first 8x8 cells
 *      and comparing against the bit order that was written.
 *
 *   3. Line geometry. 195 pixels were drawn with maxerr=200 against a diagonal
 *      through (10,10). A line of length ~195 starting at (10,10) in SOME
 *      direction is what that looks like. The bounding box tells which direction,
 *      and DIMENSION is then reinterpreted as deltas rather than an endpoint.
 *
 * SAFETY: registers below 0x400 only; via2d_write32 refuses anything above.
 *
 *   gcc -O2 -Wall via2d_exact.c via2d.c -o via2d_exact
 *   sudo ./via2d_exact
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
#define R_KEYCONTROL 0x02C
#define R_SRCBASE    0x030
#define R_DSTBASE    0x034
#define R_PITCH      0x038
#define R_COLORPAT   0x100

#define GEC_BLT      0x00000001u
#define GEC_LINE     0x00000005u
#define GEC_FIXCOLOR 0x00002000u
#define GEC_CLIP_EN  0x00001000u
#define GEC_PAT_REG  0x00000800u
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
    if (c) { printf("  ok   %-36s %s\n", n, d); ++g_ok; }
    else   { printf("  FAIL %-36s %s\n", n, d); ++g_bad; }
}
static void info(const char *n, const char *d) { printf("       %-36s %s\n", n, d); }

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

/* ---- 1. clip boundary semantics --------------------------------------- */
static void t_clip_exact(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 1. is CLIPBR inclusive? ===\n");
    const uint32_t C = 0x0000FF00u;
    const int CL = 100, CT = 20, CR = 200, CB = 60;

    memset(v->buf, 0, (size_t)pitch * 128u);
    __sync_synchronize();

    via2d_write32(g, R_KEYCONTROL, 0);
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_DSTBASE, v->off >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
    via2d_write32(g, R_CLIPTL, ((uint32_t)CT << 16) | (uint32_t)CL);
    via2d_write32(g, R_CLIPBR, ((uint32_t)CB << 16) | (uint32_t)CR);
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_DIMENSION, ((128u - 1u) << 16) | ((uint32_t)W - 1u));
    via2d_write32(g, R_FGCOLOR, C);
    via2d_write32(g, R_GECMD, GEC_BLT | GEC_FIXCOLOR | GEC_CLIP_EN | (0xF0u << 24));

    int x0 = 9999, y0 = 9999, x1 = -1, y1 = -1;
    long total = 0;
    for (int y = 0; y < 128; ++y)
        for (int x = 0; x < W; ++x)
            if (px(v, pitch, x, y) == C) {
                ++total;
                if (x < x0) x0 = x; if (y < y0) y0 = y;
                if (x > x1) x1 = x; if (y > y1) y1 = y;
            }

    char d[220];
    snprintf(d, sizeof(d), "painted box (%d,%d)-(%d,%d) = %ld px, total %ld",
             x0, y0, x1, y1, (long)(x1 - x0 + 1) * (y1 - y0 + 1), total);
    info("clip result", d);

    int incl = (x0 == CL && y0 == CT && x1 == CR && y1 == CB);
    int excl = (x1 == CR - 1 && y1 == CB - 1);
    if (incl) say(1, "CLIPBR is inclusive", "box (100,20)-(200,60) painted exactly");
    else if (excl) say(1, "CLIPBR is exclusive", "box painted (100..199, 20..59)");
    else say(0, "clip semantics", "neither inclusive nor exclusive as expected");

    snprintf(d, sizeof(d), "%ld painted, %ld expected-if-inclusive",
             total, (long)(CR - CL + 1) * (CB - CT + 1));
    say(total == (long)(CR - CL + 1) * (CB - CT + 1) || total == (long)(CR - CL) * (CB - CT),
        "clip paints only the box", d);
}

/* ---- 2. colour pattern phase ------------------------------------------ */
static void t_pattern_phase(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 2. colour-pattern bit phase ===\n");
    const uint32_t A = 0x00FF0000u, B = 0x000000FFu;

    /* Two patterns, complementing each other, so a phase error is visible as an
     * inverted first cell rather than as an ambiguous checkerboard. */
    for (int i = 0; i < 64; ++i)
        via2d_write32(g, R_COLORPAT + (uint32_t)i * 4u,
                      ((i & 7) ^ (i >> 3)) & 1 ? A : B);

    memset(v->buf, 0, (size_t)pitch * 64u);
    __sync_synchronize();

    via2d_write32(g, R_KEYCONTROL, 0);
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_DSTBASE, v->off >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_DIMENSION, (15u << 16) | ((uint32_t)W - 1u));
    via2d_write32(g, R_GECMD, GEC_BLT | GEC_PAT_REG | (0xF0u << 24));
    via2d_sync(g);

    /* Print the top-left 8x8 as C for colour A and . for colour B. */
    printf("       pattern as painted (16x8 shown, R=A .=B):\n");
    for (int y = 0; y < 8; ++y) {
        printf("         ");
        for (int x = 0; x < 16; ++x) {
            uint32_t p = px(v, pitch, x, y);
            putchar(p == A ? 'R' : (p == B ? '.' : '?'));
        }
        putchar('\n');
    }

    /* What would a correct checkerboard look like under (x XOR y) parity? */
    int matches_xor = 1;
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            uint32_t want = ((x ^ y) & 1) ? A : B;
            if (px(v, pitch, x, y) != want) matches_xor = 0;
        }
    say(matches_xor, "pattern phase is (x XOR y)", matches_xor ? "first cell is B" : "phase differs - see grid");

    /* Tile period: does the 8x8 block repeat? */
    int period = 1;
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < W - 8; ++x)
            if (px(v, pitch, x, y) != px(v, pitch, x + 8, y)) period = 0;
    say(period, "pattern tiles every 8 px", period ? "horizontal period 8" : "period is not 8");
}

/* ---- 3. line geometry ------------------------------------------------- */
static void t_line_geom(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 3. line geometry: what does DIMENSION mean ===\n");
    const uint32_t C = 0x00FFFF00u;

    /* Three interpretations, one draw each, bounding box after each. */
    struct { const char *name; uint32_t dstdpos; uint32_t dim; } tries[] = {
        { "(10,10) dim=(200,200)  endpoint?",   (10u << 16) | 10u,  (200u << 16) | 200u },
        { "(10,10) dim=(190,190)  endpoint?",   (10u << 16) | 10u,  (190u << 16) | 190u },
        { "(10,10) dim=(0,190)    dx/dy swap?", (10u << 16) | 10u,  (0u << 16)   | 190u },
    };

    for (unsigned i = 0; i < sizeof(tries) / sizeof(tries[0]); ++i) {
        memset(v->buf, 0, (size_t)pitch * 256u);
        __sync_synchronize();

        via2d_write32(g, R_KEYCONTROL, 0);
        via2d_write32(g, R_GEMODE, 0x00000300u);
        via2d_write32(g, R_DSTBASE, v->off >> 3);
        via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
        via2d_write32(g, R_DSTPOS, tries[i].dstdpos);
        via2d_write32(g, R_DIMENSION, tries[i].dim);
        via2d_write32(g, R_FGCOLOR, C);
        via2d_write32(g, R_GECMD, GEC_LINE | (0xF0u << 24));
        int rc = via2d_sync(g);

        int x0 = 9999, y0 = 9999, x1 = -1, y1 = -1;
        long n = 0;
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < W; ++x)
                if (px(v, pitch, x, y) == C) {
                    ++n;
                    if (x < x0) x0 = x; if (y < y0) y0 = y;
                    if (x > x1) x1 = x; if (y > y1) y1 = y;
                }
        char d[240];
        if (x1 < 0) snprintf(d, sizeof(d), "rc=%d nothing", rc);
        else snprintf(d, sizeof(d), "rc=%d n=%ld box (%d,%d)-(%d,%d) %dx%d",
                      rc, n, x0, y0, x1, y1, x1 - x0 + 1, y1 - y0 + 1);
        info(tries[i].name, d);
    }
}

int main(void) {
    int err = 0;
    g = via2d_open(&err);
    if (!g) { printf("RESULT no-engine err=%d\n", err); return 78; }

    const int W = 512;
    const uint32_t pitch = (uint32_t)W * 4u;
    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 78; }

    printf("buffer %.1f MiB at 0x%x, %d px, pitch %u\n",
           (double)v.size / 1048576.0, v.off, W, pitch);

    t_clip_exact(&v, pitch, W);
    t_pattern_phase(&v, pitch, W);
    t_line_geom(&v, pitch, W);

    printf("\nwrites refused past 0x400: %lu\n", via2d_refused_3d(g));
    printf("TOTAL ok=%d FAIL=%d\n", g_ok, g_bad);
    via2d_close(g);
    return g_bad ? 1 : 0;
}
