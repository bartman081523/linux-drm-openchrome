// via_scanout_verify.c — is CRTCSTART really where the visible image lives?
//
// Context: an earlier control test wrote a green rectangle through BAR0 at
// CRTCSTART and the X server saw nothing. Two explanations were left open:
//   a) CRTCSTART is not the current scanout base (double buffering / page flip)
//   b) X redraws over whatever we write
//
// This program distinguishes them without writing anything: it compares a
// region of BAR0 at CRTCSTART against the same region as the X server sees it.
// If the bytes match, CRTCSTART is the live scanout. If they differ, the
// display is somewhere else (or X keeps its own copy, as glamor does).
//
// Read-only on the framebuffer side.

#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static uint64_t bar(int idx) {
    FILE *f = fopen("/sys/bus/pci/devices/0000:01:00.0/resource", "r");
    if (!f) return 0;
    char l[256];
    uint64_t out = 0;
    for (int i = 0; fgets(l, sizeof(l), f); ++i) {
        unsigned long long s = 0, e = 0, fl = 0;
        if (sscanf(l, "%llx %llx %llx", &s, &e, &fl) == 3 && i == idx) { out = s; break; }
    }
    fclose(f);
    return out;
}

static uint8_t pack(unsigned long p) {
    /* XGetPixel on depth 24 returns 0xRRGGBB; BAR0 stores BGRA in memory. */
    return (uint8_t)(p & 0xFF);
}

int main(void) {
    Display *d = XOpenDisplay(NULL);
    if (!d) { printf("RESULT no-display\n"); return 1; }
    int scr = DefaultScreen(d);
    int W = DisplayWidth(d, scr), H = DisplayHeight(d, scr);
    Window root = DefaultRootWindow(d);

    uint64_t fb_pa = bar(0), mmio_pa = bar(1);
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) { printf("RESULT devmem-denied\n"); return 2; }

    volatile uint32_t *mmio = mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, fd, (off_t)mmio_pa);
    if (mmio == MAP_FAILED) { printf("RESULT mmio-failed\n"); return 3; }

    /* Every plausible scanout-base register on this family. */
    struct { const char *n; uint32_t off; } cand[] = {
        {"CRTCSTART 0x214", 0x214},
        {"CRTCSTART2 0x218", 0x218},
        {"V3_CRTC_CTL 0x800", 0x800},
    };
    printf("screen %dx%d\n", W, H);
    for (size_t i = 0; i < sizeof(cand) / sizeof(cand[0]); ++i)
        printf("  %-18s = 0x%08x\n", cand[i].n, mmio[cand[i].off / 4]);

    uint32_t start = mmio[0x214 / 4];
    if (start == 0 || start > 0x8000000u) { printf("RESULT implausible-start\n"); return 4; }

    size_t len = (size_t)start + (size_t)W * 4u * (size_t)H;
    len = (len + 0xFFF) & ~(size_t)0xFFF;
    volatile uint8_t *fb = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, (off_t)fb_pa);
    if (fb == MAP_FAILED) { printf("RESULT fb-mmap-failed\n"); return 5; }

    const int pitch = W * 4;

    /* Compare a band across the middle of the screen. */
    int y0 = H / 3, rows = 40;
    long same = 0, diff = 0, nonzero = 0;
    for (int y = y0; y < y0 + rows; ++y) {
        XImage *im = XGetImage(d, root, 0, y, (unsigned)W, 1, AllPlanes, ZPixmap);
        if (!im) continue;
        const volatile uint32_t *row = (const volatile uint32_t *)(fb + start + (size_t)y * pitch);
        for (int x = 0; x < W; x += 3) {
            uint32_t mem = row[x];
            unsigned long px = XGetPixel(im, x, 0);
            uint8_t mb = (uint8_t)(mem & 0xFF);
            uint8_t mg = (uint8_t)((mem >> 8) & 0xFF);
            uint8_t mr = (uint8_t)((mem >> 16) & 0xFF);
            uint8_t xb = pack(px);
            uint8_t xg = (uint8_t)((px >> 8) & 0xFF);
            uint8_t xr = (uint8_t)((px >> 16) & 0xFF);
            if (mem != 0) ++nonzero;
            if (mr == xr && mg == xg && mb == xb) ++same;
            else ++diff;
        }
        XDestroyImage(im);
    }

    long total = same + diff;
    printf("\ncompared %ld pixels at CRTCSTART\n", total);
    printf("  identical : %ld (%.1f%%)\n", same, total ? 100.0 * same / total : 0.0);
    printf("  different : %ld (%.1f%%)\n", diff, total ? 100.0 * diff / total : 0.0);
    printf("  non-zero in VRAM : %ld\n", nonzero);

    munmap((void *)fb, len);
    munmap((void *)mmio, 0x1000);
    close(fd);
    XCloseDisplay(d);

    if (total > 0 && same * 10 >= total * 6)
        printf("\nRESULT CRTCSTART_IS_SCANOUT (%.1f%% match)\n", 100.0 * same / total);
    else
        printf("\nRESULT CRTCSTART_NOT_LIVE (%.1f%% match) - display uses another buffer\n",
               100.0 * same / total);
    return 0;
}
