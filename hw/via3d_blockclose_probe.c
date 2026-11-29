/* via3d_blockclose_probe.c — the vertex block is never CLOSED.
 *
 * THE OVERSIGHT THIS TESTS
 * ========================
 * Read viaFlushPCI() again. Its inner loop is:
 *
 *     VIASETREG(TRANSET, transSetting = *bp++);
 *     while (bp < endp) {
 *         if (transSetting != HC_ParaType_CmdVdata
 *             && (*bp == HALCYON_HEADER2 || ... )) break;
 *         VIASETREG(TRANSPACE, *bp++);
 *     }
 *
 * Two things follow that I had not acted on:
 *
 *   1. For CmdVdata the parser never breaks on a header - it streams every
 *      following word to TRANSPACE. So my fire words at 0xEE were never commands;
 *      they were three more floats appended to the vertex list. Every "fire"
 *      attempt in twenty trials was swallowed as vertex data.
 *
 *   2. A block ENDS only when a new TRANSET is written. Every one of my trials
 *      ended with TRANSPACE words and then stopped - leaving a CmdVdata block
 *      open with no terminator. If CR settles the primitive list when the block
 *      is closed, then nothing fired because nothing was ever closed.
 *
 * This is not a guess about register values; it is a reading of the flush loop
 * that this repo's own DDX uses, and it explains the observed signature better
 * than anything else tried: the engine consumes vertices, counts them against
 * HVTXNum (a mismatch wedges it, so the count IS read), and never reports work.
 *
 * TRIALS, each ending by CLOSING the block with a NotTex header
 * ============================================================
 *   1  close only, no fire word            does closing alone fire
 *   2  close, then fire word in a NEW block
 *   3  close, then fire word in the SAME block re-opened
 *   4  close, then HVTXNum re-written as 0 (end of list)
 *   5  control: no close at all            the old behaviour, expected idle
 *
 * If nothing rasterises but status changes between the trials, that alone is
 * new information about what closing does. Every trial scans 8 MiB by direct
 * mapping and the low 8 MiB through the 2D reader.
 *
 * SAFETY: 2D until each single submit. A busy engine ends the run.
 *
 *   sudo ./via3d_blockclose_probe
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
#define SubA_HPrimSet 0x0020u
#define SubA_HVTXNum  0x0024u

#define HPMType_Tri   0x00000002u
#define HVCycle_Full  0x00000000u
#define HPLEND        0x00000100u
#define HPMValidN     0x00000200u
#define HE3Fire       0x00100000u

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

static uint32_t st3(void) { return via3d_read32(g3, W3D + R3D_STATUS); }
static void open_block(uint32_t p) { via3d_write32(g3, 0x43Cu, p << 16); }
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

static long count_direct(const vbuf *v, uint32_t *first_off, uint32_t *first_val) {
    long n = 0;
    const uint32_t *p = (const uint32_t *)v->buf;
    for (size_t i = 0; i < (size_t)v->size / 4u; ++i) {
        if (p[i]) {
            if (n == 0) { if (first_off) *first_off = (uint32_t)(i * 4u);
                          if (first_val) *first_val = p[i]; }
            ++n;
        }
    }
    return n;
}

static long count_via_2d(via2d_ctx *c2, const vbuf *dst, const vbuf *scope,
                         uint32_t from, uint32_t len, uint32_t *first_off) {
    const int CW = 256, CH = 256;
    const uint32_t cpitch = (uint32_t)CW * 4u;
    const uint32_t chunk = (uint32_t)(CW * CH * 4);
    long n = 0;
    int have = 0;
    for (uint32_t base = 0; base < len; base += chunk) {
        memset(scope->buf, 0, (size_t)cpitch * CH);
        if (via2d_copy(c2, from + base, cpitch, 0, 0, scope->off, cpitch, 0, 0, CW, CH) != VIA2D_OK)
            break;
        const uint32_t *p = (const uint32_t *)scope->buf;
        for (int i = 0; i < CW * CH; ++i)
            if (p[i]) { if (!have) { if (first_off) *first_off = base + (uint32_t)i * 4u; have = 1; } ++n; }
    }
    return n;
}

typedef struct {
    const char *name;
    int close_block;      /* write a NotTex header after the vertices */
    int fire_after;       /* 0 none, 1 new block, 2 same block */
    int zero_vtxnum;      /* rewrite HVTXNum = 0 after the vertices */
} trial;

static int run(const vbuf *dst, const vbuf *scope, int W, int H, uint32_t pitch,
               const trial *t) {
    printf("\n  --- %s ---\n", t->name);

    memset(dst->buf, 0, (size_t)dst->size);
    __sync_synchronize();

    open_block(0x0001u);
    sub(SubA_HDBBasL, dst->off & 0x00FFFFFFu);
    sub(SubA_HDBBasH, (dst->off >> 24) & 0xFFu);
    sub(SubA_HDBFM, 0x00090000u | (pitch & 0x3FFFu));

    open_block(0x0001u);
    sub(SubA_HROP, 0x00000CFFu);
    sub(SubA_HFBBMSKL, 0x00FFFFFFu);
    sub(SubA_HSolidCL, COLOUR & 0xFFFFFFu);
    sub(SubA_HPixGC, (COLOUR >> 24) & 0xFFu);

    open_block(0x0001u);
    sub(SubA_HEnable, 0x00110400u);   /* CW | AW | HenVertexCNT */

    open_block(0x0001u);
    sub(SubA_HClipTB, (0u << 12) | (uint32_t)H);
    sub(SubA_HClipLR, (0u << 12) | (uint32_t)W);

    open_block(0x0004u);
    sub(SubA_HFVF0, 3u);
    sub(SubA_HFVF1, 0u | (1u << 8) | (3u << 16));
    sub(SubA_HPrimSet, HPMType_Tri | HVCycle_Full);
    sub(SubA_HVTXNum, 3u);

    /* --- vertices: block stays open until an explicit new header --------- */
    open_block(0x0000u);
    flt(64.f);  flt(64.f);  flt(1.0f);
    flt(192.f); flt(64.f);  flt(1.0f);
    flt(64.f);  flt(160.f); flt(1.0f);

    if (t->close_block) {
        printf("       closing the vertex block with a NotTex header\n");
        open_block(0x0001u);          /* the terminator viaFlushPCI looks for */
    } else {
        printf("       block left open (previous behaviour)\n");
    }

    if (t->zero_vtxnum) {
        printf("       HVTXNum := 0 (end of list)\n");
        open_block(0x0004u);
        sub(SubA_HVTXNum, 0u);
    }

    if (t->fire_after == 1) {
        const uint32_t fire = (HPMType_Tri << 16) | HPLEND | HPMValidN | HE3Fire;
        printf("       fire word in its own block: 0x%06x\n", fire);
        open_block(0x0001u);
        sub(0x00EEu, fire);
        sub(0x00EEu, fire);
    } else if (t->fire_after == 2) {
        const uint32_t fire = (HPMType_Tri << 16) | HPLEND | HPMValidN | HE3Fire;
        printf("       fire word after re-opening vdata: 0x%06x\n", fire);
        open_block(0x0000u);
        sub(0x00EEu, fire);
        open_block(0x0001u);
    }

    int spins = 0; uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st3();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("       status=0x%08x spins=%d -> %s\n", s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");
    if (s & 1u) return -1;

    uint32_t fo = 0, fv = 0;
    long d = count_direct(dst, &fo, &fv);
    if (d) printf("       direct: %ld dwords, first +0x%x = 0x%08x\n", d, fo, fv);
    else   printf("       direct: clean\n");
    if (d) return 1;

    uint32_t vo = 0;
    long v = count_via_2d(g2, dst, scope, dst->off, 8u << 20, &vo);
    if (v) printf("       2D read-back: %ld dwords, first +0x%x\n", v, vo);
    else   printf("       2D read-back: clean\n");
    return v > 0 ? 1 : 0;
}

int main(void) {
    int e3 = 0, e2 = 0;
    g3 = via3d_open(&e3);
    if (!g3) { printf("RESULT no-3d err=%d\n", e3); return e3 == VIA3D_ERR_BUSY ? 3 : 2; }
    g2 = via2d_open(&e2);
    if (!g2) { printf("RESULT no-2d err=%d\n", e2); via3d_close(g3); return 2; }

    const int W = 512, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;

    vbuf dst, scope;
    if (alloc_vram(&dst, 8u << 20) != 0) { printf("RESULT alloc-dst\n"); return 2; }
    if (alloc_vram(&scope, 1u << 20) != 0) { printf("RESULT alloc-scope\n"); return 2; }

    printf("destination %.0f MiB at 0x%x, scope at 0x%x\n",
           (double)dst.size / 1048576.0, dst.off, scope.off);

    memset(dst.buf, 0, (size_t)dst.size);
    via2d_fill(g2, dst.off, pitch, 0, 0, W, H, COLOUR);
    long red = 0;
    for (int y = 0; y < H; ++y) {
        const uint32_t *r = (const uint32_t *)(dst.buf + (size_t)y * pitch);
        for (int x = 0; x < W; ++x) if ((r[x] & 0xFFFFFFu) == COLOUR) ++red;
    }
    printf("control: 2D red=%ld/%d -> %s\n", red, W * H,
           red == (long)W * H ? "harness valid" : "HARNESS BROKEN");
    memset(dst.buf, 0, (size_t)dst.size);
    __sync_synchronize();

    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g3, s) != VIA3D_OK) { printf("RESULT init-%d\n", s); return 2; }

    static const trial trials[] = {
        { "1. close block only",            1, 0, 0 },
        { "2. close + fire in new block",   1, 1, 0 },
        { "3. close + fire in same block",  1, 2, 0 },
        { "4. close + HVTXNum=0",           1, 0, 1 },
        { "5. control: no close",           0, 0, 0 },
    };

    int hit = 0, n = (int)(sizeof(trials)/sizeof(trials[0]));
    for (int i = 0; i < n; ++i) {
        int r = run(&dst, &scope, W, H, pitch, &trials[i]);
        if (r < 0) { printf("\n  BUSY at trial %d\n", i); break; }
        if (r > 0) { hit = 1; printf("\n  ==> WRITE FOUND at trial %d: %s\n", i, trials[i].name); break; }
    }

    uint32_t fin = st3();
    printf("\nengine after: 0x%08x (%s)\n", fin, (fin & 1u) ? "BUSY" : "idle");
    via3d_close(g3); via2d_close(g2);

    if (fin & 1u) { printf("RESULT 3D-BUSY\n"); return 1; }
    if (hit)      { printf("RESULT WRITE-FOUND\n"); return 0; }
    printf("RESULT nothing-written\n");
    return 4;
}
