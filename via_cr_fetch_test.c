#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <errno.h>
#include <drm/drm.h>

#define DRM_VIA_GEM_ALLOC   0x20
#define DRM_VIA_GEM_MMAP    0x21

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
#define DRM_IOCTL_VIA_GEM_MMAP  DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP, struct drm_via_gem_mmap)

#define HC_REG_BASE             0x0400
#define HC_REG_TRANS_SET        0x043C
#define HC_REG_TRANS_SPACE      0x0440

#define HC_REG_HREngSt          0x0400
#define HC_REG_FIFOstatus       0x0410
#define HC_REG_AGPstatus        0x041C

#define HALCYON_HEADER2         0xF210F110
#define HC_DUMMY                0xCCCCCCCC
#define HC_ParaType_PreCR       0x0010
#define HC_ParaType_Misc        0x0011

#define WR_REG32(mmio, addr, val)     (*(volatile uint32_t*)((uint8_t*)(mmio) + (addr)) = (val))
#define RD_REG32(mmio, addr)          (*(volatile uint32_t*)((uint8_t*)(mmio) + (addr)))

int main() {
    printf("=== Chrome9 VRAM Command Regulator Fetch Test ===\n");

    int drm_fd = open("/dev/dri/card0", O_RDWR);
    if (drm_fd < 0) {
        perror("open /dev/dri/card0");
        return 1;
    }

    struct drm_via_gem_alloc alloc = {0};
    alloc.size = 64 * 1024;
    alloc.alignment = 4096;
    alloc.domain = 2; // VRAM

    if (ioctl(drm_fd, DRM_IOCTL_VIA_GEM_ALLOC, &alloc) != 0) {
        perror("DRM_IOCTL_VIA_GEM_ALLOC");
        close(drm_fd);
        return 1;
    }

    struct drm_via_gem_mmap gem_mmap = {0};
    gem_mmap.handle = alloc.handle;
    if (ioctl(drm_fd, DRM_IOCTL_VIA_GEM_MMAP, &gem_mmap) != 0) {
        perror("DRM_IOCTL_VIA_GEM_MMAP");
        close(drm_fd);
        return 1;
    }

    uint32_t *ring_buf = (uint32_t *)mmap(NULL, alloc.size, PROT_READ | PROT_WRITE, MAP_SHARED, drm_fd, gem_mmap.offset);
    if (ring_buf == MAP_FAILED) {
        perror("mmap VRAM");
        close(drm_fd);
        return 1;
    }

    // Populate buffer with dummy words
    for (int i = 0; i < alloc.size / 4; i++) {
        ring_buf[i] = HC_DUMMY;
    }

    // Write a command stream in the ring buffer:
    // 0: HALCYON_HEADER2
    // 1: TransSet parameter type: Misc (11h)
    // 2: Write Subaddress AAh with Tag 0x55AA11
    // 3: Write Subaddress ABh with Tag 0x334455
    ring_buf[0] = HALCYON_HEADER2;
    ring_buf[1] = (HC_ParaType_Misc << 16);
    ring_buf[2] = (0xAA << 24) | 0x0055AA11;
    ring_buf[3] = (0xAB << 24) | 0x00334455;

    // Word 4-7: Dummy
    ring_buf[4] = HC_DUMMY;
    ring_buf[5] = HC_DUMMY;
    ring_buf[6] = HC_DUMMY;
    ring_buf[7] = HC_DUMMY;

    uint32_t start_addr = (uint32_t)alloc.offset;
    uint32_t stop_addr = start_addr + 128; // 128 bytes
    uint32_t end_addr = start_addr + 4096;

    // Word 16-17: Stop command marker at offset 64 bytes
    ring_buf[16] = (0x65 << 24) | (0x02 << 8) | ((stop_addr >> 24) & 0xFF); // HAGPBpH + STOP ID (02h)
    ring_buf[17] = (0x64 << 24) | (stop_addr & 0x00FFFFFF);                  // HAGPBpL

    // Open MMIO
    int pci_fd = open("/sys/bus/pci/devices/0000:01:00.0/resource1", O_RDWR | O_SYNC);
    if (pci_fd < 0) {
        perror("open resource1");
        return 1;
    }

    volatile void *mmio = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE, MAP_SHARED, pci_fd, 0);
    if (mmio == MAP_FAILED) {
        perror("mmap resource1");
        return 1;
    }

    uint32_t st_before = RD_REG32(mmio, HC_REG_HREngSt);
    uint32_t agp_before = RD_REG32(mmio, HC_REG_AGPstatus);
    printf("[1] Before Trigger: Engine Status=0x%08X, AGP Status=0x%08X\n", st_before, agp_before);

    // Program Command Regulator (PreCR: 10h)
    WR_REG32(mmio, HC_REG_TRANS_SET, (HC_ParaType_PreCR << 16));

    // Subaddress 60h: Start Address Low (Bits 1:0 = 00 for System Local Framebuffer / VRAM)
    WR_REG32(mmio, HC_REG_TRANS_SPACE, (0x60 << 24) | (start_addr & 0x00FFFFF0) | 0x00);

    // Subaddress 61h: Start Address High
    WR_REG32(mmio, HC_REG_TRANS_SPACE, (0x61 << 24) | ((start_addr >> 24) & 0xFF));

    // Subaddress 62h: End Address Low
    WR_REG32(mmio, HC_REG_TRANS_SPACE, (0x62 << 24) | (end_addr & 0x00FFFFF0));

    // Subaddress 63h: End Address High
    WR_REG32(mmio, HC_REG_TRANS_SPACE, (0x63 << 24) | ((end_addr >> 24) & 0xFF));

    // Subaddress 64h: Pause/Stop Address Low
    WR_REG32(mmio, HC_REG_TRANS_SPACE, (0x64 << 24) | (stop_addr & 0x00FFFFF0));

    // Subaddress 65h: Pause/Stop Address High + ID (0x02 = STOP)
    WR_REG32(mmio, HC_REG_TRANS_SPACE, (0x65 << 24) | (0x02 << 8) | ((stop_addr >> 24) & 0xFF));

    __asm__ __volatile__("mfence" ::: "memory");

    printf("[2] Triggering Command Regulator DMA fetch from VRAM (start=0x%08X, stop=0x%08X)...\n",
           start_addr, stop_addr);

    // Subaddress 68h: Trigger AGP cycle (HAGPBTrig = 1)
    WR_REG32(mmio, HC_REG_TRANS_SPACE, (0x68 << 24) | 0x01);

    __asm__ __volatile__("mfence" ::: "memory");

    // Wait and observe status
    int count = 10000;
    uint32_t agp_after = 0, st_after = 0;
    while (count--) {
        agp_after = RD_REG32(mmio, HC_REG_AGPstatus);
        st_after = RD_REG32(mmio, HC_REG_HREngSt);
        if (agp_after & 0x80000000) {
            printf("[3] AGP Status Bit 31 active (Paused/Stopped) at loop %d!\n", 10000 - count);
            break;
        }
        usleep(100);
    }

    printf("[4] Final Engine Status=0x%08X, AGP Status=0x%08X\n", st_after, agp_after);

    munmap((void*)mmio, 64 * 1024);
    close(pci_fd);
    munmap(ring_buf, alloc.size);
    close(drm_fd);

    printf("=== Test Finished ===\n");
    return 0;
}
