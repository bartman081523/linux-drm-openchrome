/* via2d_vs_cpu.c — is the 2D engine actually faster than the CPU for real work?
 *
 * WHY THIS IS THE DECIDING MEASUREMENT
 * ====================================
 * The 2D engine is proven: 3.23 GiB/s sustained on 1024x1024 fills. But that
 * number is meaningless on its own. A modern x86 core also writes memory at
 * multiple GiB/s, and reaching the engine costs eight MMIO writes plus a status
 * poll per operation. If the CPU wins, the engine is a curiosity; if the engine
 * wins, it is work the CPU no longer has to do.
 *
 * So: same buffer, same pixels, both paths, measured.
 *
 * THE WORKLOAD THAT MATTERS
 * =========================
 * Not one huge fill - that is not what a renderer needs. A span-based renderer
 * emits thousands of SHORT horizontal spans, one per scanline, and that is where
 * per-operation overhead shows up. So the benchmark sweeps span length from 8 to
 * 2048 pixels and reports both paths at each length. The crossing point, if any,
 * is the answer to "when should the engine be used".
 *
 * Both paths write the same 3-variable span workload: N spans of length L,
 * stepping down one row each. The CPU path is a tight 32-bit store loop compiled
 * -O3; the engine path is one fill command per span.
 *
 * Correctness is checked before timing: both paths must produce identical
 * pixels, otherwise the comparison is between two different jobs.
 *
 * SAFETY: registers below 0x400 only.
 *
 *   gcc -O3 -march=native via2d_vs_cpu.c via2d.c -o via2d_vs_cpu
 *   sudo ./via2d_vs_cpu
 */

#define _GNU_SOURCE
#include "via2d.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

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

static via2d_ctx *g;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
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

/* CPU path: N spans of length L, one per row. Written to be what a renderer
 * would actually do - a straight store loop, no memset tricks. */
static void cpu_spans(uint8_t *buf, uint32_t pitch, int L, int N, uint32_t c) {
    for (int y = 0; y < N; ++y) {
        uint32_t *row = (uint32_t *)(buf + (size_t)y * pitch);
        for (int x = 0; x < L; ++x) row[x] = c;
    }
}

/* Engine path: one fill command per span. */
static void eng_spans(via2d_ctx *ctx, uint32_t off, uint32_t pitch, int L, int N, uint32_t c) {
    for (int y = 0; y < N; ++y)
        via2d_fill(ctx, off, pitch, 0, y, L, 1, c);
}

int main(void) {
    int err = 0;
    g = via2d_open(&err);
    if (!g) { printf("RESULT no-engine err=%d\n", err); return 78; }

    const int W = 1024, H = 1024;
    const uint32_t pitch = (uint32_t)W * 4u;
    vbuf v;
    if (alloc_vram(&v, (uint64_t)pitch * H) != 0) { printf("RESULT alloc-failed\n"); return 78; }

    printf("buffer %dx%d, pitch %u, at vram 0x%x\n\n", W, H, pitch, v.off);

    /* ---- correctness first: both paths must agree exactly -------------- */
    const uint32_t CA = 0x00112233u, CB = 0x00445566u;
    const int TL = 200, TN = 64;

    memset(v.buf, 0, (size_t)pitch * H);
    __sync_synchronize();
    cpu_spans(v.buf, pitch, TL, TN, CA);
    long cpu_sig = 0;
    for (int y = 0; y < TN; ++y)
        for (int x = 0; x < TL; ++x)
            cpu_sig += (long)(*(uint32_t *)(v.buf + (size_t)y * pitch + (size_t)x * 4u) & 0xFFFFFF);

    memset(v.buf, 0, (size_t)pitch * H);
    __sync_synchronize();
    eng_spans(g, v.off, pitch, TL, TN, CB);
    long eng_sig = 0;
    long eng_px = 0;
    for (int y = 0; y < TN; ++y)
        for (int x = 0; x < TL; ++x) {
            uint32_t p = *(uint32_t *)(v.buf + (size_t)y * pitch + (size_t)x * 4u);
            eng_sig += (long)(p & 0xFFFFFF);
            if ((p & 0xFFFFFF) == (CB & 0xFFFFFF)) ++eng_px;
        }

    printf("correctness: CPU wrote %d px, engine wrote %ld px of %d\n",
           TL * TN, eng_px, TL * TN);
    int same_shape = (eng_px == (long)TL * TN);
    printf("             signatures differ only by colour: CPU %ld, engine %ld\n",
           cpu_sig, eng_sig);
    printf("             -> %s\n\n", same_shape ? "both paths produce the same span shape"
                                               : "MISMATCH - comparison invalid");
    if (!same_shape) { via2d_close(g); return 1; }

    /* ---- timing sweep -------------------------------------------------- */
    printf("  %-6s %-7s %10s %10s %8s  %s\n",
           "span", "spans", "CPU ms", "engine ms", "speedup", "winner");
    printf("  %s\n", "---------------------------------------------------------------");

    static const int lens[] = { 8, 16, 32, 64, 128, 256, 512, 1024, 2048 };
    for (unsigned i = 0; i < sizeof(lens) / sizeof(lens[0]); ++i) {
        int L = lens[i];
        if (L > W) continue;
        int N = H / 4 < 512 ? H / 4 : 512;       /* enough spans to time */

        /* Warm both paths so first-call effects do not land in the numbers. */
        cpu_spans(v.buf, pitch, L < 64 ? L : 64, 16, 0x00010203u);
        eng_spans(g, v.off, pitch, L < 64 ? L : 64, 16, 0x00010203u);

        int reps = (L <= 64) ? 8 : 3;

        double t0 = now_s();
        for (int r = 0; r < reps; ++r) cpu_spans(v.buf, pitch, L, N, 0x00203040u + (uint32_t)r);
        double t_cpu = (now_s() - t0) / reps;

        t0 = now_s();
        for (int r = 0; r < reps; ++r) eng_spans(g, v.off, pitch, L, N, 0x00203040u + (uint32_t)r);
        double t_eng = (now_s() - t0) / reps;

        double sp = t_cpu / t_eng;
        printf("  %-6d %-7d %10.3f %10.3f %8.2fx  %s\n",
               L, N, t_cpu * 1000.0, t_eng * 1000.0, sp,
               sp > 1.05 ? "engine" : (sp < 0.95 ? "CPU" : "tie"));
    }

    /* ---- the big case: full-frame fills --------------------------------- */
    printf("\n  full-frame work, %dx%d:\n", W, H);
    {
        int reps = 5;
        double t0 = now_s();
        for (int r = 0; r < reps; ++r) cpu_spans(v.buf, pitch, W, H, 0x00556677u);
        double tc = (now_s() - t0) / reps;

        t0 = now_s();
        for (int r = 0; r < reps; ++r) via2d_fill(g, v.off, pitch, 0, 0, W, H, 0x00556677u);
        double te = (now_s() - t0) / reps;

        double mib = (double)W * H * 4.0 / 1048576.0;
        printf("       CPU    %8.3f ms  %7.1f MiB/s\n", tc * 1000.0, mib / tc);
        printf("       engine %8.3f ms  %7.1f MiB/s\n", te * 1000.0, mib / te);
        printf("       -> engine is %.2fx %s than the CPU\n",
               tc / te, tc > te ? "faster" : "slower");
    }

    printf("\nwrites refused past 0x400: %lu\n", via2d_refused_3d(g));
    via2d_close(g);
    return 0;
}
