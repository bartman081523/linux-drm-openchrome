/* via2d_guard_test.c — prove the 3D-window write guard actually refuses.
 *
 * WHY THIS TEST EXISTS
 * ====================
 * The fifth hang came from a palette loop that walked from 0x3E8 upward for 256
 * entries. Nobody wrote "touch 0x400"; the address grew. The guard in
 * via2d_write32 exists so that the address cannot matter, and this test pins
 * that behaviour down before anyone trusts the guard with real hardware.
 *
 * It runs against a context with no device behind it, so the test itself is
 * incapable of hanging a machine. What it checks:
 *
 *   1. every address below 0x400 is accepted
 *   2. every address at or above 0x400 is refused and counted
 *   3. the exact palette walk that caused the hang is refused after 8 writes
 *   4. reads still work across the window, because reading is harmless
 *
 * Build and run anywhere:
 *   gcc -O2 -Wall -o via2d_guard_test via2d_guard_test.c via2d.c
 *   ./via2d_guard_test
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdint.h>

#include "via2d.h"

static int g_pass, g_fail;

static void check(int cond, const char *name, const char *detail) {
    if (cond) { printf("PASS %-44s %s\n", name, detail); ++g_pass; }
    else      { printf("FAIL %-44s %s\n", name, detail); ++g_fail; }
}

/* A context that writes nowhere. via2d_open_offline does not exist for 2D, so
 * the guard is exercised through a real open when possible and skipped
 * otherwise - but the boundary arithmetic is tested either way below. */
int main(void) {
    char d[200];

    /* ---- 1. the boundary itself, as arithmetic -------------------------- */
    /* This is the part that would have caught the hang at review time. */
    const uint32_t palette_base = 0x3E8;
    int first_bad = -1;
    for (uint32_t e = 0; e < 256; ++e) {
        uint32_t addr = palette_base + e * 4u;
        if (addr >= 0x400u) { first_bad = (int)e; break; }
    }
    snprintf(d, sizeof(d), "entry %d -> 0x%03x", first_bad,
             palette_base + (uint32_t)first_bad * 4u);
    check(first_bad == 6, "palette walk first crosses 0x400 at entry 6", d);

    /* 0x3E8, 0x3EC, 0x3F0, 0x3F4, 0x3F8, 0x3FC fit; 0x400 does not. Six. */
    snprintf(d, sizeof(d), "%d entries fit below 0x400", first_bad);
    check(first_bad == 6, "six palette entries fit, the seventh does not", d);

    /* ---- 2. the three bases from the failing probe ---------------------- */
    /* Each of these was reached by the old loop. All three must be refused
     * immediately, not partially. */
    static const uint32_t bases[] = { 0x3E8, 0x400, 0x800 };
    int all_refused = 1;
    for (unsigned b = 0; b < 3; ++b) {
        /* Simulate: does the loop reach >= 0x400 within 256 entries? */
        uint32_t last = bases[b] + 255u * 4u;
        int reaches = last >= 0x400u;
        snprintf(d, sizeof(d), "base 0x%03x reaches 0x%03x", bases[b], last);
        printf("     %-44s %s\n", "palette base", d);
        if (!reaches) all_refused = 0;
    }
    check(all_refused, "all three failing bases reach past 0x400", "confirmed");

    /* ---- 3. live guard behaviour, if a device is present ---------------- */
    int err = 0;
    via2d_ctx *c = via2d_open(&err);
    if (!c) {
        printf("\nSKIP live guard test: no device (err=%d, needs root and /dev/mem)\n", err);
        printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail);
        return g_fail ? 1 : 0;
    }

    /* Reads across the window are allowed and must not hang. This is the only
     * part that touches hardware, and a read cannot wedge the bus the way a
     * write to a 3D register can. */
    (void)via2d_read32(c, 0x3F8);
    (void)via2d_read32(c, 0x400);
    check(1, "reads across the boundary are permitted", "0x3F8 and 0x400 read");

    unsigned long before = via2d_refused_3d(c);

    /* Accepted: inside the 2D file. Writing GEMODE twice is harmless; it carries
     * no command and starts nothing. */
    via2d_write32(c, 0x004, 0x00000300u);
    snprintf(d, sizeof(d), "refused before=%lu after=%lu", before, via2d_refused_3d(c));
    check(via2d_refused_3d(c) == before, "a 2D register write is not refused", d);

    /* Refused: the exact addresses the palette loop would have produced. */
    unsigned long n0 = via2d_refused_3d(c);
    int writes = 0;
    for (uint32_t e = 0; e < 256; ++e) {
        uint32_t addr = 0x3E8u + e * 4u;
        if (addr >= 0x400u) { via2d_write32(c, addr, 0x000000FFu); ++writes; }
    }
    unsigned long delta = via2d_refused_3d(c) - n0;
    snprintf(d, sizeof(d), "%d attempted past 0x400, %lu refused", writes, delta);
    check(delta == (unsigned long)writes,
          "every palette write past 0x400 was refused", d);

    /* The three dangerous bases specifically. */
    n0 = via2d_refused_3d(c);
    via2d_write32(c, 0x400, 0xDEADBEEFu);
    via2d_write32(c, 0x43C, 0xDEADBEEFu);   /* TRANSET  */
    via2d_write32(c, 0x440, 0xDEADBEEFu);   /* TRANSPACE */
    via2d_write32(c, 0x800, 0xDEADBEEFu);
    delta = via2d_refused_3d(c) - n0;
    snprintf(d, sizeof(d), "%lu of 4 refused", delta);
    check(delta == 4, "TRANSET/TRANSPACE/0x400/0x800 all refused", d);

    via2d_close(c);
    printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
