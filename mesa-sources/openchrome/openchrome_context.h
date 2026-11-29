/**************************************************************************
 *
 * Copyright 2013-2026 The Openchrome Project [openchrome.org]
 * All Rights Reserved.
 *
 **************************************************************************/

#ifndef OPENCHROME_CONTEXT_H
#define OPENCHROME_CONTEXT_H

#include "pipe/p_context.h"
#include "pipe/p_state.h"

struct openchrome_context {
	struct pipe_context base;

	struct openchrome_screen *screen;
	struct pipe_framebuffer_state framebuffer;
	struct pipe_viewport_state viewport;
	struct pipe_scissor_state scissor;
	struct pipe_blend_color blend_color;
	struct pipe_stencil_ref stencil_ref;

	void *blend;
	void *rasterizer;
	void *dsa;
	void *fs;
	void *vs;
};

static INLINE struct openchrome_context *
openchrome_context(struct pipe_context *pctx)
{
	return (struct openchrome_context *) pctx;
}

struct pipe_context *
openchrome_context_create(struct pipe_screen *screen, void *priv);

#endif /* OPENCHROME_CONTEXT_H */
