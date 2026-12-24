/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef __QCOM_DPU_H
#define __QCOM_DPU_H

#include <dm/device.h>
#include <linux/types.h>

struct display_timing;

extern const struct udevice_id qcom_dpu_ids[];
extern const struct udevice_id qcom_mdss_ids[];

enum dpu_intf_type {
	DPU_INTF_DSI,
	DPU_INTF_DP,
};

/* Device tree port numbers are independent of hardware interface IDs. */
struct dpu_intf {
	enum dpu_intf_type type;
	u8 port;
	u8 id;
	u32 base;
	u32 underrun_irq;
	u32 vsync_irq;
};

struct dpu_cfg {
	u32 ctl0;
	u32 dma0;
	u32 lm0;
	u32 pp_done_irq;
	u16 max_linewidth;
	/* Clock in Hz, bandwidth in kB/s and inefficiency factors in percent. */
	u32 max_mdp_rate;
	u32 min_dram_ib;
	u32 max_bw;
	u8 min_prefill_lines;
	u8 clk_factor;
	u8 bw_factor;
	u16 danger_lut;
	u16 safe_lut;
	u64 creq_lut;
	unsigned int num_mem;
	const struct dpu_intf *intfs;
	unsigned int num_intfs;
};

/* Horizontal positions and vertical counters are in interface clock cycles. */
struct dpu_timing {
	bool wide;
	u32 hsync_ctl;
	u32 vsync_period;
	u32 vsync_pulse;
	u32 hctl;
	u32 vstart;
	u32 vend;
	u32 active_vend;
	u32 polarity;
};

struct dpu_perf {
	u32 core_hz;
	u32 avg_kbps;
	u32 peak_kbps;
};

u32 dpu_active_rate(const struct display_timing *t);
int dpu_calc_perf(const struct dpu_cfg *cfg, const struct display_timing *t,
		  struct dpu_perf *perf);

struct qcom_dpu {
	const struct dpu_cfg *cfg;
	const struct dpu_intf *intf;
	void __iomem *mdp;
	void __iomem *vbif;
};

int dpu_calc_timing(enum dpu_intf_type type, const struct display_timing *t,
		    struct dpu_timing *out);
int qcom_dpu_enable(struct qcom_dpu *dpu, phys_addr_t fb,
		    const struct display_timing *timing, const struct dpu_timing *regs);
int qcom_dpu_disable(struct qcom_dpu *dpu);

#endif
