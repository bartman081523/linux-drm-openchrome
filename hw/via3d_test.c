/* via3d_test.c — does the Chrome9 3D engine rasterise a triangle?
 *
 * The question in full: the engine accepts a Halcyon command stream on
 * TRANSET/TRANSPACE (write-only, so acceptance cannot be read back), and the
 * only usable evidence is whether pixels appear in the destination buffer.
 *
 * Test plan, each step falsifiable:
 *   1. report the clock/status state before doing anything
 *   2. allocate a VRAM buffer, zero it, confirm the CPU sees it zeroed
 *   3. draw one solid triangle with the engine
 *   4. count non-zero pixels inside the triangle's bounding box
 *   5. count non-zero pixels OUTSIDE it (a pass must not spill)
 *   6. report engine status afterwards
 *
 *   gcc -O2 -Wall -D_POSIX_C_SOURCE=200809L via3d.c via3d_test.c -o via3d_test
 *   sudo ./via3d_test
 */

#define _GNU_SOURCE
#include "via3d.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm/drm.h>

#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21
struct drm_via_gem_alloc { uint32_t alignment; uint32_t pad; uint64_t size;
                           uint32_t domain; uint32_t handle; uint64_t offset; };
struct drm_via_gem_mmap { uint32_t handle; uint32_t pad; uint64_t offset; };
#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP  DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP,  struct drm_via_gem_mmap)

static int g_pass, g_fail;
static void check(int cond, const char *name, const char *detail) {
    if (cond) { printf("PASS %-32s %s\n", name, detail); ++g_pass; }
    else      { printf("FAIL %-32s %s\n", name, detail); ++g_fail; }
}

int main(int argc, char **argv) {
    int allowInit = 0;
    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--allow-engine-init") == 0) allowInit = 1;

    const int W = 320, H = 200;
    const uint32_t pitch = (uint32_t)W * 4u;
    const uint32_t colour = 0x00FF8020u;

    int err = 0;
    via3d_ctx *ctx = via3d_open(&err);
    if (!ctx) {
        printf("RESULT via3d_open failed (%d)\n", err);
        printf("needs root for /dev/mem and the VIA display device\n");
        return 78;
    }

    printf("--- engine state before ---\n");
    uint32_t st = via3d_status(ctx);
    uint32_t ck = via3d_clock_status(ctx);
    printf("3D status (0x800) = 0x%08x  -> %s\n", st, (st & 1u) ? "BUSY" : "IDLE");
    printf("3D CR misc (0x830) = 0x%08x\n", ck);
    printf("  Command Acceptable (bit27) : %s\n", (ck & (1u << 27)) ? "yes" : "no");
    printf("  E3 clock read-back (bit29) : %s (register is RO; informative only)\n",
           (ck & (1u << 29)) ? "1" : "0");

    /* Dump the start of the 3D window so the register map can be confirmed
     * against the manual instead of assumed. */
    printf("\n--- 3D window dump (BAR1+0x800..0x840) ---\n");
    for (int off = 0; off <= 0x40; off += 4)
        printf("  0x%03x = 0x%08x%s\n", 0x800 + off, via3d_read32(ctx, (uint32_t)(0x800 + off)),
               (off == 0x00) ? "   <- status/idle bit" :
               (off == 0x30) ? "   <- CR misc status 0" : "");

    if (allowInit) {
        printf("\n--- programming the 3D engine (DDX UMS sequence) ---\n");
        int irc = via3d_init_engine(ctx);
        printf("init rc=%d\n", irc);
        uint32_t ck2 = via3d_clock_status(ctx);
        printf("0x830 after init  = 0x%08x (E3 clock %s, CR %s)\n", ck2,
               (ck2 & (1u << 29)) ? "ENABLED" : "gated",
               (ck2 & (1u << 27)) ? "accepting" : "not accepting");
    } else {
        printf("\n--- engine NOT initialised ---\n");
        printf("The 3D block is unprogrammed under KMS, so a draw cannot work.\n");
        printf("Re-run with --allow-engine-init, and only with the display\n");
        printf("quiesced (sudo systemctl stop lightdm). An earlier unguarded\n");
        printf("version of this sequence hung the machine; see\n");
        printf("docs/INCIDENT-2026-11-29-engine-init.md.\n");
    }

    int drmfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (drmfd < 0) { printf("RESULT no drm\n"); return 77; }
    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = (uint64_t)pitch * H;
    al.alignment = 64;
    al.domain = 2;
    if (ioctl(drmfd, IOCTL_ALLOC, &al)) { printf("RESULT alloc failed %s\n", strerror(errno)); return 77; }
    struct drm_via_gem_mmap mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = al.handle;
    if (ioctl(drmfd, IOCTL_MMAP, &mm)) { printf("RESULT mmap ioctl failed\n"); return 77; }
    uint8_t *buf = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                        drmfd, (off_t)mm.offset);
    if (buf == MAP_FAILED) { printf("RESULT mmap failed\n"); return 77; }

    printf("\nbuffer: vram_off=0x%llx size=%llu pitch=%u\n",
           (unsigned long long)al.offset, (unsigned long long)al.size, pitch);

    memset(buf, 0, (size_t)al.size);
    __sync_synchronize();
    long pre = 0;
    for (int i = 0; i < W * H; ++i) if (*(uint32_t *)(buf + (size_t)i * 4) != 0) ++pre;
    char d[200];
    snprintf(d, sizeof(d), "%ld non-zero of %d", pre, W * H);
    check(pre == 0, "buffer starts zeroed", d);

    /* Triangle well inside the buffer. */
    const float x0 = 40.f, y0 = 30.f;
    const float x1 = 260.f, y1 = 40.f;
    const float x2 = 120.f, y2 = 170.f;

    printf("\n--- drawing one solid triangle ---\n");
    int rc = via3d_solid_triangle(ctx, (uint32_t)al.offset, pitch,
                                  x0, y0, x1, y1, x2, y2, colour);
    printf("submit rc=%d submits=%lu\n", rc, via3d_submits(ctx));
    __sync_synchronize();

    usleep(50000);
    __sync_synchronize();

    /* Count inside the bounding box and outside it. */
    int bx0 = 40, by0 = 30, bx1 = 261, by1 = 171;
    long inside = 0, inside_total = 0, outside = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            uint32_t v = *(uint32_t *)(buf + (size_t)y * pitch + (size_t)x * 4);
            int inBox = (x >= bx0 && x <= bx1 && y >= by0 && y <= by1);
            if (inBox) {
                ++inside_total;
                if (v != 0) ++inside;
            } else if (v != 0) {
                ++outside;
            }
        }

    snprintf(d, sizeof(d), "%ld / %ld px written in bbox", inside, inside_total);
    check(inside > 0, "engine wrote pixels", d);

    snprintf(d, sizeof(d), "%ld px outside the bbox", outside);
    check(outside == 0, "no spill outside bbox", d);

    /* A triangle covers roughly half its bounding box. Contain rather than
     * equal: the fill rule is not documented precisely enough for an equality. */
    double frac = inside_total ? (double)inside / (double)inside_total : 0.0;
    snprintf(d, sizeof(d), "%.1f%% of bbox covered (triangle ~40-60%%)", frac * 100.0);
    check(frac > 0.20 && frac < 0.85, "coverage consistent with a triangle", d);

    /* Sample a point that must be inside the triangle: the centroid. */
    int cx = (int)((x0 + x1 + x2) / 3.0f), cy = (int)((y0 + y1 + y2) / 3.0f);
    uint32_t cent = 0;
    if (cx >= 0 && cx < W && cy >= 0 && cy < H)
        cent = *(uint32_t *)(buf + (size_t)cy * pitch + (size_t)cx * 4);
    printf("centroid (%d,%d) = 0x%08x  (colour 0x%08x)\n", cx, cy, cent, colour);
    snprintf(d, sizeof(d), "0x%08x at centroid", cent);
    check(cent != 0, "centroid painted", d);

    /* Count exact colour matches too: a solid fill should use the colour
     * verbatim, not a dither pattern. */
    long exact = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            uint32_t v = *(uint32_t *)(buf + (size_t)y * pitch + (size_t)x * 4);
            if (v == colour) ++exact;
        }
    snprintf(d, sizeof(d), "%ld px exactly 0x%08x", exact, colour);
    printf("INFO %-32s %s\n", "colour fidelity", d);

    printf("\n--- engine state after ---\n");
    uint32_t st2 = via3d_status(ctx);
    printf("0x800 status = 0x%08x (3D engine %s)\n", st2, (st2 & 1u) ? "BUSY" : "IDLE");

    via3d_close(ctx);
    munmap(buf, (size_t)al.size);
    close(drmfd);

    printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail);
    if (g_pass > 0 && g_fail == 0) printf("RESULT 3D_ENGINE_RASTERISES\n");
    else if (g_fail == 1 && inside == 0) printf("RESULT 3D_ENGINE_SILENT (no pixels)\n");
    else printf("RESULT 3D_ENGINE_PARTIAL\n");
    return g_fail == 0 ? 0 : 1;
}
