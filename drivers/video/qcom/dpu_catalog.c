// SPDX-License-Identifier: GPL-2.0-only
/* Block offsets and linear scanout QoS from the Linux MSM DPU catalogs. */

#include <dm.h>
#include "dpu.h"

static const struct dpu_intf sc7280_intfs[] = {
	{
		.type = DPU_INTF_DSI, .port = 0, .id = 1, .base = 0x35000,
		.underrun_irq = BIT(26), .vsync_irq = BIT(27),
	}, {
		.type = DPU_INTF_DP, .port = 2, .id = 0, .base = 0x34000,
		.underrun_irq = BIT(24), .vsync_irq = BIT(25),
	},
};

static const struct dpu_cfg sc7280_dpu = {
	.ctl0 = 0x15000,
	.dma0 = 0x24000,
	.lm0 = 0x44000,
	.pp_done_irq = BIT(8),
	.max_linewidth = 2400,
	.max_mdp_rate = 608000000,
	.min_dram_ib = 1600000,
	.max_bw = 8800000,
	.min_prefill_lines = 24,
	.clk_factor = 105,
	.bw_factor = 120,
	.danger_lut = 0xffff,
	.safe_lut = 0xff00,
	.creq_lut = 0x0011223344556677ULL,
	.num_mem = 1,
	.intfs = sc7280_intfs,
	.num_intfs = ARRAY_SIZE(sc7280_intfs),
};

static const struct dpu_intf sc8280xp_intfs[] = {
	{
		.type = DPU_INTF_DP, .port = 6, .id = 6, .base = 0x3a000,
		.underrun_irq = BIT(16), .vsync_irq = BIT(17),
	},
};

static const struct dpu_cfg sc8280xp_dpu = {
	.ctl0 = 0x15000,
	.dma0 = 0x24000,
	.lm0 = 0x44000,
	.pp_done_irq = BIT(8),
	.max_linewidth = 5120,
	.max_mdp_rate = 600000000,
	.min_dram_ib = 800000,
	.max_bw = 18200000,
	.clk_factor = 100,
	.bw_factor = 120,
	.danger_lut = 0xf,
	.safe_lut = 0xfe00,
	.num_mem = 2,
	.intfs = sc8280xp_intfs,
	.num_intfs = ARRAY_SIZE(sc8280xp_intfs),
};

const struct udevice_id qcom_dpu_ids[] = {
	{ .compatible = "qcom,sc7280-dpu", .data = (ulong)&sc7280_dpu },
	{ .compatible = "qcom,sc8280xp-dpu", .data = (ulong)&sc8280xp_dpu },
	{ }
};

const struct udevice_id qcom_mdss_ids[] = {
	{ .compatible = "qcom,sc7280-mdss", .data = 74000 },
	{ .compatible = "qcom,sc8280xp-mdss" },
	{ }
};
