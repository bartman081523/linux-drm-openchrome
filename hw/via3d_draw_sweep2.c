/* via3d_draw_sweep2.c — round two: why does a fired primitive write nothing?
 *
 * WHAT ROUND ONE ESTABLISHED (measured, X stopped)
 * ===============================================
 *   vertices without FVF declaration      -> BUSY forever
 *   vertices with FVF + HVTXNum = count   -> IDLE, spins=0, 0 pixels
 *   vertices with HVTXNum=1 but 3 sent    -> BUSY   (!!)
 *
 * The third line is the important one. If HVTXNum were ignored, asking for one
 * vertex while sending three could not possibly hang the vertex processor. It
 * does. So the register IS read, CR counts vertices against it, and with the
 * correct count it consumes all three and returns to idle.
 *
 * That reframes the remaining problem. The engine is not failing to accept the
 * primitive - it accepts it and finishes. Nothing appears on the destination.
 * Two explanations survive:
 *
 *   A. The vertices are transformed on the way in. A 3D pipeline maps vertex
 *      coordinates through a viewport/projection stage, and without that stage
 *      being configured, X=64 Y=64 W=0.05 can land outside the view volume and
 *      be clipped away. W in particular is a homogeneous coordinate: 0.05 is
 *      not "depth", it is a divisor, and the DDX only uses that value with its
 *      own transform set up.
 *
 *   B. The destination is mis-addressed, so the write lands somewhere other
 *      than the buffer being scanned.
 *
 * This round separates them. Every trial scans the buffer, and trial 8 also
 * scans a WIDE address range by drawing into a large allocation and reporting
 * whether ANY address in it changed - which catches a write that landed at the
 * wrong offset inside the allocation.
 *
 * THE SWEEP
 * =========
 *   1  tri,  W=1.0        homogeneous W of 1 instead of 0.05
 *   2  tri,  W=1.0, twice fire
 *   3  rect, W=0.05       manual: HPMType 0100 = Rectangle, 2 vertices
 *   4  rect, W=1.0
 *   5  tri,  W=1.0, HVTXNum=3, clip disabled by a huge window
 *   6  point W=0.05       single vertex, smallest primitive
 *   7  point W=1.0
 *   8  tri,  W=0.05, whole-allocation change detector
 *
 * SAFETY: a busy engine ends the run; exit 1 means reboot needed.
 *
 *   sudo ./via3d_draw_sweep2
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

/* Count target-colour pixels and anything else non-black. */
static long scan(const vbuf *v, uint32_t pitch, int W, int H) {
    long want = 0, nonblack = 0;
    for (int y = 0; y < H; ++y) {
        const uint32_t *row = (const uint32_t *)(v->buf + (size_t)y * pitch);
        for (int x = 0; x < W; ++x) {
            uint32_t p = row[x] & 0x00FFFFFFu;
            if (p == (COLOUR & 0x00FFFFFFu)) ++want;
            else if (p) ++nonblack;
        }
    }
    printf("       red=%ld other-nonblack=%ld\n", want, nonblack);
    return want;
}

/* Scan the ENTIRE allocation, word by word, for any non-zero dword. This is the
 * address detector: a write that landed at the wrong offset inside the buffer
 * still shows up as a changed word, even if the scanned 512x512 window misses it. */
static long scan_all(const vbuf *v) {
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
    printf("       whole-allocation: changed dwords=%ld first=0x%x val=0x%08x\n",
           changed, first_off, first_val);
    return changed;
}

typedef struct {
    const char *name;
    uint32_t pmtype;
    float w;
    int vtxnum;
    int fire_twice;
    int wide_scan;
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
    sub(SubA_HClipTB, (0u << 12) | (uint32_t)H);
    sub(SubA_HClipLR, (0u << 12) | (uint32_t)W);

    open_block(0x0004u);
    sub(SubA_HFVF0, 3u);                       /* 3 words per vertex: x, y, w */
    sub(SubA_HFVF1, 0u | (1u << 8) | (3u << 16));
    sub(SubA_HVTXNum, (uint32_t)t->vtxnum);

    open_block(0x0000u);
    const float w = t->w;
    const float tri[9]  = { 64.f, 64.f, w, 192.f, 64.f, w, 64.f, 160.f, w };
    const float rect[6] = { 64.f, 64.f, w, 192.f, 160.f, w };
    const float pt[3]   = { 128.f, 128.f, w };

    const uint32_t fire = t->pmtype | HPLEND | HPMValidN | HE3Fire;

    if (t->pmtype == HPMType_Rect)       { for (int i = 0; i < 6; ++i) flt(rect[i]); }
    else if (t->pmtype == HPMType_Point) { for (int i = 0; i < 3; ++i) flt(pt[i]); }
    else                                 { for (int i = 0; i < 9; ++i) flt(tri[i]); }

    sub(0x00EEu, fire);
    if (t->fire_twice) sub(0x00EEu, fire);

    printf("       pmtype=0x%05x w=%g vtxnum=%d fire=0x%06x twice=%d\n",
           t->pmtype, (double)t->w, t->vtxnum, fire, t->fire_twice);

    int spins = 0;
    uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("       status=0x%08x spins=%d -> %s\n", s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");

    if (s & 1u) { printf("       BUSY - stopping, reboot needed\n"); g_busy = 1; return -1; }

    long red = scan(v, pitch, W, H);
    if (t->wide_scan) scan_all(v);
    return (int)(red > 0);
}

int main(void) {
    int err = 0;
    g = via3d_open(&err);
    if (!g) { printf("RESULT no-device err=%d\n", err); return err == VIA3D_ERR_BUSY ? 3 : 2; }

    const int W = 512, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;

    /* 4 MiB: large enough that a wrong destination offset stays inside the
     * allocation and is caught by the whole-buffer scan of trial 8. */
    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 2; }

    printf("allocation %.1f MiB at vram 0x%x, drawing into %dx%d pitch %u\n",
           (double)v.size / 1048576.0, v.off, W, H, pitch);
    printf("engine before: 0x%08x\n", st());

    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g, s) != VIA3D_OK) { printf("RESULT init-stage-%d\n", s); return 2; }
    if (st() & 1u) { printf("RESULT busy-after-init\n"); return 1; }

    static const trial trials[] = {
        { "tri  W=1.0",                 HPMType_Tri,   1.0f,  3, 0, 0 },
        { "tri  W=1.0 fire twice",      HPMType_Tri,   1.0f,  3, 1, 0 },
        { "rect W=0.05",                HPMType_Rect,  0.05f, 2, 1, 0 },
        { "rect W=1.0",                 HPMType_Rect,  1.0f,  2, 1, 0 },
        { "point W=0.05",               HPMType_Point, 0.05f, 1, 1, 0 },
        { "point W=1.0",                HPMType_Point, 1.0f,  1, 1, 0 },
        { "point W=0.0",                HPMType_Point, 0.0f,  1, 1, 0 },
        { "tri  W=0.05 whole-alloc scan", HPMType_Tri, 0.05f, 3, 1, 1 },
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
