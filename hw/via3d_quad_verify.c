/* via3d_quad_verify.c — compare the emitted vertex block against the DDX, exactly.
 *
 * WHY THIS EXISTS
 * ===============
 * via3d_trace_test.c asserts the CmdVdata block has 22 words, but prints only
 * the first 64 recorded words, so the *content* of the vertex block was never
 * compared. That content is what decides whether the vertex processor fires or
 * waits: a wrong word inside a 22-word block still counts as 22 words.
 *
 * The reference is ddx-openchrome/src/via_3d.c:via3DEmitQuad(), the only code
 * known to drive this engine. For numTex == 0 it emits, inside
 * BEGIN_H2(HC_ParaType_CmdVdata, 22):
 *
 *     OUT_RING_SubA(0xEC, acmd)          acmd = (1<<14)|(1<<13)|(1<<11)
 *     OUT_RING_SubA(0xEE, acmd)          acmd = 2 << 16
 *     OUT_RING(x) OUT_RING(y) OUT_RING(w)   x6 vertices, raw CARD32
 *     OUT_RING_SubA(0xEE, acmd | fire)   0xEE appears TWICE here
 *     OUT_RING_SubA(0xEE, acmd | fire)
 *
 * Two details this test pins down, both of which were wrong at some point:
 *
 *   1. Vertex words use OUT_RING, which does NOT mask; parameters use
 *      OUT_RING_SubA, which masks to 24 bits. Float bit patterns regularly have
 *      a non-zero top AND a non-zero low byte, so applying the parameter mask
 *      to a vertex silently corrupts the coordinate.
 *
 *   2. The fire word is sent twice. A single fire word was shipped in an
 *      earlier revision.
 *
 * The recorder stores (tag, value) pairs where tag = T_WR | reg, so TRANSET
 * (0x43C) and TRANSPACE (0x440) are distinguishable. This test relies on that
 * rather than on guessing from value shapes.
 *
 * Runs unprivileged, touches no hardware: the context is offline.
 *
 * Build: gcc -O1 -o via3d_quad_verify via3d_quad_verify.c via3d.c -lm
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "via3d.h"

/* Mirrors of the recorder's public format. T_WR is the only tag kind the
 * emitter produces, and the register offset is OR-ed into the low 31 bits. */
#define T_WR        0x80000000u
#define REG_TRANSET   0x43Cu
#define REG_TRANSPACE 0x440u

static int g_pass, g_fail;

static void check(int cond, const char *name, const char *detail) {
    if (cond) { printf("PASS %-44s %s\n", name, detail); ++g_pass; }
    else      { printf("FAIL %-44s %s\n", name, detail); ++g_fail; }
}

static uint32_t fbits(float f) {
    uint32_t b;
    memcpy(&b, &f, sizeof(b));
    return b;
}

/* Is this pair a write to `reg`? */
static int is_reg(const uint32_t *t, int i, uint32_t reg) {
    return (t[i] & 0x7FFFFFFFu) == reg;
}

int main(void) {
    /* Corners chosen to be exactly representable as floats, so the expected
     * bit patterns raise no rounding question. */
    const int rx = 64, ry = 48, rw = 200, rh = 96;
    const uint32_t vram_offset = 0x00100000u;
    const uint32_t pitch = 1024;

    static uint32_t t[8192];
    via3d_ctx *c = via3d_open_offline();
    if (!c) { printf("RESULT no-context\n"); return 1; }

    via3d_record(c, t, (int)(sizeof(t) / sizeof(t[0])));
    int rc = via3d_solid_rect(c, vram_offset, pitch, rx, ry, rw, rh, 0x00FF8040u);
    int n = via3d_record_length(c);
    int ovf = via3d_record_overflowed(c);
    via3d_record_stop(c);
    via3d_close(c);

    printf("recorded %d words for one rect, rc=%d, overflow=%d\n\n", n, rc, ovf);

    char d[200];
    snprintf(d, sizeof(d), "rc=%d, overflow=%d", rc, ovf);
    check(rc == VIA3D_OK && !ovf, "solid_rect returns OK", d);

    /* ---- find the LAST TRANSET writing paraType 0 (CmdVdata) ------------- */
    /* 0x00000000 is unambiguous: every other TRANSET carries paraType << 16
     * with a non-zero paraType. */
    int hdr = -1;
    for (int i = 0; i + 1 < n; i += 2)
        if (is_reg(t, i, REG_TRANSET) && t[i + 1] == 0x00000000u) hdr = i;

    snprintf(d, sizeof(d), "%s", hdr >= 0 ? "present" : "MISSING");
    check(hdr >= 0, "CmdVdata header present", d);
    if (hdr < 0) { printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail); return 1; }

    /* ---- collect the following TRANSPACE words, stopping at the first
     * non-TRANSPACE write (that is where the block ends) -------------------- */
    uint32_t w[64];
    int nw = 0;
    for (int i = hdr + 2; i + 1 < n && nw < 64; i += 2) {
        if (!is_reg(t, i, REG_TRANSPACE)) break;
        w[nw++] = t[i + 1];
    }

    snprintf(d, sizeof(d), "%d words (DDX: 22)", nw);
    check(nw == 22, "vertex block length", d);
    if (nw != 22) { printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail); return 1; }

    /* ---- expected sequence, transcribed from via3DEmitQuad --------------- */
    const uint32_t acmd_ec = (1u << 14) | (1u << 13) | (1u << 11);
    const uint32_t sub_ec   = (0xECu << 24) | (acmd_ec & 0x00FFFFFFu);
    const uint32_t sub_ee   = (0xEEu << 24) | ((2u << 16) & 0x00FFFFFFu);
    const uint32_t fire     = (2u << 16) | 0x00000100u | 0x00000200u | 0x00100000u;
    const uint32_t sub_fire = (0xEEu << 24) | (fire & 0x00FFFFFFu);

    const float xl = (float)rx, xr = (float)(rx + rw);
    const float yt = (float)ry, yb = (float)(ry + rh);
    const float wf = 0.05f;

    uint32_t want[22];
    int k = 0;
    want[k++] = sub_ec;
    want[k++] = sub_ee;
    /* TL, TR, BL, BL, TR, BR — the DDX order for two triangles */
    want[k++] = fbits(xl); want[k++] = fbits(yt); want[k++] = fbits(wf);
    want[k++] = fbits(xr); want[k++] = fbits(yt); want[k++] = fbits(wf);
    want[k++] = fbits(xl); want[k++] = fbits(yb); want[k++] = fbits(wf);
    want[k++] = fbits(xl); want[k++] = fbits(yb); want[k++] = fbits(wf);
    want[k++] = fbits(xr); want[k++] = fbits(yt); want[k++] = fbits(wf);
    want[k++] = fbits(xr); want[k++] = fbits(yb); want[k++] = fbits(wf);
    want[k++] = sub_fire;
    want[k++] = sub_fire;

    /* ---- word-by-word ---------------------------------------------------- */
    int bad = 0;
    for (int i = 0; i < 22; ++i) {
        if (w[i] != want[i]) {
            ++bad;
            printf("  w[%2d] got 0x%08x  want 0x%08x  (%s)\n", i, w[i], want[i],
                   i < 2 ? "control" : (i < 20 ? "vertex" : "fire"));
        }
    }
    snprintf(d, sizeof(d), "%d of 22 differ%s", bad,
             bad ? "" : ", identical to via3DEmitQuad");
    check(bad == 0, "every word matches the DDX", d);

    /* ---- vertex words must be unmasked ---------------------------------- */
    /* A masked word would have its top byte cleared. 200.0f = 0x43480000 and
     * 104.0f = 0x42d00000 both have a non-zero top byte, so a mask error is
     * visible rather than trivially absent. */
    int masked = 0;
    for (int i = 2; i < 20; ++i)
        if ((want[i] & 0xFF000000u) != 0 && (w[i] & 0xFF000000u) == 0) ++masked;
    snprintf(d, sizeof(d), "%d vertex words lost their high byte", masked);
    check(masked == 0, "vertex data reaches the port unmasked", d);

    /* ---- exactly two fire words ----------------------------------------- */
    snprintf(d, sizeof(d), "w[20]=0x%08x w[21]=0x%08x", w[20], w[21]);
    check(w[20] == sub_fire && w[21] == sub_fire, "two identical fire words", d);

    /* ---- and no third fire word beyond the block ------------------------ */
    int extra_fire = 0;
    for (int i = hdr + 2 + 44; i + 1 < n; i += 2)
        if (is_reg(t, i, REG_TRANSPACE) && (t[i + 1] & 0x00FFFFFFu) == (fire & 0x00FFFFFFu))
            ++extra_fire;
    snprintf(d, sizeof(d), "%d extra fire words after the block", extra_fire);
    check(extra_fire == 0, "block is not over-fired", d);

    /* ---- readable dump --------------------------------------------------- */
    printf("\n--- the block as the hardware receives it ---\n");
    printf("  [ 0] SubA 0xEC  value 0x%06x   (acmd: 0x%04x)\n", want[0] & 0xFFFFFF, acmd_ec);
    printf("  [ 1] SubA 0xEE  value 0x%06x   (2 << 16)\n", want[1] & 0xFFFFFF);
    for (int i = 0; i < 6; ++i) {
        int b = 2 + i * 3;
        printf("  [%2d] vertex %d: (%g, %g) w=%g  bits 0x%08x 0x%08x 0x%08x\n",
               b, i,
               (double)*(float *)&w[b], (double)*(float *)&w[b + 1], (double)*(float *)&w[b + 2],
               w[b], w[b + 1], w[b + 2]);
    }
    printf("  [20] SubA 0xEE  value 0x%06x   (fire: 2<<16 | HPLEND | HPMValidN | HE3Fire)\n",
           want[20] & 0xFFFFFF);
    printf("  [21] SubA 0xEE  value 0x%06x   (fire again)\n", want[21] & 0xFFFFFF);

    printf("\nTOTAL PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
