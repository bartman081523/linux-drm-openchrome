// via_engine_trigger_test.c — which write actually fires the 2D engine?
//
// State of the evidence before this test:
//   - BAR1 registers are readable and writable from userspace (verified)
//   - GECMD reads back exactly what we wrote (0xf0002001)
//   - STATUS 0x400 reports CMD_RGTR and 2D_ENG idle, never busy
//   - no pixel in the destination buffer changes
//
// The VIA manual (UniChrome Pro II, Part I/2D, p.65) documents two ways a
// command can start:
//   GECMD bit 23 = 0 : the command starts when GECMD is written
//   GECMD bit 23 = 1 : "Quick Start" - it starts when register 10h (DIMENSION)
//                      is written
// and the DDX always sets KEYCONTROL (0x02C) to 0 before a fill.
//
// This test runs three variants against a private VRAM buffer and reports
// which one produces pixels. Each variant is verified independently.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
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

#define R_GECMD   0x000
#define R_GEMODE  0x004
#define R_DSTPOS  0x00C
#define R_DIM     0x010
#define R_FGCOLOR 0x018
#define R_KEYCTL  0x02C
#define R_DSTBASE 0x034
#define R_PITCH   0x038
#define R_STATUS  0x400

#define M_32BPP     0x00000300u
#define C_BLT       0x00000001u
#define C_FIXCOLOR  0x00002000u
#define C_QUICKSTART 0x00800000u
#define ROP_PATCOPY 0xF0000000u
#define PITCH_EN    0x80000000u

#define S_BUSY (0x00000080u | 0x00000002u)

static uint64_t bar_addr(int idx) {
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

static long count_color(const uint8_t *base, uint32_t pitch, int rx, int ry, int rw, int rh,
                        uint32_t colour, long *total) {
    long m = 0;
    *total = 0;
    for (int y = 0; y < rh; ++y)
        for (int x = 0; x < rw; ++x) {
            uint32_t v = *(const uint32_t *)(base + (size_t)(ry + y) * pitch + (size_t)(rx + x) * 4);
            ++*total;
            if ((v & 0x00FFFFFFu) == (colour & 0x00FFFFFFu)) ++m;
        }
    return m;
}

int main(void) {
    const int W = 512, H = 256;
    const uint32_t pitch = (uint32_t)W * 4u;
    const int rx = 32, ry = 24, rw = 160, rh = 80;

    int drmfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (drmfd < 0) { printf("RESULT dri-failed %s\n", strerror(errno)); return 1; }

    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = (uint64_t)pitch * H;
    al.alignment = 64;
    al.domain = 2;   // mem_type VRAM. Never 4: the loaded module oopses on it.
    if (ioctl(drmfd, IOCTL_ALLOC, &al)) { printf("RESULT alloc-failed %s\n", strerror(errno)); return 2; }

    struct drm_via_gem_mmap mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = al.handle;
    if (ioctl(drmfd, IOCTL_MMAP, &mm)) { printf("RESULT mmap-ioctl-failed\n"); return 3; }

    uint8_t *buf = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED, drmfd, (off_t)mm.offset);
    if (buf == MAP_FAILED) { printf("RESULT mmap-failed %s\n", strerror(errno)); return 4; }

    printf("buffer : handle=%u size=%llu vram_off=0x%llx domain_out=%s\n",
           al.handle, (unsigned long long)al.size, (unsigned long long)al.offset,
           al.domain == 2 ? "VRAM" : (al.domain == 1 ? "TT" : "SYSTEM"));

    uint64_t fb_pa = bar_addr(0), mmio_pa = bar_addr(1);
    int memfd = open("/dev/mem", O_RDWR | O_SYNC);
    if (memfd < 0) { printf("RESULT devmem-denied\n"); return 5; }
    volatile uint32_t *reg = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, (off_t)mmio_pa);
    if (reg == MAP_FAILED) { printf("RESULT mmio-failed\n"); return 6; }

    // Also read the destination through BAR0 so cache aliasing cannot hide it.
    uint8_t *bar = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd,
                        (off_t)(fb_pa + al.offset));

    const uint32_t colours[3] = {0x0033CC99u, 0x00CC3344u, 0x0088AA22u};
    const char *names[3] = {"A GECMD-last (bit23=0)", "B DIM-last quickstart (bit23=1)", "C GECMD-last + KEYCTL=0"};

    printf("\n%-32s %-14s %-14s %s\n", "variant", "fill(GEM)", "fill(BAR0)", "engine status");
    printf("------------------------------------------------------------------------------\n");

    for (int v = 0; v < 3; ++v) {
        memset(buf, 0, (size_t)al.size);
        __sync_synchronize();

        reg[R_KEYCTL / 4] = (v == 2) ? 0u : 0u;   // DDX always clears it; keep for all
        reg[R_GEMODE / 4] = M_32BPP;
        reg[R_DSTBASE / 4] = (uint32_t)(al.offset >> 3);
        reg[R_PITCH / 4] = PITCH_EN | ((pitch >> 3) << 16);
        reg[R_DSTPOS / 4] = ((uint32_t)ry << 16) | (uint32_t)rx;
        reg[R_FGCOLOR / 4] = colours[v];
        __sync_synchronize();

        uint32_t cmd = C_BLT | C_FIXCOLOR | ROP_PATCOPY;
        if (v == 1) {
            // Quick start: GECMD carries bit 23, the kick comes from writing 0x010.
            reg[R_GECMD / 4] = cmd | C_QUICKSTART;
            __sync_synchronize();
            reg[R_DIM / 4] = (((uint32_t)rh - 1) << 16) | ((uint32_t)rw - 1);
        } else {
            reg[R_DIM / 4] = (((uint32_t)rh - 1) << 16) | ((uint32_t)rw - 1);
            __sync_synchronize();
            reg[R_GECMD / 4] = cmd;
        }
        __sync_synchronize();

        int spins = 0;
        uint32_t st = 0;
        do {
            st = reg[R_STATUS / 4];
            ++spins;
        } while ((st & S_BUSY) && spins < 5000000);

        usleep(25000);
        __sync_synchronize();

        long tot = 0;
        long g = count_color(buf, pitch, rx, ry, rw, rh, colours[v], &tot);
        long b = -1;
        if (bar != MAP_FAILED) b = count_color(bar, pitch, rx, ry, rw, rh, colours[v], &tot);

        printf("%-32s %-14s %-14s 0x%08x%s\n", names[v],
               (g == tot) ? "FULL" : (g ? "partial" : "none"),
               (b < 0) ? "n/a" : ((b == tot) ? "FULL" : (b ? "partial" : "none")),
               st, (st & S_BUSY) ? " BUSY" : "");

        reg[R_GECMD / 4] = 0;
        __sync_synchronize();
    }

    // Clean up the engine registers we touched.
    reg[R_GECMD / 4] = 0;
    reg[R_DSTBASE / 4] = 0;
    reg[R_KEYCTL / 4] = 0;

    if (bar != MAP_FAILED) munmap(bar, (size_t)al.size);
    munmap((void *)reg, 0x1000);
    close(memfd);
    munmap(buf, (size_t)al.size);
    close(drmfd);

    printf("\nIf all three read 'none', the engine accepts register writes but does not\n"
           "execute; the remaining lever is the command regulator path (0x43C/0x440)\n"
           "described in the manual as the virtual-queue interface.\n");
    return 0;
}
