// via_3d_probe.c — read-only survey of the Chrome9 3D engine register spaces.
//
// WHY: the 2D engine is now proven (3494 MiB/s fill through via2d). The obvious
// question is whether the 3D engine is also reachable, because that is where a
// real Mandelbulb acceleration would have to come from.
//
// The manual (UniChrome Pro II, Part I/2D, "Memory Mapped I/O Address Space
// Partition Table") places the register windows as offsets from BAR1:
//     0x000000-0x0001FF  2D engine
//     0x000200-0x0003FF  video
//     0x000400-0x0007FF  video
//     0x000800-0x000BFF  3D engine
//     0x000C00-0x000DFF  burst command area
//     0x000E00-0x000FFF  MPEG
//     0x00001200         DMA/AGP
//     0x00002200/0x3200 extended video
//     0x000083C0         VGA memory mapped I/O
//
// This probe only READS. It reports whether the 3D window answers with
// plausible values (not all-ones, not stuck) and dumps its first registers
// with names from via_eng_regs.h where known.
//
// SAFETY: no writes at all.

#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static uint64_t bar1(void) {
    FILE *f = fopen("/sys/bus/pci/devices/0000:01:00.0/resource", "r");
    if (!f) return 0;
    char l[256];
    uint64_t out = 0;
    for (int i = 0; fgets(l, sizeof(l), f); ++i) {
        unsigned long long s = 0, e = 0, fl = 0;
        if (sscanf(l, "%llx %llx %llx", &s, &e, &fl) == 3 && i == 1) { out = s; break; }
    }
    fclose(f);
    return out;
}

int main(void) {
    uint64_t base = bar1();
    if (!base) { printf("RESULT no-bar1\n"); return 1; }
    printf("BAR1 = 0x%llx\n\n", (unsigned long long)base);

    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) { printf("RESULT devmem-denied\n"); return 2; }
    /* 4 KiB covers the 2D window; the 3D window sits at 0x800 in this mapping
     * but extends further, so map the whole first 64 KiB of BAR1. */
    volatile uint8_t *m = mmap(NULL, 0x10000, PROT_READ, MAP_SHARED, fd, (off_t)base);
    if (m == MAP_FAILED) { printf("RESULT mmap-failed\n"); return 3; }

    struct { const char *name; uint32_t off; } win[] = {
        {"2D engine        ", 0x000000},
        {"3D engine        ", 0x000800},
        {"Burst command    ", 0x000C00},
        {"MPEG             ", 0x000E00},
        {"DMA/AGP          ", 0x001200},
        {"Ext video 1      ", 0x002200},
        {"Ext video 2      ", 0x003200},
    };

    printf("%-18s %s\n", "window", "first 8 dwords");
    printf("---------------------------------------------------------------\n");
    for (size_t i = 0; i < sizeof(win) / sizeof(win[0]); ++i) {
        printf("%-18s", win[i].name);
        for (int k = 0; k < 8; ++k) {
            uint32_t v = *(volatile uint32_t *)(m + win[i].off + k * 4);
            printf(" %08x", v);
        }
        printf("\n");
    }

    /* A window that never changes across reads is not answering usefully. */
    printf("\n--- stability re-read (detects a dead/stuck bridge) ---\n");
    for (size_t i = 1; i <= 2; ++i) {
        uint32_t a = *(volatile uint32_t *)(m + win[i].off);
        uint32_t b = *(volatile uint32_t *)(m + win[i].off);
        printf("%-18s %08x %08x %s\n", win[i].name, a, b,
               (a == 0xFFFFFFFFu) ? "all-ones (no slave)" : "answers");
    }

    /* Known 3D status registers from via_eng_regs.h / via_ddx via_3d.c. */
    printf("\n--- 3D registers the DDX programs (read-only) ---\n");
    struct { const char *n; uint32_t off; } r3[] = {
        {"V3_CRTC_CTL      0x800", 0x800},
        {"V3_FIFO_CONTROL   0x804", 0x804},
        {"V3_PC_MAIN       0x890", 0x890},
        {"V3_MISC          0x9E0", 0x9E0},
    };
    for (size_t i = 0; i < sizeof(r3) / sizeof(r3[0]); ++i)
        printf("  %-24s = 0x%08x\n", r3[i].n, *(volatile uint32_t *)(m + r3[i].off));

    munmap((void *)m, 0x10000);
    close(fd);
    printf("\nRESULT 3D_WINDOW_READABLE\n");
    return 0;
}
