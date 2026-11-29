// via_mmio_rw_diag.c — determine whether MMIO writes from userspace land at all.
//
// The previous fill test ended ENGINE_SILENT, but it also never verified that
// its own register writes reached the hardware. Without that control, a silent
// engine and a dropped write look identical. This test separates the two.
//
// It writes only to the 2D engine block, which the kernel never touches
// (verified: no VIA_WRITE into 0x000-0x058 anywhere in via-src). It restores
// every register it modifies.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define VIA_VENDOR 0x1106
#define CLASS_DISPLAY 0x03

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
    for (int b = 0; b < 4; ++b)
        for (int s = 0; s < 32; ++s) {
            char p[512];
            snprintf(p, sizeof(p), "/sys/bus/pci/devices/0000:%02x:%02x.0", b, s);
            if (access(p, F_OK) != 0) continue;
            if (pci16(p, 0x00) != VIA_VENDOR) continue;
            if (((pci16(p, 0x0A) >> 8) & 0xFF) != CLASS_DISPLAY) continue;
            snprintf(out, sizeof(out), "%s", p);
            return out;
        }
    return NULL;
}

int main(void) {
    const char *dir = find_display();
    if (!dir) { printf("RESULT no-device\n"); return 1; }
    uint64_t mmio_pa = bar(dir, 1);
    printf("device %s\nBAR1 0x%llx\n", dir, (unsigned long long)mmio_pa);

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { printf("RESULT devmem-denied %s\n", strerror(errno)); return 2; }
    volatile uint8_t *m = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)mmio_pa);
    if (m == MAP_FAILED) { printf("RESULT mmap-failed %s\n", strerror(errno)); return 3; }

    // 2D engine block only. 0x018 FGCOLOR and 0x010 DIMENSION are harmless
    // scratch-like on a fill; we restore them unconditionally.
    const struct { const char *n; uint32_t off; } r[] = {
        {"GECMD     0x000", 0x000},
        {"GEMODE    0x004", 0x004},
        {"DIMENSION 0x010", 0x010},
        {"FGCOLOR   0x018", 0x018},
        {"DSTBASE   0x034", 0x034},
        {"PITCH     0x038", 0x038},
    };
    const int NR = (int)(sizeof(r) / sizeof(r[0]));
    uint32_t orig[8], wrote_ok = 0;

    printf("\n--- write/readback (pattern 0xA5C30000 ^ offset) ---\n");
    for (int i = 0; i < NR; ++i) {
        volatile uint32_t *p = (volatile uint32_t *)(m + r[i].off);
        orig[i] = *p;
        uint32_t pat = 0xA5C30000u ^ r[i].off;
        *p = pat;
        __sync_synchronize();
        uint32_t back = *p;
        int ok = (back == pat);
        if (ok) ++wrote_ok;
        printf("  %s orig=0x%08x wrote=0x%08x read=0x%08x %s\n",
               r[i].n, orig[i], pat, back, ok ? "LANDED" : "DROPPED");
    }

    // restore
    for (int i = 0; i < NR; ++i) *(volatile uint32_t *)(m + r[i].off) = orig[i];
    __sync_synchronize();

    printf("\n--- restore verification ---\n");
    int restored = 0;
    for (int i = 0; i < NR; ++i) {
        uint32_t v = *(volatile uint32_t *)(m + r[i].off);
        if (v == orig[i]) ++restored;
        else printf("  MISMATCH %s now=0x%08x was=0x%08x\n", r[i].n, v, orig[i]);
    }
    printf("  restored %d/%d\n", restored, NR);

    munmap((void *)m, 0x1000);
    close(fd);

    if (wrote_ok == (uint32_t)NR) printf("\nRESULT MMIO_WRITABLE %u/%d\n", wrote_ok, NR);
    else printf("\nRESULT MMIO_WRITE_BLOCKED %u/%d\n", wrote_ok, NR);
    return 0;
}
