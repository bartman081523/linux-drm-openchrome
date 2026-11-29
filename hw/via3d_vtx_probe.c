/* via3d_vtx_probe.c — does the engine need to be TOLD how many vertices come?
 *
 * THE FINDING THAT MOTIVATES THIS
 * ===============================
 * Measured on e5010, stage by stage with a status read after each:
 *
 *   after init                0x0f000000   3D=idle  vp=idle
 *   after dest                0x0f000000   3D=idle  vp=idle
 *   after drawing state       0x0f000000   3D=idle  vp=idle
 *   after clip                0x0f000000   3D=idle  vp=idle
 *   after control words       0x0f004021   3D=BUSY  vp=BUSY   <- block open, no vertex
 *   after one vertex          0x0f000021   3D=BUSY  vp=BUSY
 *   after FIRE-point          0x0f000021   STILL BUSY after 200000 spins
 *
 * Two conclusions, both earned rather than assumed:
 *
 *   1. The vertex block is NOT the problem. Previously I blamed its shape; it is
 *      byte-identical to the DDX and the BUSY appears before any vertex exists.
 *
 *   2. The fire word does not close whatever the block opened. A single point
 *      primitive - the smallest thing that can possibly fire - leaves the vertex
 *      processor waiting. So the engine is not being told that the vertex list
 *      is complete.
 *
 * THE HYPOTHESIS
 * ==============
 * HParaType 00h in the manual says CR "would also generate the PLEND (Primitive
 * List End) signal whenever the entire listed vertexes are finished (according
 * to HVTXnum)". HVTXnum lives at sub-address 24h of HParaType 04h.
 *
 * Neither the DDX nor any code in this repo ever writes it. The DDX does not
 * need to on the chips it was written for; this is a different chip. If CR is
 * counting vertices against a register that was never set, it waits forever and
 * reports exactly the BUSY bit we see.
 *
 * WHY VARIANTS AND A HARD STOP
 * ============================
 * Every attempt that leaves the engine busy costs a reboot, so one invocation
 * tries the cheapest plausible fix first and stops the instant the engine does
 * not return to idle. Nothing is retried after a BUSY, because a busy 3D block
 * holds the command regulator and every further access becomes a hazard.
 *
 *   sudo ./via3d_vtx_probe 1   HVTXnum=1, HPMType=Point,   1 vertex
 *   sudo ./via3d_vtx_probe 2   HVTXnum=3, HPMType=Tri,     3 vertices
 *   sudo ./via3d_vtx_probe 3   HVTXnum=2, HPMType=Rct,     2 vertices
 *   sudo ./via3d_vtx_probe 4   no HVTXnum (control - expected busy)
 *   sudo ./via3d_vtx_probe 5   open ParaType 00h and write NOTHING
 *   sudo ./via3d_vtx_probe 6   manual grammar: bare vertices, no control words
 *   sudo ./via3d_vtx_probe 7   variant 6 plus HVTXnum=3
 *
 * ORDER OF TRIAL. Run 5 first: it is the only variant that ends with the engine
 * either idle (block open is harmless, so the control words are the suspect) or
 * busy (opening the block alone is enough, so no fire word can help). Its answer
 * decides whether 1-4 are worth a reboot each. Then 6, which tests the manual's
 * grammar literally - it costs one reboot and settles whether 0xEC/0xEE belong
 * in this block on this chip at all.
 *
 * Exit: 0 idle, 1 busy (reboot needed), 2 no device, 3 already busy.
 */

#define _GNU_SOURCE
#include "via3d.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define W3D        0x400u
#define R3D_STATUS 0x000u

#define SubA_HEnable    0x0000u
#define SubA_HClipTB    0x0070u
#define SubA_HClipLR    0x0071u
#define SubA_HDBBasL    0x0040u
#define SubA_HDBBasH    0x0041u
#define SubA_HDBFM      0x0042u
#define SubA_HFBBMSKL   0x0043u
#define SubA_HROP       0x0044u
#define SubA_HSolidCL   0x007Au
#define SubA_HPixGC     0x007Bu

/* HParaType 04h, sub-address 24h: vertex count for the current list. */
#define SubA_HVTXNum    0x0024u

#define HPLEND      0x00000100u
#define HPMValidN   0x00000200u
#define HE3Fire     0x00100000u
#define HPMType_Point  0x00000000u
#define HPMType_Tri    0x00020000u
#define HPMType_Rect   0x00040000u    /* HPMType = 0100 = Rectangle, 2 vertices */

#define HC_HenCW_MASK 0x00010000u
#define HC_HenAW_MASK 0x00000400u

static via3d_ctx *g;

/* Every risky step names itself on disk, with fsync, BEFORE the write. If the
 * machine dies, the last line in /var/log/via3d-vtx.log names the write that
 * killed it. */
static void mark(const char *what) {
    FILE *f = fopen("/var/log/via3d-vtx.log", "a");
    if (!f) return;
    fprintf(f, "%s\n", what);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

static void rdmark(const char *what, uint32_t st) {
    FILE *f = fopen("/var/log/via3d-vtx.log", "a");
    if (!f) return;
    fprintf(f, "  %-22s status=0x%08x\n", what, st);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

static uint32_t st(void) { return via3d_read32(g, W3D + R3D_STATUS); }

static void open_block(uint32_t para) { via3d_write32(g, 0x43Cu, para << 16); }
static void sub(uint32_t a, uint32_t v) {
    via3d_write32(g, 0x440u, (a << 24) | (v & 0x00FFFFFFu));
}
static void flt(float f) {
    uint32_t b;
    memcpy(&b, &f, sizeof(b));
    via3d_write32(g, 0x440u, b);
}

static int report(const char *what) {
    uint32_t s = st();
    printf("  %-24s status=0x%08x  3D=%s vp=%s\n", what, s,
           (s & 1u) ? "BUSY" : "idle", (s & 32u) ? "BUSY" : "idle");
    rdmark(what, s);
    return (s & 1u) != 0;
}

/* The shared prefix: init, destination, drawing state, enable, clip.
 * Proven harmless by via3d_fire_probe stages 0-3: the engine stays idle. */
static int preamble(void) {
    if (via3d_init_stage(g, 1) != VIA3D_OK) return 0;
    if (via3d_init_stage(g, 2) != VIA3D_OK) return 0;
    if (via3d_init_stage(g, 3) != VIA3D_OK) return 0;
    if (via3d_init_stage(g, 4) != VIA3D_OK) return 0;
    if (via3d_init_stage(g, 5) != VIA3D_OK) return 0;
    if (via3d_init_stage(g, 6) != VIA3D_OK) return 0;
    if (via3d_init_stage(g, 7) != VIA3D_OK) return 0;
    if (via3d_init_stage(g, 8) != VIA3D_OK) return 0;
    report("after init");

    open_block(0x0001u);
    sub(SubA_HDBBasL, 0x000000u);
    sub(SubA_HDBBasH, 0x00u);
    sub(SubA_HDBFM, 0x00090000u | 1024u);
    report("after dest");
    if (st() & 1u) return 0;

    open_block(0x0001u);
    sub(SubA_HROP, 0x00000CFFu);
    sub(SubA_HFBBMSKL, 0x00FFFFFFu);
    sub(SubA_HSolidCL, 0x00FF0000u);
    sub(SubA_HPixGC, 0x000000FFu);
    report("after drawing state");
    if (st() & 1u) return 0;

    open_block(0x0001u);
    sub(SubA_HEnable, HC_HenCW_MASK | HC_HenAW_MASK);
    report("after enable");
    if (st() & 1u) return 0;

    open_block(0x0001u);
    sub(SubA_HClipTB, (0u << 12) | 512u);
    sub(SubA_HClipLR, (0u << 12) | 512u);
    report("after clip");
    return !(st() & 1u);
}

int main(int argc, char **argv) {
    int variant = argc > 1 ? atoi(argv[1]) : 1;

    int err = 0;
    g = via3d_open(&err);
    if (!g) { printf("RESULT no-device err=%d\n", err); return err == VIA3D_ERR_BUSY ? 3 : 2; }

    printf("=== variant %d ===\n", variant);
    printf("engine before: 0x%08x\n\n", st());

    mark("--- begin ---");
    if (!preamble()) {
        printf("RESULT preamble-left-engine-busy\n");
        via3d_close(g);
        return 1;
    }

    /* ---- new hypotheses, cheapest first ---------------------------------- */
    /* Variants 5-7 attack the other reading of the manual, which says for
     * HParaType 00h: "There is no sub-address in this ParaType". The DDX puts
     * sub-addressed control words 0xEC/0xEE into that block - which contradicts
     * the manual, and the DDX was written for older chips than this one.
     *
     * Variant 5 is the cheapest possible probe: open the block and write
     * nothing at all. If the engine is already busy with just a header and no
     * payload, then "block open means busy" is the engine's normal state and the
     * fire word is what fails to close it. If it stays idle, the block itself is
     * harmless and the control words are the suspect. */
    if (variant == 5) {
        mark("open-bare-cmdvdata");
        open_block(0x0000u);
        usleep(2000);
        int busy = report("after bare block open");
        via3d_close(g);
        printf("RESULT %s\n", busy ? "3D-BUSY block-open-sets-busy"
                                   : "IDLE block-open-is-harmless");
        return busy ? 1 : 0;
    }

    /* Variant 6: the manual's grammar taken literally - open ParaType 00h, then
     * stream bare vertex words with NO sub-address bytes, and let CR fire by
     * itself ("CR would generate fire signal automatically whenever all the
     * vertices of a primitive are ready"). No 0xEC, no 0xEE, no fire word. */
    if (variant == 6 || variant == 7) {
        if (variant == 7) {
            mark("vtxnum-for-bare");
            open_block(0x0004u);
            sub(SubA_HVTXNum, 3);
            report("after HVTXnum=3");
            if (st() & 1u) { printf("RESULT busy-after-vtxnum\n"); via3d_close(g); return 1; }
        }
        mark("bare-vertices");
        open_block(0x0000u);
        /* One triangle, bare floats, no control words. */
        flt(64.0f);  flt(64.0f);  flt(0.05f);
        flt(192.0f); flt(64.0f);  flt(0.05f);
        flt(64.0f);  flt(160.0f); flt(0.05f);

        int spins2 = 0;
        uint32_t s2 = 0;
        for (spins2 = 0; spins2 < 400000; ++spins2) {
            s2 = st();
            if (!(s2 & 1u)) break;
            if ((spins2 % 5000) == 0) usleep(50);
        }
        printf("  after bare triangle    status=0x%08x  spins=%d  -> %s\n",
               s2, spins2, (s2 & 1u) ? "STILL BUSY" : "IDLE");
        rdmark("after bare triangle", s2);
        via3d_close(g);
        if (s2 & 1u) { printf("RESULT 3D-BUSY do-not-touch\n"); return 1; }
        printf("RESULT IDLE variant-%d-bare-fires\n", variant);
        return 0;
    }

    /* ---- the new part: tell CR how many vertices the list holds ---------- */
    /* Variant 4 deliberately skips this, as the control. If variant 4 stays busy
     * and the others fire, HVTXnum is the missing piece and the finding is
     * attributable rather than guessed. */
    uint32_t nverts = 1, pmtype = HPMType_Point;
    if (variant == 2) { nverts = 3; pmtype = HPMType_Tri; }
    if (variant == 3) { nverts = 2; pmtype = HPMType_Rect; }

    if (variant != 4) {
        mark("vtxnum");
        open_block(0x0004u);                 /* HParaType 04h */
        sub(SubA_HVTXNum, nverts);
        printf("  wrote HVTXnum=%u via para 0x04 sub 0x24\n", nverts);
        report("after HVTXnum");
        if (st() & 1u) { printf("RESULT busy-after-vtxnum\n"); via3d_close(g); return 1; }
    } else {
        printf("  control: HVTXnum deliberately NOT written\n");
    }

    /* ---- vertex block ---------------------------------------------------- */
    const uint32_t acmd = (1u << 14) | (1u << 13) | (1u << 11);
    mark("vdata-header");
    open_block(0x0000u);
    sub(0x00ECu, acmd);
    sub(0x00EEu, 2u << 16);
    report("after control words");

    /* Vertices. Floats go unmasked, which is what the port needs. */
    mark("vertices");
    if (variant == 3) {
        /* Rectangle: two opposite corners. */
        flt(64.0f);  flt(64.0f);  flt(0.05f);
        flt(192.0f); flt(160.0f); flt(0.05f);
    } else if (variant == 2) {
        flt(64.0f);  flt(64.0f);  flt(0.05f);
        flt(192.0f); flt(64.0f);  flt(0.05f);
        flt(64.0f);  flt(160.0f); flt(0.05f);
    } else {
        flt(64.0f);  flt(64.0f);  flt(0.05f);
    }
    usleep(2000);
    report("after vertices");

    /* ---- fire ------------------------------------------------------------ */
    const uint32_t fire = pmtype | HPLEND | HPMValidN | HE3Fire;
    mark("FIRE");
    printf("  fire word = 0x%06x (pmtype 0x%05x)\n", fire, pmtype);
    sub(0x00EEu, fire);
    sub(0x00EEu, fire);          /* the DDX sends it twice */

    int spins = 0;
    uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("  after FIRE               status=0x%08x  spins=%d  -> %s\n",
           s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");
    rdmark("after FIRE", s);

    via3d_close(g);
    if (s & 1u) { printf("RESULT 3D-BUSY do-not-touch\n"); return 1; }
    printf("RESULT IDLE variant-%d-fired\n", variant);
    return 0;
}
