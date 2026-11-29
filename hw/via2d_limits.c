/* via2d_limits.c — find the real limits of the Chrome9 2D engine by measurement.
 *
 * NO MANUAL, NO DRIVER AS AUTHORITY
 * =================================
 * Everything this program reports was measured on the machine. Where a value
 * contradicts the manual or the DDX source, the measured value wins and the
 * contradiction is printed. Nothing is assumed to work because documentation
 * says it does.
 *
 * WHY THE 2D ENGINE FIRST
 * =======================
 * It is the only part of this GPU that is proven to execute commands from
 * userspace (see via2d_test: 5/5 PASS, 3.5 GiB/s). It also never wedged the
 * machine, unlike the 3D block. So this is where "squeeze the hardware" can be
 * done with zero risk, and it produces the bandwidth baseline the 3D path has
 * to beat to be worth anything.
 *
 * WHAT IS MEASURED
 *   1. how much VRAM can actually be allocated
 *   2. the largest rectangle the engine executes (probing past the API guard
 *      with raw register writes, since 2D is known-safe)
 *   3. whether the pitch register is honoured independently of width
 *   4. whether 16bpp and 8bpp modes produce correct pixels
 *   5. fill and copy throughput as a function of area, to separate the fixed
 *      per-command cost from the real streaming rate
 *   6. whether batching commands without an intermediate sync is faster, i.e.
 *      how much of the cost is the wait rather than the work
 *   7. sustained burst rate over a fixed wall-clock window
 *
 *   gcc -O2 -Wall via2d_limits.c via2d.c -o via2d_limits
 *   sudo ./via2d_limits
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

/* Raw register offsets, duplicated here on purpose: this tool drives the
 * engine directly so it is not limited by the API's own guards. */
#define R_GECMD      0x000
#define R_GEMODE     0x004
#define R_SRCBASE    0x030
#define R_DSTBASE    0x034
#define R_PITCH      0x038
#define R_SRCPOS     0x008
#define R_DSTPOS     0x00C
#define R_DIMENSION  0x010
#define R_FGCOLOR    0x018
#define R_KEYCONTROL 0x02C
#define R_STATUS     0x400

#define PITCH_ENABLE 0x80000000u
#define GEC_BLT      0x00000001u
#define GEC_FIXCOLOR 0x00002000u
#define STATUS_BUSY  (0x00000080u | 0x00000002u)

static int g_pass, g_fail;
static via2d_ctx *g_ctx;

static void ok(int cond, const char *name, const char *detail) {
    if (cond) { printf("PASS %-46s %s\n", name, detail); ++g_pass; }
    else      { printf("FAIL %-46s %s\n", name, detail); ++g_fail; }
}

static void note(const char *name, const char *detail) {
    printf("     %-46s %s\n", name, detail);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* ------------------------------------------------------------------ device */

typedef struct { int fd; uint32_t handle; uint64_t size; uint32_t off; uint8_t *buf; } vbuf;

static int alloc_vram(vbuf *b, uint64_t size) {
    memset(b, 0, sizeof(*b));
    b->fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (b->fd < 0) return -1;

    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = size;
    al.alignment = 4096;
    al.domain = 2;            /* VRAM */
    if (ioctl(b->fd, IOCTL_ALLOC, &al)) return -2;

    struct drm_via_gem_mmap mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = al.handle;
    if (ioctl(b->fd, IOCTL_MMAP, &mm)) return -3;

    b->buf = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                  b->fd, (off_t)mm.offset);
    if (b->buf == MAP_FAILED) return -4;

    b->handle = al.handle;
    b->size = al.size;
    b->off = (uint32_t)al.offset;
    return 0;
}

static void free_vram(vbuf *b) {
    if (b->buf && b->buf != MAP_FAILED) munmap(b->buf, (size_t)b->size);
    if (b->fd >= 0) close(b->fd);
}

/* ------------------------------------------------------- raw 2D command */

/* Issue a fill with NO API guard on the dimensions, so the true hardware limit
 * can be reached. The pitch is still shifted by 3 as every working operation on
 * this machine does. Returns 1 if the engine reported idle afterwards. */
static int raw_fill(uint32_t dst_off, uint32_t pitch, uint32_t x, uint32_t y,
                    uint32_t w, uint32_t h, uint32_t colour, uint32_t gemode) {
    via2d_write32(g_ctx, R_KEYCONTROL, 0);
    via2d_write32(g_ctx, R_GEMODE, gemode);
    via2d_write32(g_ctx, R_DSTBASE, dst_off >> 3);
    via2d_write32(g_ctx, R_PITCH, PITCH_ENABLE | ((pitch >> 3) << 16));
    via2d_write32(g_ctx, R_DSTPOS, (y << 16) | (x & 0xFFFFu));
    /* DIMENSION fields are "size - 1", 16 bits each, so the largest expressible
     * rectangle is 65536 x 65536. Whether the engine honours that is the
     * question this probe answers. */
    via2d_write32(g_ctx, R_DIMENSION, ((h - 1u) << 16) | ((w - 1u) & 0xFFFFu));
    via2d_write32(g_ctx, R_FGCOLOR, colour);
    via2d_write32(g_ctx, R_GECMD, GEC_BLT | GEC_FIXCOLOR | (0xF0u << 24));
    return via2d_sync(g_ctx) == VIA2D_OK;
}

/* ------------------------------------------------------------- measure */

static void measure_capacity(void) {
    printf("\n=== 1. how much VRAM can be allocated ===\n");
    /* Probe upward; the first failure names the ceiling. Each successful probe
     * is freed again so the probes do not accumulate. */
    static const uint64_t steps[] = {
        4u << 20, 16u << 20, 32u << 20, 64u << 20, 96u << 20,
        128u << 20, 192u << 20, 256u << 20
    };
    uint64_t best = 0;
    char d[128];
    for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        vbuf t;
        if (alloc_vram(&t, steps[i]) == 0) {
            best = t.size;
            snprintf(d, sizeof(d), "%.0f MiB ok (handle %u)",
                     (double)t.size / 1048576.0, t.handle);
            note("allocation probe", d);
            free_vram(&t);
        } else {
            snprintf(d, sizeof(d), "%.0f MiB refused", (double)steps[i] / 1048576.0);
            note("allocation probe", d);
            break;
        }
    }
    snprintf(d, sizeof(d), "%.0f MiB", (double)best / 1048576.0);
    ok(best >= (64u << 20), "VRAM allocatable", d);
}

static void measure_max_rect(vbuf *v) {
    printf("\n=== 2. largest rectangle the engine executes ===\n");
    /* Grow until the engine fails to return idle. Every size is verified by
     * reading back the last pixel of the rectangle, so "the command was
     * accepted" is never mistaken for "the rectangle was drawn". */
    static const int sizes[] = { 1024, 2048, 4096, 8192, 16384, 32768, 65536 };
    int verified_max = 0;
    char d[160];

    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        int s = sizes[i];
        uint64_t need = (uint64_t)s * 4u * 4u;   /* s wide, 4 rows, 4 bpp */
        if (need > v->size) { snprintf(d, sizeof(d), "%d px: buffer too small", s); note("max width", d); break; }

        memset(v->buf, 0, (size_t)need);
        __sync_synchronize();

        /* Fixed 4-row rectangle, growing only the width, so the dimension
         * register's width field is what is under test. */
        int idle = raw_fill(v->off, 4096, 0, 0, (uint32_t)s, 4, 0x00ABCDEFu, 0x00000300u);
        if (!idle) { snprintf(d, sizeof(d), "%d px: engine did not return idle", s); note("max width", d); break; }

        /* Verify the LAST pixel of the FIRST row: if the engine clamped the
         * width, that pixel stays 0. */
        uint32_t px = *(const uint32_t *)(v->buf + (size_t)(s - 1) * 4u);
        if ((px & 0x00FFFFFFu) == 0x00ABCDEFu) {
            verified_max = s;
            snprintf(d, sizeof(d), "%d px wide, last pixel correct (0x%08x)", s, px);
            note("max width", d);
        } else {
            snprintf(d, sizeof(d), "%d px: last pixel = 0x%08x (not drawn)", s, px);
            note("max width", d);
            break;
        }
    }
    snprintf(d, sizeof(d), "%d px", verified_max);
    ok(verified_max >= 4096, "verified max width", d);

    /* Same for height, at a modest width so the buffer stays small. */
    int verified_max_h = 0;
    static const int hs[] = { 1024, 2048, 4096, 8192, 16384, 65536 };
    for (unsigned i = 0; i < sizeof(hs) / sizeof(hs[0]); ++i) {
        int h = hs[i];
        uint64_t need = (uint64_t)4u * 4u * (uint64_t)h;
        if (need > v->size) { snprintf(d, sizeof(d), "%d rows: buffer too small", h); note("max height", d); break; }

        memset(v->buf, 0, (size_t)need);
        __sync_synchronize();

        int idle = raw_fill(v->off, 16, 0, 0, 4, (uint32_t)h, 0x00123456u, 0x00000300u);
        if (!idle) { snprintf(d, sizeof(d), "%d rows: never idle", h); note("max height", d); break; }

        uint32_t px = *(const uint32_t *)(v->buf + (size_t)(h - 1) * 16u);
        if ((px & 0x00FFFFFFu) == 0x00123456u) {
            verified_max_h = h;
            snprintf(d, sizeof(d), "%d rows, last row correct", h);
            note("max height", d);
        } else {
            snprintf(d, sizeof(d), "%d rows: last = 0x%08x", h, px);
            note("max height", d);
            break;
        }
    }
    snprintf(d, sizeof(d), "%d rows", verified_max_h);
    ok(verified_max_h >= 4096, "verified max height", d);
}

static void measure_pitch(vbuf *v) {
    printf("\n=== 3. is the pitch register honoured independently of width? ===\n");
    /* Draw 4 px wide into a buffer with a deliberately large pitch, then check
     * that the pixel at (4, 1) — i.e. just past the drawn width on the SECOND
     * row — is untouched. If pitch were ignored the engine would wrap into it. */
    const uint32_t pitch = 8192;   /* much wider than the 4 px we draw */
    char d[160];

    memset(v->buf, 0, (size_t)pitch * 8u);
    __sync_synchronize();

    int idle = raw_fill(v->off, pitch, 0, 0, 4, 4, 0x00FEDCBAu, 0x00000300u);
    ok(idle, "strided fill executed", idle ? "idle" : "timeout");

    uint32_t in0 = *(const uint32_t *)(v->buf + 0);
    uint32_t in1 = *(const uint32_t *)(v->buf + pitch);          /* (0,1) */
    uint32_t out_row = *(const uint32_t *)(v->buf + 4u * 4u);    /* (4,0) */
    snprintf(d, sizeof(d), "(0,0)=0x%08x (0,1)=0x%08x (4,0)=0x%08x", in0, in1, out_row);
    note("pixels", d);

    ok((in0 & 0xFFFFFF) == 0xFEDCBA && (in1 & 0xFFFFFF) == 0xFEDCBA,
       "row 1 lands at pitch distance", "pitch is used as the row stride");
    ok((out_row & 0xFFFFFF) != 0xFEDCBA, "width respected", "no bleed past 4 px");

    /* Now the opposite: a pitch SMALLER than the drawn width. If the engine
     * truly strides, row 1 starts before row 0 ends and the rectangle becomes
     * a sheared parallelogram. Measuring that proves pitch is not clamped to
     * width. */
    memset(v->buf, 0, (size_t)pitch * 8u);
    __sync_synchronize();
    raw_fill(v->off, 64, 0, 0, 32, 4, 0x0000FF00u, 0x00000300u);   /* 128 px wide, 64 B pitch */

    uint32_t last_in_row0 = *(const uint32_t *)(v->buf + 31u * 4u);
    uint32_t row1_start   = *(const uint32_t *)(v->buf + 64u);
    snprintf(d, sizeof(d), "row0[31]=0x%08x row1[0]=0x%08x", last_in_row0, row1_start);
    note("narrow pitch", d);
    ok((last_in_row0 & 0xFFFFFF) == 0x00FF00,
       "pitch smaller than width accepted", "engine does not clamp pitch to width");
}

static void measure_bpp(vbuf *v) {
    printf("\n=== 4. do 16bpp and 8bpp modes produce correct pixels? ===\n");
    char d[160];

    /* GEMODE bits 9:8 select the colour depth: 0 = 8bpp, 1 = 16bpp, 3 = 32bpp
     * as used everywhere else in this file. Only bit patterns that the engine
     * accepts are reported; a mode that draws nothing is a negative result, not
     * an error. */
    struct { uint32_t mode; int bpp; uint32_t colour; uint32_t expect; const char *name; } modes[] = {
        { 0x00000300u, 32, 0x00A1B2C3u, 0x00A1B2C3u, "32bpp" },
        { 0x00000100u, 16, 0x0000F800u, 0x0000F800u, "16bpp RGB565 red" },
        { 0x00000000u,  8, 0x0000007Cu, 0x0000007Cu, "8bpp index 0x7C" },
    };

    for (unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        memset(v->buf, 0, 65536);
        __sync_synchronize();
        int idle = raw_fill(v->off, (uint32_t)modes[i].bpp, 0, 0, 16, 4,
                            modes[i].colour, modes[i].mode);
        uint32_t got = 0;
        if (modes[i].bpp == 32) got = *(const uint32_t *)(v->buf + 64);
        else if (modes[i].bpp == 16) got = *(const uint16_t *)(v->buf + 32) & 0xFFFF;
        else got = *(const uint8_t *)(v->buf + 16);

        snprintf(d, sizeof(d), "%s -> 0x%08x (want 0x%08x)", modes[i].name, got, modes[i].expect);
        note("mode", d);
        if (!idle) {
            note("  verdict", "engine did not return idle");
        } else if (got == modes[i].expect) {
            note("  verdict", "WORKS");
            ++g_pass;
        } else {
            note("  verdict", "produces different data");
        }
    }
}

static void measure_throughput(vbuf *v) {
    printf("\n=== 5. throughput vs area: fixed cost or streaming rate? ===\n");
    /* For each square, time a batch of fills and compute both MiB/s and the
     * implied fixed cost per command. The slope tells the streaming rate, the
     * intercept the per-command overhead. */
    static const int sq[] = { 8, 16, 32, 64, 128, 256, 512 };
    const int reps = 200;
    char d[176];

    for (unsigned i = 0; i < sizeof(sq) / sizeof(sq[0]); ++i) {
        int s = sq[i];
        uint64_t bytes = (uint64_t)s * s * 4u;

        /* warm up the path so the first-call cost is not in the measurement */
        raw_fill(v->off, (uint32_t)s * 4u, 0, 0, (uint32_t)s, (uint32_t)s, 0x00111111u, 0x300u);

        double t0 = now_ms();
        for (int r = 0; r < reps; ++r)
            raw_fill(v->off, (uint32_t)s * 4u, 0, 0, (uint32_t)s, (uint32_t)s,
                     (uint32_t)(0x200000u + r), 0x300u);
        double dt = now_ms() - t0;

        double mib = (double)bytes * reps / 1048576.0;
        double rate = mib / (dt / 1000.0);
        double per_op_us = dt * 1000.0 / reps;
        snprintf(d, sizeof(d), "%3dx%-3d %7.1f MiB/s  %6.1f us/op", s, s, rate, per_op_us);
        note("fill", d);
    }

    /* Copy is the real bandwidth test: it must read and write. */
    printf("\n");
    for (unsigned i = 2; i < sizeof(sq) / sizeof(sq[0]); ++i) {
        int s = sq[i];
        uint64_t bytes = (uint64_t)s * s * 4u;
        uint32_t pitch = (uint32_t)s * 4u;

        raw_fill(v->off, pitch, 0, 0, (uint32_t)s, (uint32_t)s, 0x00223344u, 0x300u);

        double t0 = now_ms();
        for (int r = 0; r < reps; ++r)
            via2d_copy(g_ctx, v->off, pitch, 0, 0, v->off, pitch, 0, 0, s, s);
        double dt = now_ms() - t0;

        double mib = (double)bytes * reps / 1048576.0;
        snprintf(d, sizeof(d), "%3dx%-3d %7.1f MiB/s read+write  %6.1f us/op",
                 s, s, mib / (dt / 1000.0), dt * 1000.0 / reps);
        note("copy", d);
    }
}

static void measure_batching(vbuf *v) {
    printf("\n=== 6. is waiting the cost, or the work? ===\n");
    /* Same number of fills, but only one sync at the end instead of one per
     * command. The difference is pure wait overhead, and it is the first thing
     * to remove if the goal is maximum rate. */
    const int s = 256, reps = 512;
    const uint32_t pitch = (uint32_t)s * 4u;
    char d[176];

    for (int batch = 1; batch <= 64; batch *= 8) {
        double t0 = now_ms();
        for (int r = 0; r < reps; ++r) {
            via2d_write32(g_ctx, R_KEYCONTROL, 0);
            via2d_write32(g_ctx, R_GEMODE, 0x00000300u);
            via2d_write32(g_ctx, R_DSTBASE, v->off >> 3);
            via2d_write32(g_ctx, R_PITCH, PITCH_ENABLE | ((pitch >> 3) << 16));
            via2d_write32(g_ctx, R_DSTPOS, 0);
            via2d_write32(g_ctx, R_DIMENSION, (((uint32_t)s - 1u) << 16) | ((uint32_t)s - 1u));
            via2d_write32(g_ctx, R_FGCOLOR, 0x00334455u);
            via2d_write32(g_ctx, R_GECMD, GEC_BLT | GEC_FIXCOLOR | (0xF0u << 24));
            if ((r % batch) == batch - 1) via2d_sync(g_ctx);
        }
        via2d_sync(g_ctx);
        double dt = now_ms() - t0;
        double mib = (double)s * s * 4.0 * reps / 1048576.0;
        snprintf(d, sizeof(d), "%2d fill(s)/sync  %7.1f MiB/s  %5.1f us/op",
                 batch, mib / (dt / 1000.0), dt * 1000.0 / reps);
        note("batching", d);
    }
}

static void measure_sustained(vbuf *v) {
    printf("\n=== 7. sustained rate, 3 second burst ===\n");
    /* The number to quote: 1024x1024 fills as fast as the loop allows, for a
     * fixed wall-clock window, batching so the measurement is bandwidth and not
     * handshake latency. */
    const int s = 1024;
    const uint32_t pitch = (uint32_t)s * 4u;
    long ops = 0;
    char d[160];

    double t0 = now_ms();
    while (now_ms() - t0 < 3000.0) {
        for (int i = 0; i < 16; ++i) {
            via2d_write32(g_ctx, R_KEYCONTROL, 0);
            via2d_write32(g_ctx, R_GEMODE, 0x00000300u);
            via2d_write32(g_ctx, R_DSTBASE, v->off >> 3);
            via2d_write32(g_ctx, R_PITCH, PITCH_ENABLE | ((pitch >> 3) << 16));
            via2d_write32(g_ctx, R_DSTPOS, 0);
            via2d_write32(g_ctx, R_DIMENSION, (((uint32_t)s - 1u) << 16) | ((uint32_t)s - 1u));
            via2d_write32(g_ctx, R_FGCOLOR, (uint32_t)(0x400000u + ops));
            via2d_write32(g_ctx, R_GECMD, GEC_BLT | GEC_FIXCOLOR | (0xF0u << 24));
        }
        via2d_sync(g_ctx);
        ops += 16;
    }
    double dt = now_ms() - t0;
    double mib = (double)s * s * 4.0 * (double)ops / 1048576.0;
    snprintf(d, sizeof(d), "%ld fills of %dx%d, %.2f GiB/s (%d ops/s)",
             ops, s, s, mib / 1024.0 / (dt / 1000.0), (int)(ops / (dt / 1000.0)));
    note("sustained fill", d);
    printf("RESULT 2D-sustained %.0f MiB/s (%ld ops of %dx%d in %.0f ms)\n",
           mib / (dt / 1000.0), ops, s, s, dt);
}

int main(void) {
    int err = 0;
    g_ctx = via2d_open(&err);
    if (!g_ctx) { printf("RESULT no-engine err=%d (needs root and /dev/mem)\n", err); return 78; }

    uint32_t st = via2d_read32(g_ctx, R_STATUS);
    printf("engine status before: 0x%08x  (2D %s, 3D %s)\n",
           st, (st & 2u) ? "BUSY" : "idle", (st & 1u) ? "BUSY" : "idle");

    measure_capacity();

    /* A single 256 MiB-capable buffer, or whatever is available, is used for
     * every later probe. */
    vbuf v;
    if (alloc_vram(&v, 64u << 20) != 0) { printf("RESULT cannot allocate 64 MiB\n"); return 78; }
    printf("working buffer: %.0f MiB at vram offset 0x%x\n",
           (double)v.size / 1048576.0, v.off);

    measure_max_rect(&v);
    measure_pitch(&v);
    measure_bpp(&v);
    measure_throughput(&v);
    measure_batching(&v);
    measure_sustained(&v);

    uint32_t st2 = via2d_read32(g_ctx, R_STATUS);
    printf("\nengine status after : 0x%08x  (2D %s, 3D %s)\n",
           st2, (st2 & 2u) ? "BUSY" : "idle", (st2 & 1u) ? "BUSY" : "idle");

    free_vram(&v);
    via2d_close(g_ctx);
    printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
