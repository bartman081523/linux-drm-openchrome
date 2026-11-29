// via_engine_dmamem_test.c — 2D engine fill, read back through BAR0 (not via GEM mmap).
//
// Why: the previous test filled a VRAM GEM buffer and read it back through the
// DRM mmap. It found nothing. Two explanations remain:
//   a) the engine did not execute the command
//   b) the CPU mapping is a different view (cached alias / evicted copy)
// Reading the same VRAM offset through BAR0 separates them.
//
// The first and last step also compare BAR0 against the GEM mapping, so the
// final report states which view is authoritative.
//
// Build: gcc -O2 -Wall via_engine_dmamem_test.c -o via_engine_dmamem_test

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

#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP, struct drm_via_gem_mmap)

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

static uint64_t read_bar0(void) {
    FILE *f = fopen("/sys/bus/pci/devices/0000:01:00.0/resource", "r");
    if (!f) return 0;
    char line[256];
    unsigned long long s = 0, e = 0, fl = 0;
    uint64_t out = 0;
    if (fgets(line, sizeof(line), f) && sscanf(line, "%llx %llx %llx", &s, &e, &fl) == 3) out = s;
    fclose(f);
    return out;
}

int main(void) {
    const int W = 512, H = 256;
    const uint32_t pitch = (uint32_t)W * 4u;
    const uint32_t color = 0x0033CC99;
    const int rx = 32, ry = 24, rw = 160, rh = 80;

    int drmfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (drmfd < 0) { printf("RESULT dri-failed %s\n", strerror(errno)); return 1; }

    // domain 2 = VRAM mem_type. Do NOT use 4: the loaded (unpatched) module
    // leaves num_placement = 0 for that value and oopses.
    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = (uint64_t)pitch * H;
    al.alignment = 64;
    al.domain = 2;
    if (ioctl(drmfd, IOCTL_ALLOC, &al)) {
        printf("RESULT gem-alloc-failed %s\n", strerror(errno));
        return 2;
    }
    printf("gem            : handle=%u size=%llu domain_out=%u vram_off=0x%llx\n",
           al.handle, (unsigned long long)al.size, al.domain, (unsigned long long)al.offset);
    if (al.offset == 0) { printf("RESULT no-vram-offset\n"); return 3; }

    struct drm_via_gem_mmap mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = al.handle;
    if (ioctl(drmfd, IOCTL_MMAP, &mm)) { printf("RESULT mmap-ioctl-failed\n"); return 4; }

    uint8_t *gem = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                        drmfd, (off_t)mm.offset);
    if (gem == MAP_FAILED) { printf("RESULT gem-mmap-failed %s\n", strerror(errno)); return 5; }

    uint64_t fb_pa = read_bar0();
    printf("BAR0           : 0x%llx\n", (unsigned long long)fb_pa);

    int memfd = open("/dev/mem", O_RDWR | O_SYNC);
    if (memfd < 0) { printf("RESULT devmem-denied %s\n", strerror(errno)); return 6; }

    // Map BAR0 at the BO's VRAM offset.
    off_t barbo = (off_t)(fb_pa + al.offset);
    uint8_t *bar = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, barbo);
    if (bar == MAP_FAILED) {
        printf("RESULT bar-mmap-failed %s (offset 0x%llx)\n", strerror(errno), (unsigned long long)barbo);
        return 7;
    }

    // 1. Zero through GEM, then compare both views.
    memset(gem, 0, (size_t)al.size);
    __sync_synchronize();
    uint32_t viaGem = *(uint32_t *)(gem + ((size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4));
    uint32_t viaBar = *(volatile uint32_t *)(bar + ((size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4));
    printf("views equal    : gem=0x%08x bar=0x%08x %s\n", viaGem, viaBar,
           (viaGem == viaBar) ? "(same backing)" : "(DIFFERENT backing!)");

    // 2. Write through GEM, read through BAR0.
    *(uint32_t *)(gem + ((size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4)) = 0xA1B2C3D4;
    __sync_synchronize();
    uint32_t seenByBar = *(volatile uint32_t *)(bar + ((size_t)(ry + rh / 2) * pitch + (size_t)(rx + rw / 2) * 4));
    printf("gem->bar       : wrote 0xa1b2c3d4, bar reads 0x%08x %s\n", seenByBar,
           (seenByBar == 0xA1B2C3D4u) ? "OK" : "MISMATCH");
    memset(gem, 0, (size_t)al.size);
    __sync_synchronize();

    // 3. Program and fire the 2D engine at this VRAM offset.
    int mmiofd = open("/dev/mem", O_RDWR | O_SYNC);
    uint64_t mmio_pa = 0xF9000000ULL;  // BAR1, verified on this machine
    FILE *rf = fopen("/sys/bus/pci/devices/0000:01:00.0/resource", "r");
    if (rf) {
        char l[256];
        for (int i = 0; fgets(l, sizeof(l), rf); ++i)
            if (i == 1) { unsigned long long s2 = 0, e2 = 0, f2 = 0;
                          if (sscanf(l, "%llx %llx %llx", &s2, &e2, &f2) == 3) mmio_pa = s2; break; }
        fclose(rf);
    }
    volatile uint32_t *reg = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, mmiofd, (off_t)mmio_pa);
    if (reg == MAP_FAILED) { printf("RESULT mmio-mmap-failed\n"); return 8; }
    printf("BAR1           : 0x%llx\n", (unsigned long long)mmio_pa);

    reg[R_GEMODE / 4] = VIA_GEM_32bpp;
    reg[R_DSTBASE / 4] = (uint32_t)(al.offset >> 3);
    reg[R_PITCH / 4] = VIA_PITCH_ENABLE | ((pitch >> 3) << 16);
    reg[R_DSTPOS / 4] = ((uint32_t)ry << 16) | (uint32_t)rx;
    reg[R_DIMENSION / 4] = (((uint32_t)rh - 1) << 16) | ((uint32_t)rw - 1);
    reg[R_FGCOLOR / 4] = color;
    __sync_synchronize();
    printf("regs           : GEMODE=0x%08x DSTBASE=0x%08x PITCH=0x%08x DSTPOS=0x%08x DIM=0x%08x FG=0x%08x\n",
           reg[R_GEMODE / 4], reg[R_DSTBASE / 4], reg[R_PITCH / 4],
           reg[R_DSTPOS / 4], reg[R_DIMENSION / 4], reg[R_FGCOLOR / 4]);

    reg[R_GECMD / 4] = VIA_GEC_BLT | VIA_GEC_FIXCOLOR_PAT | ((uint32_t)ROP_PATCOPY << 24);
    __sync_synchronize();

    int spins = 0;
    while ((reg[R_STATUS / 4] & (VIA_CMD_RGTR_BUSY | VIA_2D_ENG_BUSY)) && spins < 5000000) ++spins;
    printf("engine         : %s (spins=%d STATUS=0x%08x GECMD=0x%08x)\n",
           (reg[R_STATUS / 4] & (VIA_CMD_RGTR_BUSY | VIA_2D_ENG_BUSY)) ? "TIMEOUT" : "idle",
           spins, reg[R_STATUS / 4], reg[R_GECMD / 4]);

    usleep(30000);
    __sync_synchronize();

    // 4. Count through BOTH views.
    long barMatch = 0, gemMatch = 0, total = 0;
    for (int y = 0; y < rh; ++y)
        for (int x = 0; x < rw; ++x) {
            size_t o = (size_t)(ry + y) * pitch + (size_t)(rx + x) * 4;
            uint32_t vb = *(volatile uint32_t *)(bar + o);
            uint32_t vg = *(uint32_t *)(gem + o);
            ++total;
            if ((vb & 0x00FFFFFF) == (color & 0x00FFFFFF)) ++barMatch;
            if ((vg & 0x00FFFFFF) == (color & 0x00FFFFFF)) ++gemMatch;
        }
    printf("fill via BAR0  : %ld / %ld (%.1f%%)\n", barMatch, total, 100.0 * barMatch / (double)total);
    printf("fill via GEM   : %ld / %ld (%.1f%%)\n", gemMatch, total, 100.0 * gemMatch / (double)total);

    // 5. Leave the engine quiet.
    reg[R_GECMD / 4] = 0;

    munmap((void *)reg, 0x1000);
    close(mmiofd);
    munmap(bar, (size_t)al.size);
    close(memfd);
    munmap(gem, (size_t)al.size);
    close(drmfd);

    if (barMatch == total) printf("\nRESULT ENGINE_WORKS_VRAM %ld/%ld (gem view %ld)\n", barMatch, total, gemMatch);
    else if (barMatch == 0) printf("\nRESULT ENGINE_SILENT_VRAM 0/%ld\n", total);
    else printf("\nRESULT ENGINE_PARTIAL %ld/%ld\n", barMatch, total);
    return barMatch == total ? 0 : 10;
}
