/* via3d_draw_sweep3.c — validate the harness before blaming the 3D pipeline.
 *
 * WHAT IS ESTABLISHED (all measured, X stopped, 2D block untouched)
 * ================================================================
 *   vertices, no FVF declaration          -> BUSY forever
 *   vertices, FVF + HVTXNum = count       -> IDLE, spins=0, 0 pixels
 *   vertices, HVTXNum=1 but 3 sent        -> BUSY
 *   rect primitive with 2 vertices        -> BUSY
 *
 * Read together: CR reads HVTXNum and counts. With a matching count the whole
 * stream is consumed and the engine returns to idle. With a mismatch, or with
 * no declared vertex layout, the vertex processor waits forever. That is a real
 * contract, discovered by measurement, and it is not in the DDX.
 *
 * SO WHY ZERO PIXELS
 * ==================
 * The engine accepts and completes, and the destination buffer is unchanged.
 * Before blaming the rasteriser, one thing has never been checked: whether the
 * address and stride this program hands the 3D block actually name the memory
 * being scanned.
 *
 * That is testable without any 3D at all. The 2D engine is proven on this
 * machine - it writes pixels and they appear. So trial 0 fills the same VRAM
 * offset through the 2D engine and counts pixels. If that fails, the harness is
 * wrong and every 3D conclusion above is suspect. If it succeeds, the addressing
 * is right and the fault is genuinely in the 3D path.
 *
 * THE TRIALS
 * ==========
 *   0  2D fill into the same offset            harness control
 *   1  3D tri, whole-allocation scan           where does the write land, if any
 *   2  3D tri, pitch in 64-byte units          the 2D engine uses pitch >> 3;
 *                                              the 3D field may do the same
 *   3  3D tri, HDBFM format 0x00000000         is the format code wrong
 *   4  3D tri, HDBFM format ABGR8888           the other 32bpp code
 *   5  3D rect with 4 vertices, HVTXNum=4      measurement says 2 was too few
 *   6  3D tri, no clip window written          clip may be excluding everything
 *   7  2D fill again after all 3D trials       did the 3D path wedge anything
 *
 * Every trial ends with a whole-allocation dword scan, not just a 512x512
 * window, so a write that landed at the wrong address is still caught.
 *
 * SAFETY: a busy engine ends the run immediately. Exit 1 = reboot needed.
 *
 *   sudo ./via3d_draw_sweep3
 */

#define _GNU_SOURCE
#include "via3d.h"
#include "via2d.h"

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

static via3d_ctx *g3;
static via2d_ctx *g2;
static const uint32_t COLOUR = 0x00FF0000u;
static int g_busy = 0;

static uint32_t st3(void) { return via3d_read32(g3, W3D + R3D_STATUS); }

static void open_block(uint32_t para) { via3d_write32(g3, 0x43Cu, para << 16); }
static void sub(uint32_t a, uint32_t v) {
    via3d_write32(g3, 0x440u, (a << 24) | (v & 0x00FFFFFFu));
}
static void flt(float f) {
    uint32_t b; memcpy(&b, &f, sizeof(b));
    via3d_write32(g3, 0x440u, b);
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

/* Whole-allocation scan: any non-zero dword, where, with what value. This is the
 * address detector. A 512x512 window at the expected offset misses a write that
 * landed elsewhere in the same allocation; this does not. */
static long scan_all(const vbuf *v, const char *tag) {
    long changed = 0;
    uint32_t first_off = 0xFFFFFFFFu, first_val = 0;
    const uint32_t *p = (const uint32_t *)v->buf;
    size_t n = (size_t)v->size / 4u;
    for (size_t i = 0; i < n; ++i) {
        if (p[i]) {
            if (first_off == 0xFFFFFFFFu) { first_off = (uint32_t)(i * 4u); first_val = p[i]; }
            ++changed;
        }
    }
    if (changed)
        printf("       %s: %ld dwords written, first at +0x%x = 0x%08x\n",
               tag, changed, first_off, first_val);
    else
        printf("       %s: nothing written anywhere in the allocation\n", tag);
    return changed;
}

static void fill_2d(vbuf *v, uint32_t pitch, int W, int H) {
    memset(v->buf, 0, (size_t)v->size);
    __sync_synchronize();
    int rc = via2d_fill(g2, v->off, pitch, 0, 0, W, H, COLOUR);
    long red = 0;
    for (int y = 0; y < H; ++y) {
        const uint32_t *row = (const uint32_t *)(v->buf + (size_t)y * pitch);
        for (int x = 0; x < W; ++x)
            if ((row[x] & 0x00FFFFFFu) == (COLOUR & 0x00FFFFFFu)) ++red;
    }
    printf("       2D fill rc=%d, red=%ld of %d\n", rc, red, W * H);
    if (rc != VIA2D_OK || red != (long)W * H) {
        printf("       HARNESS INVALID: the 2D engine cannot address this buffer\n");
    }
}

/* ---- one 3D attempt ------------------------------------------------------ */
typedef struct {
    const char *name;
    uint32_t pmtype;
    int nverts;
    uint32_t fvf_words;
    uint32_t dbm_extra;      /* pitch field, already encoded */
    uint32_t format;
    int write_clip;
} t3;

static int run3d(const vbuf *v, uint32_t pitch, int W, int H, const t3 *t) {
    printf("\n  --- %s ---\n", t->name);
    memset(v->buf, 0, (size_t)v->size);
    __sync_synchronize();

    const float w = 1.0f;
    const uint32_t fire = t->pmtype | HPLEND | HPMValidN | HE3Fire;

    open_block(0x0001u);
    sub(SubA_HDBBasL, v->off & 0x00FFFFFFu);
    sub(SubA_HDBBasH, (v->off >> 24) & 0xFFu);
    sub(SubA_HDBFM, t->format | (t->dbm_extra & 0x3FFFu));

    open_block(0x0001u);
    sub(SubA_HROP, 0x00000CFFu);
    sub(SubA_HFBBMSKL, 0x00FFFFFFu);
    sub(SubA_HSolidCL, COLOUR & 0x00FFFFFFu);
    sub(SubA_HPixGC, (COLOUR >> 24) & 0xFFu);

    open_block(0x0001u);
    sub(SubA_HEnable, 0x00010000u | 0x00000400u);

    if (t->write_clip) {
        open_block(0x0001u);
        sub(SubA_HClipTB, (0u << 12) | (uint32_t)H);
        sub(SubA_HClipLR, (0u << 12) | (uint32_t)W);
    }

    open_block(0x0004u);
    sub(SubA_HFVF0, t->fvf_words);
    sub(SubA_HFVF1, 0u | (1u << 8) | (3u << 16));
    sub(SubA_HVTXNum, (uint32_t)t->nverts);

    open_block(0x0000u);
    if (t->pmtype == HPMType_Rect) {
        /* Four corners: TL, TR, BL, BR — a rectangle needs four, not two. */
        flt(64.f);  flt(64.f);  flt(w);
        flt(192.f); flt(64.f);  flt(w);
        flt(64.f);  flt(160.f); flt(w);
        flt(192.f); flt(160.f); flt(w);
    } else if (t->pmtype == HPMType_Point) {
        flt(128.f); flt(128.f); flt(w);
    } else {
        flt(64.f);  flt(64.f);  flt(w);
        flt(192.f); flt(64.f);  flt(w);
        flt(64.f);  flt(160.f); flt(w);
    }

    sub(0x00EEu, fire);
    sub(0x00EEu, fire);

    printf("       pmtype=0x%05x nv=%d fvf=%u dbm=0x%05x fmt=0x%05x clip=%d\n",
           t->pmtype, t->nverts, t->fvf_words, t->dbm_extra, t->format, t->write_clip);

    int spins = 0;
    uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st3();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("       status=0x%08x spins=%d -> %s\n", s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");

    if (s & 1u) { printf("       BUSY - stopping, reboot needed\n"); g_busy = 1; return -1; }

    long changed = scan_all(v, "after 3D");
    return (int)(changed > 0);
}

int main(void) {
    int e3 = 0, e2 = 0;
    g3 = via3d_open(&e3);
    if (!g3) { printf("RESULT no-3d err=%d\n", e3); return e3 == VIA3D_ERR_BUSY ? 3 : 2; }
    g2 = via2d_open(&e2);
    if (!g2) { printf("RESULT no-2d err=%d\n", e2); via3d_close(g3); return 2; }

    const int W = 512, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;          /* 2048 bytes */

    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 2; }

    printf("allocation %.1f MiB at vram 0x%x, %dx%d, pitch %u\n",
           (double)v.size / 1048576.0, v.off, W, H, pitch);
    printf("engine before: 0x%08x\n", st3());

    /* --- 0. HARNESS CONTROL: the 2D engine must reach this exact buffer --- */
    printf("\n  --- 0. harness control: 2D fill into the same offset ---\n");
    fill_2d(&v, pitch, W, H);
    printf("       (if the line above is not 262144 red, stop and fix the harness)\n");

    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g3, s) != VIA3D_OK) { printf("RESULT init-stage-%d\n", s); return 2; }
    if (st3() & 1u) { printf("RESULT busy-after-init\n"); return 1; }

    /* dbm_extra is the pitch field as the hardware would see it. The 2D engine
     * takes pitch >> 3; the 3D field is tested both ways. */
    const uint32_t p_bytes = pitch;              /* 2048 */
    const uint32_t p_shift = pitch >> 3;         /* 256  */

    static const t3 trials[] = {
        { "1. tri, pitch in bytes, ARGB8888",     HPMType_Tri,   3, 3, p_bytes, 0x00090000u, 1 },
        { "2. tri, pitch in 64-byte units",       HPMType_Tri,   3, 3, p_shift, 0x00090000u, 1 },
        { "3. tri, format field zero",            HPMType_Tri,   3, 3, p_bytes, 0x00000000u, 1 },
        { "4. tri, format ABGR8888",              HPMType_Tri,   3, 3, p_bytes, 0x000B0000u, 1 },
        { "5. rect, 4 vertices",                  HPMType_Rect,  4, 3, p_bytes, 0x00090000u, 1 },
        { "6. tri, no clip window",               HPMType_Tri,   3, 3, p_bytes, 0x00090000u, 0 },
        { "7. point, 1 vertex",                   HPMType_Point, 1, 3, p_bytes, 0x00090000u, 1 },
    };

    int drew = 0, n = (int)(sizeof(trials) / sizeof(trials[0]));
    for (int i = 0; i < n && !g_busy; ++i) {
        if (run3d(&v, pitch, W, H, &trials[i]) > 0) {
            drew = 1;
            printf("\n  ==> SOMETHING WRITTEN at trial %d\n", i);
            break;
        }
    }

    /* --- final: is the 2D engine still healthy after all that? ------------ */
    if (!g_busy) {
        printf("\n  --- final: 2D fill after the 3D trials ---\n");
        fill_2d(&v, pitch, W, H);
    }

    uint32_t fin = st3();
    printf("\nengine after: 0x%08x (%s)\n", fin, (fin & 1u) ? "BUSY" : "idle");
    via3d_close(g3); via2d_close(g2);

    if (g_busy) { printf("RESULT 3D-BUSY reboot-needed\n"); return 1; }
    if (drew)   { printf("RESULT WROTE-SOMETHING\n"); return 0; }
    printf("RESULT idle-but-nothing-written\n");
    return 4;
}
