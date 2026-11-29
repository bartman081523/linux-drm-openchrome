/**************************************************************************
 *
 * Copyright 2013 The Openchrome Project [openchrome.org]
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
 * IN NO EVENT SHALL TUNGSTEN GRAPHICS AND/OR ITS SUPPLIERS BE LIABLE FOR
 * ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 **************************************************************************/

#include "util/u_string.h"
#include "util/u_memory.h"
#include "util/u_format.h"

#include "openchrome_screen.h"
#include "openchrome_context.h"
#include "openchrome_resource.h"

static const char *
openchrome_get_vendor(struct pipe_screen *screen)
{
	return "VIA Technologies, Inc.";
}

static const char *
openchrome_get_name(struct pipe_screen *screen)
{
	struct openchrome_screen *pscreen = openchrome_screen(screen);
	static char buffer[128];
	const char *chipset;

	switch (pscreen->chipset_id) {
	case PCI_CHIP_CLE3122:
		chipset = "CLE266";
		break;

	case PCI_CHIP_VT3205:
		chipset = "KM400";
		break;

	case PCI_CHIP_VT3204:
		chipset = "K8M800";
		break;

	case PCI_CHIP_VT3259:
		chipset = "PM800";
		break;

	case PCI_CHIP_VT3314:
		chipset = "VM800";
		break;

	case PCI_CHIP_VT3324:
		chipset = "CX700";
		break;

	case PCI_CHIP_VT3336:
		chipset = "K8M890";
		break;

	case PCI_CHIP_VT3327:
		chipset = "P4M890";
		break;

	case PCI_CHIP_VT3364:
		chipset = "P4M900";
		break;

	case PCI_CHIP_VT3353:
		chipset = "VX800";
		break;

	case PCI_CHIP_VT3409:
		chipset = "VX855/VX875";
		break;

	case PCI_CHIP_VT3410:
		chipset = "VX900";
		break;

	case PCI_CHIP_VT3293:
		chipset = "CN750";
		break;

	default:
		chipset = "unknown";
		break;
	}

    util_snprintf(buffer, sizeof(buffer), "via (chipset: %s)", chipset);
    return buffer;
}

static int
openchrome_get_param(struct pipe_screen *screen, enum pipe_cap param)
{
	struct openchrome_screen *pscreen = openchrome_screen(screen);

	switch (param) {
	/* Supported boolean caps */
	case PIPE_CAP_NPOT_TEXTURES:
	case PIPE_CAP_POINT_SPRITE:
	case PIPE_CAP_VERTEX_COLOR_CLAMPED:
	case PIPE_CAP_USER_VERTEX_BUFFERS:
	case PIPE_CAP_USER_INDEX_BUFFERS:
	case PIPE_CAP_USER_CONSTANT_BUFFERS:
	case PIPE_CAP_TGSI_FS_COORD_ORIGIN_UPPER_LEFT:
	case PIPE_CAP_TGSI_FS_COORD_PIXEL_CENTER_HALF_INTEGER:
	case PIPE_CAP_ACCELERATED:
	case PIPE_CAP_UMA:
		return 1;

	case PIPE_CAP_BLEND_EQUATION_SEPARATE:
	case PIPE_CAP_TWO_SIDED_STENCIL:
		return 1;

	case PIPE_CAP_GLSL_FEATURE_LEVEL:
		return 120;

	case PIPE_CAP_MAX_TEXTURE_2D_LEVELS:
	case PIPE_CAP_MAX_TEXTURE_CUBE_LEVELS:
		return 12; /* up to 2048x2048 */

	case PIPE_CAP_MAX_TEXTURE_3D_LEVELS:
		return 8;

	case PIPE_CAP_MAX_RENDER_TARGETS:
		return 1;

	case PIPE_CAP_MIN_MAP_BUFFER_ALIGNMENT:
		return 64;

	case PIPE_CAP_CONSTANT_BUFFER_OFFSET_ALIGNMENT:
		return 16;

	case PIPE_CAP_MAX_VERTEX_ATTRIB_STRIDE:
		return 2048;

	case PIPE_CAP_ENDIANNESS:
		return PIPE_ENDIAN_LITTLE;

	case PIPE_CAP_VENDOR_ID:
		return 0x1106;

	case PIPE_CAP_DEVICE_ID:
		return pscreen->chipset_id;

	case PIPE_CAP_VIDEO_MEMORY:
		return 512;

	default:
		return 0;
	}
}

static float
openchrome_get_paramf(struct pipe_screen *screen, enum pipe_capf param)
{
	switch (param) {
	case PIPE_CAPF_MAX_LINE_WIDTH:
	case PIPE_CAPF_MAX_LINE_WIDTH_AA:
		return 10.0f;
	case PIPE_CAPF_MAX_POINT_WIDTH:
	case PIPE_CAPF_MAX_POINT_WIDTH_AA:
		return 64.0f;
	case PIPE_CAPF_MAX_TEXTURE_ANISOTROPY:
		return 4.0f;
	case PIPE_CAPF_MAX_TEXTURE_LOD_BIAS:
		return 16.0f;
	default:
		return 0.0f;
	}
}

static int
openchrome_get_shader_param(struct pipe_screen *screen, unsigned shader,
                            enum pipe_shader_cap param)
{
	switch (shader) {
	case PIPE_SHADER_VERTEX:
	case PIPE_SHADER_FRAGMENT:
		switch (param) {
		case PIPE_SHADER_CAP_MAX_INSTRUCTIONS:
		case PIPE_SHADER_CAP_MAX_ALU_INSTRUCTIONS:
		case PIPE_SHADER_CAP_MAX_TEX_INSTRUCTIONS:
		case PIPE_SHADER_CAP_MAX_TEX_INDIRECTIONS:
			return 1024;
		case PIPE_SHADER_CAP_MAX_CONTROL_FLOW_DEPTH:
			return 4;
		case PIPE_SHADER_CAP_MAX_INPUTS:
			return 16;
		case PIPE_SHADER_CAP_MAX_OUTPUTS:
			return shader == PIPE_SHADER_FRAGMENT ? 1 : 16;
		case PIPE_SHADER_CAP_MAX_CONST_BUFFER_SIZE:
			return 4096 * sizeof(float[4]);
		case PIPE_SHADER_CAP_MAX_CONST_BUFFERS:
			return 1;
		case PIPE_SHADER_CAP_MAX_TEMPS:
			return 64;
		case PIPE_SHADER_CAP_MAX_PREDS:
			return 0;
		case PIPE_SHADER_CAP_TGSI_CONT_SUPPORTED:
		case PIPE_SHADER_CAP_TGSI_SQRT_SUPPORTED:
			return 0;
		case PIPE_SHADER_CAP_INDIRECT_INPUT_ADDR:
		case PIPE_SHADER_CAP_INDIRECT_OUTPUT_ADDR:
		case PIPE_SHADER_CAP_INDIRECT_TEMP_ADDR:
		case PIPE_SHADER_CAP_INDIRECT_CONST_ADDR:
			return 1;
		case PIPE_SHADER_CAP_SUBROUTINES:
		case PIPE_SHADER_CAP_INTEGERS:
			return 0;
		case PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS:
		case PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS:
			return 8;
		default:
			return 0;
		}
	default:
		return 0;
	}
}

static boolean
openchrome_is_format_supported(struct pipe_screen *screen,
                               enum pipe_format format,
                               enum pipe_texture_target target,
                               unsigned sample_count,
                               unsigned usage)
{
	static const enum pipe_format render_supported[] = {
		PIPE_FORMAT_B8G8R8A8_UNORM,
		PIPE_FORMAT_B8G8R8X8_UNORM,
		PIPE_FORMAT_R8G8B8A8_UNORM,
		PIPE_FORMAT_R8G8B8X8_UNORM,
		PIPE_FORMAT_B5G6R5_UNORM,
		PIPE_FORMAT_B5G5R5A1_UNORM,
		PIPE_FORMAT_B4G4R4A4_UNORM,
		PIPE_FORMAT_NONE
	};
	static const enum pipe_format depth_supported[] = {
		PIPE_FORMAT_Z16_UNORM,
		PIPE_FORMAT_Z24X8_UNORM,
		PIPE_FORMAT_Z24_UNORM_S8_UINT,
		PIPE_FORMAT_NONE
	};
	static const enum pipe_format tex_supported[] = {
		PIPE_FORMAT_B8G8R8A8_UNORM,
		PIPE_FORMAT_B8G8R8X8_UNORM,
		PIPE_FORMAT_R8G8B8A8_UNORM,
		PIPE_FORMAT_R8G8B8X8_UNORM,
		PIPE_FORMAT_B5G6R5_UNORM,
		PIPE_FORMAT_B5G5R5A1_UNORM,
		PIPE_FORMAT_B4G4R4A4_UNORM,
		PIPE_FORMAT_L8_UNORM,
		PIPE_FORMAT_A8_UNORM,
		PIPE_FORMAT_I8_UNORM,
		PIPE_FORMAT_L8A8_UNORM,
		PIPE_FORMAT_Z16_UNORM,
		PIPE_FORMAT_Z24X8_UNORM,
		PIPE_FORMAT_Z24_UNORM_S8_UINT,
		PIPE_FORMAT_NONE
	};
	const enum pipe_format *list;
	int i;

	if (sample_count > 1)
		return FALSE;

	if (usage & PIPE_BIND_DEPTH_STENCIL)
		list = depth_supported;
	else if (usage & PIPE_BIND_RENDER_TARGET)
		list = render_supported;
	else if (usage & PIPE_BIND_SAMPLER_VIEW)
		list = tex_supported;
	else
		return TRUE; /* vertex / index / stream buffer */

	for (i = 0; list[i] != PIPE_FORMAT_NONE; i++) {
		if (list[i] == format)
			return TRUE;
	}

	return FALSE;
}

static int
openchrome_get_video_param(struct pipe_screen *screen,
                            enum pipe_video_profile profile,
                            enum pipe_video_entrypoint entrypoint,
                            enum pipe_video_cap param)
{
	return 0;
}

static int
openchrome_get_compute_param(struct pipe_screen *screen,
                            enum pipe_compute_cap param, void *ret)
{
	return 0;
}

static uint64_t
openchrome_get_timestamp(struct pipe_screen *screen)
{
	return 0;
}

static void
openchrome_flush_frontbuffer(struct pipe_screen *screen,
                             struct pipe_resource *resource,
                             unsigned level, unsigned layer,
                             void *winsys_drawable_handle,
                             struct pipe_box *sub_box)
{
	/* Frontbuffer flush / present hook */
}

static void
openchrome_destroy_screen(struct pipe_screen *screen)
{
	struct openchrome_screen *pscreen = openchrome_screen(screen);

	FREE(pscreen);
}

struct pipe_screen *
openchrome_screen_create(struct openchrome_drm_winsys *ws,
                         struct pb_manager *mgr, int chipset_id)
{
	struct openchrome_screen *screen = CALLOC_STRUCT(openchrome_screen);
	struct pipe_screen *pscreen;

	if (!screen)
		return NULL;

	pscreen = &screen->base;

	screen->base.get_name = openchrome_get_name;
	screen->base.get_vendor = openchrome_get_vendor;
	screen->base.destroy = openchrome_destroy_screen;
	screen->base.get_param = openchrome_get_param;
	screen->base.get_paramf = openchrome_get_paramf;
	screen->base.get_shader_param = openchrome_get_shader_param;
	screen->base.get_video_param = openchrome_get_video_param;
	screen->base.get_compute_param = openchrome_get_compute_param;
	screen->base.get_timestamp = openchrome_get_timestamp;
	screen->base.is_format_supported = openchrome_is_format_supported;
	screen->base.context_create = openchrome_context_create;
	screen->base.flush_frontbuffer = openchrome_flush_frontbuffer;

	screen->chipset_id = chipset_id;
	screen->mgr = mgr;
	screen->ws = ws;

	openchrome_screen_resource_init(pscreen);

	return pscreen;
}
