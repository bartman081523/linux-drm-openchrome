/* via3d_fire_probe.c — find out empirically when the 3D engine fires.
 *
 * AUTHORITY: MEASUREMENT ONLY
 * ===========================
 * The HC3 manual in docs/ is for VX800 (2008); this machine is CN896/P4M900
 * (2007). The DDX source is for the UniChrome line and, under KMS, never even
 * reaches its 3D init. Both disagree with each other: the manual says ParaType
 * 00h has "no sub-address", the DDX writes sub-addresses 0xEC and 0xEE there.
 * So neither is treated as truth here. The only truth is what the silicon does,
 * measured as status readback after a specific sequence.
 *
 * WHAT IS ALREADY MEASURED (not re-tested here)
 *   init stages 1-8 run to completion, machine survives
 *   after a full solid_rect the status is 0x0f000021:
 *     bit 0 = 3D engine busy, bit 5 = vertex processor busy
 *   before any command the status is 0x0f000000
 *
 * THE QUESTION THIS ANSWERS
 * =========================
 * Bit 5 busy means the vertex processor is waiting for more vertex data. That
 * could be caused by the vertex block contents (already proven identical to the
 * DDX, so unlikely), or by state that tells CR what to expect. So: how far can
 * the command stream go before the engine stops returning to idle?
 *
 * WHY STAGES AND A LOG
 * ====================
 * A wrong write can wedge the PCI bus and take the machine with it. Each stage
 * is therefore its own invocation, and each step writes its name to disk with
 * fsync BEFORE the risky write. If the machine dies, the last line names the
 * write that killed it. That is the entire reason this file exists in this
 * shape rather than as one long function.
 *
 * Usage:
 *   sudo ./via3d_fire_probe 0        init only
 *   sudo ./via3d_fire_probe 1        init + destination state
 *   sudo ./via3d_fire_probe 2        + raster op, plane mask, colour, enable
 *   sudo ./via3d_fire_probe 3        + clip window
 *   sudo ./via3d_fire_probe 4        + CmdVdata header and the two control words
 *   sudo ./via3d_fire_probe 5        + one vertex (no fire)
 *   sudo ./via3d_fire_probe 6        + one fire word          <-- may hang
 *   sudo ./via3d_fire_probe 7        + a full triangle, two fires
 *   sudo ./via3d_fire_probe 8        untextured quad, as via3d_solid_rect
 *
 * Exit codes: 0 idle, 1 3D busy (do not touch the device), 2 no device,
 *             3 refused because the engine was already busy.
 */

#define _GNU_SOURCE
#include "via3d.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Register window: BAR1 + 0x400, measured. */
#define W3D            0x400u
#define R3D_STATUS     0x000u
#define R_TRANSET      0x43Cu
#define R_TRANSPACE    0x440u

/* Sub-addresses inside ParaType 01h (not-texture), transcribed from the values
 * the DDX actually writes. Only the ones this probe needs. */
#define SubA_HEnable     0x0000u
#define SubA_HDBBasL     0x0040u
#define SubA_HDBBasH     0x0041u
#define SubA_HDBFM       0x0042u
#define SubA_HFBBMSKL    0x0043u
#define SubA_HROP        0x0044u
#define SubA_HClipTB     0x0070u
#define SubA_HClipLR     0x0071u
#define SubA_HSolidCL    0x007Au
#define SubA_HPixGC      0x007Bu

#define HDBFM_ARGB8888   0x00090000u
#define HROP_P           0x00000C00u
#define HenCW            0x00010000u
#define HenAW            0x00000400u

#define HPLEND           0x00000100u
#define HPMValidN        0x00000200u
#define HE3Fire          0x00100000u
#define HPMType_Point    0x00000000u
#define HPMType_Tri      0x00020000u

static const char *LOG = "/var/log/via3d-fire.log";
static int logfd = -1;

/* Write a step name and force it to disk. Called BEFORE every risky write, so
 * a hang leaves the name of the step that caused it. */
static void mark(const char *step) {
    if (logfd < 0) logfd = open(LOG, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (logfd < 0) return;
    char line[256];
    int n = snprintf(line, sizeof(line), "%ld %s\n", (long)getpid(), step);
    if (n > 0) { if (write(logfd, line, (size_t)n) < 0) { /* best effort */ } }
    fsync(logfd);
}

static inline void wr(via3d_ctx *c, uint32_t reg, uint32_t val) {
    via3d_write32(c, reg, val);
}
static inline uint32_t rd(via3d_ctx *c, uint32_t reg) {
    return via3d_read32(c, reg);
}

static void open_block(via3d_ctx *c, uint32_t para) {
    wr(c, R_TRANSET, para << 16);
}
static void sub(via3d_ctx *c, uint32_t suba, uint32_t val) {
    wr(c, R_TRANSPACE, (suba << 24) | (val & 0x00FFFFFFu));
}
static void word(via3d_ctx *c, uint32_t w) {
    wr(c, R_TRANSPACE, w);
}
static void flt(via3d_ctx *c, float f) {
    uint32_t b;
    memcpy(&b, &f, sizeof(b));
    word(c, b);
}

/* The status word carries everything; the context is not needed to interpret it.
 * Kept as a named predicate so the call sites read as a question. */
static int status_busy(uint32_t s) { return (s & 1u) != 0; }

static void report(via3d_ctx *c, const char *where) {
    uint32_t s = rd(c, W3D + R3D_STATUS);
    printf("  %-26s status=0x%08x  3D=%s vp=%s cmdq=%s reg=%s\n", where, s,
           (s & 1u) ? "BUSY" : "idle",
           (s & 32u) ? "BUSY" : "idle",
           (s & 4u) ? "BUSY" : "idle",
           (s & 16u) ? "BUSY" : "idle");
}

int main(int argc, char **argv) {
    int stage = (argc > 1) ? atoi(argv[1]) : 0;

    int err = 0;
    via3d_ctx *c = via3d_open(&err);
    if (!c) { printf("RESULT no-device err=%d\n", err); return 2; }

    uint32_t s0 = rd(c, W3D + R3D_STATUS);
    printf("engine before: 0x%08x\n", s0);
    if (s0 & 1u) {
        printf("RESULT REFUSED engine already 3D-BUSY, not touching it\n");
        via3d_close(c);
        return 3;
    }

    mark("pre");
    printf("\n--- init (stages 0..7, each proven safe) ---\n");
    for (int st = 0; st <= 7; ++st) {
        char name[8];
        snprintf(name, sizeof(name), "%d.%d", stage, st);
        mark(name);
        int rc = via3d_init_stage(c, st);
        if (rc != VIA3D_OK) { printf("init stage %d rc=%d\n", st, rc); }
    }
    usleep(20000);
    report(c, "after init");
    if (stage <= 0) { via3d_close(c); return 0; }

    /* --- destination state ------------------------------------------------ */
    mark("dest");
    open_block(c, 0x0001u);
    sub(c, SubA_HDBBasL, 0x00100000u & 0x00FFFFFFu);
    sub(c, SubA_HDBBasH, 0x00100000u >> 24);
    sub(c, SubA_HDBFM, HDBFM_ARGB8888 | (1024u & 0x3FFFu));
    report(c, "after dest");
    if (stage <= 1) { via3d_close(c); return 0; }

    /* --- drawing state ---------------------------------------------------- */
    mark("draw");
    open_block(c, 0x0001u);
    sub(c, SubA_HROP, HROP_P | 0xFFu);              /* 0x0CFF, ROPS + mask hi */
    sub(c, SubA_HFBBMSKL, 0x00FFFFFFu);
    sub(c, SubA_HSolidCL, 0x00FF8040u);
    sub(c, SubA_HPixGC, 0x000000FFu);
    open_block(c, 0x0001u);
    sub(c, SubA_HEnable, HenCW | HenAW);
    report(c, "after drawing state");
    if (stage <= 2) { via3d_close(c); return 0; }

    /* --- clip ------------------------------------------------------------- */
    mark("clip");
    open_block(c, 0x0001u);
    sub(c, SubA_HClipTB, (0u << 12) | 512u);
    sub(c, SubA_HClipLR, (0u << 12) | 512u);
    report(c, "after clip");
    if (stage <= 3) { via3d_close(c); return 0; }

    /* --- vertex block without any vertex data ----------------------------- */
    /* This is the interesting boundary: a CmdVdata block is open, two control
     * words are in, but the vertex processor has received no vertex. If the
     * engine goes busy simply because a block is open, the fault is in the
     * opening, not in the geometry. */
    const uint32_t acmd = (1u << 14) | (1u << 13) | (1u << 11);
    mark("vdata-header");
    open_block(c, 0x0000u);                          /* HC_ParaType_CmdVdata */
    sub(c, 0x00ECu, acmd);
    sub(c, 0x00EEu, 2u << 16);
    report(c, "after control words");
    if (stage <= 4) { via3d_close(c); return 0; }

    /* --- one vertex, no fire ---------------------------------------------- */
    mark("one-vertex");
    flt(c, 64.0f); flt(c, 64.0f); flt(c, 0.05f);
    usleep(2000);
    report(c, "after one vertex");
    if (stage <= 5) { via3d_close(c); return 0; }

    /* --- one fire --------------------------------------------------------- */
    /* HPMType_Point with a single vertex: the smallest thing that can plausibly
     * fire. If the engine completes here, the command path works and only the
     * triangle state is wrong. If it stays busy, the fire mechanism itself is
     * not being reached and the geometry is irrelevant. */
    const uint32_t fire_point = HPMType_Point | HPLEND | HPMValidN | HE3Fire;
    mark("FIRE-point");
    sub(c, 0x00EEu, fire_point);

    /* Poll with a short bound: 2 s is far longer than any legitimate draw on
     * this hardware, and short enough that a wedged engine is reported rather
     * than waited on. */
    int spins = 0;
    uint32_t s = 0;
    for (spins = 0; spins < 200000; ++spins) {
        s = rd(c, W3D + R3D_STATUS);
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("  after FIRE-point          status=0x%08x  spins=%d  -> %s\n",
           s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");
    if (stage <= 6) {
        int busy = status_busy(s);
        via3d_close(c);
        if (busy) { printf("RESULT 3D-BUSY do-not-touch\n"); return 1; }
        printf("RESULT IDLE fire-mechanism-works\n");
        return 0;
    }

    if (s & 1u) { printf("RESULT 3D-BUSY after point fire, stopping\n"); via3d_close(c); return 1; }

    /* --- full triangle ---------------------------------------------------- */
    mark("FIRE-triangle");
    open_block(c, 0x0001u);
    sub(c, SubA_HEnable, HenCW | HenAW);
    open_block(c, 0x0000u);
    sub(c, 0x00ECu, acmd);
    sub(c, 0x00EEu, 2u << 16);
    flt(c, 64.0f);  flt(c, 64.0f);  flt(c, 0.05f);
    flt(c, 192.0f); flt(c, 64.0f);  flt(c, 0.05f);
    flt(c, 64.0f);  flt(c, 192.0f); flt(c, 0.05f);
    const uint32_t fire_tri = HPMType_Tri | HPLEND | HPMValidN | HE3Fire;
    sub(c, 0x00EEu, fire_tri);

    for (spins = 0; spins < 200000; ++spins) {
        s = rd(c, W3D + R3D_STATUS);
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("  after FIRE-triangle       status=0x%08x  spins=%d  -> %s\n",
           s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");
    if (stage <= 7) {
        int busy = status_busy(s);
        via3d_close(c);
        if (busy) { printf("RESULT 3D-BUSY do-not-touch\n"); return 1; }
        printf("RESULT IDLE triangle-works\n");
        return 0;
    }

    via3d_close(c);
    printf("RESULT done\n");
    return 0;
}
