/* via2d.c — VIA Chrome9 2D engine driver for userspace.
 *
 * See via2d.h for the measurements this is based on and for the honest limits.
 * Every register write below is justified by the VIA programming manual
 * (UniChrome Pro II, Part I: Graphics Core / 2D, rev 1.08) and cross-checked
 * against the working DDX implementation in ddx-openchrome/src/via_exa_h2.c.
 */

#define _GNU_SOURCE
#include "via2d.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>

#define VIA_VENDOR 0x1106
#define PCI_CLASS_DISPLAY 0x03

/* 2D engine register file, offsets from BAR1. */
#define R_GECMD 0x000
#define R_GEMODE 0x004
#define R_SRCBASE 0x030
#define R_DSTBASE 0x034
#define R_PITCH 0x038
#define R_SRCPOS 0x008
#define R_DSTPOS 0x00C
#define R_DIMENSION 0x010
#define R_FGCOLOR 0x018
#define R_KEYCONTROL 0x02C
#define R_STATUS 0x400

#define GEMODE_32BPP 0x00000300u
#define GEC_BLT 0x00000001u
#define GEC_FIXCOLOR 0x00002000u
#define GEC_SRC_FB 0x00000000u
#define GEC_DST_XY 0x00000000u
#define GEC_SRC_XY 0x00000000u
#define ROP_PATCOPY 0xF0u
#define ROP_SRCCOPY 0xCCu
#define PITCH_ENABLE 0x80000000u

#define STATUS_BUSY (0x00000080u | 0x00000002u)
#define STATUS_SPIN_LIMIT 4000000

struct via2d_ctx {
    int memfd;
    void *mmio;
    unsigned long ops;
    /* Writes refused because the address landed in the 3D window. Non-zero here
     * means a caller tried to reach past the 2D register file; see the comment
     * on via2d_write32 for why that is not survivable on this hardware. */
    unsigned long refused_3d;
};

/* ---------------------------------------------------------------- helpers */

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
        unsigned long long start = 0, end = 0, flags = 0;
        if (sscanf(line, "%llx %llx %llx", &start, &end, &flags) == 3 && i == index) {
            out = start;
            break;
        }
    }
    fclose(f);
    return out;
}

/* Finds the VIA display controller. Matching the vendor alone is wrong: the
 * northbridge and several PCI bridges share vendor 0x1106 on this machine. */
static const char *find_display(char *buf, size_t len) {
    for (int bus = 0; bus < 8; ++bus) {
        for (int slot = 0; slot < 32; ++slot) {
            char dir[640];
            snprintf(dir, sizeof(dir), "/sys/bus/pci/devices/0000:%02x:%02x.0", bus, slot);
            if (access(dir, F_OK) != 0) continue;
            if (pci_read16(dir, 0x00) != VIA_VENDOR) continue;
            if (((pci_read16(dir, 0x0A) >> 8) & 0xFF) != PCI_CLASS_DISPLAY) continue;
            snprintf(buf, len, "%s", dir);
            return buf;
        }
    }
    return NULL;
}

static inline void wr(via2d_ctx *c, uint32_t reg, uint32_t val) {
    *(volatile uint32_t *)((uint8_t *)c->mmio + reg) = val;
}

static inline uint32_t rd(via2d_ctx *c, uint32_t reg) {
    return *(volatile uint32_t *)((uint8_t *)c->mmio + reg);
}

/* -------------------------------------------------------------- lifecycle */

via2d_ctx *via2d_open(int *err) {
    if (err) *err = VIA2D_OK;

    char dir[640];
    if (!find_display(dir, sizeof(dir))) {
        if (err) *err = VIA2D_ERR_NODEV;
        return NULL;
    }

    uint64_t mmio_pa = pci_bar(dir, 1);
    if (!mmio_pa) {
        if (err) *err = VIA2D_ERR_NODEV;
        return NULL;
    }

    via2d_ctx *c = calloc(1, sizeof(*c));
    if (!c) {
        if (err) *err = VIA2D_ERR_OPEN;
        return NULL;
    }
    c->memfd = -1;
    c->mmio = MAP_FAILED;

    c->memfd = open("/dev/mem", O_RDWR | O_SYNC);
    if (c->memfd < 0) {
        if (err) *err = VIA2D_ERR_MMIO;
        free(c);
        return NULL;
    }

    c->mmio = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, c->memfd, (off_t)mmio_pa);
    if (c->mmio == MAP_FAILED) {
        if (err) *err = VIA2D_ERR_MMIO;
        close(c->memfd);
        free(c);
        return NULL;
    }

    /* A bus that reads back all ones is not answering; refuse to pretend. */
    if (rd(c, R_STATUS) == 0xFFFFFFFFu) {
        if (err) *err = VIA2D_ERR_MMIO;
        via2d_close(c);
        return NULL;
    }

    /* --- the BUSY gate ------------------------------------------------------
     *
     * STATUS at 0x400 carries both engines: bit 0 is 3D, bit 1 is 2D. This
     * function drives only the 2D block, so bit 1 is its own business - but
     * bit 0 is not, and that is the whole point.
     *
     * Measured: with the 3D engine left busy (0x0f000021), starting X and then
     * running a pure 2D test killed the machine. The 3D block holds the command
     * regulator that the 2D block also needs, so "I am only doing 2D" is not a
     * safety argument on this chip.
     *
     * Refusing here means a 2D tool cannot be run against a wedged engine at
     * all, whatever its author believed. Reading the status word is safe;
     * writing anything is what hangs.
     */
    {
        uint32_t st = rd(c, R_STATUS);
        if (st & 1u) {
            if (err) *err = VIA2D_ERR_3D_BUSY;
            via2d_close(c);
            return NULL;
        }
    }

    /* Clear the destination byte mask. This is the single register that made
     * every earlier attempt fail silently: the interface acknowledged commands
     * while the engine suppressed all destination writes. */
    wr(c, R_KEYCONTROL, 0);
    wr(c, R_GECMD, 0);
    if (err) *err = VIA2D_OK;
    return c;
}

void via2d_close(via2d_ctx *c) {
    if (!c) return;
    if (c->mmio != MAP_FAILED) {
        wr(c, R_GECMD, 0);
        munmap(c->mmio, 0x1000);
    }
    if (c->memfd >= 0) close(c->memfd);
    free(c);
}

unsigned long via2d_ops(const via2d_ctx *c) {
    return c ? c->ops : 0;
}

uint32_t via2d_read32(via2d_ctx *c, uint32_t reg) {
    if (!c || reg > 0xFFC) return 0;
    return rd(c, reg);
}

/* Writing into the 3D window from the 2D path has hung this machine five times.
 *
 * The first two were 0x41c/0x420 in the 3D init sequence. The fifth was a
 * palette loop that walked from 0x3E8 upwards in 4-byte steps for 256 entries,
 * which crosses 0x400 after eight of them and then sweeps straight through the
 * 3D register file, three times over (from 0x3E8, 0x400 and 0x800).
 *
 * Both were the same mistake in different clothes: a loop whose upper bound was
 * reasoned about from a base address plus a count, with no guard on the address
 * actually reached. So the guard goes here, at the only place a 2D register can
 * be written, and it refuses by construction rather than by convention.
 *
 * The 2D register file ends before 0x400. Everything at or above it belongs to
 * the 3D block or the burst/DMA area, and this API has no business there.
 */
#define VIA2D_2D_WINDOW_END 0x400u

void via2d_write32(via2d_ctx *c, uint32_t reg, uint32_t value) {
    if (!c) return;
    if (reg >= VIA2D_2D_WINDOW_END) {
        /* Counted, not silent: a caller that trips this is a bug worth seeing. */
        ++c->refused_3d;
        return;
    }
    wr(c, reg, value);
}

unsigned long via2d_refused_3d(const via2d_ctx *c) {
    return c ? c->refused_3d : 0;
}

/* ----------------------------------------------------------------- engine */

int via2d_sync(via2d_ctx *c) {
    if (!c) return VIA2D_ERR_ARG;
    int spins = 0;
    while ((rd(c, R_STATUS) & STATUS_BUSY) && spins < STATUS_SPIN_LIMIT) ++spins;
    return (rd(c, R_STATUS) & STATUS_BUSY) ? VIA2D_ERR_TIMEOUT : VIA2D_OK;
}

/* Both offsets and pitches feed >>3 fields, so both need 8-byte granularity.
 * The manual additionally asks for 128-bit alignment; the callers allocate
 * with at least 64-byte alignment, which satisfies it. */
static int args_ok(uint32_t offset, uint32_t pitch) {
    if (pitch == 0 || (pitch & 7u)) return 0;
    if (offset & 7u) return 0;
    if ((pitch >> 3) > 0x3FFu) return 0;   /* bits 26:16 hold pitch >> 3 */
    if ((offset >> 3) > 0x3FFFFFFu) return 0;
    return 1;
}

int via2d_fill(via2d_ctx *c, uint32_t vram_offset, uint32_t pitch,
               int x, int y, int w, int h, uint32_t colour) {
    if (!c || w <= 0 || h <= 0 || x < 0 || y < 0) return VIA2D_ERR_ARG;
    if (w > 4096 || h > 4096) return VIA2D_ERR_ARG;
    if (!args_ok(vram_offset, pitch)) return VIA2D_ERR_ARG;

    /* Order matters: everything else first, GECMD last. GECMD bit 23 is clear,
     * so writing GECMD is what starts the operation. */
    wr(c, R_KEYCONTROL, 0);
    wr(c, R_GEMODE, GEMODE_32BPP);
    wr(c, R_DSTBASE, vram_offset >> 3);
    wr(c, R_PITCH, PITCH_ENABLE | ((pitch >> 3) << 16));
    wr(c, R_DSTPOS, ((uint32_t)y << 16) | ((uint32_t)x & 0xFFFFu));
    wr(c, R_DIMENSION, (((uint32_t)h - 1u) << 16) | ((uint32_t)w - 1u));
    wr(c, R_FGCOLOR, colour);

    wr(c, R_GECMD, GEC_BLT | GEC_FIXCOLOR | (ROP_PATCOPY << 24));

    int rc = via2d_sync(c);
    if (rc == VIA2D_OK) ++c->ops;
    return rc;
}

/* A copy uses the source position/buffer and ROP 0xCC (SRCCOPY), with the
 * source taken from the frame buffer. Both rectangles must fit the pitch. */
int via2d_copy(via2d_ctx *ctx,
               uint32_t src_offset, uint32_t src_pitch, int src_x, int src_y,
               uint32_t dst_offset, uint32_t dst_pitch, int dst_x, int dst_y,
               int w, int h) {
    if (!ctx || w <= 0 || h <= 0) return VIA2D_ERR_ARG;
    if (src_x < 0 || src_y < 0 || dst_x < 0 || dst_y < 0) return VIA2D_ERR_ARG;
    if (!args_ok(src_offset, src_pitch) || !args_ok(dst_offset, dst_pitch)) return VIA2D_ERR_ARG;
    if (w > 4096 || h > 4096) return VIA2D_ERR_ARG;

    via2d_ctx *c = ctx;
    wr(c, R_KEYCONTROL, 0);
    wr(c, R_GEMODE, GEMODE_32BPP);
    wr(c, R_SRCBASE, src_offset >> 3);
    wr(c, R_SRCPOS, ((uint32_t)src_y << 16) | ((uint32_t)src_x & 0xFFFFu));
    wr(c, R_DSTBASE, dst_offset >> 3);
    wr(c, R_DSTPOS, ((uint32_t)dst_y << 16) | ((uint32_t)dst_x & 0xFFFFu));
    /* Destination pitch in the high half, source pitch in the low half. */
    wr(c, R_PITCH, PITCH_ENABLE | ((dst_pitch >> 3) << 16) | ((src_pitch >> 3) & 0x7FFu));
    wr(c, R_DIMENSION, (((uint32_t)h - 1u) << 16) | ((uint32_t)w - 1u));

    wr(c, R_GECMD, GEC_BLT | GEC_SRC_FB | GEC_SRC_XY | GEC_DST_XY | (ROP_SRCCOPY << 24));

    int rc = via2d_sync(c);
    if (rc == VIA2D_OK) ++c->ops;
    return rc;
}
