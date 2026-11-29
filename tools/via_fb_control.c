// via_fb_control.c — control experiment for the engine test.
//
// The engine test ended ENGINE_SILENT, but before blaming the engine we must
// prove that our idea of "where the visible pixel lives" is correct at all.
// This program writes one rectangle with the CPU through /dev/mem and asks the
// X server whether the screen changed.
//
//   screen unchanged  -> our BAR0/CRTCSTART/pitch model is wrong; the engine
//                        test was invalid, not the engine.
//   screen changed    -> the model is right, and the 2D engine truly did not
//                        execute the command.
//
// Fully reversible: the rectangle is saved and restored.

#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define VIA_VENDOR 0x1106
#define CLASS_DISPLAY 0x03
#define R_CRTCSTART 0x214

static uint16_t pci16(const char *dir, int off) {
    char p[600];
    snprintf(p, sizeof(p), "%s/config", dir);
    int fd = open(p, O_RDONLY);
    if (fd < 0) return 0xFFFF;
    uint16_t v = 0xFFFF;
    if (pread(fd, &v, 2, off) != 2) v = 0xFFFF;
    close(fd);
    return v;
}

static uint64_t bar(const char *dir, int n) {
    char p[600];
    snprintf(p, sizeof(p), "%s/resource", dir);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    char line[256];
    uint64_t out = 0;
    for (int i = 0; fgets(line, sizeof(line), f); ++i) {
        unsigned long long s = 0, e = 0, fl = 0;
        if (sscanf(line, "%llx %llx %llx", &s, &e, &fl) == 3 && i == n) { out = s; break; }
    }
    fclose(f);
    return out;
}

static const char *find_display(void) {
    static char out[600];
    for (int b = 0; b < 4; ++b)
        for (int s = 0; s < 32; ++s) {
            char p[600];
            snprintf(p, sizeof(p), "/sys/bus/pci/devices/0000:%02x:%02x.0", b, s);
            if (access(p, F_OK) != 0) continue;
            if (pci16(p, 0x00) != VIA_VENDOR) continue;
            if (((pci16(p, 0x0A) >> 8) & 0xFF) != CLASS_DISPLAY) continue;
            snprintf(out, sizeof(out), "%s", p);
            return out;
        }
    return NULL;
}

// Counts pixels differing from a reference sample colour, read via the server.
static long count_colour_change(Display *d, Window root, int x, int y, int w, int h,
                                unsigned long *first) {
    XImage *im = XGetImage(d, root, x, y, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
    if (!im) return -1;
    unsigned long target = *first;
    long n = 0;
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) {
            unsigned long p = XGetPixel(im, i, j) & 0x00FFFFFFUL;
            if (p == target) ++n;
        }
    XDestroyImage(im);
    return n;
}

int main(void) {
    const char *dir = find_display();
    if (!dir) { printf("RESULT no-device\n"); return 1; }
    uint64_t fb_pa = bar(dir, 0), mmio_pa = bar(dir, 1);
    printf("device      : %s\n", dir);
    printf("BAR0        : 0x%llx\n", (unsigned long long)fb_pa);
    printf("BAR1        : 0x%llx\n", (unsigned long long)mmio_pa);

    Display *d = XOpenDisplay(NULL);
    if (!d) { printf("RESULT no-x-display\n"); return 2; }
    Window root = DefaultRootWindow(d);
    int W = DisplayWidth(d, DefaultScreen(d));
    int H = DisplayHeight(d, DefaultScreen(d));
    printf("X screen    : %dx%d\n", W, H);

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { printf("RESULT devmem-denied %s\n", strerror(errno)); return 3; }

    volatile uint8_t *mmio = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)mmio_pa);
    if (mmio == MAP_FAILED) { printf("RESULT mmio-fail\n"); return 4; }
    uint32_t crtcstart = *(volatile uint32_t *)(mmio + R_CRTCSTART);
    printf("CRTCSTART   : 0x%08x\n", crtcstart);

    const uint32_t pitch = (uint32_t)W * 4u;
    size_t fb_len = (size_t)crtcstart + (size_t)pitch * (size_t)H;
    fb_len = (fb_len + 0xFFF) & ~(size_t)0xFFF;
    volatile uint8_t *fb = mmap(NULL, fb_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)fb_pa);
    if (fb == MAP_FAILED) { printf("RESULT fb-fail\n"); return 5; }

    const int rx = 200, ry = 200, rw = 120, rh = 64;
    const uint32_t color = 0x0000FF00;  // pure green, unmistakable

    // Reference: the colour currently at the rectangle centre, via the server.
    XImage *im = XGetImage(d, root, rx + rw / 2, ry + rh / 2, 1, 1, AllPlanes, ZPixmap);
    unsigned long ref = im ? (XGetPixel(im, 0, 0) & 0x00FFFFFFUL) : 0;
    if (im) XDestroyImage(im);
    printf("server pixel before : 0x%06lx\n", ref);

    uint8_t *base = (uint8_t *)fb + crtcstart;
    // save
    uint8_t *saved = malloc((size_t)pitch * rh);
    for (int y = 0; y < rh; ++y)
        memcpy(saved + (size_t)y * pitch, base + (size_t)(ry + y) * pitch + (size_t)rx * 4, (size_t)rw * 4);

    // CPU write through BAR0
    for (int y = 0; y < rh; ++y) {
        volatile uint32_t *row = (volatile uint32_t *)(base + (size_t)(ry + y) * pitch + (size_t)rx * 4);
        for (int x = 0; x < rw; ++x) row[x] = color;
    }
    __sync_synchronize();

    XSync(d, False);
    usleep(200000);
    XSync(d, False);

    // Does the server see it?
    unsigned long probe = color;
    long seen = count_colour_change(d, root, rx, ry, rw, rh, &probe);
    printf("server sees green   : %ld / %d pixels\n", seen, rw * rh);

    XImage *im2 = XGetImage(d, root, rx + rw / 2, ry + rh / 2, 1, 1, AllPlanes, ZPixmap);
    unsigned long after = im2 ? (XGetPixel(im2, 0, 0) & 0x00FFFFFFUL) : 0;
    if (im2) XDestroyImage(im2);
    printf("server pixel after  : 0x%06lx\n", after);

    // restore
    for (int y = 0; y < rh; ++y)
        memcpy(base + (size_t)(ry + y) * pitch + (size_t)rx * 4, saved + (size_t)y * pitch, (size_t)rw * 4);
    __sync_synchronize();
    XSync(d, False);
    usleep(150000);
    XSync(d, False);

    unsigned long probe2 = ref;
    long back = count_colour_change(d, root, rx, ry, rw, rh, &probe2);
    printf("server restored     : %ld / %d pixels match original colour\n", back, rw * rh);

    free(saved);
    munmap((void *)fb, fb_len);
    munmap((void *)mmio, 0x1000);
    close(fd);
    XCloseDisplay(d);

    if (seen > (long)(rw * rh) / 2)
        printf("\nRESULT MAPPING_CORRECT cpu write became visible (%ld px)\n", seen);
    else
        printf("\nRESULT MAPPING_WRONG cpu write stayed invisible (%ld px) - engine test was invalid\n", seen);
    return 0;
}
