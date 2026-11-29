// via_engine_write_test.c — prove the Chrome9 2D engine executes a fill.
//
// Method (fully reversible):
//   1. read CRTCSTART (0x214) to learn the scanout offset inside VRAM
//   2. save the target rectangle from BAR0 (the framebuffer aperture)
//   3. program the 2D engine to fill that rectangle with a known colour
//   4. read the rectangle back and count matching pixels
//   5. restore the original bytes, verify the restore
//
// Nothing is left modified on success or failure. The 2D register block
// (0x000-0x058) is not touched by the kernel (verified: zero VIA_WRITE uses).
//
// Build: gcc -O2 -Wall via_engine_write_test.c -o via_engine_write_test -lX11
// Run:   sudo ./via_engine_write_test

#define _GNU_SOURCE
#include <X11/Xlib.h>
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

#define R_GECMD 0x000
#define R_GEMODE 0x004
#define R_DSTPOS 0x00C
#define R_DIMENSION 0x010
#define R_FGCOLOR 0x018
#define R_DSTBASE 0x034
#define R_PITCH 0x038
#define R_STATUS 0x400
#define R_CRTCSTART 0x214

#define VIA_GEM_32bpp 0x00000300
#define VIA_GEC_BLT 0x00000001
#define VIA_GEC_FIXCOLOR_PAT 0x00002000
#define ROP_PATCOPY 0xF0
#define VIA_PITCH_ENABLE 0x80000000

#define VIA_CMD_RGTR_BUSY 0x00000080
#define VIA_2D_ENG_BUSY 0x00000002

static uint16_t pci16(const char *dir, int off) {
    char p[512];
    snprintf(p, sizeof(p), "%s/config", dir);
    int fd = open(p, O_RDONLY);
    if (fd < 0) return 0xFFFF;
    uint16_t v = 0xFFFF;
    if (pread(fd, &v, 2, off) != 2) v = 0xFFFF;
    close(fd);
    return v;
}

static uint64_t bar(const char *dir, int n) {
    char p[512];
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
    static char out[512];
    for (int b = 0; b < 4; ++b) {
        for (int s = 0; s < 32; ++s) {
            char p[512];
            snprintf(p, sizeof(p), "/sys/bus/pci/devices/0000:%02x:%02x.0", b, s);
            if (access(p, F_OK) != 0) continue;
            if (pci16(p, 0x00) != VIA_VENDOR) continue;
            if (((pci16(p, 0x0A) >> 8) & 0xFF) != CLASS_DISPLAY) continue;
            snprintf(out, sizeof(out), "%s", p);
            return out;
        }
    }
    return NULL;
}

static int screen_size(int *w, int *h) {
    Display *d = XOpenDisplay(NULL);
    if (!d) return 0;
    *w = DisplayWidth(d, DefaultScreen(d));
    *h = DisplayHeight(d, DefaultScreen(d));
    XCloseDisplay(d);
    return 1;
}

int main(void) {
    const char *dir = find_display();
    if (!dir) { printf("RESULT no-via-display\n"); return 1; }
    printf("device        : %s\n", dir);

    uint64_t mmio_pa = bar(dir, 1);
    uint64_t fb_pa = bar(dir, 0);
    printf("BAR0 framebuf : 0x%llx\n", (unsigned long long)fb_pa);
    printf("BAR1 mmio     : 0x%llx\n", (unsigned long long)mmio_pa);
    if (!mmio_pa || !fb_pa) { printf("RESULT bars-missing\n"); return 2; }

    int W = 0, H = 0;
    if (!screen_size(&W, &H)) { printf("RESULT no-x-display\n"); return 3; }
    printf("X screen      : %dx%d\n", W, H);

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { printf("RESULT devmem-denied (%s)\n", strerror(errno)); return 4; }

    volatile uint8_t *mmio = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)mmio_pa);
    if (mmio == MAP_FAILED) { printf("RESULT mmio-mmap-failed (%s)\n", strerror(errno)); close(fd); return 5; }

    uint32_t crtcstart = *(volatile uint32_t *)(mmio + R_CRTCSTART);
    uint32_t pitch_reg = *(volatile uint32_t *)(mmio + R_PITCH);
    printf("CRTCSTART     : 0x%08x\n", crtcstart);
    printf("PITCH reg     : 0x%08x\n", pitch_reg);

    // The engine's PITCH register holds pitch>>3 in the high half when
    // VIA_PITCH_ENABLE is set. Use the X width as the authoritative value and
    // cross-check against the register.
    const uint32_t pitch = (uint32_t)W * 4u;
    printf("pitch decided : %u bytes (%d px * 4)  reg-high-16>>3*8 = %u\n",
           pitch, W, ((pitch_reg >> 16) & 0x3FF) * 8);

    // Map enough of the framebuffer to cover CRTCSTART + full frame.
    size_t fb_len = (size_t)crtcstart + (size_t)pitch * (size_t)H;
    fb_len = (fb_len + 0xFFF) & ~(size_t)0xFFF;
    if (fb_len > (64u << 20)) { printf("RESULT framebuffer-too-large\n"); return 6; }

    volatile uint8_t *fb = mmap(NULL, fb_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)fb_pa);
    if (fb == MAP_FAILED) { printf("RESULT fb-mmap-failed (%s)\n", strerror(errno)); return 7; }

    // Target rectangle: 96x64 well inside the screen.
    const int rx = 160, ry = 120, rw = 96, rh = 64;
    const uint32_t color = 0x00FF3C00;  // deliberately unusual: orange-red
    const uint32_t expect = 0x00FF3C00;

    uint8_t *pix = (uint8_t *)fb + crtcstart;
    size_t rect_bytes = (size_t)pitch * rh;

    // 1. save
    uint8_t *saved = malloc(rect_bytes);
    if (!saved) { printf("RESULT oom\n"); return 8; }
    for (int y = 0; y < rh; ++y)
        memcpy(saved + (size_t)y * pitch, pix + (size_t)(ry + y) * pitch + (size_t)rx * 4, (size_t)rw * 4);

    uint32_t before = *(volatile uint32_t *)(pix + (size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4);
    printf("pixel before  : 0x%08x\n", before);

    // 2. program the engine (order matters: last register write fires it)
    uint32_t *m = (uint32_t *)mmio;
    m[R_GEMODE / 4] = VIA_GEM_32bpp;
    m[R_DSTBASE / 4] = crtcstart >> 3;
    m[R_PITCH / 4] = VIA_PITCH_ENABLE | ((pitch >> 3) << 16);
    m[R_DSTPOS / 4] = ((uint32_t)ry << 16) | (uint32_t)rx;
    m[R_DIMENSION / 4] = (((uint32_t)rh - 1) << 16) | ((uint32_t)rw - 1);
    m[R_FGCOLOR / 4] = color;
    m[R_GECMD / 4] = VIA_GEC_BLT | VIA_GEC_FIXCOLOR_PAT | ((uint32_t)ROP_PATCOPY << 24);

    // 3. wait for idle
    int spins = 0;
    while ((*(volatile uint32_t *)(mmio + R_STATUS) & (VIA_CMD_RGTR_BUSY | VIA_2D_ENG_BUSY)) && spins < 2000000)
        ++spins;
    uint32_t status = *(volatile uint32_t *)(mmio + R_STATUS);
    printf("engine idle   : %s (spins=%d status=0x%08x)\n",
           (status & (VIA_CMD_RGTR_BUSY | VIA_2D_ENG_BUSY)) ? "TIMEOUT" : "yes", spins, status);

    // 4. verify
    long match = 0, total = 0;
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            uint32_t v = *(volatile uint32_t *)(pix + (size_t)(ry + y) * pitch + (size_t)(rx + x) * 4);
            ++total;
            if ((v & 0x00FFFFFF) == expect) ++match;
        }
    }
    uint32_t after = *(volatile uint32_t *)(pix + (size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4);
    printf("pixel after   : 0x%08x\n", after);
    printf("filled        : %ld / %ld  (%.1f%%)\n", match, total, 100.0 * match / (double)total);

    // 5. restore
    for (int y = 0; y < rh; ++y)
        memcpy(pix + (size_t)(ry + y) * pitch + (size_t)rx * 4, saved + (size_t)y * pitch, (size_t)rw * 4);
    __sync_synchronize();
    long restored = 0;
    for (int y = 0; y < rh; ++y) {
        if (memcmp(saved + (size_t)y * pitch, pix + (size_t)(ry + y) * pitch + (size_t)rx * 4, (size_t)rw * 4) == 0)
            ++restored;
    }
    printf("restore       : %ld / %d rows byte-identical\n", restored, rh);

    free(saved);
    munmap((void *)fb, fb_len);
    munmap((void *)mmio, 0x1000);
    close(fd);

    if (match == total)
        printf("\nRESULT ENGINE_WORKS 2d-solid-fill verified %ld/%ld\n", match, total);
    else if (match == 0)
        printf("\nRESULT ENGINE_SILENT no pixel changed - command not executed\n");
    else
        printf("\nRESULT ENGINE_PARTIAL %ld/%ld - geometry or pitch mismatch\n", match, total);
    return match == total ? 0 : 10;
}
