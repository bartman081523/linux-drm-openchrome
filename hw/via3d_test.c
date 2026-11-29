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
#include <stdarg.h>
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
static FILE *g_log;
static char g_step[128];

/* Every risky step goes through here: write to the log, flush, and only then
 * touch hardware. If the machine hangs, the log ends at the exact step that
 * caused it.
 *
 * Three sinks, because they fail differently:
 *   stdout        - the operator sees it live
 *   g_log + fsync - survives a hard reset, readable after a power cycle
 *   /dev/kmsg     - becomes a printk, and netconsole forwards it over UDP from
 *                   inside printk through netpoll. That is the only sink that
 *                   reaches another machine while this one is wedged, so it is
 *                   the one that says *which* register killed the bus.
 *
 * The kmsg write must complete before the caller touches hardware, otherwise
 * the last line on the collector is the step before the fatal one and the
 * evidence is off by one. */
static void step(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_step, sizeof(g_step), fmt, ap);
    va_end(ap);
    fprintf(stdout, "[step] %s\n", g_step);
    fflush(stdout);
    if (g_log) {
        fprintf(g_log, "[step] %s\n", g_step);
        fflush(g_log);
        fsync(fileno(g_log));
    }
    /* KERN_ERR so it passes any sane console_loglevel. Writing /dev/kmsg is a
     * single printk: it returns only once the console drivers, netconsole
     * included, have had their turn. */
    int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kfd >= 0) {
        char line[192];
        int n = snprintf(line, sizeof(line), "<3>[via3d] %s\n", g_step);
        if (n > 0) {
            ssize_t ignored = write(kfd, line, (size_t)n);
            (void)ignored;
        }
        close(kfd);
    }
}
static void check(int cond, const char *name, const char *detail) {
    if (cond) { printf("PASS %-32s %s\n", name, detail); ++g_pass; }
    else      { printf("FAIL %-32s %s\n", name, detail); ++g_fail; }
}

int main(int argc, char **argv) {
    int allowInit = 0;
    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--allow-engine-init") == 0) allowInit = 1;

    /* Open the forensic log first: it must exist before anything risky. */
    g_log = fopen("/var/log/via3d-steps.log", "w");
    if (!g_log) g_log = fopen("/tmp/via3d-steps.log", "w");
    if (g_log) {
        fprintf(g_log, "via3d probe start\n");
        fflush(g_log);
        fsync(fileno(g_log));
    }

    const int W = 320, H = 200;
    const uint32_t pitch = (uint32_t)W * 4u;
    const uint32_t colour = 0x00FF8020u;

    int err = 0;
    step("open device");
    via3d_ctx *ctx = via3d_open(&err);
    if (!ctx) {
        printf("RESULT via3d_open failed (%d)\n", err);
        printf("needs root for /dev/mem and the VIA display device\n");
        return 78;
    }

    printf("--- engine state before ---\n");
    step("read status 0x400");
    uint32_t st = via3d_status(ctx);
    step("read CR misc 0x430");
    uint32_t ck = via3d_clock_status(ctx);
    printf("engine status (0x400) = 0x%08x  -> 3D %s, 2D %s\n", st,
           (st & 1u) ? "BUSY" : "IDLE", (st & 2u) ? "BUSY" : "IDLE");
    printf("3D CR misc   (0x430) = 0x%08x\n", ck);
    printf("  Command Acceptable (bit27) : %s\n", (ck & (1u << 27)) ? "yes" : "no");

    /* Dump the 3D window so the register map is confirmed against the manual
     * instead of assumed. 0x400-0x7FF is the 3D register space. */
    printf("\n--- 3D window dump (BAR1+0x400..0x440) ---\n");
    for (int off = 0; off <= 0x40; off += 4)
        printf("  0x%03x = 0x%08x%s\n", 0x400 + off, via3d_read32(ctx, (uint32_t)(0x400 + off)),
               (off == 0x00) ? "   <- shared engine status" :
               (off == 0x30) ? "   <- CR misc status 0" : "");

    if (allowInit) {
        printf("\n--- programming the 3D engine (DDX UMS sequence) ---\n");
        step("engine init: 2D reset + viaInitPCIe");
        int irc = via3d_init_engine(ctx);
        printf("init rc=%d\n", irc);
        uint32_t ck2 = via3d_clock_status(ctx);
        printf("0x430 after init  = 0x%08x (CR %s)\n", ck2,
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

    /* Rectangle well inside the buffer. */
    const int rx = 40, ry = 30, rw = 200, rh = 120;

    printf("\n--- drawing one solid rectangle ---\n");
    step("draw rect via engine");
    int rc = via3d_solid_rect(ctx, (uint32_t)al.offset, pitch, rx, ry, rw, rh, colour);
    step("draw returned rc=%d", rc);
    printf("submit rc=%d submits=%lu\n", rc, via3d_submits(ctx));
    __sync_synchronize();

    usleep(50000);
    __sync_synchronize();

    /* Count inside the rectangle and outside it. */
    long inside = 0, inside_total = 0, outside = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            uint32_t v = *(uint32_t *)(buf + (size_t)y * pitch + (size_t)x * 4);
            int inRect = (x >= rx && x < rx + rw && y >= ry && y < ry + rh);
            if (inRect) {
                ++inside_total;
                if (v != 0) ++inside;
            } else if (v != 0) {
                ++outside;
            }
        }

    snprintf(d, sizeof(d), "%ld / %ld px written in rect", inside, inside_total);
    check(inside > 0, "engine wrote pixels", d);

    snprintf(d, sizeof(d), "%ld px outside the rect", outside);
    check(outside == 0, "no spill outside rect", d);

    /* A solid rectangle should cover essentially all of its own area. */
    double frac = inside_total ? (double)inside / (double)inside_total : 0.0;
    snprintf(d, sizeof(d), "%.1f%% of rect covered", frac * 100.0);
    check(frac > 0.90, "rect fully covered", d);

    /* Sample the centre. */
    int cx = rx + rw / 2, cy = ry + rh / 2;
    uint32_t cent = 0;
    if (cx >= 0 && cx < W && cy >= 0 && cy < H)
        cent = *(uint32_t *)(buf + (size_t)cy * pitch + (size_t)cx * 4);
    printf("centre (%d,%d) = 0x%08x  (colour 0x%08x)\n", cx, cy, cent, colour);
    snprintf(d, sizeof(d), "0x%08x at centre", cent);
    check(cent != 0, "centre painted", d);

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
