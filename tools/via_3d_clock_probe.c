// via_3d_clock_probe.c — is the 3D engine clocked at all?
//
// Correction of an earlier conclusion: I read the 3D register window at 0x800
// as all zeros and called it "uninitialised/dead". That was wrong. Per the
// Chrome9 HC3 manual, 0x800 holds the 3D command/status block where
//   bit 0 = 3D Engine Status, 0 = IDLE
// so a zero value means "3D engine idle", which is exactly what a machine that
// never issued a 3D command looks like. A read cannot distinguish "idle" from
// "absent" — only a write and a reaction can.
//
// This probe answers three questions in order, cheapest first:
//   1. clock state:  CR Miscellaneous Status 0 (0x30) bit 29 = E3_CLK_EN
//   2. liveness:     do the 3D registers accept and return writes?
//   3. sanity:       what does the command regulator say (bit 27 CR_ACTIVE)?
//
// It restores every register it writes. It issues NO 3D command.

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
    printf("BAR1 = 0x%llx\n", (unsigned long long)base);

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { printf("RESULT devmem-denied\n"); return 2; }
    volatile uint32_t *m = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)base);
    if (m == MAP_FAILED) { printf("RESULT mmap-failed\n"); return 3; }

    /* ---- 1. clock and engine status, pure reads ---- */
    uint32_t clock = m[0x30 / 4];           /* CR Miscellaneous Status 0 */
    uint32_t eng   = m[0x00 / 4];           /* 3D command/status            */
    printf("\n--- clocks and status (read only) ---\n");
    printf("0x030 CR Misc Status 0 = 0x%08x\n", clock);
    printf("  CR  clock (bit31) : %s\n", (clock & (1u << 31)) ? "ENABLED" : "gated");
    printf("  E2  clock (bit30) : %s\n", (clock & (1u << 30)) ? "ENABLED" : "gated");
    printf("  E3  clock (bit29) : %s\n", (clock & (1u << 29)) ? "ENABLED" : "GATED  <-- 3D has no clock");
    printf("  MC  clock (bit28) : %s\n", (clock & (1u << 28)) ? "ENABLED" : "gated");
    printf("  CR_ACTIVE (bit27) : %s\n", (clock & (1u << 27)) ? "accepting" : "not accepting");
    printf("0x000 3D status      = 0x%08x  -> 3D engine %s\n",
           eng, (eng & 1u) ? "BUSY" : "IDLE");
    printf("0x400 2D/3D combined = 0x%08x\n", m[0x400 / 4]);

    /* ---- 2. do 3D registers take writes? ---- */
    printf("\n--- 3D register write/readback ---\n");
    struct { const char *n; uint32_t off; uint32_t mask; } r[] = {
        {"3D reg 0x800", 0x800, 0xFFFFFFFFu},
        {"3D reg 0x804", 0x804, 0xFFFFFFFFu},
        {"3D reg 0x808", 0x808, 0xFFFFFFFFu},
        {"3D reg 0x810", 0x810, 0xFFFFFFFFu},
        {"TRANSET 0x43C", 0x43C, 0xFFFFFFFFu},
    };
    const int N = (int)(sizeof(r) / sizeof(r[0]));
    uint32_t saved[8];
    int landed = 0;
    for (int i = 0; i < N; ++i) {
        saved[i] = m[r[i].off / 4];
        uint32_t pat = 0x5A5A0000u ^ r[i].off;
        m[r[i].off / 4] = pat;
        __sync_synchronize();
        uint32_t back = m[r[i].off / 4];
        int ok = (back == (pat & r[i].mask));
        if (ok) ++landed;
        printf("  %-14s orig=0x%08x wrote=0x%08x read=0x%08x %s\n",
               r[i].n, saved[i], pat, back, ok ? "LANDED" : "masked/dropped");
    }
    for (int i = 0; i < N; ++i) m[r[i].off / 4] = saved[i];
    __sync_synchronize();

    printf("\n--- restore ---\n");
    int restored = 0;
    for (int i = 0; i < N; ++i) if (m[r[i].off / 4] == saved[i]) ++restored;
    printf("  %d/%d registers back to original\n", restored, N);

    munmap((void *)m, 0x10000);
    close(fd);

    if (clock & (1u << 29))
        printf("\nRESULT E3_CLOCKED  writable=%d/%d\n", landed, N);
    else
        printf("\nRESULT E3_CLOCK_GATED  writable=%d/%d (clock must be enabled before any 3D work)\n",
               landed, N);
    return 0;
}
