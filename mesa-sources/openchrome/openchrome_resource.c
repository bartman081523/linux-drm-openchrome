/**************************************************************************
 *
 * Copyright 2013-2026 The Openchrome Project [openchrome.org]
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

#include <xf86drm.h>
#include <errno.h>
#include <fcntl.h>

#include "pipebuffer/pb_bufmgr.h"
#include "state_tracker/drm_driver.h"
#include "util/u_transfer.h"
#include "util/u_memory.h"
#include "util/u_format.h"
#include "util/u_inlines.h"

#include "winsys/openchrome/drm/via_drm.h"
#include "winsys/openchrome/drm/openchrome_drm_winsys.h"
#include "winsys/openchrome/drm/openchrome_drm_bufmgr.h"

#include "openchrome_screen.h"
#include "openchrome_resource.h"

static void
openchrome_buffer_destroy(struct pipe_screen *screen,
                          struct pipe_resource *resource)
{
	struct openchrome_resource *res = openchrome_resource(resource);

	if (res->buf)
		pb_reference(&res->buf, NULL);
	FREE(res);
}

static void *
openchrome_buffer_transfer_map(struct pipe_context *ctx,
                               struct pipe_resource *resource, unsigned level,
                               unsigned usage, const struct pipe_box *box,
                               struct pipe_transfer **ptransfer)
{
	struct openchrome_resource *res = openchrome_resource(resource);
	struct pipe_transfer *transfer = CALLOC_STRUCT(pipe_transfer);
	uint8_t *map;

	if (!transfer)
		return NULL;

	pipe_resource_reference(&transfer->resource, resource);
	transfer->level = level;
	transfer->usage = usage;
	transfer->box = *box;
	transfer->stride = res->stride;
	transfer->layer_stride = res->layer_stride;

	map = pb_map(res->buf, usage, NULL);
	if (!map) {
		pipe_resource_reference(&transfer->resource, NULL);
		FREE(transfer);
		return NULL;
	}

	*ptransfer = transfer;
	return map + box->y * res->stride + box->x * util_format_get_blocksize(resource->format);
}

static void
openchrome_buffer_transfer_unmap(struct pipe_context *ctx,
                                 struct pipe_transfer *transfer)
{
	struct openchrome_resource *res = openchrome_resource(transfer->resource);
	pb_unmap(res->buf);
	pipe_resource_reference(&transfer->resource, NULL);
	FREE(transfer);
}

static boolean
openchrome_resource_get_handle(struct pipe_screen *screen,
                               struct pipe_resource *resource,
                               struct winsys_handle *whandle)
{
	struct openchrome_screen *pscreen = openchrome_screen(screen);
	struct openchrome_resource *res = openchrome_resource(resource);
	struct openchrome_bo *bo = (struct openchrome_bo *)res->buf;

	if (!bo || !pscreen->ws)
		return FALSE;

	if (whandle->type == DRM_API_HANDLE_TYPE_SHARED) {
		struct drm_gem_flink flink;
		memset(&flink, 0, sizeof(flink));
		flink.handle = bo->handle;
		if (drmIoctl(pscreen->ws->fd, DRM_IOCTL_GEM_FLINK, &flink)) {
			debug_printf("DRM_IOCTL_GEM_FLINK failed\n");
			return FALSE;
		}
		whandle->handle = flink.name;
	} else if (whandle->type == DRM_API_HANDLE_TYPE_KMS) {
		whandle->handle = bo->handle;
	} else if (whandle->type == DRM_API_HANDLE_TYPE_FD) {
		if (drmPrimeHandleToFD(pscreen->ws->fd, bo->handle, DRM_CLOEXEC, (int *)&whandle->handle))
			return FALSE;
	} else {
		return FALSE;
	}

	whandle->stride = res->stride;
	return TRUE;
}

struct u_resource_vtbl openchrome_buffer_vtbl =
{
	openchrome_resource_get_handle,		/* get_handle */
	openchrome_buffer_destroy,			/* resource_destroy */
	openchrome_buffer_transfer_map,		/* transfer_map */
	u_default_transfer_flush_region,	/* transfer_flush_region */
	openchrome_buffer_transfer_unmap,	/* transfer_unmap */
	u_default_transfer_inline_write		/* transfer_inline_write */
};

static struct pipe_resource *
openchrome_resource_create(struct pipe_screen *screen,
                           const struct pipe_resource *template)
{
	struct openchrome_resource *res = CALLOC_STRUCT(openchrome_resource);
	struct openchrome_screen *pscreen = openchrome_screen(screen);
	struct pb_desc desc;
	unsigned int stride;
	pb_size size;

	if (!res)
		return NULL;

	if (template->target == PIPE_BUFFER) {
		stride = template->width0;
		size = align(stride, 64);
	} else {
		stride = align(util_format_get_stride(template->format, template->width0), 128);
		size = align(stride * template->height0, 4096);
	}

	memset(&desc, 0, sizeof(desc));
	desc.alignment = 4096;
	desc.usage = PB_USAGE_GPU_READ | PB_USAGE_GPU_WRITE;

	res->buf = pscreen->mgr->create_buffer(pscreen->mgr, size, &desc);
	if (!res->buf) {
		FREE(res);
		return NULL;
	}

	res->base.b = *template;
	res->base.vtbl = &openchrome_buffer_vtbl;
	pipe_reference_init(&res->base.b.reference, 1);
	res->base.b.screen = screen;
	res->stride = stride;
	res->layer_stride = size;

	return &res->base.b;
}

static struct pipe_resource *
openchrome_resource_from_handle(struct pipe_screen *screen,
                                const struct pipe_resource *template,
                                struct winsys_handle *whandle)
{
	struct openchrome_screen *pscreen = openchrome_screen(screen);
	struct openchrome_bufmgr *bomgr;
	struct openchrome_resource *res;
	struct openchrome_bo *bo;
	struct drm_via_gem_mmap mmap_args;
	uint32_t handle = 0;

	if (!pscreen->ws || !pscreen->mgr)
		return NULL;

	bomgr = openchrome_bomgr(pscreen->mgr);

	if (whandle->type == DRM_API_HANDLE_TYPE_SHARED) {
		struct drm_gem_open open_arg;
		memset(&open_arg, 0, sizeof(open_arg));
		open_arg.name = whandle->handle;
		if (drmIoctl(pscreen->ws->fd, DRM_IOCTL_GEM_OPEN, &open_arg))
			return NULL;
		handle = open_arg.handle;
	} else if (whandle->type == DRM_API_HANDLE_TYPE_KMS) {
		handle = whandle->handle;
	} else if (whandle->type == DRM_API_HANDLE_TYPE_FD) {
		if (drmPrimeFDToHandle(pscreen->ws->fd, whandle->handle, &handle))
			return NULL;
	} else {
		return NULL;
	}

	bo = CALLOC_STRUCT(openchrome_bo);
	if (!bo)
		return NULL;

	memset(&mmap_args, 0, sizeof(mmap_args));
	mmap_args.handle = handle;
	if (drmIoctl(pscreen->ws->fd, DRM_IOCTL_VIA_GEM_MMAP, &mmap_args)) {
		FREE(bo);
		return NULL;
	}

	bo->map_offset = mmap_args.offset;
	bo->handle = handle;
	bo->offset = 0;
	bo->mgr = bomgr;
	bo->base.alignment = 4096;
	bo->base.usage = PB_USAGE_GPU_READ | PB_USAGE_GPU_WRITE;
	bo->base.size = whandle->stride * template->height0;
	bo->base.vtbl = &openchrome_vtbl;

	res = CALLOC_STRUCT(openchrome_resource);
	if (!res) {
		FREE(bo);
		return NULL;
	}

	res->buf = &bo->base;
	res->base.b = *template;
	res->base.vtbl = &openchrome_buffer_vtbl;
	pipe_reference_init(&res->base.b.reference, 1);
	res->base.b.screen = screen;
	res->stride = whandle->stride;
	res->layer_stride = bo->base.size;

	return &res->base.b;
}

void openchrome_screen_resource_init(struct pipe_screen *screen)
{
	screen->resource_create = openchrome_resource_create;
	screen->resource_from_handle = openchrome_resource_from_handle;
	screen->resource_get_handle = u_resource_get_handle_vtbl;
	screen->resource_destroy = u_resource_destroy_vtbl;
}
