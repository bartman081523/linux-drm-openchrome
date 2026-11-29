/* via3d_base_probe.c — two things never varied: base-address encoding, enable mask.
 *
 * WHAT IS ALREADY RULED OUT BY MEASUREMENT
 * ========================================
 *   harness reaches the buffer             2D fill: 262144/262144 pixels
 *   coordinate space                      eight ranges, [-1,1] to pixel space
 *   format                              0x00000 / 0x90000 / 0xB0000
 *   pitch field                         bytes and >>3
 *   clip window                         with and without
 *   primitive type                      04h/20h: point, line, tri, rect
 *   vertex count                        HVTXNum matching and mismatching
 *   destination = VRAM 0                nothing appeared at 0 either
 *   VRAM scope via 2D copy              low 1 MiB unchanged, repeatedly
 *
 * In every one of those runs the engine consumed the stream and returned to
 * idle. So it accepts, it completes, and it writes nothing visible.
 *
 * THE TWO REMAINING CANDIDATES
 * ============================
 * A. BASE ADDRESS ENCODING. The 2D engine takes DSTBASE >> 3 - it has 8-byte
 *    units. Every 3D attempt so far wrote raw bytes to HDBBasL/H. If the 3D
 *    register uses the same units, then writing 0x3e8000 makes the engine
 *    address 0x3e8000 * 8 = 31 MiB, which is outside both the allocation and
 *    the 1 MiB scope that was scanned. That would produce exactly this symptom:
 *    a completed draw, and nothing found where it was looked for.
 *
 *    Note the earlier "destination = 0" trial does NOT settle this: raw 0 and
 *    >>3-encoded 0 are the same value. It ruled out offset 0 as a destination
 *    but said nothing about the encoding.
 *
 * B. ENABLE MASK. The run set HEnable = HenCW | HenAW only. A rasteriser that
 *    is not told to write may accept the primitive and drop every fragment. So
 *    the mask is swept as well.
 *
 * HOW THIS AVOIDS LOOKING IN THE WRONG PLACE
 * ==========================================
 * One 32 MiB allocation is zeroed, used as the 3D destination under a given
 * encoding, and then scanned in full through the 2D engine acting as a reader.
 * If the engine multiplied the address by 8, the write lands inside this window
 * at a computable place, and the scan reports exactly where. Nothing is assumed
 * about where a write "should" go.
 *
 * TRIALS  (each followed by a full 32 MiB scan)
 * ============================================
 *   1  base = raw bytes,     enable = CW|AW
 *   2  base = bytes >> 3,    enable = CW|AW
 *   3  base = raw bytes,     enable = all bits set
 *   4  base = bytes >> 3,    enable = all bits set
 *   5  base = raw bytes,     dest = 0, enable = CW|AW      (control)
 *
 * SAFETY: 2D until each single submit. A busy engine ends the run.
 *
 *   sudo ./via3d_base_probe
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

#define EN_CW_AW      0x00010400u
#define EN_ALL        0x001FFFFFu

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

/* Scan the target allocation through the 2D engine, in 256x256 chunks, counting
 * non-zero dwords and reporting the first absolute VRAM offset found. */
static long scan_via_2d(via2d_ctx *c2, const vbuf *t, uint32_t from, uint32_t len,
                        const char *tag, uint32_t *hit_off, uint32_t *hit_val) {
    const int CW = 256, CH = 256;
    const uint32_t cpitch = (uint32_t)CW * 4u;
    const uint32_t chunk = (uint32_t)(CW * CH * 4);
    long changed = 0;
    int have = 0;
    uint32_t fo = 0, fv = 0;

    for (uint32_t base = 0; base < len; base += chunk) {
        memset(t->buf, 0, (size_t)cpitch * CH);
        int rc = via2d_copy(c2, from + base, cpitch, 0, 0,
                            t->off, cpitch, 0, 0, CW, CH);
        if (rc != VIA2D_OK) { printf("       %s: copy rc=%d at +0x%x\n", tag, rc, base); break; }
        const uint32_t *p = (const uint32_t *)t->buf;
        for (int i = 0; i < CW * CH; ++i) {
            if (p[i]) {
                if (!have) { fo = base + (uint32_t)i * 4u; fv = p[i]; have = 1;
                             if (hit_off) *hit_off = fo; if (hit_val) *hit_val = fv; }
                ++changed;
            }
        }
    }
    if (changed) printf("       %s: %ld dwords, first +0x%x = 0x%08x\n", tag, changed, fo, fv);
    else         printf("       %s: clean\n", tag);
    return changed;
}

typedef struct {
    const char *name;
    int base_shift;      /* 0 = raw bytes, 3 = bytes >> 3 */
    uint32_t enable;
    int force_zero;
} trial;

static int run(const vbuf *dst, const vbuf *scope, int W, int H, uint32_t pitch,
               const trial *t) {
    printf("\n  --- %s ---\n", t->name);

    uint32_t addr = t->force_zero ? 0u : (uint32_t)(dst->off >> t->base_shift);
    printf("       base written = 0x%x (shift %d)  enable = 0x%06x\n",
           addr, t->base_shift, t->enable);

    /* zero the destination through its own mapping (safe, no engine involved) */
    memset(dst->buf, 0, (size_t)dst->size);
    __sync_synchronize();

    open_block(0x0001u);
    sub(SubA_HDBBasL, addr & 0x00FFFFFFu);
    sub(SubA_HDBBasH, (addr >> 24) & 0xFFu);
    sub(SubA_HDBFM, 0x00090000u | (pitch & 0x3FFFu));

    open_block(0x0001u);
    sub(SubA_HROP, 0x00000CFFu);
    sub(SubA_HFBBMSKL, 0x00FFFFFFu);
    sub(SubA_HSolidCL, COLOUR & 0xFFFFFFu);
    sub(SubA_HPixGC, (COLOUR >> 24) & 0xFFu);

    open_block(0x0001u);
    sub(SubA_HEnable, t->enable);

    open_block(0x0001u);
    sub(SubA_HClipTB, (0u << 12) | (uint32_t)H);
    sub(SubA_HClipLR, (0u << 12) | (uint32_t)W);

    open_block(0x0004u);
    sub(SubA_HFVF0, 3u);
    sub(SubA_HFVF1, 0u | (1u << 8) | (3u << 16));
    sub(SubA_HPrimSet, HPMType_Tri | HVCycle_Full);
    sub(SubA_HVTXNum, 3u);

    open_block(0x0000u);
    flt(64.f);  flt(64.f);  flt(1.0f);
    flt(192.f); flt(64.f);  flt(1.0f);
    flt(64.f);  flt(160.f); flt(1.0f);

    int spins = 0; uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st3();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("       status=0x%08x spins=%d -> %s\n", s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");
    if (s & 1u) return -1;

    /* Direct read through the mapping first: if the engine honoured the base as
     * written, the pixels are already here. */
    long direct = 0;
    uint32_t dfo = 0, dfv = 0;
    int dhave = 0;
    const uint32_t *p = (const uint32_t *)dst->buf;
    for (size_t i = 0; i < (size_t)dst->size / 4u; ++i) {
        if (p[i]) { if (!dhave) { dfo = (uint32_t)(i * 4u); dfv = p[i]; dhave = 1; } ++direct; }
    }
    if (direct) printf("       direct mapping: %ld dwords, first +0x%x = 0x%08x\n",
                       direct, dfo, dfv);
    else        printf("       direct mapping: clean\n");

    if (direct) return 1;

    /* Then sweep the whole allocation through the 2D reader, in case the write
     * landed at base*8 or some other multiple that is still inside it. */
    uint32_t ho = 0, hv = 0;
    long swept = scan_via_2d(g2, scope, dst->off, 8u << 20, "2D read-back of low 8 MiB", &ho, &hv);

    /* Also check whether anything appeared at the address the engine WOULD have
     * used if it multiplied by 8 - directly through the mapping if in range. */
    if (t->base_shift == 0) {
        uint64_t alt = (uint64_t)dst->off * 8u;
        if (alt + (1u << 20) <= (uint64_t)dst->off + dst->size && alt >= dst->off) {
            const uint32_t *q = (const uint32_t *)(dst->buf + (alt - dst->off));
            long n = 0;
            for (int i = 0; i < (1 << 18); ++i) if (q[i]) ++n;
            printf("       at base*8 (offset +0x%llx): %ld non-zero\n",
                   (unsigned long long)(alt - dst->off), n);
            if (n) return 1;
        } else {
            printf("       base*8 = 0x%llx is outside the allocation\n",
                   (unsigned long long)alt);
        }
    }
    return swept > 0 ? 1 : 0;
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
    /* 32 MiB destination: big enough that base*8 stays inside it for the offsets
     * that matter, which is what makes the encoding question answerable. */
    if (alloc_vram(&dst, 32u << 20) != 0) { printf("RESULT alloc-dst-failed\n"); return 2; }
    if (alloc_vram(&scope, 1u << 20) != 0) { printf("RESULT alloc-scope-failed\n"); return 2; }

    printf("destination: %.0f MiB at VRAM 0x%x\n", (double)dst.size / 1048576.0, dst.off);
    printf("scope      : %.0f MiB at VRAM 0x%x\n", (double)scope.size / 1048576.0, scope.off);
    printf("base*8 would be 0x%x, inside the destination: %s\n",
           dst.off * 8, (uint64_t)dst.off * 8 < (uint64_t)dst.off + dst.size ? "yes" : "no");

    /* Control: 2D must be able to reach this allocation. */
    memset(dst.buf, 0, (size_t)dst.size);
    int rc = via2d_fill(g2, dst.off, pitch, 0, 0, W, H, COLOUR);
    long red = 0;
    for (int y = 0; y < H; ++y) {
        const uint32_t *r = (const uint32_t *)(dst.buf + (size_t)y * pitch);
        for (int x = 0; x < W; ++x) if ((r[x] & 0xFFFFFFu) == COLOUR) ++red;
    }
    printf("control: 2D rc=%d red=%ld/%d -> %s\n", rc, red, W * H,
           red == (long)W * H ? "harness valid" : "HARNESS BROKEN");
    memset(dst.buf, 0, (size_t)dst.size);
    __sync_synchronize();

    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g3, s) != VIA3D_OK) { printf("RESULT init-%d\n", s); return 2; }

    static const trial trials[] = {
        { "1. base raw,     enable CW|AW",  0, EN_CW_AW, 0 },
        { "2. base >>3,     enable CW|AW",  3, EN_CW_AW, 0 },
        { "3. base raw,     enable all",    0, EN_ALL,   0 },
        { "4. base >>3,     enable all",    3, EN_ALL,   0 },
        { "5. control: raw, dest 0",        0, EN_CW_AW, 1 },
    };

    int hit = 0, n = (int)(sizeof(trials)/sizeof(trials[0]));
    for (int i = 0; i < n; ++i) {
        int r = run(&dst, &scope, W, H, pitch, &trials[i]);
        if (r < 0) { printf("\n  BUSY at trial %d - reboot needed\n", i); break; }
        if (r > 0) { hit = 1; printf("\n  ==> WRITE FOUND at trial %d: %s\n", i, trials[i].name); break; }
    }

    uint32_t fin = st3();
    printf("\nengine after: 0x%08x (%s)\n", fin, (fin & 1u) ? "BUSY" : "idle");
    via3d_close(g3); via2d_close(g2);

    if (fin & 1u) { printf("RESULT 3D-BUSY reboot-needed\n"); return 1; }
    if (hit)      { printf("RESULT WRITE-FOUND\n"); return 0; }
    printf("RESULT nothing-in-32-MiB\n");
    return 4;
}
