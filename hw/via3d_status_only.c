/* via3d_status_only.c — read the engine status word and nothing else.
 *
 * Separate from the test binaries on purpose. Before any draw I need exactly one
 * fact: is the engine idle. Every test binary in this directory goes on to
 * allocate buffers and submit commands, which is the opposite of what you want
 * when the answer might be "3D is still BUSY from the last attempt".
 *
 * Bit meanings, measured on this machine (BAR1+0x400):
 *   bit 0 3D engine    bit 1 2D engine    bit 2 command queue
 *   bit 4 command regulator                bit 5 vertex processor
 *   0x0f000000 = all idle; 0x0f000021 = 3D + vertex processor BUSY.
 *
 * Exit code 0 = idle (safe to proceed), 1 = busy (do not touch the device),
 * 2 = could not open the device.
 *
 *   gcc -O2 -D_POSIX_C_SOURCE=200809L via3d.c via3d_status_only.c -o via3d_status
 *   sudo ./via3d_status
 */
#define _GNU_SOURCE
#include "via3d.h"

#include <stdio.h>

int main(void) {
    int err = 0;
    via3d_ctx *ctx = via3d_open(&err);
    if (!ctx) {
        printf("RESULT open-failed err=%d\n", err);
        return 2;
    }
    uint32_t st = via3d_status(ctx);
    via3d_close(ctx);

    int busy3d = (st & 1u) != 0;
    int busy2d = (st & 2u) != 0;
    printf("status(0x400) = 0x%08x  3D=%s 2D=%s cmdq=%s regulator=%s vp=%s\n",
           st,
           busy3d ? "BUSY" : "idle",
           busy2d ? "BUSY" : "idle",
           (st & 4u) ? "BUSY" : "idle",
           (st & 16u) ? "BUSY" : "idle",
           (st & 32u) ? "BUSY" : "idle");

    if (busy3d) {
        printf("RESULT 3D-BUSY do-not-touch\n");
        return 1;
    }
    printf("RESULT IDLE\n");
    return 0;
}
