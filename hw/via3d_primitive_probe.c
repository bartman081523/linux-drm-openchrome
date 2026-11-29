/* via3d_primitive_probe.c — HPMType lives at ParaType 04h sub 20h, not in the vertex block.
 *
 * THE REASONING, AND WHAT IN IT IS MEASURED
 * =========================================
 * Measured on e5010, X stopped, 2D control proving the harness reaches the
 * buffer (262144/262144 pixels from a 2D fill into the same offset):
 *
 *   every 3D attempt        -> status 0x0f000000, IDLE, spins=0, 0 dwords written
 *   HVTXNum=1, 3 sent       -> status 0x0f000021, BUSY forever
 *   HVTXNum=3, 3 sent       -> IDLE
 *
 * Two facts come out of that. First: addressing, pitch, format, clip window and
 * coordinate space are ruled out - eight coordinate ranges from [-1,1] to pixel
 * space all wrote nothing, and the 2D control proves the buffer is reachable.
 *
 * Second, and this is the one that matters: `spins=0`. The very first status
 * read after the "fire" word was already idle. Nothing was ever queued. So the
 * fire cannot be happening at all, and the reason is the block it is sent in.
 *
 * HParaType 00h has NO sub-address. Every word in that block is vertex data.
 * My fire word 0xEE120300 therefore reaches the engine as a float
 * (0xEE120300 = -1.06e28), not as a command. It is swallowed as a vertex.
 *
 * Where the primitive control actually lives, per the register map, is
 * HParaType 04h sub-address 20h:
 *
 *   bits 23:16   H2nd1VT   how each of vertex a/b/c is reused
 *   bits 15:8    HVCycle   vertex cycling mode for the primitive
 *   bits  3:0    HPMType   0 point, 1 line, 2 triangle, 4 rectangle
 *
 * AND THAT MAP IS CALIBRATED ON THIS CHIP, not taken on faith: HVTXNum sits at
 * 04h/24h, and writing 1 there while sending 3 vertices demonstrably wedged the
 * vertex processor while 3 did not. The engine reads 04h/24h. So the sub-address
 * layout of HParaType 04h is live on this silicon, which is the best evidence
 * available that 04h/20h is where the primitive type has to be written.
 *
 * TRIALS
 * ======
 *   0  control: HVTXNum only, as before      expected idle, no pixels
 *   1  HPMType=Tri,  HVCycle=Full           the minimal fix
 *   2  HPMType=Tri,  HVCycle=Full, + fire    both mechanisms together
 *   3  HPMType=Tri,  HVCycle=AFP            automatic fast primitive cycling
 *   4  HPMType=Rect, 4 vertices             rectangle as the manual defines it
 *   5  HPMType=Tri,  two triangles in one list (6 verts, HVTXNum=6)
 *
 * Every trial scans the entire allocation for any written dword, so a write that
 * lands at an unexpected address is still caught.
 *
 * SAFETY: a busy engine stops the run. Exit 1 means reboot.
 *
 *   sudo ./via3d_primitive_probe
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
#define SubA_HPrimSet 0x0020u    /* H2nd1VT | HVCycle | HPMType */
#define SubA_HVTXNum  0x0024u

#define HPLEND         0x00000100u
#define HPMValidN      0x00000200u
#define HE3Fire        0x00100000u

#define HPMType_Point  0x00000000u
#define HPMType_Line   0x00000001u
#define HPMType_Tri    0x00000002u
#define HPMType_Rect   0x00000004u
#define HVCycle_Full   0x00000000u
#define HVCycle_AFP    0x00010000u    /* x1xxxxxx in bits 15:8 */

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

static long scan_all(const vbuf *v, const char *tag) {
    long changed = 0;
    uint32_t fo = 0xFFFFFFFFu, fv = 0;
    const uint32_t *p = (const uint32_t *)v->buf;
    size_t n = (size_t)v->size / 4u;
    for (size_t i = 0; i < n; ++i) {
        if (p[i]) {
            if (fo == 0xFFFFFFFFu) { fo = (uint32_t)(i * 4u); fv = p[i]; }
            ++changed;
        }
    }
    if (changed) printf("       %s: %ld dwords written, first +0x%x = 0x%08x\n",
                        tag, changed, fo, fv);
    else         printf("       %s: nothing written\n", tag);
    return changed;
}

typedef struct {
    const char *name;
    uint32_t primset;    /* H2nd1VT | HVCycle | HPMType, as written to 04h/20h */
    uint32_t hpmtype;    /* low nibble of primset, for the vertex data count */
    int nverts;
    int write_fire_word;
} trial;

static int run(const vbuf *v, uint32_t pitch, int W, int H, const trial *t) {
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
    sub(SubA_HSolidCL, COLOUR & 0xFFFFFFu);
    sub(SubA_HPixGC, (COLOUR >> 24) & 0xFFu);

    open_block(0x0001u);
    sub(SubA_HEnable, 0x00010000u | 0x00000400u);

    open_block(0x0001u);
    sub(SubA_HClipTB, (0u << 12) | (uint32_t)H);
    sub(SubA_HClipLR, (0u << 12) | (uint32_t)W);

    /* --- the new part: primitive type at 04h/20h ------------------------- */
    open_block(0x0004u);
    sub(SubA_HFVF0, 3u);
    sub(SubA_HFVF1, 0u | (1u << 8) | (3u << 16));
    if (t->primset != 0xFFFFFFFFu) {
        sub(SubA_HPrimSet, t->primset);
        printf("       04h/20h = 0x%06x  (HPMType=%u HVCycle=0x%02x H2nd1VT=0x%02x)\n",
               t->primset, t->primset & 0xFu, (t->primset >> 8) & 0xFFu,
               (t->primset >> 16) & 0xFFu);
    } else {
        printf("       04h/20h not written (control)\n");
    }
    sub(SubA_HVTXNum, (uint32_t)t->nverts);
    printf("       HVTXNum = %d\n", t->nverts);

    /* --- vertices -------------------------------------------------------- */
    open_block(0x0000u);
    const float w = 1.0f;
    if (t->hpmtype == HPMType_Rect) {
        flt(64.f);  flt(64.f);  flt(w);
        flt(192.f); flt(64.f);  flt(w);
        flt(64.f);  flt(160.f); flt(w);
        flt(192.f); flt(160.f); flt(w);
    } else if (t->nverts == 6) {
        /* two coplanar triangles */
        flt(64.f);  flt(64.f);  flt(w);
        flt(128.f); flt(64.f);  flt(w);
        flt(64.f);  flt(128.f); flt(w);
        flt(128.f); flt(128.f); flt(w);
        flt(192.f); flt(128.f); flt(w);
        flt(128.f); flt(192.f); flt(w);
    } else {
        flt(64.f);  flt(64.f);  flt(w);
        flt(192.f); flt(64.f);  flt(w);
        flt(64.f);  flt(160.f); flt(w);
    }

    if (t->write_fire_word) {
        /* Still sent in the vertex block, as the DDX does. Kept as a variant
         * because it costs nothing to test both mechanisms together. */
        const uint32_t fire = (t->hpmtype << 16) | HPLEND | HPMValidN | HE3Fire;
        sub(0x00EEu, fire);
        sub(0x00EEu, fire);
        printf("       fire word sent: 0x%06x\n", fire);
    } else {
        printf("       no fire word (relying on automatic fire)\n");
    }

    int spins = 0; uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st3();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("       status=0x%08x spins=%d -> %s\n", s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");
    if (s & 1u) { printf("       BUSY - stopping\n"); g_busy = 1; return -1; }

    return (int)(scan_all(v, "after 3D") > 0);
}

int main(void) {
    int e3 = 0, e2 = 0;
    g3 = via3d_open(&e3);
    if (!g3) { printf("RESULT no-3d err=%d\n", e3); return e3 == VIA3D_ERR_BUSY ? 3 : 2; }
    g2 = via2d_open(&e2);
    if (!g2) { printf("RESULT no-2d err=%d\n", e2); via3d_close(g3); return 2; }

    const int W = 512, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;
    vbuf v;
    if (alloc_vram(&v, 4u << 20) != 0) { printf("RESULT alloc-failed\n"); return 2; }

    printf("buffer %.1f MiB at 0x%x, %dx%d pitch %u\n",
           (double)v.size / 1048576.0, v.off, W, H, pitch);

    /* Control: the harness must be able to reach this buffer at all. */
    memset(v.buf, 0, (size_t)v.size);
    via2d_fill(g2, v.off, pitch, 0, 0, W, H, COLOUR);
    long red = 0;
    for (int y = 0; y < H; ++y) {
        const uint32_t *r = (const uint32_t *)(v.buf + (size_t)y * pitch);
        for (int x = 0; x < W; ++x) if ((r[x] & 0xFFFFFFu) == COLOUR) ++red;
    }
    printf("control: 2D red = %ld / %d -> %s\n\n", red, W * H,
           red == (long)W * H ? "harness valid" : "HARNESS BROKEN");

    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g3, s) != VIA3D_OK) { printf("RESULT init-%d\n", s); return 2; }

    static const trial trials[] = {
        { "0. control: HVTXNum only",          0xFFFFFFFFu,                     HPMType_Tri,  3, 0 },
        { "1. HPMType=Tri, HVCycle=Full",      HPMType_Tri | HVCycle_Full,      HPMType_Tri,  3, 0 },
        { "2. ...plus fire word",              HPMType_Tri | HVCycle_Full,      HPMType_Tri,  3, 1 },
        { "3. HPMType=Tri, HVCycle=AFP",       HPMType_Tri | HVCycle_AFP,       HPMType_Tri,  3, 0 },
        { "4. HPMType=Rect, 4 verts",          HPMType_Rect | HVCycle_Full,     HPMType_Rect, 4, 0 },
        { "5. Tri, 6 verts, HVTXNum=6",        HPMType_Tri | HVCycle_Full,      HPMType_Tri,  6, 0 },
    };

    int drew = 0, n = (int)(sizeof(trials)/sizeof(trials[0]));
    for (int i = 0; i < n && !g_busy; ++i) {
        if (run(&v, pitch, W, H, &trials[i]) > 0) {
            drew = 1;
            printf("\n  ==> WROTE PIXELS at trial %d: %s\n", i, trials[i].name);
            break;
        }
    }

    uint32_t fin = st3();
    printf("\nengine after: 0x%08x (%s)\n", fin, (fin & 1u) ? "BUSY" : "idle");
    via3d_close(g3); via2d_close(g2);

    if (g_busy) { printf("RESULT 3D-BUSY reboot-needed\n"); return 1; }
    if (drew)   { printf("RESULT DREW-PIXELS\n"); return 0; }
    printf("RESULT idle-nothing-written\n");
    return 4;
}
