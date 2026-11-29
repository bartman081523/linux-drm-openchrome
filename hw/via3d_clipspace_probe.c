/* via3d_clipspace_probe.c — the vertices are being clipped away.
 *
 * THE CHAIN OF MEASUREMENTS THAT LEADS HERE
 * =========================================
 * All on e5010, X stopped, 2D block untouched, status read after every step.
 *
 *   2D fill into the SAME vram offset      262144/262144 pixels   harness valid
 *   3D tri, pitch in bytes                 IDLE, 0 dwords written anywhere
 *   3D tri, pitch in 64-byte units         IDLE, 0 dwords written anywhere
 *   3D tri, format 0x00000 / 0x90000 / 0xB0000   all IDLE, 0 written
 *   3D tri, with and without clip window   both IDLE, 0 written
 *   3D rect, 4 vertices                    IDLE, 0 written
 *   3D point, 1 vertex                     BUSY
 *
 * The 2D control rules out addressing, pitch and format: the same offset, the
 * same stride, the same allocation receives 262144 pixels from the 2D engine.
 * So the 3D engine is not writing to the wrong place - it is not writing at all.
 *
 * It does consume the stream: HVTXNum=1 while sending 3 vertices wedges the
 * vertex processor, HVTXNum=3 does not. And a single-vertex point wedges it
 * while three-vertex triangles do not. Both say CR is counting primitives and
 * needs a complete one before it will fire.
 *
 * THE HYPOTHESIS
 * ==============
 * A 3D pipeline transforms vertices before rasterising them, and the transform
 * maps the vertex into a clip volume. Without that stage configured, the
 * coordinates go through unchanged - so X=64, Y=64 sits far outside a volume
 * that spans roughly [-1,1] or [0,1]. Everything is clipped, the primitive
 * completes correctly, and nothing is drawn. That matches every observation
 * above exactly, including the clean return to idle.
 *
 * So this probe sweeps the coordinate MAGNITUDE, not the register set:
 *
 *   1  X,Y in [0,1]      normalised device coordinates
 *   2  X,Y in [-1,1]     signed normalised
 *   3  X,Y in [0,16]     small pixel space
 *   4  X,Y/W normalised  64,64 with W=64  (ratio 1.0)
 *   5  X,Y = 0.5, W=1    single centre point as a big triangle
 *   6  negative coords   [-0.5,-0.5]
 *   7  full-screen tri   [-1,-1] [3,-1] [-1,3]
 *
 * A hit at any trial means the clip volume is the missing piece and the
 * coordinate convention is known from that trial's numbers.
 *
 * SAFETY: a busy engine stops the run; exit 1 means reboot.
 *
 *   sudo ./via3d_clipspace_probe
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
#define HPMType_Tri    0x00020000u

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
    if (changed) printf("       %s: %ld dwords, first +0x%x = 0x%08x\n", tag, changed, fo, fv);
    else         printf("       %s: nothing written\n", tag);
    return changed;
}

typedef struct { const char *name; float x0,y0,x1,y1,x2,y2,w; } tcoord;

static int run(const vbuf *v, uint32_t pitch, int W, int H, const tcoord *t) {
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

    open_block(0x0004u);
    sub(SubA_HFVF0, 3u);
    sub(SubA_HFVF1, 0u | (1u << 8) | (3u << 16));   /* X, Y, W */
    sub(SubA_HVTXNum, 3u);

    open_block(0x0000u);
    flt(t->x0); flt(t->y0); flt(t->w);
    flt(t->x1); flt(t->y1); flt(t->w);
    flt(t->x2); flt(t->y2); flt(t->w);

    const uint32_t fire = HPMType_Tri | HPLEND | HPMValidN | HE3Fire;
    sub(0x00EEu, fire);
    sub(0x00EEu, fire);

    printf("       v=(%g,%g) (%g,%g) (%g,%g) w=%g\n",
           (double)t->x0,(double)t->y0,(double)t->x1,(double)t->y1,
           (double)t->x2,(double)t->y2,(double)t->w);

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

    /* Control first: if 2D cannot reach it, nothing below means anything. */
    memset(v.buf, 0, (size_t)v.size);
    via2d_fill(g2, v.off, pitch, 0, 0, W, H, COLOUR);
    long red = 0;
    for (int y = 0; y < H; ++y) {
        const uint32_t *r = (const uint32_t *)(v.buf + (size_t)y * pitch);
        for (int x = 0; x < W; ++x) if ((r[x] & 0xFFFFFFu) == COLOUR) ++red;
    }
    printf("control: 2D red = %ld / %d  -> %s\n\n", red, W * H,
           red == (long)W * H ? "harness valid" : "HARNESS BROKEN");

    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g3, s) != VIA3D_OK) { printf("RESULT init-%d\n", s); return 2; }

    static const tcoord trials[] = {
        { "1. NDC [0,1]",       0.1f,0.1f, 0.9f,0.1f, 0.1f,0.9f, 1.0f },
        { "2. NDC [-1,1]",     -0.9f,-0.9f, 0.9f,-0.9f,-0.9f,0.9f, 1.0f },
        { "3. small pixel [0,16]", 2.f,2.f, 14.f,2.f, 2.f,14.f, 1.0f },
        { "4. ratio 1.0 (W=64)", 64.f,64.f, 192.f,64.f, 64.f,160.f, 64.0f },
        { "5. centre 0.5",       0.4f,0.4f, 0.6f,0.4f, 0.4f,0.6f, 1.0f },
        { "6. negative [-0.5]", -0.4f,-0.4f, 0.4f,-0.4f,-0.4f,0.4f, 1.0f },
        { "7. full-screen",     -1.f,-1.f, 3.f,-1.f, -1.f,3.f, 1.0f },
        { "8. pixel W=1",       64.f,64.f, 192.f,64.f, 64.f,160.f, 1.0f },
    };

    int drew = 0, n = (int)(sizeof(trials)/sizeof(trials[0]));
    for (int i = 0; i < n && !g_busy; ++i) {
        if (run(&v, pitch, W, H, &trials[i]) > 0) {
            drew = 1;
            printf("\n  ==> WROTE SOMETHING at trial %d: %s\n", i, trials[i].name);
            break;
        }
    }

    uint32_t fin = st3();
    printf("\nengine after: 0x%08x (%s)\n", fin, (fin & 1u) ? "BUSY" : "idle");
    via3d_close(g3); via2d_close(g2);

    if (g_busy) { printf("RESULT 3D-BUSY reboot-needed\n"); return 1; }
    if (drew)   { printf("RESULT WROTE-SOMETHING\n"); return 0; }
    printf("RESULT no-coordinate-space-worked\n");
    return 4;
}
