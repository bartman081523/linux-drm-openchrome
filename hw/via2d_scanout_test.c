// via2d_scanout_test.c — can the 2D engine write straight into the visible frame?
//
// This is the question that decides whether the engine is useful for
// presentation or only for offscreen work.
//
// Context already established:
//   - the 2D engine executes fills at 3494 MiB/s (verified, via2d_test)
//   - CRTCSTART (0x214) matches what the X server shows (70.3% pixel match)
//   - a CPU write through BAR0 at CRTCSTART did NOT become visible
//
// That last point is the interesting one. If the engine write IS visible while
// the CPU write is not, then glamor/the server keeps its own copy for CPU
// writes but the scanout really is CRTCSTART - and the engine can bypass the
// whole compositor.
//
// The test saves the rectangle from BAR0 first and restores it afterwards.

#define _GNU_SOURCE
#include "via2d.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <drm/drm.h>

#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21
struct drm_via_gem_alloc { uint32_t alignment; uint32_t pad; uint64_t size;
                           uint32_t domain; uint32_t handle; uint64_t offset; };
struct drm_via_gem_mmap { uint32_t handle; uint32_t pad; uint64_t offset; };
#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP  DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP,  struct drm_via_gem_mmap)

static uint64_t bar(int idx) {
    FILE *f = fopen("/sys/bus/pci/devices/0000:01:00.0/resource", "r");
    if (!f) return 0;
    char l[256]; uint64_t out = 0;
    for (int i = 0; fgets(l, sizeof(l), f); ++i) {
        unsigned long long s = 0, e = 0, fl = 0;
        if (sscanf(l, "%llx %llx %llx", &s, &e, &fl) == 3 && i == idx) { out = s; break; }
    }
    fclose(f);
    return out;
}

int main(void) {
    Display *d = XOpenDisplay(NULL);
    if (!d) { printf("RESULT no-display\n"); return 1; }
    int scr = DefaultScreen(d);
    int W = DisplayWidth(d, scr), H = DisplayHeight(d, scr);
    Window root = DefaultRootWindow(d);
    printf("screen %dx%d\n", W, H);

    uint64_t fb_pa = bar(0), mmio_pa = bar(1);
    int memfd = open("/dev/mem", O_RDWR | O_SYNC);
    if (memfd < 0) { printf("RESULT devmem-denied\n"); return 2; }
    volatile uint32_t *mmio = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, (off_t)mmio_pa);
    if (mmio == MAP_FAILED) { printf("RESULT mmio-failed\n"); return 3; }
    uint32_t start = mmio[0x214 / 4];
    printf("CRTCSTART = 0x%08x\n", start);

    const int rx = 420, ry = 260, rw = 240, rh = 120;
    const uint32_t colour = 0x0000FFC8u;   /* bright teal, unmistakable */
    const int pitch = W * 4;

    /* Save the rectangle straight out of VRAM. */
    size_t need = (size_t)start + (size_t)pitch * (size_t)H;
    need = (need + 0xFFF) & ~(size_t)0xFFF;
    uint8_t *fb = mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, (off_t)fb_pa);
    if (fb == MAP_FAILED) { printf("RESULT fb-mmap-failed\n"); return 4; }
    uint8_t *base = fb + start;
    uint8_t *saved = malloc((size_t)pitch * rh);
    for (int y = 0; y < rh; ++y)
        memcpy(saved + (size_t)y * pitch, base + (size_t)(ry + y) * pitch + (size_t)rx * 4,
               (size_t)rw * 4);

    int err = 0;
    via2d_ctx *ctx = via2d_open(&err);
    if (!ctx) { printf("RESULT via2d_open failed %d\n", err); return 5; }

    /* Fire the fill with the ENGINE, straight at the scanout offset. */
    int rc = via2d_fill(ctx, start, (uint32_t)pitch, rx, ry, rw, rh, colour);
    printf("engine fill rc=%d\n", rc);

    XSync(d, False);
    usleep(250000);
    XSync(d, False);

    /* What does the server see now? */
    XImage *im = XGetImage(d, root, rx, ry, (unsigned)rw, (unsigned)rh, AllPlanes, ZPixmap);
    long engSeen = 0, total = 0;
    if (im) {
        for (int y = 0; y < rh; ++y)
            for (int x = 0; x < rw; ++x) {
                unsigned long p = XGetPixel(im, x, y) & 0x00FFFFFFUL;
                ++total;
                if (p == (colour & 0x00FFFFFFu)) ++engSeen;
            }
        XDestroyImage(im);
    }

    /* And what does VRAM hold (independent of the X server)? */
    long vramHit = 0, vramTotal = 0;
    for (int y = 0; y < rh; ++y)
        for (int x = 0; x < rw; ++x) {
            uint32_t v = *(uint32_t *)(base + (size_t)(ry + y) * pitch + (size_t)(rx + x) * 4);
            ++vramTotal;
            if ((v & 0x00FFFFFFu) == (colour & 0x00FFFFFFu)) ++vramHit;
        }

    printf("engine fill visible via X : %ld / %ld (%.1f%%)\n", engSeen, total,
           total ? 100.0 * engSeen / total : 0.0);
    printf("engine fill present in VRAM: %ld / %ld (%.1f%%)\n", vramHit, vramTotal,
           vramTotal ? 100.0 * vramHit / vramTotal : 0.0);

    /* Restore. The engine marks the region dirty in the shadow, so also ask
     * the server to repaint that area to get its own copy back in sync. */
    for (int y = 0; y < rh; ++y)
        memcpy(base + (size_t)(ry + y) * pitch + (size_t)rx * 4, saved + (size_t)y * pitch,
               (size_t)rw * 4);
    __sync_synchronize();
    XClearArea(d, root, rx, ry, (unsigned)rw, (unsigned)rh, True);
    XSync(d, False);
    usleep(200000);
    XSync(d, False);

    via2d_close(ctx);
    free(saved);
    munmap(fb, need);
    munmap((void *)mmio, 0x1000);
    close(memfd);
    XCloseDisplay(d);

    if (engSeen > total * 8 / 10)
        printf("\nRESULT ENGINE_PRESENTS_DIRECTLY %ld/%ld visible\n", engSeen, total);
    else if (vramHit > vramTotal * 8 / 10)
        printf("\nRESULT ENGINE_WRITES_SCANOUT_BUT_SERVER_OVERDRAWS vram=%ld visible=%ld\n",
               vramHit, engSeen);
    else
        printf("\nRESULT ENGINE_FILL_FAILED vram=%ld\n", vramHit);
    return 0;
}
