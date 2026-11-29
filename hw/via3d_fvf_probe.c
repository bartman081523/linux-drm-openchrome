/* via3d_fvf_probe.c — is the engine waiting because nobody told it the vertex size?
 *
 * THE MEASUREMENT THAT POINTS HERE
 * ================================
 * Stage-by-stage status readback on e5010, 2D-engine untouched, X stopped:
 *
 *   init / dest / drawing / enable / clip    0x0f000000   idle
 *   open ParaType 00h and write NOTHING      0x0f000000   idle   <- header harmless
 *   ...then the two control words 0xEC/0xEE  0x0f004021   BUSY
 *   ...bare vertices, no control words       0x0f000021   BUSY   <- VP waiting
 *
 * Two things follow. The block header is harmless, so the fault is in what goes
 * INTO the block. And the vertex processor accepts data and then waits - the
 * BUSY-bit-5 signature of "I have vertices buffered and I am not finished".
 *
 * THE HYPOTHESIS
 * ==============
 * Something must tell CR how to packetise the vertex stream: how many 32-bit
 * words make one vertex, which attributes they carry, and how many vertices the
 * list holds. In the VX800 manual that is HParaType 04h sub-address 00h (FVF
 * length) and 01h (attribute list), plus 24h (vertex count for the list).
 *
 * Nothing in this repo writes any of it - not the DDX, not the kernel driver.
 * If the length defaults to zero, CR can never complete a vertex, so it waits
 * forever and reports exactly the bit pattern measured above.
 *
 * WHY THIS FILE VERIFIES PIXELS AND NOT JUST "IDLE"
 * =================================================
 * "Engine idle" is not success. An engine that silently dropped the command is
 * also idle. So this probe allocates VRAM through the kernel's own GEM ioctl,
 * points the destination at it, and counts pixels of the requested colour after
 * the draw. A run only counts as a draw if pixels actually changed.
 *
 * VARIANTS (one per boot - a failure leaves the engine BUSY)
 * =========================================================
 *   1  FVF(3 words, X/Y/W) + HVTXNum=3 + 3 bare vertices          no fire word
 *   2  as 1, plus one fire word (HPMType_Tri | LEND | ValidN | Fire)
 *   3  as 2, but FVF says 6 words per vertex (x,y,w + 3 spare)
 *   4  no FVF at all, bare vertices + fire word (control for 2)
 *
 * Run 1 first. If it draws, automatic firing works and no fire word is needed.
 * If it goes idle without pixels, the FVF is right but the fire is missing, and
 * 2 is the next step. If it stays BUSY, the FVF encoding is wrong, and 3 tests
 * whether the length unit is what the manual says.
 *
 * Exit: 0 drew pixels, 1 engine BUSY (reboot), 2 no device, 3 already busy,
 *       4 idle but no pixels.
 */

#define _GNU_SOURCE
#include "via3d.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <drm/drm.h>

#define W3D        0x400u
#define R3D_STATUS 0x000u

#define SubA_HDBBasL  0x0040u
#define SubA_HDBBasH  0x0041u
#define SubA_HDBFM    0x0042u
#define SubA_HFBBMSKL 0x0043u
#define SubA_HROP     0x0044u
#define SubA_HSolidCL 0x007Au
#define SubA_HPixGC   0x007Bu
#define SubA_HEnable  0x0000u
#define SubA_HClipTB  0x0070u
#define SubA_HClipLR  0x0071u

/* HParaType 04h: vertex and primitive setting. */
#define SubA_HFVF0    0x0000u    /* bits 5:0 FVF vertex length, words */
#define SubA_HFVF1    0x0001u    /* attribute numbers */
#define SubA_HVTXNum  0x0024u    /* vertices in the current list */

#define HPLEND      0x00000100u
#define HPMValidN   0x00000200u
#define HE3Fire     0x00100000u
#define HPMType_Tri 0x00020000u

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
static const uint32_t COLOUR = 0x00FF0000u;   /* red, opaque */

static void mark(const char *what, uint32_t st) {
    FILE *f = fopen("/var/log/via3d-fvf.log", "a");
    if (!f) return;
    if (st == 0xFFFFFFFFu) fprintf(f, "%s\n", what);
    else fprintf(f, "  %-26s status=0x%08x\n", what, st);
    fflush(f); fsync(fileno(f)); fclose(f);
}

static uint32_t st(void) { return via3d_read32(g, W3D + R3D_STATUS); }

static void open_block(uint32_t para) { via3d_write32(g, 0x43Cu, para << 16); }
static void sub(uint32_t a, uint32_t v) {
    via3d_write32(g, 0x440u, (a << 24) | (v & 0x00FFFFFFu));
}
static void flt(float f) {
    uint32_t b; memcpy(&b, &f, sizeof(b));
    via3d_write32(g, 0x440u, b);
}

static int report(const char *what) {
    uint32_t s = st();
    printf("  %-26s status=0x%08x  3D=%s vp=%s\n", what, s,
           (s & 1u) ? "BUSY" : "idle", (s & 32u) ? "BUSY" : "idle");
    mark(what, s);
    return (s & 1u) != 0;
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

int main(int argc, char **argv) {
    int variant = argc > 1 ? atoi(argv[1]) : 1;

    int err = 0;
    g = via3d_open(&err);
    if (!g) { printf("RESULT no-device err=%d\n", err); return err == VIA3D_ERR_BUSY ? 3 : 2; }

    const int BW = 512, BH = 512;
    const uint32_t pitch = (uint32_t)BW * 4u;

    vbuf v;
    if (alloc_vram(&v, (uint64_t)pitch * BH) != 0) { printf("RESULT alloc-failed\n"); via3d_close(g); return 2; }
    memset(v.buf, 0, (size_t)v.size);
    __sync_synchronize();

    printf("=== variant %d, target %dx%d at vram 0x%x ===\n", variant, BW, BH, v.off);
    printf("engine before: 0x%08x\n\n", st());
    mark("--- begin ---", 0xFFFFFFFFu);

    /* --- proven-harmless preamble ---------------------------------------- */
    for (int s = 1; s <= 8; ++s)
        if (via3d_init_stage(g, s) != VIA3D_OK) { printf("RESULT init-stage-%d-failed\n", s); return 2; }
    report("after init");
    if (st() & 1u) { printf("RESULT busy-after-init\n"); return 1; }

    open_block(0x0001u);
    sub(SubA_HDBBasL, v.off & 0x00FFFFFFu);
    sub(SubA_HDBBasH, (v.off >> 24) & 0xFFu);
    sub(SubA_HDBFM, 0x00090000u | (pitch & 0x3FFFu));
    report("after dest");
    if (st() & 1u) { printf("RESULT busy-after-dest\n"); return 1; }

    open_block(0x0001u);
    sub(SubA_HROP, 0x00000CFFu);
    sub(SubA_HFBBMSKL, 0x00FFFFFFu);
    sub(SubA_HSolidCL, COLOUR & 0x00FFFFFFu);
    sub(SubA_HPixGC, (COLOUR >> 24) & 0xFFu);
    report("after drawing");
    if (st() & 1u) { printf("RESULT busy-after-drawing\n"); return 1; }

    open_block(0x0001u);
    sub(SubA_HEnable, 0x00010000u | 0x00000400u);   /* write colour + alpha */
    report("after enable");
    if (st() & 1u) { printf("RESULT busy-after-enable\n"); return 1; }

    open_block(0x0001u);
    sub(SubA_HClipTB, (0u << 12) | (uint32_t)BH);
    sub(SubA_HClipLR, (0u << 12) | (uint32_t)BW);
    report("after clip");
    if (st() & 1u) { printf("RESULT busy-after-clip\n"); return 1; }

    /* --- the hypothesis: declare the vertex layout ------------------------ */
    const int words_per_vertex = (variant == 3) ? 6 : 3;

    if (variant != 4) {
        mark("FVF-length", 0xFFFFFFFFu);
        open_block(0x0004u);
        sub(SubA_HFVF0, (uint32_t)words_per_vertex & 0x3Fu);   /* bits 5:0 */
        printf("  FVF sub 00h = %d words/vertex\n", words_per_vertex);

        /* Attribute list: 1st = X (0), 2nd = Y (1), 3rd = W (3).
         * Packed as the manual lays them out: bits 5:0, 13:8, 21:16. */
        sub(SubA_HFVF1, (0u) | (1u << 8) | (3u << 16));
        printf("  FVF sub 01h = attrs X,Y,W\n");

        sub(SubA_HVTXNum, 3u);
        printf("  HVTXNum     = 3 vertices\n");

        report("after FVF");
        if (st() & 1u) { printf("RESULT busy-after-fvf\n"); return 1; }
    } else {
        printf("  control: no FVF written\n");
    }

    /* --- vertices --------------------------------------------------------- */
    mark("vertices", 0xFFFFFFFFu);
    open_block(0x0000u);
    const float tri[9] = { 64.f, 64.f, 0.05f,
                           192.f, 64.f, 0.05f,
                           64.f, 160.f, 0.05f };
    for (int i = 0; i < 9; ++i) flt(tri[i]);
    if (variant == 3) {                       /* pad to 6 words per vertex */
        for (int i = 0; i < 9; ++i) flt(0.0f);
    }
    usleep(2000);
    report("after vertices");

    /* --- fire ------------------------------------------------------------- */
    const int want_fire = (variant == 2 || variant == 3 || variant == 4);
    if (want_fire) {
        const uint32_t fire = HPMType_Tri | HPLEND | HPMValidN | HE3Fire;
        mark("FIRE", 0xFFFFFFFFu);
        printf("  fire word = 0x%06x\n", fire);
        sub(0x00EEu, fire);
        sub(0x00EEu, fire);
    } else {
        printf("  no fire word written (testing automatic fire)\n");
    }

    int spins = 0;
    uint32_t s = 0;
    for (spins = 0; spins < 400000; ++spins) {
        s = st();
        if (!(s & 1u)) break;
        if ((spins % 5000) == 0) usleep(50);
    }
    printf("  after settle               status=0x%08x  spins=%d  -> %s\n",
           s, spins, (s & 1u) ? "STILL BUSY" : "IDLE");
    mark("after settle", s);

    int busy = (s & 1u) != 0;

    /* --- the only thing that counts: did pixels change -------------------- */
    long drawn = 0;
    for (int y = 0; y < BH; ++y) {
        const uint32_t *row = (const uint32_t *)(v.buf + (size_t)y * pitch);
        for (int x = 0; x < BW; ++x)
            if ((row[x] & 0x00FFFFFFu) == (COLOUR & 0x00FFFFFFu)) ++drawn;
    }
    printf("  pixels of colour 0x%06x in the buffer: %ld\n", COLOUR, drawn);

    via3d_close(g);

    if (busy)   { printf("RESULT 3D-BUSY after %ld px\n", drawn); return 1; }
    if (drawn)  { printf("RESULT DREW %ld px\n", drawn); return 0; }
    printf("RESULT idle-but-no-pixels\n");
    return 4;
}
