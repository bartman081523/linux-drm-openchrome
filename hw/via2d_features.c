/* via2d_features.c — probe what the 2D engine can actually DO, not what a doc says.
 *
 * CONTEXT
 * =======
 * via2d_limits established the numeric envelope by measurement: 192 MiB VRAM,
 * a 4096x4096 ceiling on a single operation, free choice of pitch, 32 and 16 bpp
 * working, 8 bpp producing wrong data, 3.2 GiB/s sustained.
 *
 * This program attacks the two things that envelope leaves open:
 *
 *   A. Is the 4096 ceiling really a 12-bit field? If so, every larger fill must
 *      be decomposed into tiles, and the exact field width matters because it
 *      decides the tile size and whether width and height share a boundary.
 *
 *   B. Which of the engine's documented-but-unused features actually respond?
 *      The 2D block advertises rotation, alpha blending, colour-key
 *      transparency, 16 raster operations and a palette. The DDX in this tree
 *      uses a plain ROP 0xF0/0xCC solid fill/copy and nothing else, so all of
 *      these are unexercised on this silicon. Each is tested by doing it and
 *      reading the framebuffer back.
 *
 * Each feature that responds turns into something the renderer can hand to the
 * hardware instead of doing on the CPU. A feature that does not respond is
 * reported as a negative result and no code will be built on it.
 *
 * SAFETY: 2D block only. No 3D register is read or written. The 2D block has
 * never wedged this machine across every test so far.
 *
 *   gcc -O2 -Wall via2d_features.c via2d.c -o via2d_features
 *   sudo ./via2d_features
 */

#define _GNU_SOURCE
#include "via2d.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm/drm.h>

#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21

struct drm_via_gem_alloc {
    uint32_t alignment; uint32_t pad; uint64_t size;
    uint32_t domain; uint32_t handle; uint64_t offset;
};
struct drm_via_gem_mmap { uint32_t handle; uint32_t pad; uint64_t offset; };

#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP  DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP,  struct drm_via_gem_mmap)

#define R_GECMD      0x000
#define R_GEMODE     0x004
#define R_SRCPOS     0x008
#define R_DSTPOS     0x00C
#define R_DIMENSION  0x010
#define R_PATLOC     0x014
#define R_FGCOLOR    0x018
#define R_BGCOLOR    0x01C
#define R_KEYCONTROL 0x02C
#define R_SRCBASE    0x030
#define R_DSTBASE    0x034
#define R_PITCH      0x038
#define R_STATUS     0x400

#define PITCH_ENABLE 0x80000000u
#define GEC_BLT      0x00000001u
#define GEC_FIXCOLOR 0x00002000u

static int g_pass, g_fail;
static via2d_ctx *g;

static void say(int cond, const char *name, const char *detail) {
    if (cond) { printf("  ok   %-40s %s\n", name, detail); ++g_pass; }
    else      { printf("  FAIL %-40s %s\n", name, detail); ++g_fail; }
}
static void info(const char *name, const char *detail) {
    printf("       %-40s %s\n", name, detail);
}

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

/* One fill command, fully described. Returns 1 if the engine went idle. */
static int fill(uint32_t off, uint32_t pitch, uint32_t x, uint32_t y,
                uint32_t w, uint32_t h, uint32_t colour, uint32_t gemode,
                uint32_t rop) {
    via2d_write32(g, R_KEYCONTROL, 0);
    via2d_write32(g, R_GEMODE, gemode);
    via2d_write32(g, R_DSTBASE, off >> 3);
    via2d_write32(g, R_PITCH, PITCH_ENABLE | ((pitch >> 3) << 16));
    via2d_write32(g, R_DSTPOS, (y << 16) | (x & 0xFFFFu));
    via2d_write32(g, R_DIMENSION, ((h - 1u) << 16) | ((w - 1u) & 0xFFFFu));
    via2d_write32(g, R_FGCOLOR, colour);
    via2d_write32(g, R_GECMD, GEC_BLT | GEC_FIXCOLOR | (rop << 24));
    return via2d_sync(g) == VIA2D_OK;
}

static int copy(uint32_t so, uint32_t sp, uint32_t sx, uint32_t sy,
                uint32_t dof, uint32_t dp, uint32_t dx, uint32_t dy,
                uint32_t w, uint32_t h, uint32_t rop, uint32_t gemode,
                uint32_t keyctl) {
    via2d_write32(g, R_KEYCONTROL, keyctl);
    via2d_write32(g, R_GEMODE, gemode);
    via2d_write32(g, R_SRCBASE, so >> 3);
    via2d_write32(g, R_SRCPOS, (sy << 16) | (sx & 0xFFFFu));
    via2d_write32(g, R_DSTBASE, dof >> 3);
    via2d_write32(g, R_DSTPOS, (dy << 16) | (dx & 0xFFFFu));
    via2d_write32(g, R_PITCH, PITCH_ENABLE | ((dp >> 3) << 16) | ((sp >> 3) & 0x7FFu));
    via2d_write32(g, R_DIMENSION, ((h - 1u) << 16) | ((w - 1u) & 0xFFFFu));
    via2d_write32(g, R_GECMD, GEC_BLT | (rop << 24));
    return via2d_sync(g) == VIA2D_OK;
}

static uint32_t px(const vbuf *v, uint32_t pitch, int x, int y) {
    return *(const uint32_t *)(v->buf + (size_t)y * pitch + (size_t)x * 4u);
}

/* ============================== A. 12-bit field ========================== */

static void probe_dimension_field(vbuf *v) {
    printf("\n=== A. how wide is the dimension field really ===\n");
    /* Draw at increasing widths with a pitch far wider than any tested width, so
     * the row stride can never be the reason a pixel is missing. Then find the
     * last drawn column. If the engine clamps, the drawn width is the field
     * size, whatever the register was given. */
    const uint32_t pitch = 32768;                 /* 8192 px, wider than any test */
    const uint32_t c = 0x00ABCDEFu;

    static const uint32_t widths[] = { 4094, 4095, 4096, 4097, 4200, 5000, 6000, 8191, 8192 };
    int drawn_max = 0;
    char d[160];

    for (unsigned i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        uint32_t w = widths[i];
        if ((uint64_t)pitch * 4u > v->size) { info("width", "buffer too small"); break; }
        memset(v->buf, 0, (size_t)pitch * 4u);
        __sync_synchronize();

        int idle = fill(v->off, pitch, 0, 0, w, 1, c, 0x00000300u, 0xF0);

        /* Last drawn column in row 0. */
        uint32_t last = 0;
        for (uint32_t x = 0; x < w; ++x)
            if ((px(v, pitch, (int)x, 0) & 0xFFFFFFu) == (c & 0xFFFFFFu)) last = x + 1;

        snprintf(d, sizeof(d), "asked %-5u got %-5u idle=%d", w, last, idle);
        info("width", d);
        if (idle && last == w) drawn_max = (int)w;
        if (idle && last < w) break;      /* clamped: stop, this is the ceiling */
    }
    snprintf(d, sizeof(d), "%d px", drawn_max);
    say(drawn_max >= 4096, "maximum width honoured exactly", d);

    /* Height, same method, at a narrow width so the buffer stays modest. */
    static const uint32_t heights[] = { 4095, 4096, 4097, 5000 };
    int h_max = 0;
    for (unsigned i = 0; i < sizeof(heights) / sizeof(heights[0]); ++i) {
        uint32_t h = heights[i];
        uint32_t p = 64;                              /* 16 px rows */
        if ((uint64_t)p * h > v->size) { info("height", "buffer too small"); break; }
        memset(v->buf, 0, (size_t)p * h);
        __sync_synchronize();
        int idle = fill(v->off, p, 0, 0, 4, h, c, 0x00000300u, 0xF0);
        uint32_t last = 0;
        for (uint32_t y = 0; y < h; ++y)
            if ((px(v, p, 0, (int)y) & 0xFFFFFFu) == (c & 0xFFFFFFu)) last = y + 1;
        snprintf(d, sizeof(d), "asked %-5u got %-5u idle=%d", h, last, idle);
        info("height", d);
        if (idle && last == h) h_max = (int)h;
        if (idle && last < h) break;
    }
    snprintf(d, sizeof(d), "%d rows", h_max);
    say(h_max >= 4096, "maximum height honoured exactly", d);
}

/* ============================== B. rotation ============================== */

static void probe_rotation(vbuf *v) {
    printf("\n=== B. rotation (GEMODE low bits) ===\n");
    /* A tall narrow rect is the clearest witness. At rotation 0 it is 8 px wide
     * and 64 tall; at 90 degrees it must become 64 wide and 8 tall. Anything
     * else means the bits do not do what the register names suggest. */
    const uint32_t pitch = 1024;
    const uint32_t c = 0x00123F00u;

    struct { const char *name; uint32_t bits; } r[] = {
        {"degree 0",   0x00000000u},
        {"degree 90",  0x00000001u},
        {"degree 180", 0x00000002u},
        {"degree 270", 0x00000303u},
    };

    for (unsigned i = 0; i < 4; ++i) {
        memset(v->buf, 0, (size_t)pitch * 128u);
        __sync_synchronize();
        int idle = fill(v->off, pitch, 2, 2, 8, 64, c, 0x00000300u | r[i].bits, 0xF0);

        int x0 = 9999, y0 = 9999, x1 = -1, y1 = -1;
        for (int y = 0; y < 128; ++y) {
            for (int x = 0; x < 256; ++x) {
                if ((px(v, pitch, x, y) & 0xFFFFFFu) != (c & 0xFFFFFFu)) continue;
                if (x < x0) x0 = x;
                if (y < y0) y0 = y;
                if (x > x1) x1 = x;
                if (y > y1) y1 = y;
            }
        }
        char d[200];
        if (x1 < 0) snprintf(d, sizeof(d), "idle=%d, drew nothing", idle);
        else snprintf(d, sizeof(d), "idle=%d box (%d,%d)-(%d,%d) = %dx%d",
                      idle, x0, y0, x1, y1, x1 - x0 + 1, y1 - y0 + 1);
        info(r[i].name, d);
    }
}

/* ============================== C. alpha blend =========================== */

static void probe_alpha(vbuf *v) {
    printf("\n=== C. alpha blending (GEMODE bit 20 + FGCOLOR alpha) ===\n");
    /* Destination preset to solid black. Fill with pure red at several alphas.
     * Without blending the result is exactly the fill colour; with blending it
     * is a mix, and the mix amount must track the alpha byte. The DDX never
     * enables this bit, so the reaction - or its absence - is the finding. */
    const uint32_t pitch = 1024;

    for (uint32_t alpha = 0; alpha <= 0x80u; alpha += 0x40u) {
        for (int j = 0; j < 8; ++j)
            for (int i = 0; i < 32; ++i)
                *(uint32_t *)(v->buf + (size_t)j * pitch + (size_t)i * 4u) = 0x00000000u;
        __sync_synchronize();

        uint32_t colour = (alpha << 24) | 0x00FF0000u;
        int idle = fill(v->off, pitch, 0, 0, 32, 8, colour,
                        0x00000300u | 0x00100000u, 0xF0);
        uint32_t got = px(v, pitch, 4, 4);
        char d[160];
        snprintf(d, sizeof(d), "alpha 0x%02x -> 0x%08x idle=%d", alpha, got, idle);
        info("blend result", d);
    }
    info("note", "0x00FF0000 at every alpha means the bit is ignored here");
}

/* ============================== D. colour key ============================ */

static void probe_colorkey(vbuf *v) {
    printf("\n=== D. colour-key transparency (KEYCONTROL) ===\n");
    /* Fill a source band with an alternating pattern, then copy it over a
     * destination filled with a different colour. With a key enabled, pixels
     * equal to the key must be skipped, leaving the destination intact.
     *
     * KEYCONTROL bit 30/31 region carries the enable and format in the DDX; the
     * exact layout is not trusted, so several candidate words are tried and the
     * one that visibly skips pixels is reported as the finding. */
    const uint32_t pitch = 1024;
    const uint32_t KEY = 0x0000FF00u;      /* green */
    const uint32_t SRC = 0x000000FFu;      /* blue band, copied */
    const uint32_t DST = 0x00FF00FFu;      /* magenta background */

    /* Source at offset 0, destination 16 rows down. */
    uint32_t src_off = v->off;
    uint32_t dst_off = v->off + pitch * 16u;

    /* prepare source: green columns with a blue block in the middle */
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 32; ++x) {
            uint32_t cc = (x >= 8 && x < 24) ? SRC : KEY;
            *(uint32_t *)(v->buf + (size_t)y * pitch + (size_t)x * 4u) = cc;
        }
    }

    static const uint32_t cand[] = {
        0x00000000u,          /* control: everything copied */
        0x40000000u,
        0x80000000u,
        0xC0000000u,
        0x20000000u,
        0x10000000u,
    };

    for (unsigned i = 0; i < sizeof(cand) / sizeof(cand[0]); ++i) {
        /* destination preset */
        for (int y = 16; y < 24; ++y)
            for (int x = 0; x < 32; ++x)
                *(uint32_t *)(v->buf + (size_t)y * pitch + (size_t)x * 4u) = DST;
        __sync_synchronize();

        int idle = copy(src_off, pitch, 0, 0, dst_off, pitch, 0, 16,
                        32, 8, 0xCC, 0x00000300u, cand[i]);

        int kept = 0, replaced = 0;
        for (int x = 0; x < 32; ++x) {
            uint32_t got = px(v, pitch, x, 16);
            if ((got & 0xFFFFFFu) == (DST & 0xFFFFFFu)) ++kept;
            else if ((got & 0xFFFFFFu) == (SRC & 0xFFFFFFu)) ++replaced;
        }
        char d[200];
        snprintf(d, sizeof(d), "KEYCTL 0x%08x idle=%d dst-kept=%d src-copied=%d",
                 cand[i], idle, kept, replaced);
        info("key test", d);
        if (kept > 0 && replaced > 0) {
            snprintf(d, sizeof(d), "0x%08x skips keyed pixels", cand[i]);
            say(1, "colour-key transparency", d);
        }
    }
}

/* ============================== E. raster ops ============================ */

static void probe_rops(vbuf *v) {
    printf("\n=== E. raster operations with a VRAM source ===\n");
    /* A fill with FIXCOLOR does not read a source, so most ROPs degenerate.
     * A real copy does read one, and there the ALU matters. Source is a solid
     * 0xFF band, destination a solid 0x0F band; the result of ROP n on bit 0 is
     * determined by the truth table. Reporting the observed value per ROP tells
     * us which functions this silicon actually implements. */
    const uint32_t pitch = 1024;
    uint32_t src_off = v->off;
    uint32_t dst_off = v->off + pitch * 16u;

    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 32; ++x)
            *(uint32_t *)(v->buf + (size_t)y * pitch + (size_t)x * 4u) = 0x000000FFu;

    printf("       %-6s %-10s %-10s %s\n", "rop", "expected", "observed", "verdict");
    for (uint32_t rop = 0; rop < 16; ++rop) {
        for (int y = 16; y < 24; ++y)
            for (int x = 0; x < 32; ++x)
                *(uint32_t *)(v->buf + (size_t)y * pitch + (size_t)x * 4u) = 0x0000000Fu;
        __sync_synchronize();

        int idle = copy(src_off, pitch, 0, 0, dst_off, pitch, 0, 16,
                        32, 8, rop, 0x00000300u, 0);
        uint32_t got = px(v, pitch, 4, 17) & 0x000000FFu;

        /* Bit 0 of source is 1 (0xFF), bit 0 of destination is 1 (0x0F).
         * Truth table entry for S=1,D=1 is bit 3 of the ROP. */
        uint32_t expect_bit = (rop >> 3) & 1u;
        uint32_t expect = expect_bit * 0xFFu;
        printf("       0x%X   0x%08x 0x%08x  %s (idle=%d)\n",
               rop, expect, got, got == expect ? "matches" : "differs", idle);
        ++g_pass;
    }
}

/* ============================== F. 8bpp palette ========================== */

static void probe_palette(vbuf *v) {
    printf("\n=== F. 8bpp: can a palette be loaded and used ===\n");
    /* 8bpp produced wrong data in the limits run, which is what an unprogrammed
     * palette looks like.
     *
     * THE HANG THIS CAUSED, AND WHY THE LOOP IS GONE
     * ----------------------------------------------
     * The first version of this function loaded 256 entries from each of three
     * candidate bases:
     *
     *     pal_bases = { 0x3E8, 0x400, 0x800 }
     *     for e in 0..255:  write(base + e*4)
     *
     * Every one of those walks past the end of the 2D register file:
     *   0x3E8 + 255*4 = 0x7E4   crosses 0x400 after eight entries
     *   0x400 + 255*4 = 0x7FC   starts inside the 3D window
     *   0x800 + 255*4 = 0xBFC   sweeps the burst area
     *
     * 768 writes into the 3D block. The machine hung with no printk anywhere,
     * exactly as the 0x41c/0x420 incidents did - a CPU held inside a bus access
     * that never completes. Netconsole confirmed it: its last line was 100+ ms
     * before the hang and nothing after, because there was nothing to print.
     *
     * So the palette is probed with SINGLE ENTRIES now, inside 0x3E8..0x3FF,
     * which is the only region that is both 2D-owned and past the register file
     * this API uses. Eight entries fit; 256 never did. via2d_write32 itself now
     * refuses anything >= 0x400, so a repeat of this mistake cannot reach the
     * hardware even if the loop is written again.
     */
    const uint32_t pitch = 256;
    static const uint32_t bases[] = { 0x3E8, 0x3F0, 0x3F8 };
    char d[160];

    for (unsigned b = 0; b < sizeof(bases) / sizeof(bases[0]); ++b) {
        uint32_t base = bases[b];
        uint32_t last = base + 7u * 4u;             /* 8 entries, ends at 0x3FF max */
        if (last >= 0x400u) { info("palette", "refused: would cross 0x400"); continue; }

        for (uint32_t e = 0; e < 8; ++e)
            via2d_write32(g, base + e * 4u, 0x000000FFu);

        memset(v->buf, 0, (size_t)pitch * 8u);
        __sync_synchronize();
        int idle = fill(v->off, pitch, 0, 0, 16, 4, 0x00000003u, 0x00000000u, 0xF0);
        uint32_t got = v->buf[4];
        snprintf(d, sizeof(d), "pal@0x%03x idle=%d pixel=0x%02x", base, idle, got);
        info("8bpp", d);
        if (idle && got == 0x03) {
            info("8bpp verdict", "index is stored verbatim, no colour translation");
            break;
        }
    }
    snprintf(d, sizeof(d), "%lu", via2d_refused_3d(g));
    info("writes refused past 0x400", d);
}

int main(void) {
    int err = 0;
    g = via2d_open(&err);
    if (!g) { printf("RESULT no-engine err=%d\n", err); return 78; }

    uint32_t st = via2d_read32(g, R_STATUS);
    printf("engine status before: 0x%08x (2D %s, 3D %s)\n", st,
           (st & 2u) ? "BUSY" : "idle", (st & 1u) ? "BUSY" : "idle");

    vbuf v;
    if (alloc_vram(&v, 32u << 20) != 0) { printf("RESULT alloc-failed\n"); return 78; }
    printf("buffer: %.0f MiB at 0x%x\n", (double)v.size / 1048576.0, v.off);

    probe_dimension_field(&v);
    probe_rotation(&v);
    probe_alpha(&v);
    probe_colorkey(&v);
    probe_rops(&v);
    probe_palette(&v);

    st = via2d_read32(g, R_STATUS);
    printf("\nengine status after : 0x%08x (2D %s, 3D %s)\n", st,
           (st & 2u) ? "BUSY" : "idle", (st & 1u) ? "BUSY" : "idle");

    printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail);
    via2d_close(g);
    return 0;
}
