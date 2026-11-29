// via_engine_gem_test.c — isolated 2D engine test on a private VRAM buffer.
//
// Why this shape: the previous attempt wrote into the framebuffer we believed
// was being scanned out, and a CPU control write did not become visible either.
// So that test could not distinguish "engine broken" from "wrong window".
//
// This test removes the display entirely from the experiment:
//   1. allocate a GEM buffer in VRAM (VIA_GEM_ALLOC) -> handle + VRAM offset
//   2. map it and zero it
//   3. program the 2D engine to fill a rectangle at that VRAM offset
//   4. read the buffer back through the CPU and count filled pixels
//
// If the rectangle fills, the engine executes our commands and DSTBASE
// addressing works. If it stays zero, the engine did not consume the command.
//
// Build: gcc -O2 -Wall via_engine_gem_test.c -o via_engine_gem_test

#define _GNU_SOURCE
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

#define VIA_VENDOR 0x1106
#define CLASS_DISPLAY 0x03

// --- via uapi (must match include/uapi/drm/via_drm.h) ---
#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21

struct drm_via_gem_alloc {
    uint32_t alignment;
    uint32_t pad;
    uint64_t size;
    uint32_t domain;
    uint32_t handle;
    uint64_t offset;
};

struct drm_via_gem_mmap {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

#define DRM_IOCTL_VIA_GEM_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define DRM_IOCTL_VIA_GEM_MMAP DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP, struct drm_via_gem_mmap)

#define VIA_TTM_PL_SYSTEM 0
#define VIA_TTM_PL_TT 1
#define VIA_TTM_PL_VRAM 2

// --- 2D engine registers (H2 family, offsets relative to BAR1) ---
#define R_GECMD 0x000
#define R_GEMODE 0x004
#define R_DSTPOS 0x00C
#define R_DIMENSION 0x010
#define R_FGCOLOR 0x018
#define R_DSTBASE 0x034
#define R_PITCH 0x038
#define R_STATUS 0x400

#define VIA_GEM_32bpp 0x00000300
#define VIA_GEC_BLT 0x00000001
#define VIA_GEC_FIXCOLOR_PAT 0x00002000
#define ROP_PATCOPY 0xF0
#define VIA_PITCH_ENABLE 0x80000000

#define VIA_CMD_RGTR_BUSY 0x00000080
#define VIA_2D_ENG_BUSY 0x00000002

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

int main(int argc, char **argv) {
    const int W = 640, H = 256;
    const uint32_t pitch = (uint32_t)W * 4u;
    const uint32_t color = 0x0022CC44;   // opaque green, 32bpp BGRA
    const int rx = 40, ry = 32, rw = 200, rh = 96;

    int domain = VIA_TTM_PL_VRAM;
    if (argc > 1 && strcmp(argv[1], "--system") == 0) domain = VIA_TTM_PL_SYSTEM;

    const char *dir = find_display();
    if (!dir) { printf("RESULT no-device\n"); return 1; }
    uint64_t mmio_pa = bar(dir, 1);
    printf("device        : %s\nBAR1          : 0x%llx\n", dir, (unsigned long long)mmio_pa);

    int drmfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (drmfd < 0) { printf("RESULT dri-open-failed %s\n", strerror(errno)); return 2; }

    // 1. allocate
    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = (uint64_t)pitch * H;
    al.alignment = 64;
    al.domain = (uint32_t)domain;
    if (ioctl(drmfd, DRM_IOCTL_VIA_GEM_ALLOC, &al)) {
        printf("RESULT gem-alloc-failed %s\n", strerror(errno));
        return 3;
    }
    printf("gem alloc     : handle=%u size=%llu domain_out=%u vram_off=0x%llx\n",
           al.handle, (unsigned long long)al.size, al.domain, (unsigned long long)al.offset);

    // 2. map via GEM_MMAP offset
    struct drm_via_gem_mmap mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = al.handle;
    if (ioctl(drmfd, DRM_IOCTL_VIA_GEM_MMAP, &mm)) {
        printf("RESULT gem-mmap-ioctl-failed %s\n", strerror(errno));
        return 4;
    }
    printf("mmap offset   : 0x%llx\n", (unsigned long long)mm.offset);

    size_t maplen = (size_t)al.size;
    uint8_t *cpu = mmap(NULL, maplen, PROT_READ | PROT_WRITE, MAP_SHARED, drmfd, (off_t)mm.offset);
    if (cpu == MAP_FAILED) { printf("RESULT mmap-failed %s\n", strerror(errno)); return 5; }

    // 3. zero it and confirm the CPU can see the buffer
    memset(cpu, 0, maplen);
    __sync_synchronize();
    uint32_t c0 = *(uint32_t *)(cpu + ((size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4));
    printf("centre before : 0x%08x (expect 0)\n", c0);

    // CPU control write to the same buffer: proves our mapping works at all.
    *(uint32_t *)(cpu + ((size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4)) = 0xDEADBEEF;
    __sync_synchronize();
    uint32_t c1 = *(uint32_t *)(cpu + ((size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4));
    printf("cpu self-test : 0x%08x (expect 0xdeadbeef)\n", c1);
    memset(cpu, 0, maplen);
    __sync_synchronize();

    if (c1 != 0xDEADBEEFu) { printf("RESULT cpu-mapping-broken\n"); return 6; }

    int memfd = open("/dev/mem", O_RDWR | O_SYNC);
    if (memfd < 0) { printf("RESULT devmem-denied %s\n", strerror(errno)); return 7; }
    volatile uint8_t *m = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, (off_t)mmio_pa);
    if (m == MAP_FAILED) { printf("RESULT mmio-failed\n"); return 8; }
    volatile uint32_t *reg = (volatile uint32_t *)m;

    printf("\n--- engine ---\n");
    printf("before: GECMD=0x%08x GEMODE=0x%08x PITCH=0x%08x DSTBASE=0x%08x\n",
           reg[R_GECMD / 4], reg[R_GEMODE / 4], reg[R_PITCH / 4], reg[R_DSTBASE / 4]);

    reg[R_GEMODE / 4] = VIA_GEM_32bpp;
    reg[R_DSTBASE / 4] = (uint32_t)(al.offset >> 3);
    reg[R_PITCH / 4] = VIA_PITCH_ENABLE | ((pitch >> 3) << 16);
    reg[R_DSTPOS / 4] = ((uint32_t)ry << 16) | (uint32_t)rx;
    reg[R_DIMENSION / 4] = (((uint32_t)rh - 1) << 16) | ((uint32_t)rw - 1);
    reg[R_FGCOLOR / 4] = color;
    __sync_synchronize();
    printf("setup : GEMODE=0x%08x DSTBASE=0x%08x PITCH=0x%08x DSTPOS=0x%08x DIM=0x%08x\n",
           reg[R_GEMODE / 4], reg[R_DSTBASE / 4], reg[R_PITCH / 4],
           reg[R_DSTPOS / 4], reg[R_DIMENSION / 4]);

    reg[R_GECMD / 4] = VIA_GEC_BLT | VIA_GEC_FIXCOLOR_PAT | ((uint32_t)ROP_PATCOPY << 24);
    __sync_synchronize();
    printf("fire  : GECMD=0x%08x\n", reg[R_GECMD / 4]);

    int spins = 0;
    while ((reg[R_STATUS / 4] & (VIA_CMD_RGTR_BUSY | VIA_2D_ENG_BUSY)) && spins < 5000000) ++spins;
    printf("idle  : %s spins=%d STATUS=0x%08x\n",
           (reg[R_STATUS / 4] & (VIA_CMD_RGTR_BUSY | VIA_2D_ENG_BUSY)) ? "TIMEOUT" : "yes",
           spins, reg[R_STATUS / 4]);

    usleep(20000);
    __sync_synchronize();

    long match = 0, total = 0;
    for (int y = 0; y < rh; ++y)
        for (int x = 0; x < rw; ++x) {
            uint32_t v = *(uint32_t *)(cpu + (size_t)(ry + y) * pitch + (size_t)(rx + x) * 4);
            ++total;
            if ((v & 0x00FFFFFF) == (color & 0x00FFFFFF)) ++match;
        }
    uint32_t centre = *(uint32_t *)(cpu + ((size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4));
    printf("centre after : 0x%08x\n", centre);
    printf("filled       : %ld / %ld (%.1f%%)\n", match, total, 100.0 * match / (double)total);

    // restore the registers we changed
    reg[R_GECMD / 4] = 0x00000000;

    munmap((void *)m, 0x1000);
    close(memfd);
    munmap(cpu, maplen);
    close(drmfd);

    if (match == total) printf("\nRESULT ENGINE_WORKS %ld/%ld\n", match, total);
    else if (match == 0) printf("\nRESULT ENGINE_SILENT 0/%ld\n", total);
    else printf("\nRESULT ENGINE_PARTIAL %ld/%ld\n", match, total);
    return match == total ? 0 : 10;
}
