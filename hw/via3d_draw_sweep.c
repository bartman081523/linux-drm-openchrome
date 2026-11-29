/* via3d_draw_sweep.c — iterate draw state without rebooting.
 *
 * WHY THIS IS POSSIBLE NOW
 * ========================
 * Measured on e5010, X stopped, 2D block untouched:
 *
 *   vertices WITHOUT an FVF declaration   -> status 0x0f000021  VP BUSY, forever
 *   vertices WITH FVF + HVTXNum           -> status 0x0f000000  IDLE, spins=0
 *
 * The FVF declaration is the difference between a vertex processor that waits
 * forever and one that consumes the stream and returns to idle. That means the
 * draw sequence can now be varied and repeated inside a single process: whatever
 * is still missing (the triangle does not rasterise - 0 pixels so far) does not
 * wedge the engine.
 *
 * So instead of one configuration per reboot, this sweeps the remaining
 * unknowns and reports pixels for each:
 *
 *   1. primitive type      triangle / rectangle / point / line
 *   2. fire placement      inside the vertex block, or in its own NotTex block
 *   3. fire count          once or twice (the DDX sends two)
 *   4. vertex count field  HVTXnum = 3, or a value the stream does not satisfy
 *   5. clip window         full target, or a tight box around the triangle
 *   6. FVF length          3 words (x,y,w), or 6 words (x,y,w plus padding)
 *
 * THE MEASUREMENT THAT MATTERS
 * ============================
 * Every attempt scans the whole destination buffer and reports the colour
 * histogram. "0 pixels of red" alone cannot distinguish "nothing was written"
 * from "something was written in the wrong colour"; the histogram can, without
 * a second run.
 *
 * SAFETY
 * ======
 * A busy engine stops the sweep immediately - no further variant is attempted,
 * because a busy 3D block holds the command regulator. Exit 1 means the engine
 * needs a reboot; any other exit leaves it idle.
 *
 *   sudo ./via3d_draw_sweep
 */

#define _GNU_SOURCE
#include "via3d.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <drm/drm.h>

#define W3D        0x400u
#define R3D_STATUS 0x000u

#define SubA_HEnable  0x0000u
#define SubA_HDBBasL  0x0040u
#define SubA_HDBBasH  0x0041u
#define SubA_HDBFM    0x0042u
#define SubA_HFBBMSKL 0x0043u
#define SubA_HROP     0x0044u
#define SubA_HClipTB  0x0070u
#define SubA_HClipLR  0x0071u
#define SubA_HSolidCL 0x007Au
#define SubA_HPixGC   0x007Bu

#define SubA_HFVF0    0x0000u
#define SubA_HFVF1    0x0001u
#define SubA_HVTXNum  0x0024u

#define HPLEND         0x00000100u
#define HPMValidN      0x00000200u
#define HE3Fire        0x00100000u
#define HPMType_Point  0x00000000u
#define HPMType_Line   0x00010000u
#define HPMType_Tri    0x00020000u
#define HPMType_Rect   0x00040000u

#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21
struct drm_via_gem_alloc {
    uint32_t alignment; uint32_t pad; uint64_t size;
    uint32_t domain; uint32_t handle; uint64_t offset;
};
struct drm_via_gem_mmap { uint32_t handle; uint32_t pad; uint64_t offset; };
#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP  DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP,  struct drm_via_gem_mmap)

static via3d_ctx *g;
static const uint32_t COLOUR = 0x00FF0000u;

static uint32_t st(void) { return via3d_read32(g, W3D + R3D_STATUS); }

static void open_block(uint32_t para) { via3d_write32(g, 0x43Cu, para << 16); }
static void sub(uint32_t a, uint32_t v) {
    via3d_write32(g, 0x440u, (a << 24) | (v & 0x00FFFFFFu));
}
static void flt(float f) {
    uint32_t b; memcpy(&b, &f, sizeof(b));
    via3d_write32(g, 0x440u, b);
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

/* Pixels of the target colour, plus a small histogram of anything else that is
 * not black - so "wrong colour" and "nothing written" are distinguishable. */
static long scan(const vbuf *v, uint32_t pitch, int W, int H) {
    long want = 0, nonblack = 0;
    uint32_t hc[6] = {0};
    long hn[6] = {0};
    int used = 0;

    for (int y = 0; y < H; ++y) {
        const uint32_t *row = (const uint32_t *)(v->buf + (size_t)y * pitch);
        for (int x = 0; x < W; ++x) {
            uint32_t p = row[x] & 0x00FFFFFFu;
            if (p == (COLOUR & 0x00FFFFFFu)) { ++want; continue; }
            if (p == 0) continue;
            ++nonblack;
            int f = -1;
            for (int i = 0; i < used; ++i) if (hc[i] == p) { f = i; break; }
            if (f >= 0) ++hn[f];
            else if (used < 6) { hc[used] = p; hn[used] = 1; ++used; }
        }
    }

    printf("       red=%ld other-nonblack=%ld", want, nonblack);
    for (int i = 0; i < used; ++i) printf("  0x%06x:%ld", hc[i], hn[i]);
    printf("\n");
    return want;
}

typedef struct {
    const char *name;
    uint32_t pmtype;
    int fire_mode;      /* 0 none, 1 inside vdata block, 2 separate NotTex block */
    int fire_twice;
    uint32_t vtxnum;
    int tight_clip;
    int fvf_words;
} trial;

static int g_busy = 0;

static int run_trial(const vbuf *v, uint32_t pitch, int W, int H, const trial *t) {
    printf("\n  --- %s ---\n", t->name);

    memset(v->buf, 0, (size_t)v->size);
    __sync_synchronize();

    open_block(0x0001u);
    sub(SubA_HDBBasL, v->off & 0x00FFFFFFu);
    sub(SubA_HDBBasH, (v->off >> 24) & 0xFFu);
    sub(SubA_HDBFM, 0x00090000u | (pitch & 0x3FFFu));

    open_block(0x0001u);
    sub(SubA_HROP, 0x00000CFFu);
    sub(SubA_HFBBMSKL, 0x00FFFFFFu);
    sub(SubA_HSolidCL, COLOUR & 0x00FFFFFFu);
    sub(SubA_HPixGC, (COLOUR >> 24) & 0xFFu);

    open_block(0x0001u);
    sub(SubA_HEnable, 0x00010000u | 0x00000400u);

    open_block(0x0001u);
    if (t->tight_clip) {
        sub(SubA_HClipTB, (50u << 12) | 200u);
        sub(SubA_HClipLR, (50u << 12) | 220u);
    } else {
        sub(SubA_HClipTB, (0u << 12) | (uint32_t)H);
        sub(SubA_HClipLR, (0u << 12) | (uint32_t)W);
    }

    open_block(0x0004u);
    sub(SubA_HFVF0, (uint32_t)t->fvf_words & 0x3Fu);
    sub(SubA_HFVF1, 0u | (1u << 8) | (3u << 16));   /* X, Y, W */
    sub(SubA_HVTXNum, t->vtxnum);

    open_block(0x0000u);
    const float tri[9]  = { 64.f, 64.f, 0.05f, 192.f, 64.f, 0.05f, 64.f, 160.f, 0.05f };
    const float rect[6] = { 64.f, 64.f, 0.05f, 192.f, 160.f, 0.05f };
    const float pt[3]   = { 128.f, 128.f, 0.05f };
    const float ln[6]   = { 64.f, 64.f, 0.05f, 192.f, 160.f, 0.05f };

    int nv;
    if (t->pmtype == HPMType_Rect)       { nv = 2; for (int i = 0; i < 6; ++i) flt(rect[i]); }
    else if (t->pmtype == HPMType_Point) { nv = 1; for (int i = 0; i < 3; ++i) flt(pt[i]); }
    else if (t->pmtype == HPMType_Line)  { nv = 2; for (int i = 0; i < 6; ++i) flt(ln[i]); }
    else                                 { nv = 3; for (int i = 0; i < 9; ++i) flt(tri[i]); }

    if (t->fvf_words == 6) for (int i = 0; i < nv * 3; ++i) flt(0.0f);

    const uint32_t fire = t->pmtype | HPLEND | HPMValidN | HE3Fire;
    if (t->fire_mode == 1) {
        sub(0x00EEu, fire);
        if (t->fire_twice) sub(0x00EEu, fire);
    } else if (t->fire_mode == 2) {
        open_block(0x0001u);
        sub(0x00EEu, fire);
        if (t->fire_twice) sub(0x00EEu, fire);
    }

    printf("       fire=0x%06x mode=%d twice=%d vtxnum=%u clip=%s fvf=%d\n",
           fire, t->fire_mode, t->fire_twice, t->vtxnum,
           t->tight_clip ? "tight" : "full", t->fvf_words);

    int spins = 0;
    uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("       status=0x%08x spins=%d -> %s\n", s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");

    if (s & 1u) {
        printf("       BUSY - stopping, reboot needed\n");
        g_busy = 1;
        return -1;
    }

    return (int)(scan(v, pitch, W, H) > 0);
}

int main(void) {
    int err = 0;
    g = via3d_open(&err);
    if (!g) { printf("RESULT no-device err=%d\n", err); return err == VIA3D_ERR_BUSY ? 3 : 2; }

    const int W = 512, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;

    vbuf v;
    if (alloc_vram(&v, (uint64_t)pitch * H) != 0) { printf("RESULT alloc-failed\n"); return 2; }

    printf("target %dx%d pitch %u at vram 0x%x\n", W, H, pitch, v.off);
    printf("engine before: 0x%08x\n", st());

    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g, s) != VIA3D_OK) { printf("RESULT init-stage-%d\n", s); return 2; }
    if (st() & 1u) { printf("RESULT busy-after-init\n"); return 1; }

    static const trial trials[] = {
        /* name                              pmtype         fm tw vtx clip fvf */
        { "tri, fire inside, twice",         HPMType_Tri,    1, 1, 3, 0, 3 },
        { "tri, fire inside, once",          HPMType_Tri,    1, 0, 3, 0, 3 },
        { "tri, fire own NotTex block",      HPMType_Tri,    2, 1, 3, 0, 3 },
        { "tri, tight clip",                 HPMType_Tri,    1, 1, 3, 1, 3 },
        { "tri, HVTXnum=6",                  HPMType_Tri,    1, 1, 6, 0, 3 },
        { "tri, HVTXnum=1",                  HPMType_Tri,    1, 1, 1, 0, 3 },
        { "tri, FVF 6 words",                HPMType_Tri,    1, 1, 3, 0, 6 },
        { "rect, fire twice",                HPMType_Rect,   1, 1, 2, 0, 3 },
        { "point, fire twice",               HPMType_Point,  1, 1, 1, 0, 3 },
        { "line, fire twice",                HPMType_Line,   1, 1, 2, 0, 3 },
    };

    int drew = 0, n = (int)(sizeof(trials) / sizeof(trials[0]));
    for (int i = 0; i < n && !g_busy; ++i) {
        if (run_trial(&v, pitch, W, H, &trials[i]) > 0) {
            drew = 1;
            printf("\n  ==> DRAW CONFIRMED at trial %d\n", i);
            break;
        }
    }

    uint32_t fin = st();
    printf("\nengine after: 0x%08x (%s)\n", fin, (fin & 1u) ? "BUSY" : "idle");
    via3d_close(g);

    if (g_busy) { printf("RESULT 3D-BUSY reboot-needed\n"); return 1; }
    if (drew)   { printf("RESULT DREW\n"); return 0; }
    printf("RESULT all-idle-no-pixels\n");
    return 4;
}
