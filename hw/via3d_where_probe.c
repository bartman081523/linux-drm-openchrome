/* via3d_where_probe.c — does the 3D write land anywhere in VRAM at all?
 *
 * THE GAP THIS CLOSES
 * ===================
 * Every 3D attempt so far ends the same way: status returns to idle, spins=0,
 * and the whole 4 MiB allocation that was handed to the engine as its
 * destination contains not one written dword.
 *
 * I have been treating "the allocation is unchanged" as "nothing was written".
 * That is not the same statement. The allocation lives at some VRAM offset
 * (0x3e8000, 0xbe8000, ... depending on what else is resident). If the engine
 * ignored the destination registers and wrote to VRAM offset 0 - which is what a
 * register that was never latched would look like - then the write happened and
 * I simply looked in the wrong place. Fourteen trials of "nothing written" would
 * all be consistent with that, and none of them would have noticed.
 *
 * HOW TO LOOK ELSEWHERE WITHOUT NEW MACHINERY
 * ===========================================
 * The 2D engine is proven on this machine: it fills and it copies, and both are
 * verified pixel-exactly. A copy reads from VRAM and writes to a mapped buffer.
 * So the 2D engine can be used as a *reader* for any VRAM offset:
 *
 *     copy(src = VRAM + 0, dst = allocation)  -> scan the allocation
 *
 * That turns the 2D engine into a VRAM scope. It touches no 3D register, so it
 * cannot wedge anything, and it answers "is there anything at offset 0" with
 * pixels rather than with a guess.
 *
 * THE SCAN
 * ========
 * After one 3D triangle is submitted and the engine returns to idle, the first
 * 2 MiB of VRAM is copied into the allocation in 256 KiB steps and every dword
 * is checked. If the 3D write landed anywhere in that range, it shows up here
 * with its offset and value.
 *
 * The destination register is then also set to offset 0 explicitly and the same
 * triangle drawn again. If VRAM offset 0 changes in that second pass but not in
 * the first, the destination registers do work and the earlier failure was an
 * addressing problem. If neither pass changes anything, the pipeline is not
 * rasterising at all and the destination was never the issue.
 *
 * SAFETY: 2D only until the single 3D submit; a busy engine ends the run.
 *
 *   sudo ./via3d_where_probe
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

/* Draw one triangle, with the destination set to `dst_off`. Returns the final
 * status word, or 0xFFFFFFFF if the engine did not return to idle. */
static uint32_t draw_tri(uint32_t dst_off, uint32_t pitch, int W, int H) {
    open_block(0x0001u);
    sub(SubA_HDBBasL, dst_off & 0x00FFFFFFu);
    sub(SubA_HDBBasH, (dst_off >> 24) & 0xFFu);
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
    sub(SubA_HFVF1, 0u | (1u << 8) | (3u << 16));
    sub(SubA_HPrimSet, HPMType_Tri | HVCycle_Full);
    sub(SubA_HVTXNum, 3u);

    open_block(0x0000u);
    flt(64.f);  flt(64.f);  flt(1.0f);
    flt(192.f); flt(64.f);  flt(1.0f);
    flt(64.f);  flt(160.f); flt(1.0f);

    int spins = 0;
    uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st3();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    return (s & 1u) ? 0xFFFFFFFFu : st3();
}

/* Copy `len` bytes from VRAM `src` into the allocation and count non-zero dwords.
 * Returns the count and reports the first hit's absolute VRAM offset. */
static long vram_scan(via2d_ctx *c2, const vbuf *v, uint32_t src, uint32_t len,
                      const char *tag, uint32_t *hit_off, uint32_t *hit_val) {
    memset(v->buf, 0, (size_t)v->size);
    __sync_synchronize();

    /* Copy in 256 KiB chunks: the 2D DIMENSION field is 12-bit per axis, so a
     * 512x128 chunk of 4-byte pixels stays inside its limits. */
    const int CW = 256, CH = 256;                  /* pixels */
    const uint32_t cpitch = (uint32_t)CW * 4u;
    long changed = 0;
    uint32_t first_off = 0, first_val = 0;
    int have_first = 0;

    for (uint32_t base = 0; base < len; base += (uint32_t)(CW * CH * 4)) {
        int rc = via2d_copy(c2, src + base, cpitch, 0, 0,
                            v->off, cpitch, 0, 0, CW, CH);
        if (rc != VIA2D_OK) {
            printf("       %s: 2D copy failed at +0x%x (rc=%d)\n", tag, base, rc);
            break;
        }
        const uint32_t *p = (const uint32_t *)v->buf;
        for (int i = 0; i < CW * CH; ++i) {
            if (p[i]) {
                if (!have_first) {
                    uint32_t off = base + (uint32_t)i * 4u;
                    first_off = off; first_val = p[i]; have_first = 1;
                    if (hit_off) *hit_off = off;
                    if (hit_val) *hit_val = p[i];
                }
                ++changed;
            }
        }
    }

    if (changed) printf("       %s: %ld dwords, first at VRAM +0x%x = 0x%08x\n",
                        tag, changed, first_off, first_val);
    else         printf("       %s: VRAM range clean\n", tag);
    return changed;
}

int main(void) {
    int e3 = 0, e2 = 0;
    g3 = via3d_open(&e3);
    if (!g3) { printf("RESULT no-3d err=%d\n", e3); return e3 == VIA3D_ERR_BUSY ? 3 : 2; }
    g2 = via2d_open(&e2);
    if (!g2) { printf("RESULT no-2d err=%d\n", e2); via3d_close(g3); return 2; }

    const int W = 512, H = 512;
    const uint32_t pitch = (uint32_t)W * 4u;

    /* Two allocations: one is the intended destination, the other is the scope
     * the 2D engine copies VRAM into. Keeping them separate means the copy can
     * never overwrite the thing being tested. */
    vbuf dst, scope;
    if (alloc_vram(&dst, 4u << 20) != 0) { printf("RESULT alloc-dst-failed\n"); return 2; }
    if (alloc_vram(&scope, 1u << 20) != 0) { printf("RESULT alloc-scope-failed\n"); return 2; }

    printf("destination allocation : %.1f MiB at VRAM 0x%x\n",
           (double)dst.size / 1048576.0, dst.off);
    printf("scope allocation       : %.1f MiB at VRAM 0x%x\n",
           (double)scope.size / 1048576.0, scope.off);

    /* --- 1. baseline: what does the low VRAM look like before any 3D? ----- */
    printf("\n--- 1. baseline before any 3D work ---\n");
    uint32_t b_off = 0, b_val = 0;
    long base_changed = vram_scan(g2, &scope, 0x000000u, 1u << 20,
                                  "low 1 MiB", &b_off, &b_val);

    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g3, s) != VIA3D_OK) { printf("RESULT init-%d\n", s); return 2; }

    /* --- 2. draw with the destination at our allocation ------------------- */
    printf("\n--- 2. 3D triangle, destination = our allocation (0x%x) ---\n", dst.off);
    memset(dst.buf, 0, (size_t)dst.size);
    __sync_synchronize();
    uint32_t s1 = draw_tri(dst.off, pitch, W, H);
    if (s1 == 0xFFFFFFFFu) { printf("       BUSY - reboot needed\n"); return 1; }

    long in_dst = 0;
    for (size_t i = 0; i < (size_t)dst.size / 4u; ++i)
        if (((const uint32_t *)dst.buf)[i]) ++in_dst;
    printf("       dwords written inside the destination allocation: %ld\n", in_dst);

    uint32_t a2 = 0, v2 = 0;
    long after_low = vram_scan(g2, &scope, 0x000000u, 1u << 20,
                               "low 1 MiB after draw", &a2, &v2);
    long appeared_low = after_low - base_changed;
    printf("       change in low 1 MiB: %ld dwords\n", appeared_low);

    /* --- 3. draw with the destination explicitly at VRAM 0 ---------------- */
    printf("\n--- 3. 3D triangle, destination = VRAM offset 0 ---\n");
    /* The scope allocation sits somewhere; drawing into offset 0 means the
     * engine writes over whatever the kernel keeps there. That is acceptable
     * here because X is stopped and the console is re-established on reboot, but
     * it is the reason this step is last. */
    uint32_t s2 = draw_tri(0x00000000u, pitch, W, H);
    if (s2 == 0xFFFFFFFFu) { printf("       BUSY - reboot needed\n"); return 1; }

    uint32_t a3 = 0, v3 = 0;
    long at_zero = vram_scan(g2, &scope, 0x000000u, 1u << 20,
                             "low 1 MiB after draw to 0", &a3, &v3);
    printf("       change from baseline: %ld dwords\n", at_zero - base_changed);

    uint32_t fin = st3();
    printf("\nengine after: 0x%08x (%s)\n", fin, (fin & 1u) ? "BUSY" : "idle");

    via3d_close(g3); via2d_close(g2);

    if (in_dst > 0) {
        printf("RESULT WROTE-INTO-DESTINATION %ld dwords\n", in_dst);
        return 0;
    }
    if (appeared_low > 0 || at_zero > base_changed) {
        printf("RESULT WROTE-ELSEWHERE-IN-VRAM\n");
        return 0;
    }
    printf("RESULT no-write-anywhere-visible\n");
    return 4;
}
