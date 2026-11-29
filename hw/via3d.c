/* via3d.c — VIA Chrome9 3D engine access from userspace.
 *
 * The stream emitted here is the same one the DDX builds in via_3d.c and dumps
 * to the engine in via_exa.c:viaFlushPCI(). Two ports carry it:
 *
 *   TRANSET   (0x43C)  receives the parameter type for a header-2 block
 *   TRANSPACE (0x440)  receives the parameter words
 *
 * A header-1 word (0xF0000000 | (offset >> 2)) makes the hardware write the
 * following word straight into that register. That is how the 2D engine is
 * driven as well, and it is how the DDX pushes 3D state that has no parameter
 * sub-address.
 *
 * Both ports are documented WRITE-ONLY, so no readback can confirm delivery.
 * The only usable evidence is the result in memory, which is what via3d_test
 * checks.
 */

#define _GNU_SOURCE
#include "via3d.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define VIA_VENDOR 0x1106
#define PCI_CLASS_DISPLAY 0x03

/* Ports */
#define R_TRANSET 0x43C
#define R_TRANSPACE 0x440
#define R_STATUS 0x400

/* The 3D register window starts at BAR1+0x800 (manual, "Memory Mapped I/O
 * Address Space Partition Table": 0x800-0xBFF = 3D engine). Offsets below are
 * relative to that window. An earlier version read offset 0x000 for the status,
 * which is the 2D GECMD register - that is why a "0x800 status" line printed
 * 0xff7fff76 (a stale 2D command) while the real 3D window read 0. */
#define W3D 0x800
#define R3D_STATUS 0x000
#define R3D_CR_MISC0 0x030

/* Command header markers (via_3d_reg.h) */
#define HALCYON_HEADER2 0xF210F110u
#define HALCYON_HEADER1MASK 0xFFFFFC00u
#define HALCYON_HEADER1 0xF0000000u

/* Parameter types */
#define HC_ParaType_NotTex 0x0001u
#define HC_ParaType_CmdVdata 0x0000u

/* NotTex sub-addresses */
#define HC_SubA_HEnable 0x0000u
#define HC_SubA_HABLRFCa 0x0039u
#define HC_SubA_HABLCsat 0x0034u
#define HC_SubA_HABLAsat 0x0036u
#define HC_SubA_HABLCop 0x0035u
#define HC_SubA_HABLAop 0x0037u
#define HC_SubA_HABLRFCb 0x003au
#define HC_SubA_HDBBasL 0x0040u
#define HC_SubA_HDBBasH 0x0041u
#define HC_SubA_HDBFM 0x0042u
#define HC_SubA_HFBBMSKL 0x0043u
#define HC_SubA_HROP 0x0044u
#define HC_SubA_HClipTB 0x0070u
#define HC_SubA_HClipLR 0x0071u
#define HC_SubA_HSolidCL 0x007au
#define HC_SubA_HPixGC 0x007bu

/* Enable bits */
#define HC_HenCW_MASK 0x00010000u
#define HC_HenAW_MASK 0x00000400u

/* Destination format */
#define HC_HDBPit_MASK 0x00003fffu
#define HC_HDBFM_ARGB8888 0x00090000u
#define HC_HDBLoc_Local 0x00000000u

/* ROP: the DDX solid path uses 0x0c (pattern) */
#define HC_HROP_P 0x00000c00u

/* Primitive / fire */
#define HC_HPMType_Tri 0x00020000u
#define HC_HPLEND_MASK 0x00000100u
#define HC_HPMValidN_MASK 0x00000200u
#define HC_HE3Fire_MASK 0x00100000u

/* Status bits */
#define STATUS_BUSY (0x00000080u | 0x00000002u)
#define STATUS_SPIN_LIMIT 4000000

struct via3d_ctx {
    int memfd;
    void *mmio;
    unsigned long submits;
};

/* ---------------------------------------------------------------- plumbing */

static uint16_t pci_read16(const char *dir, int off) {
    char path[640];
    snprintf(path, sizeof(path), "%s/config", dir);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0xFFFF;
    uint16_t v = 0xFFFF;
    if (pread(fd, &v, 2, off) != 2) v = 0xFFFF;
    close(fd);
    return v;
}

static uint64_t pci_bar(const char *dir, int index) {
    char path[640];
    snprintf(path, sizeof(path), "%s/resource", dir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    uint64_t out = 0;
    for (int i = 0; fgets(line, sizeof(line), f); ++i) {
        unsigned long long s = 0, e = 0, fl = 0;
        if (sscanf(line, "%llx %llx %llx", &s, &e, &fl) == 3 && i == index) { out = s; break; }
    }
    fclose(f);
    return out;
}

static const char *find_display(char *buf, size_t len) {
    for (int bus = 0; bus < 8; ++bus)
        for (int slot = 0; slot < 32; ++slot) {
            char dir[640];
            snprintf(dir, sizeof(dir), "/sys/bus/pci/devices/0000:%02x:%02x.0", bus, slot);
            if (access(dir, F_OK) != 0) continue;
            if (pci_read16(dir, 0x00) != VIA_VENDOR) continue;
            if (((pci_read16(dir, 0x0A) >> 8) & 0xFF) != PCI_CLASS_DISPLAY) continue;
            snprintf(buf, len, "%s", dir);
            return buf;
        }
    return NULL;
}

static inline void wr(via3d_ctx *c, uint32_t reg, uint32_t val) {
    *(volatile uint32_t *)((uint8_t *)c->mmio + reg) = val;
}

static inline uint32_t rd(via3d_ctx *c, uint32_t reg) {
    return *(volatile uint32_t *)((uint8_t *)c->mmio + reg);
}

/* Wait between stream words, exactly as viaFlushPCI does before a header-1
 * word: the command regulator must have room. */
static void wait_room(via3d_ctx *c) {
    int spins = 0;
    while ((rd(c, R_STATUS) & STATUS_BUSY) && spins < STATUS_SPIN_LIMIT) ++spins;
}

/* header 1: a direct register write.
 *
 * In via_exa.c:viaFlushPCI() the header-1 branch does exactly this:
 *   offset = (*bp++ & 0x0FFFFFFF) << 2;
 *   value  = *bp++;
 *   VIASETREG(offset, value);
 * i.e. the word pair is decoded into a plain register write, NOT queued on
 * TRANSET. HALCYON_HEADER1 is only the marker that the decoder consumes. */
static void emit_h1(via3d_ctx *c, uint32_t offset, uint32_t value) {
    (void)0;
    wr(c, offset, value);
}

/* header 2: open a parameter block.
 *
 * The DDX stores HALCYON_HEADER2 in its command buffer as a marker, then the
 * next buffer word - which is (paraType << 16) - is what actually reaches
 * TRANSET:
 *   VIASETREG(VIA_REG_TRANSET, transSetting = *bp++);
 *
 * Writing 0xF210F110 to TRANSET (as an earlier version of this file did) hands
 * the engine a header marker instead of a parameter type. The engine acknowledges
 * the writes and produces nothing, which is exactly what the first test run
 * showed: submit rc=0, 0 pixels.
 *
 * A paraType of HC_ParaType_CmdVdata (0x0000) makes the decoder stream every
 * following word to TRANSPACE without looking for headers - that is how vertex
 * data travels, and it is why the branch in viaFlushPCI tests
 * `transSetting != HC_ParaType_CmdVdata` before checking for a new header. */
static void emit_h2_open(via3d_ctx *c, uint32_t para_type) {
    wait_room(c);
    wr(c, R_TRANSET, para_type << 16);
}

/* one parameter: (subAddress << 24) | (value & 0xFFFFFF) */
static void emit_sub(via3d_ctx *c, uint32_t sub_a, uint32_t value) {
    wr(c, R_TRANSPACE, (sub_a << 24) | (value & 0x00FFFFFFu));
}

/* raw word into TRANSPACE, used for vertex data and floats */
static void emit_word(via3d_ctx *c, uint32_t word) {
    wr(c, R_TRANSPACE, word);
}

static void emit_float(via3d_ctx *c, float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    emit_word(c, bits);
}

/* -------------------------------------------------------------- lifecycle */

via3d_ctx *via3d_open(int *err) {
    if (err) *err = VIA3D_OK;
    char dir[640];
    if (!find_display(dir, sizeof(dir))) { if (err) *err = VIA3D_ERR_NODEV; return NULL; }

    uint64_t mmio_pa = pci_bar(dir, 1);
    if (!mmio_pa) { if (err) *err = VIA3D_ERR_NODEV; return NULL; }

    via3d_ctx *c = calloc(1, sizeof(*c));
    if (!c) { if (err) *err = VIA3D_ERR_OPEN; return NULL; }
    c->memfd = open("/dev/mem", O_RDWR | O_SYNC);
    if (c->memfd < 0) { if (err) *err = VIA3D_ERR_MMIO; free(c); return NULL; }
    c->mmio = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_SHARED, c->memfd, (off_t)mmio_pa);
    if (c->mmio == MAP_FAILED) {
        if (err) *err = VIA3D_ERR_MMIO;
        close(c->memfd);
        free(c);
        return NULL;
    }
    if (rd(c, R_STATUS) == 0xFFFFFFFFu) {
        if (err) *err = VIA3D_ERR_MMIO;
        via3d_close(c);
        return NULL;
    }
    return c;
}

void via3d_close(via3d_ctx *c) {
    if (!c) return;
    if (c->mmio != MAP_FAILED) munmap(c->mmio, 0x10000);
    if (c->memfd >= 0) close(c->memfd);
    free(c);
}

/* The 3D engine's idle bit, per the HC3 manual: offset 0x00, bit 0,
 * "3D Engine Status, 0: Idle, 1: Busy". Offset is inside the 3D window. */
uint32_t via3d_status(via3d_ctx *c) { return c ? rd(c, W3D + R3D_STATUS) : 0xFFFFFFFFu; }

/* CR Miscellaneous Status 0 (3D window + 0x30). Bit 27 is documented as
 * "Command Acceptable"; bit 29 is "E3 Clock Enable" but the register is marked
 * read-only there, so it cannot be set and must not be interpreted as a switch
 * we forgot to flip. */
uint32_t via3d_clock_status(via3d_ctx *c) { return c ? rd(c, W3D + R3D_CR_MISC0) : 0; }
unsigned long via3d_submits(const via3d_ctx *c) { return c ? c->submits : 0; }

uint32_t via3d_read32(via3d_ctx *c, uint32_t reg) {
    if (!c || reg > 0xFFFC) return 0;
    return rd(c, reg);
}

void via3d_write32(via3d_ctx *c, uint32_t reg, uint32_t value) {
    if (!c || reg > 0xFFFC) return;
    wr(c, reg, value);
}

void via3d_write_trans(via3d_ctx *c, uint32_t transet, uint32_t transpce) {
    if (!c) return;
    wr(c, R_TRANSET, transet);
    wr(c, R_TRANSPACE, transpce);
}

/* ---------------------------------------------------------- engine init */

/* Replays viaInitialize3DEngine() from ddx-openchrome/src/via_ums.c:584.
 *
 * That function is the only place in the whole stack that brings the 3D engine
 * out of reset, and it is reachable only through the DDX UMS acceleration path
 * (via_ums.c:673 inside viaUMSAccelInit). Under KMS - which is how this machine
 * runs - the kernel driver does modesetting and the DDX skips UMS entirely, so
 * the 3D block is never programmed. That is the real reason a fully formed
 * command stream produced no pixels:
 *
 *   before: 0x800 = 0x00000000, 0x830 = 0x00000000
 *            E3 clock gated, CR_ACTIVE "not accepting"
 *
 * The sequence is chip-family specific; P4M900 uses the PCIe VQ variant.
 * It is long (hundreds of TRANSPACE words) because it clears the parameter
 * memories and sets the engine's default hazard table. Writes are batched with
 * the same spacing the DDX uses.
 */
int via3d_init_engine(via3d_ctx *c) {
    if (!c) return VIA3D_ERR_ARG;
    uint32_t before = rd(c, W3D + R3D_CR_MISC0);
    int i;

    /* --- 2D/3D shared reset: clear the parameter address space.
     * viaInitialize2DEngine() first zeroes 0x04..0x40 of the 2D block and then
     * runs viaInitPCIe(); both are part of getting the engines out of a state
     * left behind by the firmware. --- */
    for (i = 0x04; i <= 0x40; i += 4) wr(c, (uint32_t)i, 0x0);

    /* viaInitPCIe(), via_ums.c:400 */
    wr(c, 0x41c, 0x00100000);
    wr(c, 0x420, 0x680A0000);
    wr(c, 0x420, 0x02000000);

    /* --- viaInitialize3DEngine(), via_ums.c:584 --- */

    /* 1. clear parameter memory for the NotTex space */
    wr(c, R_TRANSET, 0x00010000);
    for (i = 0; i <= 0x7D; ++i) wr(c, R_TRANSPACE, (uint32_t)i << 24);

    /* 2. clear the texture parameter memory, then set the default at 0x94 */
    wr(c, R_TRANSET, 0x00020000);
    for (i = 0; i <= 0x94; ++i) wr(c, R_TRANSPACE, (uint32_t)i << 24);
    wr(c, R_TRANSPACE, 0x82400000);

    /* 3. same for the second texture space */
    wr(c, R_TRANSET, 0x01020000);
    for (i = 0; i <= 0x94; ++i) wr(c, R_TRANSPACE, (uint32_t)i << 24);
    wr(c, R_TRANSPACE, 0x82400000);

    /* 4. automatic parameter space */
    wr(c, R_TRANSET, 0xfe020000);
    for (i = 0; i <= 0x03; ++i) wr(c, R_TRANSPACE, (uint32_t)i << 24);

    /* 5. clear the 256-entry parameter RAM */
    wr(c, R_TRANSET, 0x00030000);
    for (i = 0; i <= 0xFF; ++i) wr(c, R_TRANSPACE, 0);

    /* 6. engine defaults: hazard table entries, then the queue pointers.
     *    The literal values come from the vendor sequence. */
    wr(c, R_TRANSET, 0x00100000);
    wr(c, R_TRANSPACE, 0x00333004);
    wr(c, R_TRANSPACE, 0x10000002);
    wr(c, R_TRANSPACE, 0x60000000);
    wr(c, R_TRANSPACE, 0x61000000);
    wr(c, R_TRANSPACE, 0x62000000);
    wr(c, R_TRANSPACE, 0x63000000);
    wr(c, R_TRANSPACE, 0x64000000);

    wr(c, R_TRANSET, 0x00fe0000);
    wr(c, R_TRANSPACE, 0x4000800f);   /* non-CLE266 default from via_ums.c:621 */
    wr(c, R_TRANSPACE, 0x44000000);
    wr(c, R_TRANSPACE, 0x45080C04);
    wr(c, R_TRANSPACE, 0x46800408);

    /* 7. VIRTUAL QUEUE - NOT PROGRAMMED HERE.
     *
     * This is the block that hung the machine on 2026-11-29. In the DDX those
     * four words are not literals:
     *
     *   vqStartL = 0x50000000 | (vqStartAddr & 0xFFFFFF)
     *   vqEndL   = 0x51000000 | (vqEndAddr   & 0xFFFFFF)
     *   ...
     *
     * where VQStart/VQEnd come from a real drm_bo_alloc of VIA_VQ_SIZE. I had
     * copied the bare 0x50000000..0x53000000 markers, and the hardware takes
     * only value & 0xFFFFFF, so the engine was told its command queue sits at
     * VRAM offset 0 - the frame buffer - and started reading pixels as
     * commands. The host stopped answering ARP within seconds.
     *
     * The DDX guards the whole block with `if (pVia->VQStart != 0)`
     * (via_ums.c:558). Reproducing that condition is the minimum; requiring a
     * real allocation is the honest version, so this function refuses to emit
     * these words unless the caller supplies one. See docs/INCIDENT-2026-11-29.
     *
     * Header-2 traffic does not need the queue, so leaving it unprogrammed
     * costs nothing for the draw path tested here.
     */

    /* 8. opening-state defaults from the vendor blob (no queue pointers). */
    wr(c, R_TRANSET, 0x00fe0000);
    wr(c, R_TRANSPACE, 0x08000001);
    wr(c, R_TRANSPACE, 0x0A000183);
    wr(c, R_TRANSPACE, 0x0B00019F);
    wr(c, R_TRANSPACE, 0x0C00018B);
    wr(c, R_TRANSPACE, 0x0D00019B);
    wr(c, R_TRANSPACE, 0x0E000000);
    wr(c, R_TRANSPACE, 0x0F000000);
    wr(c, R_TRANSPACE, 0x10000000);
    wr(c, R_TRANSPACE, 0x11000000);
    wr(c, R_TRANSPACE, 0x20000000);

    /* Give the regulator time to drain the stream before reading status. */
    usleep(20000);
    int rc = via3d_sync(c);

    uint32_t after = rd(c, W3D + R3D_CR_MISC0);
    fprintf(stderr,
            "[via3d] init: 0x830 0x%08x -> 0x%08x (E3 clock %s, CR %s), rc=%d\n",
            before, after,
            (after & (1u << 29)) ? "ENABLED" : "gated",
            (after & (1u << 27)) ? "accepting" : "not accepting", rc);
    return rc;
}

int via3d_sync(via3d_ctx *c) {    if (!c) return VIA3D_ERR_ARG;
    int spins = 0;
    while ((rd(c, W3D + R3D_STATUS) & 1u) && spins < STATUS_SPIN_LIMIT) ++spins;
    if (rd(c, W3D + R3D_STATUS) & 1u) return VIA3D_ERR_TIMEOUT;
    spins = 0;
    while ((rd(c, R_STATUS) & STATUS_BUSY) && spins < STATUS_SPIN_LIMIT) ++spins;
    return (rd(c, R_STATUS) & STATUS_BUSY) ? VIA3D_ERR_TIMEOUT : VIA3D_OK;
}

/* ------------------------------------------------------------------ draw */

int via3d_solid_triangle(via3d_ctx *c, uint32_t vram_offset, uint32_t pitch,
                         float x0, float y0, float x1, float y1,
                         float x2, float y2, uint32_t colour) {
    if (!c) return VIA3D_ERR_ARG;
    if (pitch == 0 || (pitch & 7u) || (vram_offset & 7u)) return VIA3D_ERR_ARG;
    if ((pitch & ~HC_HDBPit_MASK) != 0) return VIA3D_ERR_ARG;

    /* Bounding box for the clip window, clamped to sane values. */
    float minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    float maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    float miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    float maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    if (maxx <= minx || maxy <= miny) return VIA3D_ERR_ARG;
    int cx = (int)minx, cy = (int)miny;
    int cw = (int)(maxx - minx) + 1, ch = (int)(maxy - miny) + 1;
    if (cx < 0) { cw += cx; cx = 0; }
    if (cy < 0) { ch += cy; cy = 0; }
    if (cw <= 0 || ch <= 0) return VIA3D_ERR_ARG;
    if (cw > 4095) cw = 4095;
    if (ch > 4095) ch = 4095;

    /* --- destination: offset, format + pitch --- */
    emit_h2_open(c, HC_ParaType_NotTex);
    emit_sub(c, HC_SubA_HDBBasL, vram_offset & 0x00FFFFFFu);
    emit_sub(c, HC_SubA_HDBBasH, vram_offset >> 24);
    emit_sub(c, HC_SubA_HDBFM, HC_HDBFM_ARGB8888 | (pitch & HC_HDBPit_MASK) | HC_HDBLoc_Local);

    /* --- blending off --- */
    emit_h2_open(c, HC_ParaType_NotTex);
    emit_sub(c, HC_SubA_HABLRFCa, 0);
    emit_sub(c, HC_SubA_HABLRFCb, 0);
    emit_sub(c, HC_SubA_HABLCsat, 0);
    emit_sub(c, HC_SubA_HABLCop, 0);
    emit_sub(c, HC_SubA_HABLAsat, 0);
    emit_sub(c, HC_SubA_HABLAop, 0);

    /* --- raster op, plane mask, solid colour --- */
    emit_h2_open(c, HC_ParaType_NotTex);
    emit_sub(c, HC_SubA_HROP, HC_HROP_P | 0x00);          /* plane mask hi = 0 */
    emit_sub(c, HC_SubA_HFBBMSKL, 0x00FFFFFFu);           /* plane mask lo      */
    emit_sub(c, HC_SubA_HSolidCL, colour & 0x00FFFFFFu);
    emit_sub(c, HC_SubA_HPixGC, ((colour & 0xFF000000u) >> 16) | 0xFFu);

    /* --- enables: write colour and alpha, no texture, no blend --- */
    emit_h2_open(c, HC_ParaType_NotTex);
    emit_sub(c, HC_SubA_HEnable, HC_HenCW_MASK | HC_HenAW_MASK);

    /* --- clip window --- */
    emit_h2_open(c, HC_ParaType_NotTex);
    emit_sub(c, HC_SubA_HClipTB, ((uint32_t)cy << 12) | (uint32_t)(cy + ch));
    emit_sub(c, HC_SubA_HClipLR, ((uint32_t)cx << 12) | (uint32_t)(cx + cw));

    /* --- vertex data: one triangle --- */
    emit_h2_open(c, HC_ParaType_CmdVdata);
    /* acmd: bits 14,13,11 as the DDX sets them for an untextured primitive */
    emit_sub(c, 0x00ECu, (1u << 14) | (1u << 13) | (1u << 11));
    /* primitive type, carried on the second CmdVdata slot */
    emit_sub(c, 0x00EEu, HC_HPMType_Tri);

    /* CCW winding, w = 0.05 as the DDX uses */
    emit_float(c, x0); emit_float(c, y0); emit_float(c, 0.05f);
    emit_float(c, x1); emit_float(c, y1); emit_float(c, 0.05f);
    emit_float(c, x2); emit_float(c, y2); emit_float(c, 0.05f);

    /* fire */
    uint32_t fire = HC_HPMType_Tri | HC_HPLEND_MASK | HC_HPMValidN_MASK | HC_HE3Fire_MASK;
    emit_sub(c, 0x00EEu, fire);
    emit_sub(c, 0x00EEu, fire);

    int rc = via3d_sync(c);
    if (rc == VIA3D_OK) ++c->submits;
    return rc;
}
