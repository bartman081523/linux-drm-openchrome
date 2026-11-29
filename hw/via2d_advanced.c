/* via2d_advanced.c — the 2D engine's unused capabilities, measured.
 *
 * WHY HERE AND NOT 3D
 * ===================
 * The 3D block is a documented negative result (docs/3D-NEGATIVE-RESULT.md):
 * thirty trials, every one idle with nothing written, every variable swept. The
 * 2D block is the opposite - it is proven at 3.23 GiB/s with pixel-exact
 * verification. So this is where the hardware can still be pushed.
 *
 * The DDX in this repo uses exactly two 2D commands: a solid fill at ROP 0xF0
 * and a copy at ROP 0xCC. Everything else the engine advertises is unexercised
 * on this silicon: line drawing, alpha blending, a clipping window, an 8x8
 * colour pattern, and rotation. Each one, if it works, is work the CPU no longer
 * has to do.
 *
 * METHOD
 * ======
 * Every feature is proven by pixels, not by an ioctl return. A feature counts
 * only if the framebuffer shows exactly the expected result. Where the expected
 * result is not obvious (rotation direction, blend arithmetic) the program
 * reports what it observed instead of asserting, because a wrong assertion
 * teaches nothing.
 *
 * SAFETY
 * ======
 * Only registers below 0x400 are written, and via2d_write32 refuses anything at
 * or above it. The 0x034 register is deliberately NOT used for scaling: on this
 * chip it is an alias of DSTBASE, which the working fill path depends on, and
 * breaking a proven path to test an unproven one is a bad trade.
 *
 *   gcc -O2 -Wall via2d_advanced.c via2d.c -o via2d_advanced
 *   sudo ./via2d_advanced
 */

#define _GNU_SOURCE
#include "via2d.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <drm/drm.h>

#define R_GECMD      0x000
#define R_GEMODE     0x004
#define R_SRCPOS     0x008
#define R_DSTPOS     0x00C
#define R_DIMENSION  0x010
#define R_FGCOLOR    0x018
#define R_BGCOLOR    0x01C
#define R_CLIPTL     0x020
#define R_CLIPBR     0x024
#define R_KEYCONTROL 0x02C
#define R_SRCBASE    0x030
#define R_DSTBASE    0x034
#define R_PITCH      0x038
#define R_COLORPAT   0x100        /* 64 dwords, 0x100..0x1FF */

#define GEC_BLT        0x00000001u
#define GEC_LINE       0x00000005u
#define GEC_ALPHA      0x00000003u
#define GEC_ROT        0x00000008u
#define GEC_FIXCOLOR   0x00002000u
#define GEC_CLIP_EN    0x00001000u
#define GEC_PAT_REG    0x00000800u
#define GEC_PAT_MONO   0x00000200u
#define PITCH_EN      0x80000000u

#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21
struct drm_via_gem_alloc {
    uint32_t alignment; uint32_t pad; uint64_t size;
    uint32_t domain; uint32_t handle; uint64_t offset;
};
struct drm_via_gem_mmap { uint32_t handle; uint32_t pad; uint64_t offset; };
#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP  DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP,  struct drm_via_gem_mmap)

static via2d_ctx *g;
static int g_ok, g_bad;

static void say(int cond, const char *name, const char *detail) {
    if (cond) { printf("  ok   %-38s %s\n", name, detail); ++g_ok; }
    else      { printf("  FAIL %-38s %s\n", name, detail); ++g_bad; }
}
static void info(const char *name, const char *detail) {
    printf("       %-38s %s\n", name, detail);
}

typedef struct { int fd; uint32_t handle; uint64_t size; uint32_t off; uint8_t *buf; } vbuf;

static int alloc_vram(vbuf *b, uint64_t size) {
    memset(b, 0, sizeof(*b));
    b->fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (b->fd < 0) return -1;
    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = size; al.alignment = 4096; al.domain = 2;
    if (ioctl(b->fd, IOCTL_ALLOC, &al)) return -2;
    struct drm_via_gem_mmap mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = al.handle;
    if (ioctl(b->fd, IOCTL_MMAP, &mm)) return -3;
    b->buf = mmap(NULL, (size_t)al.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                  b->fd, (off_t)mm.offset);
    if (b->buf == MAP_FAILED) return -4;
    b->handle = al.handle; b->size = al.size; b->off = (uint32_t)al.offset;
    return 0;
}

static uint32_t px(const vbuf *v, uint32_t pitch, int x, int y) {
    return *(const uint32_t *)(v->buf + (size_t)y * pitch + (size_t)x * 4u);
}

/* ---- 1. the proven baseline: solid fill -------------------------------- */
static void t_fill(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 1. baseline solid fill (proves the harness) ===\n");
    const uint32_t C = 0x00123456u;
    memset(v->buf, 0, (size_t)pitch * 64u);
    __sync_synchronize();
    int rc = via2d_fill(g, v->off, pitch, 0, 0, W, 64, C);
    long n = 0;
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < W; ++x)
            if ((px(v, pitch, x, y) & 0xFFFFFFu) == C) ++n;
    char d[128];
    snprintf(d, sizeof(d), "rc=%d %ld/%d px", rc, n, W * 64);
    say(rc == 0 && n == (long)W * 64, "fill 512x64", d);
}

/* ---- 2. clipping window ------------------------------------------------ */
static void t_clip(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 2. clipping window (CLIPTL 0x020 / CLIPBR 0x024) ===\n");
    /* Fill a rectangle far larger than the clip box. If clipping works, only the
     * box is painted; the rest of the buffer stays zero. */
    const uint32_t C = 0x0000FF00u;
    const int CL = 100, CT = 20, CR = 200, CB = 60;

    memset(v->buf, 0, (size_t)pitch * 128u);
    __sync_synchronize();

    via2d_write32(g, R_KEYCONTROL, 0);
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_DSTBASE, v->off >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
    via2d_write32(g, R_CLIPTL, ((uint32_t)CT << 16) | (uint32_t)CL);
    via2d_write32(g, R_CLIPBR, ((uint32_t)CB << 16) | (uint32_t)CR);
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_DIMENSION, ((uint32_t)128u - 1u) << 16 | ((uint32_t)W - 1u));
    via2d_write32(g, R_FGCOLOR, C);
    via2d_write32(g, R_GECMD, GEC_BLT | GEC_FIXCOLOR | GEC_CLIP_EN | (0xF0u << 24));
    int rc = via2d_sync(g);

    long inside = 0, outside = 0;
    for (int y = 0; y < 128; ++y)
        for (int x = 0; x < W; ++x) {
            int in = (x >= CL && x < CR && y >= CT && y < CB);
            uint32_t p = px(v, pitch, x, y) & 0xFFFFFFu;
            if (in && p == C) ++inside;
            if (!in && p == C) ++outside;
        }
    long want = (long)(CR - CL) * (CB - CT);
    char d[160];
    snprintf(d, sizeof(d), "rc=%d inside=%ld/%ld outside=%ld", rc, inside, want, outside);
    say(rc == 0 && inside == want && outside == 0, "clip box respected", d);
}

/* ---- 3. alpha blending ------------------------------------------------- */
static void t_alpha(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 3. alpha blend (GECMD type 0x03) ===\n");
    /* Destination preset to mid grey via the proven fill. Then a blend of a
     * solid colour. Without blending the result is the source colour; with it,
     * something between. Report the observed value rather than assert an
     * arithmetic that may differ from this silicon. */
    const uint32_t DST = 0x00808080u;
    const uint32_t SRC = 0x00FF0000u;

    memset(v->buf, 0, (size_t)pitch * 64u);
    __sync_synchronize();
    via2d_fill(g, v->off, pitch, 0, 0, W, 64, DST);
    uint32_t base = px(v, pitch, 16, 16);
    info("destination before blend", "see next line");
    char d[160];
    snprintf(d, sizeof(d), "0x%08x", base);

    via2d_write32(g, R_KEYCONTROL, 0);
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_DSTBASE, v->off >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_DIMENSION, (32u << 16) | ((uint32_t)W - 1u));
    via2d_write32(g, R_FGCOLOR, SRC);
    via2d_write32(g, R_GECMD, GEC_ALPHA | GEC_FIXCOLOR | (0xF0u << 24));
    int rc = via2d_sync(g);

    uint32_t after = px(v, pitch, 16, 16);
    char dd[200];
    snprintf(dd, sizeof(dd), "rc=%d base=0x%08x after=0x%08x", rc, base, after);
    info("blend result", dd);

    if (!rc && after != base && after != SRC) say(1, "alpha blend", "result is a mix - blending works");
    else if (!rc && after == SRC)             say(0, "alpha blend", "opaque overwrite - blend ignored");
    else                                       say(0, "alpha blend", "engine did not finish");
}

/* ---- 4. colour pattern ------------------------------------------------ */
static void t_pattern(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 4. 8x8 colour pattern (COLORPAT 0x100..0x1FF) ===\n");
    /* Load a two-colour checkerboard into the 64-dword pattern RAM and fill with
     * PAT_REG instead of FIXCOLOR. If the pattern is used, alternate pixels in
     * both axes carry alternating colours and nothing is flat. */
    const uint32_t A = 0x00FF0000u, B = 0x000000FFu;

    memset(v->buf, 0, (size_t)pitch * 64u);
    __sync_synchronize();

    for (int i = 0; i < 64; ++i)
        via2d_write32(g, R_COLORPAT + (uint32_t)i * 4u, ((i & 7) ^ (i >> 3)) & 1 ? A : B);

    via2d_write32(g, R_KEYCONTROL, 0);
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_DSTBASE, v->off >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_DIMENSION, (31u << 16) | ((uint32_t)W - 1u));
    /* Pattern from registers, no source read: pattern + destination ROP. */
    via2d_write32(g, R_GECMD, GEC_BLT | GEC_PAT_REG | (0xF0u << 24));
    int rc = via2d_sync(g);

    long nA = 0, nB = 0, nOther = 0;
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < W; ++x) {
            uint32_t p = px(v, pitch, x, y) & 0xFFFFFFu;
            if (p == A) ++nA; else if (p == B) ++nB; else ++nOther;
        }
    char d[200];
    snprintf(d, sizeof(d), "rc=%d A=%ld B=%ld other=%ld", rc, nA, nB, nOther);
    info("pattern fill", d);
    say(rc == 0 && nA > 0 && nB > 0 && nOther == 0, "colour pattern applied",
        nA > 0 && nB > 0 ? "both colours present" : "pattern ignored");
}

/* ---- 5. line drawing -------------------------------------------------- */
static void t_line(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 5. line drawing (GECMD type 0x05) ===\n");
    /* A diagonal line from (10,10) to (200,200). The engine's line command takes
     * the endpoints in DSTPOS and DIMENSION on this family. Verify that pixels
     * lie on the diagonal and that the buffer is not simply filled. */
    const uint32_t C = 0x00FFFF00u;

    memset(v->buf, 0, (size_t)pitch * 256u);
    __sync_synchronize();

    via2d_write32(g, R_KEYCONTROL, 0);
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_DSTBASE, v->off >> 3);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16));
    via2d_write32(g, R_DSTPOS, (10u << 16) | 10u);
    via2d_write32(g, R_DIMENSION, (200u << 16) | 200u);
    via2d_write32(g, R_FGCOLOR, C);
    via2d_write32(g, R_GECMD, GEC_LINE | (0xF0u << 24));
    int rc = via2d_sync(g);

    long total = 0, ondiag = 0;
    int maxerr = 0;
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < W; ++x)
            if ((px(v, pitch, x, y) & 0xFFFFFFu) == C) {
                ++total;
                int err = x - y;                       /* diagonal x == y */
                if (err < 0) err = -err;
                if (err <= 2) ++ondiag;
                if (err > maxerr) maxerr = err;
            }
    char d[200];
    snprintf(d, sizeof(d), "rc=%d pixels=%ld on-diagonal=%ld maxerr=%d",
             rc, total, ondiag, maxerr);
    info("line result", d);
    if (rc == 0 && total == 0)  say(0, "line drawing", "nothing drawn");
    else if (rc == 0 && ondiag > total / 2) say(1, "line drawing", "pixels follow the diagonal");
    else if (rc == 0)            say(0, "line drawing", "pixels drawn but not on the diagonal");
    else                         say(0, "line drawing", "engine did not finish");
}

/* ---- 6. rotation ------------------------------------------------------ */
static void t_rotate(const vbuf *v, uint32_t pitch, int W) {
    printf("\n=== 6. rotate command (GECMD type 0x08/0x09) ===\n");
    /* Fill a wide, short block, then rotate 90 degrees into a second region. A
     * successful rotation turns a 128x16 block into a 16x128 block, which is
     * unmistakable in a bounding-box scan. */
    const uint32_t C = 0x00FF00FFu;
    const int BW = 128, BH = 16;

    memset(v->buf, 0, (size_t)pitch * 256u);
    __sync_synchronize();

    via2d_fill(g, v->off, pitch, 0, 0, BW, BH, C);
    uint32_t src_off = v->off;
    uint32_t dst_off = v->off + pitch * 32u;      /* row 32 downward */

    via2d_write32(g, R_KEYCONTROL, 0);
    via2d_write32(g, R_GEMODE, 0x00000300u);
    via2d_write32(g, R_SRCBASE, src_off >> 3);
    via2d_write32(g, R_SRCPOS, 0);
    via2d_write32(g, R_DSTBASE, dst_off >> 3);
    via2d_write32(g, R_DSTPOS, 0);
    via2d_write32(g, R_PITCH, PITCH_EN | ((pitch >> 3) << 16) | ((pitch >> 3) & 0x7FFu));
    via2d_write32(g, R_DIMENSION, ((uint32_t)BH - 1u) << 16 | ((uint32_t)BW - 1u));
    via2d_write32(g, R_GECMD, GEC_ROT | (0xCCu << 24));
    int rc = via2d_sync(g);

    /* Bounding box of the colour in the destination region. */
    int x0 = 9999, y0 = 9999, x1 = -1, y1 = -1;
    for (int y = 32; y < 200; ++y)
        for (int x = 0; x < W; ++x)
            if ((px(v, pitch, x, y) & 0xFFFFFFu) == C) {
                if (x < x0) x0 = x; if (y < y0) y0 = y;
                if (x > x1) x1 = x; if (y > y1) y1 = y;
            }
    char d[220];
    if (x1 < 0) snprintf(d, sizeof(d), "rc=%d nothing copied", rc);
    else snprintf(d, sizeof(d), "rc=%d box %dx%d at (%d,%d)-(%d,%d)",
                  rc, x1 - x0 + 1, y1 - y0 + 1, x0, y0 - 32, x1, y1 - 32);
    info("rotate result", d);

    if (rc != 0)                   say(0, "rotate", "engine did not finish");
    else if (x1 < 0)               say(0, "rotate", "nothing copied");
    else if (y1 - y0 + 1 > x1 - x0 + 1) say(1, "rotate 90", "tall and narrow - rotated");
    else                           say(0, "rotate 90", "wide and short - copied unrotated");
}

int main(void) {
    int err = 0;
    g = via2d_open(&err);
    if (!g) { printf("RESULT no-engine err=%d (needs root)\n", err); return 78; }

    printf("engine status: 0x%08x\n", via2d_read32(g, 0x400));

    const int W = 512;
    const uint32_t pitch = (uint32_t)W * 4u;

    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 78; }
    printf("buffer %.1f MiB at vram 0x%x, %d px wide, pitch %u\n",
           (double)v.size / 1048576.0, v.off, W, pitch);

    t_fill(&v, pitch, W);
    t_clip(&v, pitch, W);
    t_alpha(&v, pitch, W);
    t_pattern(&v, pitch, W);
    t_line(&v, pitch, W);
    t_rotate(&v, pitch, W);

    printf("\nwrites refused past 0x400: %lu\n", via2d_refused_3d(g));
    printf("engine status: 0x%08x\n", via2d_read32(g, 0x400));
    printf("\nTOTAL ok=%d FAIL=%d\n", g_ok, g_bad);

    via2d_close(g);
    return g_bad ? 1 : 0;
}
