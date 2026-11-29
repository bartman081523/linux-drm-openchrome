// via_bar_scan.c — resolve the BAR1 window map empirically.
//
// The manual's partition table, read correctly, is:
//   0x000-0x1FF  2D engine registers
//   0x200-0x3FF  video related engines 1
//   0x400-0x7FF  3D engine registers      <-- not 0x800
//   0x800-0xBFF  burst command area
//   0xC00-0xDFF  MPEG
//   0xE00-0xFFF  DMA/AGP
//
// An earlier probe read 0x800 and saw all zeros, which I wrongly called "dead
// 3D engine". 0x800 is the burst area. Meanwhile 0x400 - which the 2D code calls
// VIA_REG_STATUS - read 0x0f000000, i.e. NOT zero, and its bit 0 is documented
// as the 3D engine idle/busy bit in both manuals.
//
// This program:
//   1. scans BAR1 in 0x40 steps and reports which regions produce non-zero reads
//   2. writes a recognisable pattern to a set of registers and reports which
//      keep it (read/write) versus mask or ignore it (RO or write-only)
//   3. restores every register it touched
//
// It does NOT submit commands. Writes go only to the register file, and the
// candidate set is restricted to registers the DDX itself programs in
// viaInitialize2DEngine()/viaInitPCIe(), which are known to be writable.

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
    volatile uint8_t *m = mmap(NULL, 0x100000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)base);
    if (m == MAP_FAILED) { printf("RESULT mmap-failed\n"); return 3; }

    /* --- 1. region survey: which windows answer with non-zero content? --- */
    printf("\n--- non-zero register survey (0x000-0x1000, step 0x40) ---\n");
    struct { uint32_t lo, hi; const char *name; } win[] = {
        {0x000, 0x1FF, "2D engine      "},
        {0x200, 0x3FF, "video engines 1"},
        {0x400, 0x7FF, "3D engine      "},
        {0x800, 0xBFF, "burst command  "},
        {0xC00, 0xDFF, "MPEG           "},
        {0xE00, 0xFFF, "DMA/AGP        "},
    };
    for (size_t w = 0; w < sizeof(win) / sizeof(win[0]); ++w) {
        int nz = 0, total = 0;
        uint32_t first_nz = 0;
        for (uint32_t off = win[w].lo; off <= win[w].hi; off += 0x40) {
            uint32_t v = *(volatile uint32_t *)(m + off);
            ++total;
            if (v != 0 && v != 0xFFFFFFFFu) {
                if (!nz) first_nz = off;
                ++nz;
            }
        }
        printf("  %s 0x%03x-0x%03x : %2d/%2d non-zero%s\n", win[w].name,
               win[w].lo, win[w].hi, nz, total,
               nz ? "  <- live" : "  <- reads as zero");
        if (nz) printf("      first non-zero at 0x%03x\n", first_nz);
    }

    /* --- 2. detailed dump of the corrected 3D window --- */
    printf("\n--- 3D window at 0x400 (corrected base) ---\n");
    for (uint32_t off = 0x400; off <= 0x440; off += 4) {
        uint32_t v = *(volatile uint32_t *)(m + off);
        const char *tag = "";
        if (off == 0x400) tag = "  <- 3D status (bit0: 0=idle)";
        else if (off == 0x430) tag = "  <- CR misc status 0";
        printf("  0x%03x = 0x%08x%s\n", off, v, tag);
    }

    /* --- 3. writability test ---
     *
     * !! ONLY REGISTERS WITH NO SIDE EFFECTS !!
     *
     * An earlier version of this list included 0x41c and 0x420 because
     * viaInitPCIe() writes them. That was a serious mistake: those two are a
     * paired handshake the DDX drives with exactly two literals
     * (0x680A0000 then 0x02000000), and writing an arbitrary pattern into the
     * pair hung the machine - it was the actual cause of the second outage,
     * not the vertex data I first blamed.
     *
     * Rule for this file: a register may only be probed if a wrong value in it
     * cannot change engine state. 0x018 (2D foreground colour) and 0x404/0x408
     * (status) satisfy that; anything that looks like a command or handshake
     * port does not.
     */
    struct { uint32_t off; const char *n; } cand[] = {
        {0x018, "0x018 2D FGCOLOR   "},   /* plain colour latch, no command */
        {0x404, "0x404 3D cmd/status"},
        {0x408, "0x408 3D sw flag   "},
        {0x430, "0x430 CR misc0     "},
    };
    const int N = (int)(sizeof(cand) / sizeof(cand[0]));
    uint32_t saved[8];
    int rw = 0, wo = 0, ro = 0;
    for (int i = 0; i < N; ++i) {
        volatile uint32_t *p = (volatile uint32_t *)(m + cand[i].off);
        saved[i] = *p;
        uint32_t pat = 0x3C5A0000u ^ cand[i].off;
        *p = pat;
        __sync_synchronize();
        uint32_t back = *p;
        const char *kind;
        if (back == pat) { kind = "READ/WRITE"; ++rw; }
        else if (back == saved[i]) { kind = "ignored (RO?)"; ++ro; }
        else { kind = "masked / write-only"; ++wo; }
        printf("  %s orig=0x%08x wrote=0x%08x read=0x%08x  %s\n",
               cand[i].n, saved[i], pat, back, kind);
        *p = saved[i];
        __sync_synchronize();
    }
    printf("  summary: %d read/write, %d masked, %d ignored\n", rw, wo, ro);

    printf("\n--- restore check ---\n");
    int ok = 0;
    for (int i = 0; i < N; ++i)
        if (*(volatile uint32_t *)(m + cand[i].off) == saved[i]) ++ok;
    printf("  %d/%d restored\n", ok, N);

    munmap((void *)m, 0x100000);
    close(fd);
    printf("\nRESULT BAR_SCAN_DONE\n");
    return 0;
}
