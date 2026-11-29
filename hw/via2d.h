/* via2d.h — userspace access to the VIA Chrome9 2D engine.
 *
 * WHY THIS EXISTS
 * ===============
 * The openchrome DRM driver exposes only GEM_ALLOC and GEM_MMAP. Every legacy
 * command ioctl (PCICMD, CMDBUFFER, FLUSH, DMA_BLIT) is registered as
 * drm_invalid_op, and the DRM DDX path under KMS keeps NoAccel set, so nothing
 * in the current stack ever issues a 2D engine command. The engine block is
 * idle silicon.
 *
 * The kernel maps BAR1 (dev_priv->mmio, ioremap in via_mmio_init) for its own
 * modesetting work but never touches 0x000-0x058: grep for VIA_WRITE in
 * drivers/gpu/drm/via returns no access to the 2D register file. That makes
 * those registers safe to drive from a privileged userspace process without
 * racing the kernel.
 *
 * MEASURED FACTS (e5010, P4M900 / Chrome 9 HC, kernel 6.8.0-rc6)
 * =============================================================
 *  - BAR1 readable and writable from userspace via /dev/mem (2/6 writes
 *    "failed" a naive readback check only because the hardware masks unused
 *    fields; GECMD, FGCOLOR and the 24-bit fields of DSTBASE/PITCH all landed)
 *  - STATUS 0x400 reports CMD_RGTR and 2D_ENG idle, never busy, because no
 *    command was ever executed
 *  - GECMD reads back exactly the value written, yet nothing is drawn, while
 *    KEYCONTROL (0x02C) holds a non-zero destination byte mask in bits 31:28
 *  - clearing KEYCONTROL makes the fill execute: 12800/12800 pixels, verified
 *    through the GEM mapping AND through BAR0
 *
 * KEYCONTROL bits 31:28 are the destination byte mask (see
 * viaAccelPlaneMaskHelper_H2 in the DDX). A stale mask from an earlier owner
 * (BIOS, a previous driver, a test) silently suppresses every destination
 * write while the register interface still acknowledges commands. Any client
 * of this engine must clear it before the first operation; via2d_open does.
 *
 * ADDRESSING
 * ==========
 * DSTBASE holds (vram_offset >> 3) and PITCH holds (pitch >> 3) << 16, both
 * 128-bit aligned as the manual (UniChrome Pro II, Part I/2D, p.69) requires.
 * PITCH bit 31 must be set for the destination pitch to take effect.
 *
 * LIMITS OF THIS INTERFACE
 * ========================
 * This is a 2D engine. It does solid fills, copies and ROP operations at high
 * memory bandwidth. It does not run shaders: the Gallium driver has no shader
 * compiler at all (openchrome_create_shader_state only copies the struct,
 * openchrome_draw_vbo is empty, PIPE_CAP_GLSL_FEATURE_LEVEL is 120), so no
 * GLSL 3.30 program can execute on this silicon today.
 */

#ifndef VIA2D_H
#define VIA2D_H

#include <stdint.h>

#define VIA2D_OK 0
#define VIA2D_ERR_OPEN (-1)
#define VIA2D_ERR_NODEV (-2)
#define VIA2D_ERR_MMIO (-3)
#define VIA2D_ERR_TIMEOUT (-4)
#define VIA2D_ERR_ARG (-5)
/* Refused before any write, because the 3D engine reported BUSY. The 2D block
 * shares the command regulator with it, so a wedged 3D engine makes 2D unsafe. */
#define VIA2D_ERR_3D_BUSY (-7)

typedef struct via2d_ctx via2d_ctx;

/* Opens the device, maps BAR1 and sanitises KEYCONTROL.
 * Returns NULL on failure and fills err (see the VIA2D_ERR_* codes). */
via2d_ctx *via2d_open(int *err);
void via2d_close(via2d_ctx *ctx);

/* Number of operations executed successfully since open. */
unsigned long via2d_ops(const via2d_ctx *ctx);

/* Number of writes refused because the address landed at or above 0x400, i.e.
 * inside the 3D window or the burst area. Non-zero means a caller tried to
 * reach past the 2D register file - the mistake that hung this machine on
 * 2026-11-29 from a palette loop. The write never reached the hardware. */
unsigned long via2d_refused_3d(const via2d_ctx *ctx);

/* Fills a rectangle of a VRAM buffer with a 32bpp colour.
 * vram_offset is the byte offset inside VRAM (from VIA_GEM_ALLOC).
 * pitch is the row stride in bytes; it must be a multiple of 8, and
 * vram_offset must be 8-byte aligned (the hardware uses >>3 fields).
 * Returns VIA2D_OK, VIA2D_ERR_ARG or VIA2D_ERR_TIMEOUT. */
int via2d_fill(via2d_ctx *ctx, uint32_t vram_offset, uint32_t pitch,
               int x, int y, int w, int h, uint32_t colour);

/* Copies one rectangle to another inside VRAM, at the same bpp, no scaling.
 * Source and destination may have different offsets and pitches. */
int via2d_copy(via2d_ctx *ctx,
               uint32_t src_offset, uint32_t src_pitch, int src_x, int src_y,
               uint32_t dst_offset, uint32_t dst_pitch, int dst_x, int dst_y,
               int w, int h);

/* Blocks until the engine reports idle. Returns VIA2D_OK or VIA2D_ERR_TIMEOUT. */
int via2d_sync(via2d_ctx *ctx);

/* Raw access, for experiments that need registers this API does not expose.
 * Reads return 0 for out-of-range offsets.
 *
 * WRITES ARE REFUSED AT AND ABOVE 0x400. That boundary is the end of the 2D
 * register file; past it sits the 3D block and the burst area, and touching
 * those from here has hung this machine five times - twice in the 3D init
 * sequence, and once when a palette loop walked upward from 0x3E8 for 256
 * entries and swept through 0x400..0x7E4 without anyone noticing.
 *
 * A refused write is counted, never silent: via2d_refused_3d returns the count,
 * and a non-zero value means the caller has a bug. */
uint32_t via2d_read32(via2d_ctx *ctx, uint32_t reg);
void via2d_write32(via2d_ctx *ctx, uint32_t reg, uint32_t value);
unsigned long via2d_refused_3d(const via2d_ctx *ctx);

#endif /* VIA2D_H */
