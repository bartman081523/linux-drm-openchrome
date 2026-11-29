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
#define W3D 0x400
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

    /* Recording mode: when rec is non-NULL the emitter writes the exact word
     * sequence it WOULD send into this buffer instead of touching the hardware.
     * This exists because every attempt to validate the command format on the
     * live device has either hung the machine or told us nothing, and a format
     * error is exactly what a recording can catch for free. */
    uint32_t *rec;
    int rec_cap;
    int rec_len;
    int rec_overflow;
};

/* Ports and registers captured into the trace so a reviewer can see the
 * complete transaction, not just the data words. */
#define T_WR 0x80000000u   /* plain register write: reg in low bits, value next */

static void rec_push(via3d_ctx *c, uint32_t kind, uint32_t reg, uint32_t value) {
    if (!c->rec) return;
    if (c->rec_len + 2 > c->rec_cap) { c->rec_overflow = 1; return; }
    c->rec[c->rec_len++] = kind | (reg & 0x7FFFFFFFu);
    c->rec[c->rec_len++] = value;
}

void via3d_record(via3d_ctx *c, uint32_t *buf, int capacity_words) {
    if (!c) return;
    c->rec = buf;
    c->rec_cap = capacity_words;
    c->rec_len = 0;
    c->rec_overflow = 0;
}

int via3d_record_length(const via3d_ctx *c) { return c ? c->rec_len : 0; }
int via3d_record_overflowed(const via3d_ctx *c) { return c ? c->rec_overflow : 1; }

void via3d_record_stop(via3d_ctx *c) {
    if (c) c->rec = NULL;
}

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
    /* Room for dir plus the longest suffix appended below ("/resource").
     * Sized from the parameter so the compiler can prove no truncation. */
    char path[640 + 16];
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
    rec_push(c, T_WR, reg, val);
    if (c->rec && c->rec_cap > 0) return;   /* recording: hardware untouched */
    *(volatile uint32_t *)((uint8_t *)c->mmio + reg) = val;
}

static inline uint32_t rd(via3d_ctx *c, uint32_t reg) {
    /* In recording mode the hardware is never read either: report idle so the
     * emitter's wait loops fall through immediately. */
    if (c->rec && c->rec_cap > 0) return 0;
    return *(volatile uint32_t *)((uint8_t *)c->mmio + reg);
}

/* Wait between stream words, exactly as viaFlushPCI does before a header-1
 * word: the command regulator must have room. */
static void wait_room(via3d_ctx *c) {
    int spins = 0;
    while ((rd(c, R_STATUS) & STATUS_BUSY) && spins < STATUS_SPIN_LIMIT) ++spins;
}

/* header 1: a direct register write, NOT a TRANSET command.
 *
 * In via_exa.c:viaFlushPCI() the header-1 branch does exactly this:
 *   offset = (*bp++ & 0x0FFFFFFF) << 2;
 *   value  = *bp++;
 *   VIASETREG(offset, value);
 * i.e. the word pair is decoded into a plain register write on the MMIO window.
 * HALCYON_HEADER1 is only the marker that the decoder consumes, never a value
 * that reaches hardware. There is deliberately no helper for it here: a direct
 * register write is just wr(c, offset, value), and wrapping that in a second
 * name implied the header marker had to be sent, which it must not be.
 */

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

    /* --- the BUSY gate ------------------------------------------------------
     *
     * An engine that reports BUSY is not "a bit behind". It is holding the
     * command regulator, and every later access to the device - including a
     * plain 2D fill or a GEM allocation - can hang on it. Measured on this
     * machine: after a draw left 0x0f000021 (3D + vertex processor BUSY),
     * starting X and then running the 2D test killed the box.
     *
     * That lesson was written down after the fourth hang and then broken after
     * the fifth, because the breaking code was "only 2D" and the rule lived in
     * a document rather than in the code path. So it lives here now: nothing
     * this library opens will touch a device whose 3D engine is busy.
     *
     * Reading the status word is safe. Writing to the engine is not.
     */
    uint32_t st = rd(c, W3D + R3D_STATUS);
    if (st & 1u) {
        if (err) *err = VIA3D_ERR_BUSY;
        via3d_close(c);
        return NULL;
    }

    return c;
}

/* Opens a context that owns NO hardware. Every call is a no-op; all emission
 * goes to the recorder buffer. This makes the command format testable on any
 * machine, by an unprivileged user, with zero risk to a running display. */
via3d_ctx *via3d_open_offline(void) {
    via3d_ctx *c = calloc(1, sizeof(*c));
    if (c) c->memfd = -1;
    return c;
}

void via3d_close(via3d_ctx *c) {
    if (!c) return;
    if (c->mmio && c->mmio != MAP_FAILED) munmap(c->mmio, 0x10000);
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

    /*
     * DELIBERATELY NOT REPLAYED: viaInitPCIe() from via_ums.c:400.
     *
     * That function writes 0x41c and 0x420 and is labelled by the DDX itself as
     * "Leftover from VIA's code". Per the Chrome9 HC3 manual those addresses are
     * inside the 3D window (0x400-0x7FF):
     *
     *   window +0x1c  "Command Head SW Flag from E3's BE"   read-only
     *   window +0x20  "3D Global Register 0" (E32CR_WBREG)  CR<->E3 mailbox
     *
     * Writing an arbitrary value into a read-only debug flag and into the
     * command-regulator mailbox is exactly the kind of access that leaves the
     * engine unable to complete a transaction.
     *
     * EVIDENCE, from the step log of the third outage
     * (/var/log/via3d-attempt.log):
     *
     *   [step] open device
     *   [step] read status 0x400
     *   [step] read CR misc 0x430
     *   [step] engine init: 2D reset + viaInitPCIe     <-- last line, then hang
     *
     * Every read before that point completed. The machine died inside the step
     * that zeroed 0x04..0x40 and wrote 0x41c/0x420.
     *
     * That log cannot say WHICH of the two was fatal, because a previous version
     * of this function put them in one step. Splitting them is what makes the
     * next run informative instead of another guess, so via3d_init_stage() below
     * exposes them separately and the test driver calls one stage at a time.
     */

    /* --- viaInitialize3DEngine(), via_ums.c:584, run as stages --- */

    for (int s = 1; s <= 8; ++s) {
        int src = via3d_init_stage(c, s);
        if (src != VIA3D_OK) return src;
    }

    uint32_t after = rd(c, W3D + R3D_CR_MISC0);
    fprintf(stderr, "[via3d] init complete: CR misc 0x%08x -> 0x%08x (CR %s)\n",
            before, after, (after & (1u << 27)) ? "accepting" : "not accepting");
    return VIA3D_OK;
}

/* Runs one numbered stage of the engine init sequence.
 *
 * WHY STAGES. The step log of the third outage ended at
 * "engine init: 2D reset + viaInitPCIe" - a single opaque step that wrote
 * 0x04..0x40 and then 0x41c/0x420. When the machine died there, the log could
 * not say which write was fatal, so the next attempt would have been another
 * guess. Splitting the sequence into stages means the next failure names its
 * own cause.
 *
 * Stage map, matching viaInitialize3DEngine() in via_ums.c:584:
 *   1   clear NotTex parameter memory       (0x7E words)
 *   2   clear texture parameter memory 0    (0x95 words + default)
 *   3   clear texture parameter memory 1    (0x95 words + default)
 *   4   automatic parameter space
 *   5   clear the 256-entry parameter RAM
 *   6   hazard table and queue-pointer block (queue words stay omitted)
 *   7   opening-state defaults
 *   8   wait for idle and report
 *
 * Returns VIA3D_OK, or VIA3D_ERR_ARG for an unknown stage. A stage that wedges
 * the bus never returns at all - which is itself the answer. */
int via3d_init_stage(via3d_ctx *c, int stage) {
    if (!c) return VIA3D_ERR_ARG;
    int i;

    switch (stage) {
    case 0:
        /* The smallest transaction the command regulator accepts: one write
         * that only opens a parameter block, with no data word after it.
         *
         * This exists to separate two very different conclusions that the
         * larger stages cannot distinguish:
         *
         *   stage 0 hangs  -> the TRANSET port itself cannot be driven from
         *                     userspace on this device. No sequence would work;
         *                     splitting stages further is pointless.
         *   stage 0 ok     -> the port works, and a later stage is at fault.
         *                     Then the stage that hangs names itself in the log.
         *
         * Writing a parameter type without following data leaves the block
         * open, which the hardware must tolerate: the DDX does exactly this
         * when a block is the last thing in a command buffer. */
        wr(c, R_TRANSET, HC_ParaType_NotTex << 16);
        break;

    case 1:
        wr(c, R_TRANSET, 0x00010000);
        for (i = 0; i <= 0x7D; ++i) wr(c, R_TRANSPACE, (uint32_t)i << 24);
        break;

    case 2:
        wr(c, R_TRANSET, 0x00020000);
        for (i = 0; i <= 0x94; ++i) wr(c, R_TRANSPACE, (uint32_t)i << 24);
        wr(c, R_TRANSPACE, 0x82400000);
        break;

    case 3:
        wr(c, R_TRANSET, 0x01020000);
        for (i = 0; i <= 0x94; ++i) wr(c, R_TRANSPACE, (uint32_t)i << 24);
        wr(c, R_TRANSPACE, 0x82400000);
        break;

    case 4:
        wr(c, R_TRANSET, 0xfe020000);
        for (i = 0; i <= 0x03; ++i) wr(c, R_TRANSPACE, (uint32_t)i << 24);
        break;

    case 5:
        wr(c, R_TRANSET, 0x00030000);
        for (i = 0; i <= 0xFF; ++i) wr(c, R_TRANSPACE, 0);
        break;

    case 6:
        /* Hazard table and queue-pointer block.
         *
         * The queue words (0x50..0x53) are omitted on purpose: in the DDX they
         * are computed from a real drm_bo_alloc, and writing the bare markers
         * pointed the engine at VRAM offset 0 as its command queue. The DDX
         * also guards the whole block with `if (pVia->VQStart != 0)`; without an
         * allocation that condition is false, so omitting it matches the DDX
         * behaviour for a client that owns no queue. */
        wr(c, R_TRANSET, 0x00100000);
        wr(c, R_TRANSPACE, 0x00333004);
        wr(c, R_TRANSPACE, 0x10000002);
        wr(c, R_TRANSPACE, 0x60000000);
        wr(c, R_TRANSPACE, 0x61000000);
        wr(c, R_TRANSPACE, 0x62000000);
        wr(c, R_TRANSPACE, 0x63000000);
        wr(c, R_TRANSPACE, 0x64000000);

        wr(c, R_TRANSET, 0x00fe0000);
        wr(c, R_TRANSPACE, 0x4000800f); /* non-CLE266 default, via_ums.c:621 */
        wr(c, R_TRANSPACE, 0x44000000);
        wr(c, R_TRANSPACE, 0x45080C04);
        wr(c, R_TRANSPACE, 0x46800408);
        break;

    case 7:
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
        break;

    case 8: {
        usleep(20000);
        int rc = via3d_sync(c);
        uint32_t ck = rd(c, W3D + R3D_CR_MISC0);
        fprintf(stderr, "[via3d] stage 8: CR misc 0x%08x, rc=%d\n", ck, rc);
        return rc;
    }

    default:
        return VIA3D_ERR_ARG;
    }
    return VIA3D_OK;
}

int via3d_sync(via3d_ctx *c) {
    if (!c) return VIA3D_ERR_ARG;
    int spins = 0;
    while ((rd(c, W3D + R3D_STATUS) & 1u) && spins < STATUS_SPIN_LIMIT) ++spins;
    if (rd(c, W3D + R3D_STATUS) & 1u) return VIA3D_ERR_TIMEOUT;
    spins = 0;
    while ((rd(c, R_STATUS) & STATUS_BUSY) && spins < STATUS_SPIN_LIMIT) ++spins;
    return (rd(c, R_STATUS) & STATUS_BUSY) ? VIA3D_ERR_TIMEOUT : VIA3D_OK;
}

/* ------------------------------------------------------------------ draw */

int via3d_solid_rect(via3d_ctx *c, uint32_t vram_offset, uint32_t pitch,
                     int rx, int ry, int rw, int rh, uint32_t colour) {
    if (!c) return VIA3D_ERR_ARG;
    if (pitch == 0 || (pitch & 7u) || (vram_offset & 7u)) return VIA3D_ERR_ARG;
    if ((pitch & ~HC_HDBPit_MASK) != 0) return VIA3D_ERR_ARG;
    if (rw <= 0 || rh <= 0) return VIA3D_ERR_ARG;

    /* Clip window: the rectangle itself, clamped into the drawable range.
     * The engine's clip fields are 12 bits each, so 0..4095. */
    int cx = rx < 0 ? 0 : rx;
    int cy = ry < 0 ? 0 : ry;
    int cw = rw - (cx - rx);
    int ch = rh - (cy - ry);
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
    /* Raster operation + frame-buffer byte mask.
     *
     * via_3d.c:via3DEmitState() packs both into one word:
     *
     *   OUT_RING_SubA(HC_SubA_HROP, ((v3d->rop & 0x0F) << 8) | planeMaskHi);
     *   OUT_RING_SubA(HC_SubA_HFBBMSKL, planeMaskLo);
     *
     * with planeMaskHi = planeMask >> 24 and planeMaskLo = planeMask & 0xFFFFFF.
     * For the DDX's own solid path the full mask is 0xFFFFFFFF, so the word is
     *
     *   (0x0C << 8) | 0xFF  =  0x0CFF
     *
     * Per via_3d_reg.h the field layout is
     *   HC_HROP_MASK     0x00000f00   raster operation  (bits 11:8)
     *   HC_HFBBMSKH_MASK 0x000000ff   byte mask, high   (bits  7:0)
     *
     * An earlier version of this function emitted 0x0C00, dropping the high
     * byte of the mask. That masks off part of every pixel, so even a correct
     * primitive would write nothing recognisable. Fixed to match the DDX. */
    const uint32_t planeMask = 0xFFFFFFFFu;
    emit_sub(c, HC_SubA_HROP, HC_HROP_P | ((planeMask >> 24) & 0xFFu));
    emit_sub(c, HC_SubA_HFBBMSKL, planeMask & 0x00FFFFFFu);
    emit_sub(c, HC_SubA_HSolidCL, colour & 0x00FFFFFFu);
    /* HC_SubA_HPixGC: solid alpha in bits 7:0. The DDX writes
     *
     *   ((solidColor & 0xFF000000) >> 16) | (0 << 23) | (solidAlpha & 0xFF)
     *
     * and passes solidColor as a 24-bit value with alpha separately, so its first
     * term is always zero and the register reduces to the alpha byte.
     *
     * Honest note on the whole function: the DDX has no untextured 3D solid fill
     * to copy from. viaExaSolid_H2() drives the 2D engine, and every 3D path the
     * DDX takes carries at least one texture. What follows is therefore the
     * composite path's register set with texture and blend bits cleared - the
     * closest defensible extrapolation, not a copied sequence. If the primitive
     * is still rejected, the missing piece lies somewhere the DDX never goes
     * rather than in a word that differs from a reference. */
    emit_sub(c, HC_SubA_HPixGC, (colour >> 24) & 0xFFu);

    /* --- enables: write colour and alpha, no texture, no blend ---
     * HC_HenCW (write colour) and HC_HenAW (write alpha). blend and texture stay
     * clear because this is an untextured opaque primitive. Worth flagging for
     * whoever picks this up next: the DDX has no equivalent, because it never
     * draws an untextured 3D solid - every 3D path it takes carries a texture,
     * and setFlags() there is only ever called with numTextures >= 1. So these
     * two bits are reasoned, not copied, and are the first thing to vary if the
     * primitive keeps being rejected. */
    emit_h2_open(c, HC_ParaType_NotTex);
    emit_sub(c, HC_SubA_HEnable, HC_HenCW_MASK | HC_HenAW_MASK);

    /* --- clip window --- */
    emit_h2_open(c, HC_ParaType_NotTex);
    emit_sub(c, HC_SubA_HClipTB, ((uint32_t)cy << 12) | (uint32_t)(cy + ch));
    emit_sub(c, HC_SubA_HClipLR, ((uint32_t)cx << 12) | (uint32_t)(cx + cw));

    /* --- vertex data: two triangles forming the quad, exactly as the DDX ---
     *
     * via_3d.c:via3DEmitQuad() opens this block as
     *     BEGIN_H2(HC_ParaType_CmdVdata, 22 + numTex * 6)
     * and for numTex == 0 the 22 words are:
     *     SubA 0xEC (acmd)         1
     *     SubA 0xEE (2 << 16)      1
     *     six vertices x,y,w      18
     *     SubA 0xEE fire           2      <- TWICE, not once
     *
     * An earlier version sent THREE vertices and one fire word: half a quad and
     * half a fire. Both are now fixed.
     *
     * STATUS OF THIS CODE — measured, and it corrects an earlier diagnosis
     * ---------------------------------------------------------------------
     * hw/via3d_quad_verify.c compares this block against the sequence
     * transcribed from via3DEmitQuad, word by word, and passes 7/7:
     *
     *     PASS vertex block length                 22 words (DDX: 22)
     *     PASS every word matches the DDX          0 of 22 differ
     *     PASS vertex data reaches the port unmasked
     *     PASS two identical fire words            w[20]=0xee120300 w[21]=0xee120300
     *
     * That matters because it REFUTES the previous explanation. I had written
     * that the BUSY state (0x400 bits 0,4,5) after a draw was caused by the
     * vertex block being the wrong shape. The block is now byte-identical to
     * the only code known to drive this engine, so the shape is not the defect.
     * The remaining rc=-4 has to come from elsewhere: the DDX never runs an
     * untextured 3D path (every via_exa* 3D call sets numTextures >= 1), so the
     * state I set up around this block has no working reference to compare to.
     *
     * Do not "fix" this block again without re-running via3d_quad_verify.
     */
    emit_h2_open(c, HC_ParaType_CmdVdata);
    emit_sub(c, 0x00ECu, (1u << 14) | (1u << 13) | (1u << 11));
    emit_sub(c, 0x00EEu, 2u << 16);

    /* Quad corners, wound as the DDX does: TL, TR, BL, BL, TR, BR */
    const float xl = (float)cx, xr = (float)(cx + cw);
    const float yt = (float)cy, yb = (float)(cy + ch);
    const float wf = 0.05f;
    emit_float(c, xl); emit_float(c, yt); emit_float(c, wf);
    emit_float(c, xr); emit_float(c, yt); emit_float(c, wf);
    emit_float(c, xl); emit_float(c, yb); emit_float(c, wf);
    emit_float(c, xl); emit_float(c, yb); emit_float(c, wf);
    emit_float(c, xr); emit_float(c, yt); emit_float(c, wf);
    emit_float(c, xr); emit_float(c, yb); emit_float(c, wf);

    const uint32_t fire = 2u << 16 | HC_HPLEND_MASK | HC_HPMValidN_MASK | HC_HE3Fire_MASK;
    emit_sub(c, 0x00EEu, fire);
    emit_sub(c, 0x00EEu, fire);

    int rc = via3d_sync(c);
    if (rc == VIA3D_OK) ++c->submits;
    return rc;
}
