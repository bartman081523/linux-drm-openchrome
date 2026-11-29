// via_engine_probe.c — read-only probe of the VIA Chrome9 2D engine.
//
// WHY: our kernel maps BAR1 (dev_priv->mmio) for its own modesetting work but
// exposes no command path to userspace. Before building one, we must know
// whether the engine block answers at all under KMS, and what its status
// register reports while the kernel owns the device.
//
// SAFETY: this program only READS registers. It never writes, so it cannot
// disturb the running display. Everything it prints is measured, not assumed.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define VIA_VENDOR 0x1106
#define VIA_DEV_P4M900 0x3371

#define VIA_REG_STATUS 0x400
#define VIA_REG_TRANSET 0x43C
#define VIA_REG_TRANSPACE 0x440
#define VIA_REG_GECMD 0x000
#define VIA_REG_GEMODE 0x004
#define VIA_REG_GESTATUS 0x004
#define VIA_REG_PITCH 0x038
#define VIA_REG_DSTBASE 0x034
#define VIA_REG_DSTPOS 0x00C
#define VIA_REG_DIMENSION 0x010
#define VIA_REG_FGCOLOR 0x018

#define VIA_CMD_RGTR_BUSY 0x00000080
#define VIA_2D_ENG_BUSY 0x00000002
#define VIA_VR_QUEUE_BUSY 0x00008000
#define VIA_VR_QUEUE_EMPTY 0x00010000

static uint64_t bar_base(const char *sysdir, int bar) {
    char path[512];
    snprintf(path, sizeof(path), "%s/resource", sysdir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    int i = 0;
    uint64_t start = 0;
    while (i <= bar && fgets(line, sizeof(line), f)) {
        unsigned long long s = 0, e = 0, flags = 0;
        if (sscanf(line, "%llx %llx %llx", &s, &e, &flags) == 3) {
            if (i == bar) start = s;
        }
        ++i;
    }
    fclose(f);
    return start;
}

static uint16_t pci_read16(const char *sysdir, int off) {
    char path[512];
    snprintf(path, sizeof(path), "%s/config", sysdir);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0xFFFF;
    uint16_t v = 0;
    if (pread(fd, &v, 2, off) != 2) v = 0xFFFF;
    close(fd);
    return v;
}

int main(void) {
    // Find the VIA display device by PCI class (0x03 = display controller).
    // Matching only vendor 0x1106 is wrong: the northbridge shares that vendor.
    char sysdir[512] = {0};
    for (int d = 0; d < 64 && !sysdir[0]; ++d) {
        char p[512];
        int bus = (d < 32) ? 0 : 1;
        int slot = d % 32;
        snprintf(p, sizeof(p), "/sys/bus/pci/devices/0000:%02x:%02x.0", bus, slot);
        if (access(p, F_OK) != 0) continue;
        uint16_t ven = pci_read16(p, 0x00);
        uint8_t cls = (uint8_t)(pci_read16(p, 0x0A) >> 8);  // base class
        if (ven != VIA_VENDOR) continue;
        printf("candidate %s ven=0x%04x class=0x%02x\n", p, ven, cls);
        if (cls == 0x03) snprintf(sysdir, sizeof(sysdir), "%s", p);
    }
    if (!sysdir[0]) { printf("RESULT no-via-display-device\n"); return 1; }

    uint16_t ven = pci_read16(sysdir, 0x00);
    uint16_t dev = pci_read16(sysdir, 0x02);
    printf("selected %s ven=0x%04x dev=0x%04x\n", sysdir, ven, dev);

    uint16_t cmd = pci_read16(sysdir, 0x04);
    printf("pci command        : 0x%04x  (memory-space %s, bus-master %s)\n",
           cmd, (cmd & 0x2) ? "ENABLED" : "disabled", (cmd & 0x4) ? "ENABLED" : "disabled");

    uint64_t base1 = bar_base(sysdir, 1);
    if (!base1) { printf("RESULT bar1-missing\n"); return 2; }
    printf("BAR1 (MMIO) base   : 0x%llx\n", (unsigned long long)base1);

    // /dev/mem gives a privileged window on the same physical bridge the
    // kernel already uses. Read-only mapping: no write can occur.
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) {
        printf("RESULT devmem-denied (%s)\n", strerror(errno));
        printf("hint: needs root, and CONFIG_STRICT_DEVMEM may block it\n");
        return 3;
    }

    const size_t maplen = 0x1000;
    volatile uint8_t *m = mmap(NULL, maplen, PROT_READ, MAP_SHARED, fd, (off_t)base1);
    if (m == MAP_FAILED) {
        printf("RESULT mmap-failed (%s)\n", strerror(errno));
        close(fd);
        return 4;
    }

    printf("\n--- 2D engine registers (read-only) ---\n");
    const struct { const char *name; uint32_t off; } regs[] = {
        {"GECMD      0x000", VIA_REG_GECMD},
        {"GESTATUS   0x004", VIA_REG_GESTATUS},
        {"DSTPOS     0x00C", VIA_REG_DSTPOS},
        {"DIMENSION  0x010", VIA_REG_DIMENSION},
        {"FGCOLOR    0x018", VIA_REG_FGCOLOR},
        {"DSTBASE    0x034", VIA_REG_DSTBASE},
        {"PITCH      0x038", VIA_REG_PITCH},
        {"STATUS     0x400", VIA_REG_STATUS},
        {"TRANSET    0x43C", VIA_REG_TRANSET},
    };
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); ++i) {
        uint32_t v = *(volatile uint32_t *)(m + regs[i].off);
        printf("  %s = 0x%08x\n", regs[i].name, v);
    }

    uint32_t status = *(volatile uint32_t *)(m + VIA_REG_STATUS);
    printf("\n--- interpretation of STATUS 0x400 ---\n");
    printf("  CMD_RGTR_BUSY (0x0080) : %s\n", (status & VIA_CMD_RGTR_BUSY) ? "SET" : "clear");
    printf("  2D_ENG_BUSY   (0x0002) : %s\n", (status & VIA_2D_ENG_BUSY) ? "SET" : "clear");
    printf("  VR_QUEUE_BUSY (0x8000) : %s\n", (status & VIA_VR_QUEUE_BUSY) ? "SET" : "clear");
    printf("  VR_QUEUE_EMPTY(0x10000): %s\n", (status & VIA_VR_QUEUE_EMPTY) ? "SET" : "clear");

    // A blocked bus or unresponsive engine shows up as all-ones or all-zero.
    int allOne = (status == 0xFFFFFFFFu);
    int allZero = (status == 0x00000000u);
    printf("\nRESULT ");
    if (allOne) printf("bar-not-responding (0xffffffff)\n");
    else if (allZero) printf("readable-but-zero\n");
    else printf("engine-readable status=0x%08x idle=%d\n", status,
                ((status & (VIA_CMD_RGTR_BUSY | VIA_2D_ENG_BUSY)) == 0));

    munmap((void *)m, maplen);
    close(fd);
    return 0;
}
