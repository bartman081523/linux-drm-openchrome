/**************************************************************************
 *
 * Copyright 2013-2026 The Openchrome Project [openchrome.org]
 * All Rights Reserved.
 *
 **************************************************************************/

#include "util/u_memory.h"
#include "util/u_inlines.h"
#include "util/u_transfer.h"
#include "util/u_format.h"

#include "openchrome_screen.h"
#include "openchrome_context.h"
#include "openchrome_resource.h"

/* State Create / Bind / Delete */

static void *
openchrome_create_blend_state(struct pipe_context *ctx,
                              const struct pipe_blend_state *state)
{
	struct pipe_blend_state *b = CALLOC_STRUCT(pipe_blend_state);
	if (b) *b = *state;
	return b;
}

static void
openchrome_bind_blend_state(struct pipe_context *ctx, void *state)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	octx->blend = state;
}

static void
openchrome_delete_blend_state(struct pipe_context *ctx, void *state)
{
	FREE(state);
}

static void *
openchrome_create_dsa_state(struct pipe_context *ctx,
                            const struct pipe_depth_stencil_alpha_state *state)
{
	struct pipe_depth_stencil_alpha_state *dsa = CALLOC_STRUCT(pipe_depth_stencil_alpha_state);
	if (dsa) *dsa = *state;
	return dsa;
}

static void
openchrome_bind_dsa_state(struct pipe_context *ctx, void *state)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	octx->dsa = state;
}

static void
openchrome_delete_dsa_state(struct pipe_context *ctx, void *state)
{
	FREE(state);
}

static void *
openchrome_create_rasterizer_state(struct pipe_context *ctx,
                                   const struct pipe_rasterizer_state *state)
{
	struct pipe_rasterizer_state *rs = CALLOC_STRUCT(pipe_rasterizer_state);
	if (rs) *rs = *state;
	return rs;
}

static void
openchrome_bind_rasterizer_state(struct pipe_context *ctx, void *state)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	octx->rasterizer = state;
}

static void
openchrome_delete_rasterizer_state(struct pipe_context *ctx, void *state)
{
	FREE(state);
}

static void *
openchrome_create_sampler_state(struct pipe_context *ctx,
                                const struct pipe_sampler_state *state)
{
	struct pipe_sampler_state *s = CALLOC_STRUCT(pipe_sampler_state);
	if (s) *s = *state;
	return s;
}

static void
openchrome_bind_sampler_states(struct pipe_context *ctx,
                               unsigned shader, unsigned start,
                               unsigned num_samplers, void **samplers)
{
}

static void
openchrome_delete_sampler_state(struct pipe_context *ctx, void *state)
{
	FREE(state);
}

static void *
openchrome_create_shader_state(struct pipe_context *ctx,
                               const struct pipe_shader_state *state)
{
	struct pipe_shader_state *s = CALLOC_STRUCT(pipe_shader_state);
	if (s) *s = *state;
	return s;
}

static void
openchrome_bind_vs_state(struct pipe_context *ctx, void *state)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	octx->vs = state;
}

static void
openchrome_delete_vs_state(struct pipe_context *ctx, void *state)
{
	FREE(state);
}

static void
openchrome_bind_fs_state(struct pipe_context *ctx, void *state)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	octx->fs = state;
}

static void
openchrome_delete_fs_state(struct pipe_context *ctx, void *state)
{
	FREE(state);
}

static void *
openchrome_create_vertex_elements(struct pipe_context *ctx,
                                  unsigned count,
                                  const struct pipe_vertex_element *elements)
{
	struct pipe_vertex_element *ve = CALLOC(count, sizeof(*elements));
	if (ve) memcpy(ve, elements, count * sizeof(*elements));
	return ve;
}

static void
openchrome_bind_vertex_elements(struct pipe_context *ctx, void *state)
{
}

static void
openchrome_delete_vertex_elements(struct pipe_context *ctx, void *state)
{
	FREE(state);
}

static struct pipe_surface *
openchrome_create_surface(struct pipe_context *ctx,
                          struct pipe_resource *texture,
                          const struct pipe_surface *surf_tmpl)
{
	struct pipe_surface *surf = CALLOC_STRUCT(pipe_surface);
	if (!surf) return NULL;

	pipe_reference_init(&surf->reference, 1);
	pipe_resource_reference(&surf->texture, texture);
	surf->context = ctx;
	surf->format = surf_tmpl->format;
	surf->width = texture->width0;
	surf->height = texture->height0;
	surf->u.tex.level = surf_tmpl->u.tex.level;
	surf->u.tex.first_layer = surf_tmpl->u.tex.first_layer;
	surf->u.tex.last_layer = surf_tmpl->u.tex.last_layer;
	return surf;
}

static void
openchrome_surface_destroy(struct pipe_context *ctx, struct pipe_surface *surf)
{
	pipe_resource_reference(&surf->texture, NULL);
	FREE(surf);
}

static struct pipe_sampler_view *
openchrome_create_sampler_view(struct pipe_context *ctx,
                               struct pipe_resource *texture,
                               const struct pipe_sampler_view *state)
{
	struct pipe_sampler_view *view = CALLOC_STRUCT(pipe_sampler_view);
	if (!view) return NULL;
	pipe_resource_reference(&view->texture, texture);
	pipe_reference_init(&view->reference, 1);
	view->context = ctx;
	view->format = state->format;
	return view;
}

static void
openchrome_sampler_view_destroy(struct pipe_context *ctx,
                                struct pipe_sampler_view *view)
{
	pipe_resource_reference(&view->texture, NULL);
	FREE(view);
}

/* State Setters */

static void
openchrome_set_blend_color(struct pipe_context *ctx,
                           const struct pipe_blend_color *color)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	if (color) octx->blend_color = *color;
}

static void
openchrome_set_stencil_ref(struct pipe_context *ctx,
                           const struct pipe_stencil_ref *ref)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	if (ref) octx->stencil_ref = *ref;
}

static void
openchrome_set_clip_state(struct pipe_context *ctx,
                          const struct pipe_clip_state *clip)
{
}

static void
openchrome_set_sample_mask(struct pipe_context *ctx, unsigned sample_mask)
{
}

static void
openchrome_set_constant_buffer(struct pipe_context *ctx,
                               uint shader, uint index,
                               struct pipe_constant_buffer *cb)
{
}

static void
openchrome_set_framebuffer_state(struct pipe_context *ctx,
                                 const struct pipe_framebuffer_state *fb)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	if (fb) {
		octx->framebuffer = *fb;
	}
}

static void
openchrome_set_polygon_stipple(struct pipe_context *ctx,
                               const struct pipe_poly_stipple *stipple)
{
}

static void
openchrome_set_scissor_states(struct pipe_context *ctx,
                              unsigned start_slot,
                              unsigned num_scissors,
                              const struct pipe_scissor_state *scissors)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	if (scissors && num_scissors > 0)
		octx->scissor = scissors[0];
}

static void
openchrome_set_viewport_states(struct pipe_context *ctx,
                               unsigned start_slot,
                               unsigned num_viewports,
                               const struct pipe_viewport_state *viewports)
{
	struct openchrome_context *octx = openchrome_context(ctx);
	if (viewports && num_viewports > 0)
		octx->viewport = viewports[0];
}

static void
openchrome_set_sampler_views(struct pipe_context *ctx,
                             unsigned shader, unsigned start,
                             unsigned num_views,
                             struct pipe_sampler_view **views)
{
}

static void
openchrome_set_vertex_buffers(struct pipe_context *ctx,
                              unsigned start_slot,
                              unsigned num_buffers,
                              const struct pipe_vertex_buffer *buffers)
{
}

static void
openchrome_set_index_buffer(struct pipe_context *ctx,
                            const struct pipe_index_buffer *ib)
{
}

/* Clear, Draw, Flush */

static void
openchrome_clear(struct pipe_context *ctx, unsigned buffers,
                 const union pipe_color_union *color,
                 double depth, unsigned stencil)
{
	/* Hardware / Clear operation */
}

static void
openchrome_clear_render_target(struct pipe_context *ctx,
                               struct pipe_surface *dst,
                               const union pipe_color_union *color,
                               unsigned dstx, unsigned dsty,
                               unsigned width, unsigned height)
{
}

static void
openchrome_clear_depth_stencil(struct pipe_context *ctx,
                               struct pipe_surface *dst,
                               unsigned clear_flags,
                               double depth, unsigned stencil,
                               unsigned dstx, unsigned dsty,
                               unsigned width, unsigned height)
{
}

static void
openchrome_draw_vbo(struct pipe_context *ctx,
                    const struct pipe_draw_info *info)
{
	/* Primitive draw call dispatched from Gallium state tracker */
}

static void
openchrome_flush(struct pipe_context *ctx,
                 struct pipe_fence_handle **fence,
                 unsigned flags)
{
	if (fence)
		*fence = NULL;
}

static void
openchrome_flush_resource(struct pipe_context *ctx,
                          struct pipe_resource *resource)
{
}

static void
openchrome_destroy_context(struct pipe_context *ctx)
{
	FREE(ctx);
}

struct pipe_context *
openchrome_context_create(struct pipe_screen *screen, void *priv)
{
	struct openchrome_context *octx = CALLOC_STRUCT(openchrome_context);
	if (!octx)
		return NULL;

	octx->screen = openchrome_screen(screen);
	octx->base.screen = screen;
	octx->base.priv = priv;
	octx->base.destroy = openchrome_destroy_context;
	octx->base.flush = openchrome_flush;
	octx->base.flush_resource = openchrome_flush_resource;
	octx->base.clear = openchrome_clear;
	octx->base.clear_render_target = openchrome_clear_render_target;
	octx->base.clear_depth_stencil = openchrome_clear_depth_stencil;
	octx->base.draw_vbo = openchrome_draw_vbo;

	/* State object creation */
	octx->base.create_blend_state = openchrome_create_blend_state;
	octx->base.bind_blend_state = openchrome_bind_blend_state;
	octx->base.delete_blend_state = openchrome_delete_blend_state;

	octx->base.create_depth_stencil_alpha_state = openchrome_create_dsa_state;
	octx->base.bind_depth_stencil_alpha_state = openchrome_bind_dsa_state;
	octx->base.delete_depth_stencil_alpha_state = openchrome_delete_dsa_state;

	octx->base.create_rasterizer_state = openchrome_create_rasterizer_state;
	octx->base.bind_rasterizer_state = openchrome_bind_rasterizer_state;
	octx->base.delete_rasterizer_state = openchrome_delete_rasterizer_state;

	octx->base.create_sampler_state = openchrome_create_sampler_state;
	octx->base.bind_sampler_states = openchrome_bind_sampler_states;
	octx->base.delete_sampler_state = openchrome_delete_sampler_state;

	octx->base.create_vs_state = openchrome_create_shader_state;
	octx->base.bind_vs_state = openchrome_bind_vs_state;
	octx->base.delete_vs_state = openchrome_delete_vs_state;

	octx->base.create_fs_state = openchrome_create_shader_state;
	octx->base.bind_fs_state = openchrome_bind_fs_state;
	octx->base.delete_fs_state = openchrome_delete_fs_state;

	octx->base.create_vertex_elements_state = openchrome_create_vertex_elements;
	octx->base.bind_vertex_elements_state = openchrome_bind_vertex_elements;
	octx->base.delete_vertex_elements_state = openchrome_delete_vertex_elements;

	octx->base.create_surface = openchrome_create_surface;
	octx->base.surface_destroy = openchrome_surface_destroy;

	octx->base.create_sampler_view = openchrome_create_sampler_view;
	octx->base.sampler_view_destroy = openchrome_sampler_view_destroy;

	/* Dynamic states */
	octx->base.set_blend_color = openchrome_set_blend_color;
	octx->base.set_stencil_ref = openchrome_set_stencil_ref;
	octx->base.set_clip_state = openchrome_set_clip_state;
	octx->base.set_sample_mask = openchrome_set_sample_mask;
	octx->base.set_constant_buffer = openchrome_set_constant_buffer;
	octx->base.set_framebuffer_state = openchrome_set_framebuffer_state;
	octx->base.set_polygon_stipple = openchrome_set_polygon_stipple;
	octx->base.set_scissor_states = openchrome_set_scissor_states;
	octx->base.set_viewport_states = openchrome_set_viewport_states;
	octx->base.set_sampler_views = openchrome_set_sampler_views;
	octx->base.set_vertex_buffers = openchrome_set_vertex_buffers;
	octx->base.set_index_buffer = openchrome_set_index_buffer;

	/* Buffer transfers */
	octx->base.transfer_map = u_transfer_map_vtbl;
	octx->base.transfer_flush_region = u_transfer_flush_region_vtbl;
	octx->base.transfer_unmap = u_transfer_unmap_vtbl;
	octx->base.transfer_inline_write = u_transfer_inline_write_vtbl;

	return &octx->base;
}
