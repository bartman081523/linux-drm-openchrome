/* via3d_cr_probe.c — read the 3D window's CR status registers, read-only.
 *
 * WHY. The HC3 manual (docs/OGPM_Chrome9_HC3_Part2_3D_Video.pdf, "For Read
 * Mode") says IO 430h-5FCh hold read-back registers for the sub-engine selected
 * by HSetRGBID, and HSetRGBID[7:0] = 0 selects "RB registers from CR". So with
 * the default selection, 0x430 is CR Miscellaneous Status 0 - which the manual
 * documents bit by bit:
 *
 *   bit 31 CR Clock Enable      0 gating, 1 enable
 *   bit 30 E2 Clock Enable
 *   bit 29 E3 Clock Enable
 *   bit 28 VIDEO Clock Enable
 *   bit 27 Command Acceptable
 *   bit 26 CR4 ACK      25 CR4 E-pip ACK   24 CR4 V-pip ACK
 *   bit 23 CR3 FMTDEC ACK   22 CR3 FMTDEC Ready
 *   bit 21 Interrupt State On   20 Fence State On
 *   bit 19 Lock E2 Request      18 Lock E3 Request
 *   bit 17 F2 Empty  16 F1 Empty  15 F2 Full  14 F1 Full
 *
 * This matters because an earlier note in this repo retracted a "the E3 clock is
 * gated" diagnosis as over-reading. That retraction was itself partly wrong: the
 * bit genuinely reports clock gating. What remains true is the part that
 * mattered - this is a STATUS register, so it cannot be used to switch the clock
 * on, and the DDX's init sequence contains no clock enable because there is
 * nothing here to write.
 *
 * Read-only. No writes, no risk. Exit 0 always unless the device cannot open.
 *
 *   gcc -O2 -D_POSIX_C_SOURCE=200809L via3d.c via3d_cr_probe.c -o via3d_cr_probe
 *   sudo ./via3d_cr_probe
 */
#define _GNU_SOURCE
#include "via3d.h"

#include <stdio.h>

static const char *gate(uint32_t v, int bit) { return (v >> bit) & 1u ? "ENABLED" : "gated"; }
static const char *flag(uint32_t v, int bit) { return (v >> bit) & 1u ? "1" : "0"; }

int main(void) {
    int err = 0;
    via3d_ctx *ctx = via3d_open(&err);
    if (!ctx) {
        printf("RESULT open-failed err=%d\n", err);
        return 2;
    }

    uint32_t st = via3d_status(ctx);
    uint32_t cr = via3d_clock_status(ctx);
    via3d_close(ctx);

    printf("0x400 status        = 0x%08x   3D=%s 2D=%s cmdq=%s regulator=%s vp=%s\n",
           st, (st & 1u) ? "BUSY" : "idle", (st & 2u) ? "BUSY" : "idle",
           (st & 4u) ? "BUSY" : "idle", (st & 16u) ? "BUSY" : "idle",
           (st & 32u) ? "BUSY" : "idle");

    printf("0x430 CR Misc0      = 0x%08x\n", cr);
    printf("  bit31 CR clock    = %s\n", gate(cr, 31));
    printf("  bit30 E2 clock    = %s\n", gate(cr, 30));
    printf("  bit29 E3 clock    = %s\n", gate(cr, 29));
    printf("  bit28 VIDEO clock = %s\n", gate(cr, 28));
    printf("  bit27 cmd accepted= %s  (Command Acceptable: 1 = accepting)\n", flag(cr, 27));
    printf("  bit23 FMTDEC ACK  = %s\n", flag(cr, 23));
    printf("  bit22 FMTDEC ready= %s\n", flag(cr, 22));
    printf("  bit17 F2 empty    = %s\n", flag(cr, 17));
    printf("  bit16 F1 empty    = %s\n", flag(cr, 16));
    printf("  bit15 F2 full     = %s\n", flag(cr, 15));
    printf("  bit14 F1 full     = %s\n", flag(cr, 14));

    if ((cr & (1u << 27)) && ((cr >> 29) & 1u)) {
        printf("RESULT 3D-ACCEPTING clocks-on\n");
    } else if (!((cr >> 29) & 1u)) {
        printf("RESULT 3D-CLOCK-GATED engine cannot accept work\n");
    } else {
        printf("RESULT 3D-NOT-ACCEPTING clock on, command path not ready\n");
    }
    return 0;
}
