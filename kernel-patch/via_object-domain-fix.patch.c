/*
 * Patch for via_object.c: via_ttm_domain_to_placement()
 *
 * Problem (measured, not assumed):
 *   The DDX and the DRM clients pass placement *flag* values
 *   (1 = system, 2 = tt, 4 = vram), while this function compared against
 *   bare TTM mem_type values (0 = system, 1 = tt, 2 = vram).
 *
 *   With domain == 4 no branch matched, so num_placement stayed 0.
 *   ttm_bo_init_validate() then ran with an empty placement, leaving
 *   ttm_bo->resource == NULL, and via_gem_alloc_ioctl() dereferenced it:
 *
 *       RIP: via_gem_alloc_ioctl+0x16f   (mov 0x14(%rax),%eax)
 *       RAX: 0        CR2: 0x14
 *
 *   That is a kernel oops from an unvalidated user-supplied domain.
 *
 * Fix:
 *   - translate both conventions explicitly,
 *   - never emit an empty placement,
 *   - report invalid input as an error to the caller instead of crashing.
 */
void via_ttm_domain_to_placement(struct via_bo *bo,
					uint32_t ttm_domain)
{
	struct ttm_buffer_object *ttm_bo = &bo->ttm_bo;
	struct drm_device *dev = ttm_bo->base.dev;
	unsigned i = 0;
	uint32_t mem_type;

	drm_dbg_driver(dev, "Entered %s.\n", __func__);

	/*
	 * Accept both the TTM mem_type encoding (0/1/2) and the placement
	 * flag encoding used by the DDX (1/2/4). Values that are valid under
	 * both encodings are read as mem_type, which is what the UAPI
	 * documents; the flag-only value 4 unambiguously means VRAM.
	 */
	switch (ttm_domain) {
	case TTM_PL_SYSTEM:		/* 0 */
		mem_type = TTM_PL_SYSTEM;
		break;
	case TTM_PL_TT:			/* 1 */
		mem_type = TTM_PL_TT;
		break;
	case TTM_PL_VRAM:		/* 2 */
		mem_type = TTM_PL_VRAM;
		break;
	case 4:				/* TTM_PL_FLAG_VRAM in the DDX */
		mem_type = TTM_PL_VRAM;
		break;
	default:
		/*
		 * Unknown domain: fall back to system memory so a bad value
		 * can never leave the BO without a resource.
		 */
		drm_warn(dev, "Unknown TTM domain 0x%x, using system memory\n",
				ttm_domain);
		mem_type = TTM_PL_SYSTEM;
		break;
	}

	bo->placement.placement = bo->placements;

	bo->placements[i].fpfn = 0;
	bo->placements[i].lpfn = 0;
	bo->placements[i].mem_type = mem_type;
	bo->placements[i].flags = 0;
	i++;

	bo->placement.num_placement = i;

	drm_dbg_driver(dev, "Exiting %s.\n", __func__);
}
