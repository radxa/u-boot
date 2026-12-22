/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef __QCOM_DPU_H
#define __QCOM_DPU_H

#include <linux/types.h>

struct display_timing;
struct udevice;

/* Block offsets relative to MDP, pipe limits and interrupt masks. */
struct qcom_dpu_cfg {
	u32 ctl0;
	u32 dma0;
	u32 lm0;
	u32 intf_base;
	unsigned int intf;
	u32 max_linewidth;
	u32 pp_done_irq;
	u32 underrun_irq;
	u32 vsync_irq;
};

extern const struct qcom_dpu_cfg sc8280xp_dpu;

/*
 * The caller owns the clocks, DP link and linear XRGB8888 buffer. Stop
 * scanout before releasing them, even when enabling the DPU failed.
 */
int qcom_dpu_enable(struct udevice *dev, phys_addr_t fb,
		    const struct display_timing *timing);
int qcom_dpu_disable(struct udevice *dev);

#endif
