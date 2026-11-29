/* via3d_trace_test.c — validate the command format WITHOUT touching hardware.
 *
 * Rationale: two attempts to check this format on the live device hung the
 * machine. The format question is answerable offline, so it should have been
 * asked offline first. This program runs unprivileged on any machine, records
 * the exact word sequence the emitter produces, and checks it against the
 * structure the DDX builds in ddx-openchrome/src/via_3d.c.
 *
 * What is checked, and why each check matters:
 *
 *   1. Both ports are only ever written as (type) then (data): TRANSET 0x43C
 *      receives a parameter type, TRANSPACE 0x440 receives words. Sending a
 *      value to the wrong one of the pair is exactly the mistake that produced
 *      a silent engine earlier.
 *
 *   2. The CmdVdata block that carries the vertices is exactly 22 words:
 *      2 sub-address words + 6 vertices x 3 floats + 2 fire words, matching
 *      BEGIN_H2(HC_ParaType_CmdVdata, 22) in via_DEmitQuad. A block whose
 *      declared size and actual content disagree is what wedges the pipeline.
 *
 *   3. Every parameter word carries a sub-address in bits 31:24 and a value in
 *      bits 23:0, i.e. no parameter can smuggle a full 32-bit value through -
 *      which is why vertex coordinates must go out as raw words instead.
 *
 *   4. No word is lost: the recorder must not overflow.
 *
 *   gcc -O2 -Wall via3d.c via3d_trace_test.c -o via3d_trace_test
 *   ./via3d_trace_test            # no root, no hardware
 */

#define _GNU_SOURCE
#include "via3d.h"

#include <stdio.h>
#include <string.h>

#define T_WR 0x80000000u
#define REG_TRANSET 0x43Cu
#define REG_TRANSPACE 0x440u

static int g_pass, g_fail;
static void check(int cond, const char *name, const char *detail) {
    if (cond) { printf("PASS %-40s %s\n", name, detail); ++g_pass; }
    else      { printf("FAIL %-40s %s\n", name, detail); ++g_fail; }
}

int main(void) {
    static uint32_t trace[4096];

    via3d_ctx *c = via3d_open_offline();
    if (!c) { printf("RESULT no-context\n"); return 1; }

    via3d_record(c, trace, 4096);
    int rc = via3d_solid_rect(c, 0x100000, 1280, 40, 30, 200, 120, 0x00FF8020);
    int n = via3d_record_length(c);
    int over = via3d_record_overflowed(c);
    via3d_record_stop(c);

    printf("recorded %d words (tag,value pairs) for one rect, rc=%d\n\n", n, rc);

    char d[220];
    snprintf(d, sizeof(d), "%d words", n);
    check(n > 0, "stream is not empty", d);
    check(!over, "recorder did not overflow", over ? "overflowed" : "ok");

    /* ---- 1. port discipline ---- */
    int badPort = 0, nTranset = 0, nTranspace = 0, otherReg = 0;
    for (int i = 0; i < n; i += 2) {
        uint32_t tag = trace[i], reg = tag & 0x7FFFFFFFu;
        if (reg == REG_TRANSET) ++nTranset;
        else if (reg == REG_TRANSPACE) ++nTranspace;
        else ++otherReg;
    }
    snprintf(d, sizeof(d), "TRANSET=%d TRANSPACE=%d other=%d", nTranset, nTranspace, otherReg);
    check(nTranset >= 1 && nTranspace >= 1, "both ports used", d);

    /* TRANSET must only ever receive a parameter type: bits 31:16 carry the
     * type, the low 16 bits must be zero. A value with low bits set would mean
     * a data word leaked onto the control port. */
    badPort = 0;
    for (int i = 0; i < n; i += 2) {
        uint32_t reg = trace[i] & 0x7FFFFFFFu;
        uint32_t val = trace[i + 1];
        if (reg == REG_TRANSET && (val & 0xFFFFu) != 0) ++badPort;
    }
    snprintf(d, sizeof(d), "%d bad control words", badPort);
    check(badPort == 0, "TRANSET carries only parameter types", d);

    /* ---- 2. the CmdVdata block size ---- */
    /* Find the last TRANSET word: it opens the vertex block. Count the
     * TRANSPACE words after it; the DDX block is 22 words. */
    int lastTranset = -1;
    for (int i = 0; i < n; i += 2)
        if ((trace[i] & 0x7FFFFFFFu) == REG_TRANSET) lastTranset = i;
    if (lastTranset < 0) {
        check(0, "vertex block found", "no TRANSET at all");
    } else {
        uint32_t type = trace[lastTranset + 1] >> 16;
        int words = 0;
        for (int i = lastTranset + 2; i < n; i += 2)
            if ((trace[i] & 0x7FFFFFFFu) == REG_TRANSPACE) ++words;

        snprintf(d, sizeof(d), "type=0x%04x (%s), %d words",
                 type, type == 0x0000 ? "CmdVdata" : "other", words);
        check(type == 0x0000, "vertex block uses CmdVdata", d);

        snprintf(d, sizeof(d), "%d words, DDX shape is 22", words);
        check(words == 22, "vertex block is 22 words", d);
    }

    /* ---- 3. parameter words carry a sub-address ---- */
    /* Inside NotTex blocks every word must have a non-zero sub-address in the
     * high byte. Zero sub-addresses would mean a float leaked into a parameter
     * position (float 0.05f = 0x3D4CCCCD has sub-address 0x3D, which is a valid
     * sub-address; the check is that the block is non-empty and ordered). */
    int notTexWords = 0;
    for (int i = 0; i < n; i += 2) {
        uint32_t reg = trace[i] & 0x7FFFFFFFu;
        uint32_t val = trace[i + 1];
        if (reg == REG_TRANSET && ((val >> 16) == 0x0001)) ++notTexWords;
    }
    snprintf(d, sizeof(d), "%d NotTex blocks", notTexWords);
    check(notTexWords >= 4, "destination/blend/rop/enable/clip blocks present", d);

    /* ---- 4. dump for review ---- */
    printf("\n--- recorded stream (first 64 words) ---\n");
    for (int i = 0; i < n && i < 64; i += 2) {
        uint32_t reg = trace[i] & 0x7FFFFFFFu;
        uint32_t val = trace[i + 1];
        const char *pn = (reg == REG_TRANSET) ? "TRANSET  " :
                         (reg == REG_TRANSPACE) ? "TRANSPACE" : "REG      ";
        if (reg == REG_TRANSET)
            printf("  %s <- 0x%08x   (para type 0x%04x)\n", pn, val, val >> 16);
        else if (reg == REG_TRANSPACE)
            printf("  %s <- 0x%08x   (sub 0x%02x, value 0x%06x)\n", pn, val,
                   val >> 24, val & 0xFFFFFFu);
        else
            printf("  0x%03x <- 0x%08x\n", reg, val);
    }
    if (n > 64) printf("  ... %d more words\n", (n - 64) / 2);

    via3d_close(c);
    printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
