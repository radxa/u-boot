// SPDX-License-Identifier: GPL-2.0-only
/* Translate a progressive RGB mode to DPU timing generator counters. */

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
