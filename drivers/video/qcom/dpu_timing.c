// SPDX-License-Identifier: GPL-2.0-only
/* Translate a progressive RGB mode to DPU timing generator counters. */

#include <div64.h>
#include <fdtdec.h>
#include <limits.h>
#include "dpu.h"

#define INTF_HSYNC_LOW		BIT(0)
#define INTF_VSYNC_LOW		BIT(1)
#define DPU_MAX_IMG_HEIGHT	0x3fff

int dpu_calc_timing(enum dpu_intf_type type, const struct display_timing *t,
		    struct dpu_timing *out)
{
	u32 width = t->hactive.typ, height = t->vactive.typ;
	u32 hsync = t->hsync_len.typ, vsync = t->vsync_len.typ;
	u64 htotal = (u64)width + hsync + t->hback_porch.typ + t->hfront_porch.typ;
	u64 vtotal = (u64)height + vsync + t->vback_porch.typ + t->vfront_porch.typ;
	u32 x, y, polarity = 0;

	if (!width || width > U16_MAX / 4 || !height || height > DPU_MAX_IMG_HEIGHT ||
	    !t->pixelclock.typ || t->pixelclock.typ > U32_MAX / 4 || !hsync || !vsync ||
	    htotal > U16_MAX || vtotal > U16_MAX ||
	    (t->flags & (DISPLAY_FLAGS_INTERLACED | DISPLAY_FLAGS_DOUBLESCAN |
			 DISPLAY_FLAGS_DOUBLECLK)))
		return -EINVAL;

	out->wide = type == DPU_INTF_DP;
	switch (type) {
	case DPU_INTF_DSI:
		x = hsync + t->hback_porch.typ;
		y = vsync + t->vback_porch.typ;
		out->vstart = y * htotal;
		out->vend = (y + height) * htotal - 1;
		break;
	case DPU_INTF_DP:
		/* Two pixels per clock, with active video at the bottom right. */
		if ((width | htotal | hsync) & 1)
			return -EINVAL;
		htotal /= 2;
		hsync /= 2;
		width /= 2;
		x = htotal - width;
		y = vtotal - height;
		out->vstart = y * htotal + x;
		out->vend = vtotal * htotal - 1;
		if (t->flags & DISPLAY_FLAGS_HSYNC_LOW)
			polarity |= INTF_HSYNC_LOW;
		if (t->flags & DISPLAY_FLAGS_VSYNC_LOW)
			polarity |= INTF_VSYNC_LOW;
		break;
	default:
		return -EOPNOTSUPP;
	}

	out->hsync_ctl = htotal << 16 | hsync;
	out->vsync_period = vtotal * htotal;
	out->vsync_pulse = vsync * htotal;
	out->hctl = (x + width - 1) << 16 | x;
	out->active_vend = out->vstart + height * htotal - 1;
	out->polarity = polarity;

	return 0;
}

u32 dpu_active_rate(const struct display_timing *t)
{
	u32 width = t->hactive.typ;
	u32 htotal = width + t->hfront_porch.typ + t->hsync_len.typ + t->hback_porch.typ;

	if (!htotal)
		return 0;

	return DIV_ROUND_UP_ULL((u64)t->pixelclock.typ * width, htotal);
}

/*
 * Single unscaled XRGB8888 plane. Like MSM DPU, account for vertical
 * blanking in the fetch rate and extra prefill for short blanking periods.
 * The two-pixel DP interface does not halve the MDP's fetch requirement.
 */
int dpu_calc_perf(const struct dpu_cfg *cfg, const struct display_timing *t,
		  struct dpu_perf *perf)
{
	u32 vblank = t->vfront_porch.typ + t->vsync_len.typ + t->vback_porch.typ;
	u64 pixels = dpu_active_rate(t);
	u64 core, bw;

	if (!pixels || !vblank || !cfg->num_mem)
		return -EINVAL;

	core = DIV_ROUND_UP_ULL(pixels * cfg->clk_factor, 100);
	if (core > cfg->max_mdp_rate)
		return -ERANGE;

	bw = pixels * 4;
	if (vblank < cfg->min_prefill_lines)
		bw = DIV_ROUND_UP_ULL(bw * cfg->min_prefill_lines, vblank);

	/* ICC units are decimal kB/s. Split average traffic across memory paths. */
	bw = DIV_ROUND_UP_ULL(bw * cfg->bw_factor, 100 * 1000);
	if (bw > cfg->max_bw)
		return -ERANGE;

	perf->core_hz = core;
	perf->avg_kbps = DIV_ROUND_UP_ULL(bw, cfg->num_mem);
	perf->peak_kbps = max(cfg->min_dram_ib, perf->avg_kbps);

	return 0;
}
