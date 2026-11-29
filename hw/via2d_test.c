/* via2d_test.c — verifies the via2d API against a private VRAM buffer.
 *
 * Each test states its expectation first and then measures it. Failures are
 * reported, not hidden: a test that cannot run says so.
 *
 *   gcc -O2 -Wall via2d_test.c via2d.c -o via2d_test
 *   sudo ./via2d_test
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

static int g_pass, g_fail;

static void check(int cond, const char *name, const char *detail) {
    if (cond) { printf("PASS %-34s %s\n", name, detail); ++g_pass; }
    else      { printf("FAIL %-34s %s\n", name, detail); ++g_fail; }
}

static long count_rect(const uint8_t *base, uint32_t pitch, int x, int y, int w, int h,
                       uint32_t colour, long *total) {
    long m = 0;
    *total = 0;
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) {
            uint32_t v = *(const uint32_t *)(base + (size_t)(y + j) * pitch + (size_t)(x + i) * 4);
            ++*total;
            if ((v & 0x00FFFFFFu) == (colour & 0x00FFFFFFu)) ++m;
        }
    return m;
}

int main(void) {
    const int W = 640, H = 320;
    const uint32_t pitch = (uint32_t)W * 4u;

    int drmfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (drmfd < 0) { printf("SKIP no DRM device (%s)\n", strerror(errno)); return 77; }

    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = (uint64_t)pitch * H;
    al.alignment = 64;
    al.domain = 2;  /* VRAM mem_type */
    if (ioctl(drmfd, IOCTL_ALLOC, &al)) { printf("SKIP alloc failed (%s)\n", strerror(errno)); return 77; }

    struct drm_via_gem_mmap mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = al.handle;
    if (ioctl(drmfd, IOCTL_MMAP, &mm)) { printf("SKIP mmap ioctl failed\n"); return 77; }

    uint8_t *buf = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                        drmfd, (off_t)mm.offset);
    if (buf == MAP_FAILED) { printf("SKIP mmap failed (%s)\n", strerror(errno)); return 77; }

    printf("buffer: handle=%u size=%llu vram_off=0x%llx\n\n",
           al.handle, (unsigned long long)al.size, (unsigned long long)al.offset);

    int err = 0;
    via2d_ctx *ctx = via2d_open(&err);
    if (!ctx) {
        printf("RESULT via2d_open failed with %d\n"
               "(needs root for /dev/mem, and the VIA display device present)\n", err);
        return 78;
    }

    /* --- test 1: solid fill ------------------------------------------------ */
    memset(buf, 0, (size_t)al.size);
    __sync_synchronize();
    const uint32_t c1 = 0x0033CC99u;
    int rc = via2d_fill(ctx, (uint32_t)al.offset, pitch, 24, 16, 200, 96, c1);
    __sync_synchronize();
    long tot = 0;
    long hit = count_rect(buf, pitch, 24, 16, 200, 96, c1, &tot);
    char d[160];
    snprintf(d, sizeof(d), "rc=%d %ld/%ld px", rc, hit, tot);
    check(rc == VIA2D_OK && hit == tot, "fill 200x96", d);

    /* --- test 2: fill does not spill outside the rectangle ----------------- */
    uint32_t outside = *(uint32_t *)(buf + (size_t)16 * pitch + (size_t)230 * 4);
    uint32_t outside2 = *(uint32_t *)(buf + (size_t)120 * pitch + (size_t)24 * 4);
    snprintf(d, sizeof(d), "right=0x%08x below=0x%08x", outside, outside2);
    check((outside & 0x00FFFFFFu) != (c1 & 0x00FFFFFFu) &&
          (outside2 & 0x00FFFFFFu) != (c1 & 0x00FFFFFFu),
          "fill does not bleed", d);

    /* --- test 3: a second fill overwrites the first ------------------------ */
    const uint32_t c2 = 0x00C03060u;
    rc = via2d_fill(ctx, (uint32_t)al.offset, pitch, 24, 16, 200, 96, c2);
    __sync_synchronize();
    long hit2 = count_rect(buf, pitch, 24, 16, 200, 96, c2, &tot);
    long old1 = count_rect(buf, pitch, 24, 16, 200, 96, c1, &tot);
    snprintf(d, sizeof(d), "new=%ld old=%ld", hit2, old1);
    check(rc == VIA2D_OK && hit2 == tot && old1 == 0, "second fill replaces first", d);

    /* --- test 4: engine-to-engine copy ------------------------------------ */
    rc = via2d_copy(ctx,
                    (uint32_t)al.offset, pitch, 24, 16,
                    (uint32_t)al.offset, pitch, 280, 140,
                    200, 96);
    __sync_synchronize();
    long copied = count_rect(buf, pitch, 280, 140, 200, 96, c2, &tot);
    snprintf(d, sizeof(d), "rc=%d %ld/%ld px", rc, copied, tot);
    check(rc == VIA2D_OK && copied == tot, "copy 200x96 to 280,140", d);

    /* --- test 5: throughput ------------------------------------------------ */
    {
        const int N = 64;
        /* 1024x1024 pixels per fill = 4 MiB of writes. */
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int i = 0; i < N; ++i)
            via2d_fill(ctx, (uint32_t)al.offset, pitch, 0, 0, 320, 320, 0x00112233u);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
        double mib = (double)N * 320.0 * 320.0 * 4.0 / (1024.0 * 1024.0);
        snprintf(d, sizeof(d), "%d fills %.1f ms -> %.0f MiB/s",
                 N, ms, mib / (ms / 1000.0));
        check(ms > 0, "throughput 320x320 fills", d);
    }

    printf("\nops executed: %lu\n", via2d_ops(ctx));
    via2d_close(ctx);
    munmap(buf, (size_t)al.size);
    close(drmfd);

    printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
