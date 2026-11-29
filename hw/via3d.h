/* via3d.h — userspace access to the VIA Chrome9 3D engine.
 *
 * CORRECTING AN EARLIER CONCLUSION
 * ================================
 * I previously read the 3D window at BAR1+0x800, saw all zeros, and concluded
 * "3D engine uninitialised / dead". That was wrong. Per the Chrome9 HC3 manual
 * (docs/OGPM_Chrome9_HC3_Part2_3D_Video.pdf, "3D Engine Register Descriptions"):
 *
 *   offset 0x00, bit 0 = "3D Engine Status, 0: Idle, 1: Busy"
 *
 * A zero therefore means IDLE - precisely what a machine that has never issued
 * a 3D command looks like. A read cannot tell "idle" from "absent"; only a
 * write plus an observable reaction can.
 *
 * A second correction: TRANSET (0x43C) and TRANSPACE (0x440) are documented
 * WRITE-ONLY. My readback test there returned a constant, which proves nothing
 * about either acceptance or execution.
 *
 * THE COMMAND PATH
 * ================
 * 3D work is driven through the Halcyon command stream on those two ports
 * (manual p.72: "For Virtual Queue setting, set 00FE 0000h in OF-Address 43Ch
 * first and then set the registers' values in OF-Address 440h"). The DDX
 * emits exactly this format in ddx-openchrome/src/via_3d.c and dumps it to the
 * engine in via_exa.c:viaFlushPCI().
 *
 * Stream grammar, taken from that code:
 *
 *   header 1   : 0xF0000000 | (register_offset >> 2), then the value
 *                -> the parser writes that value straight to that register
 *   header 2   : 0xF210F110, then (paraType << 16) into TRANSET,
 *                then (subAddress << 24) | (value & 0xFFFFFF) words into
 *                TRANSPACE until the next header
 *
 * For 3D parameters paraType is HC_ParaType_NotTex (0x0001); for vertex data it
 * is HC_ParaType_CmdVdata (0x0000), in which case the parser keeps streaming
 * TRANSPACE writes without checking for headers.
 *
 * WHAT THIS CAN AND CANNOT DO
 * ===========================
 * The Chrome9 HC3 3D pipeline is DirectX 9 class: programmable vertex and pixel
 * shaders, a texture unit and a rasteriser. Reaching it means the engine can
 * rasterise triangles into VRAM at hardware speed.
 *
 * It does NOT mean GLSL runs. Mesa's openchrome Gallium driver on this machine
 * contains no shader compiler at all (openchrome_create_shader_state only
 * copies the struct; openchrome_draw_vbo is empty), so nothing translates GLSL
 * into Chrome9 shader instructions. A GLSL 3.30 raymarcher still cannot run.
 * What CAN run is geometry the CPU prepares: triangles, textures, solid fills.
 */

#ifndef VIA3D_H
#define VIA3D_H

#include <stdint.h>

#define VIA3D_OK 0
#define VIA3D_ERR_OPEN (-1)
#define VIA3D_ERR_NODEV (-2)
#define VIA3D_ERR_MMIO (-3)
#define VIA3D_ERR_TIMEOUT (-4)
#define VIA3D_ERR_ARG (-5)
/* Refused before any engine write, because the engine reported BUSY. */
#define VIA3D_ERR_BUSY (-7)
#define VIA3D_ERR_REJECTED (-6)

typedef struct via3d_ctx via3d_ctx;

/* Opens the device and maps BAR1. Does not touch engine state. */
via3d_ctx *via3d_open(int *err);

/* Opens a context with NO hardware behind it: every write is discarded and
 * every read reports 0. Intended for recording the command stream and
 * validating its format on any machine, unprivileged, with no risk. */
via3d_ctx *via3d_open_offline(void);
void via3d_close(via3d_ctx *ctx);

/* Reads the 3D command/status word at BAR1+0x000.
 * bit 0 = 3D engine busy, 0 means idle. */
uint32_t via3d_status(via3d_ctx *ctx);

/* Reads CR Miscellaneous Status 0 at the 3D window (0x800 + 0x30).
 * bit 29 = E3 clock enabled, bit 27 = command regulator active. */
uint32_t via3d_clock_status(via3d_ctx *ctx);

/* Runs ONE numbered stage of the engine init sequence (1..8).
 *
 * The monolithic via3d_init_engine() is what hung this machine three times. Its
 * step log recorded only "engine init: 2D reset + viaInitPCIe" before dying, so
 * the exact fatal write was never identified. Each stage here is small enough
 * that a hang names its own cause.
 *
 * !!! WRITES TO THE LIVE DISPLAY CONTROLLER !!!
 * Only call with the display quiesced, and expect that a wrong stage may wedge
 * the PCI bus with no software recovery on this machine (see
 * docs/SAFETY-NET.md). Returns VIA3D_OK, or VIA3D_ERR_ARG for an unknown stage.
 * A stage that wedges the bus does not return. */
int via3d_init_stage(via3d_ctx *ctx, int stage);

/* Programs the 3D engine for this chip.
 *
 * REQUIRED BEFORE ANY DRAW. Under KMS nothing initialises the 3D block: the
 * DDX calls viaInitialize3DEngine() only from its UMS acceleration path
 * (ddx-openchrome/src/via_ums.c:673), and that path is skipped whenever the
 * kernel driver provides modesetting. Measured on a fresh boot:
 *
 *   0x800 status  = 0x00000000   (3D engine idle)
 *   0x830 CR misc = 0x00000000   E3 clock gated, CR_ACTIVE not accepting
 *
 * !!! THIS WRITES TO THE LIVE DISPLAY CONTROLLER !!!
 *
 * An earlier version of this function hard-hung the machine. It reproduced the
 * DDX's virtual-queue words as literals (0x50000000..0x53000000); the hardware
 * keeps only value & 0xFFFFFF, so the engine was pointed at VRAM offset 0 as
 * its command queue and began reading the frame buffer as commands. ARP died
 * within seconds. See docs/INCIDENT-2026-11-29-engine-init.md.
 *
 * The queue words are no longer emitted. What remains reprograms the command
 * regulator, so this must only be called with the display quiesced:
 *
 *     sudo systemctl stop lightdm     # or run from a spare VT with no X
 *     sudo ./via3d_test --allow-engine-init
 *
 * Returns VIA3D_OK on success. */
int via3d_init_engine(via3d_ctx *ctx);

/* Waits for the 3D engine to report idle. */
int via3d_sync(via3d_ctx *ctx);

/* Draws one solid-colour rectangle into a 32bpp VRAM buffer.
 *
 * This is the smallest complete 3D operation: destination setup, solid colour,
 * clip window, then one primitive fired at the engine. It is a rectangle rather
 * than a triangle because the DDX's own path (via_3d.c:via3DEmitQuad) emits a
 * quad as two triangles in a single 22-word command block, and a block whose
 * vertex count disagrees with its declared size leaves the engine waiting.
 *
 * Coordinates are pixels with the origin at the buffer's top-left.
 * Returns VIA3D_OK when the engine accepted the stream and went idle, or an
 * error code. Note that "accepted" is not "pixels written" - callers must read
 * the buffer back to know that. */
int via3d_solid_rect(via3d_ctx *ctx, uint32_t vram_offset, uint32_t pitch,
                     int x, int y, int w, int h, uint32_t colour);

/* Number of command streams successfully submitted since open. */
unsigned long via3d_submits(const via3d_ctx *ctx);

/* ---- recording mode ----------------------------------------------------
 *
 * Validating the command format on the live device has twice hung the machine,
 * so the format is checked offline instead: with recording on, the emitter
 * writes every word it WOULD send into a caller-supplied buffer and touches no
 * hardware at all. No /dev/mem access, no risk, works without root.
 *
 * Drive it like this:
 *
 *     uint32_t trace[4096];
 *     via3d_record(ctx, trace, 4096);
 *     via3d_solid_rect(ctx, 0, 1280, 40, 30, 200, 120, 0x00FF8020);
 *     int n = via3d_record_length(ctx);
 *     via3d_record_stop(ctx);
 *
 * Each entry is a pair: (tag | register, value). Tag T_WR means a plain write.
 * This lets a test compare the produced stream against the DDX's own sequence
 * word by word, which is a real check rather than a hope.
 */
void via3d_record(via3d_ctx *ctx, uint32_t *buf, int capacity_words);
int via3d_record_length(const via3d_ctx *ctx);
int via3d_record_overflowed(const via3d_ctx *ctx);
void via3d_record_stop(via3d_ctx *ctx);

/* Raw port access for experiments. */
void via3d_write_trans(via3d_ctx *ctx, uint32_t transet, uint32_t transpce);
uint32_t via3d_read32(via3d_ctx *ctx, uint32_t reg);
void via3d_write32(via3d_ctx *ctx, uint32_t reg, uint32_t value);

#endif /* VIA3D_H */
