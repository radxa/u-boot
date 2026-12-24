// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm DPU video mode timing tests */

#include <dm/test.h>
#include <fdtdec.h>
#include <test/ut.h>

#include "../../drivers/video/qcom/dpu.h"

static int dm_test_qcom_dpu_timing(struct unit_test_state *uts)
{
	struct display_timing t = {
		.pixelclock.typ = 160000000,
		.hactive.typ = 1200,
		.hfront_porch.typ = 80,
		.hsync_len.typ = 60,
		.hback_porch.typ = 4,
		.vactive.typ = 1920,
		.vfront_porch.typ = 35,
		.vsync_len.typ = 25,
		.vback_porch.typ = 4,
		.flags = DISPLAY_FLAGS_HSYNC_LOW | DISPLAY_FLAGS_VSYNC_LOW,
	};
	struct dpu_timing regs;

	/* DSI keeps the front porches outside the active region. */
	ut_assertok(dpu_calc_timing(DPU_INTF_DSI, &t, &regs));
	ut_assert(!regs.wide);
	ut_asserteq(1344 << 16 | 60, regs.hsync_ctl);
	ut_asserteq(1263 << 16 | 64, regs.hctl);
	ut_asserteq(1984 * 1344, regs.vsync_period);
	ut_asserteq(25 * 1344, regs.vsync_pulse);
	ut_asserteq(29 * 1344, regs.vstart);
	ut_asserteq(1949 * 1344 - 1, regs.vend);
	ut_asserteq(0, regs.polarity);

	/* DP moves blanking before active video and packs two pixels per clock. */
	ut_assertok(dpu_calc_timing(DPU_INTF_DP, &t, &regs));
	ut_assert(regs.wide);
	ut_asserteq(672 << 16 | 30, regs.hsync_ctl);
	ut_asserteq(671 << 16 | 72, regs.hctl);
	ut_asserteq(64 * 672 + 72, regs.vstart);
	ut_asserteq(1984 * 672 - 1, regs.vend);
	ut_asserteq(regs.vend + 72, regs.active_vend);
	ut_asserteq(3, regs.polarity);

	t.hfront_porch.typ++;
	ut_asserteq(-EINVAL, dpu_calc_timing(DPU_INTF_DP, &t, &regs));
	ut_assertok(dpu_calc_timing(DPU_INTF_DSI, &t, &regs));
	t.hfront_porch.typ = ~0U;
	ut_asserteq(-EINVAL, dpu_calc_timing(DPU_INTF_DSI, &t, &regs));
	t.hfront_porch.typ = 80;
	t.flags = DISPLAY_FLAGS_INTERLACED;
	ut_asserteq(-EINVAL, dpu_calc_timing(DPU_INTF_DP, &t, &regs));

	return 0;
}

DM_TEST(dm_test_qcom_dpu_timing, 0);

static int dm_test_qcom_dpu_perf(struct unit_test_state *uts)
{
	struct dpu_cfg cfg = {
		.max_mdp_rate = 600000000, .min_dram_ib = 800000,
		.max_bw = 18200000, .clk_factor = 100, .bw_factor = 120, .num_mem = 2,
	};
	struct display_timing t = {
		.pixelclock.typ = 594000000,
		.hactive.typ = 3840, .hfront_porch.typ = 176,
		.hsync_len.typ = 88, .hback_porch.typ = 296,
		.vactive.typ = 2160, .vfront_porch.typ = 8,
		.vsync_len.typ = 10, .vback_porch.typ = 72,
	};
	struct dpu_perf perf;

	ut_assertok(dpu_calc_perf(&cfg, &t, &perf));
	ut_asserteq(518400000, perf.core_hz);
	ut_asserteq(1244160, perf.avg_kbps);
	ut_asserteq(1244160, perf.peak_kbps);
	cfg.max_mdp_rate = 500000000;
	ut_asserteq(-ERANGE, dpu_calc_perf(&cfg, &t, &perf));
	t.pixelclock.typ /= 2;
	ut_assertok(dpu_calc_perf(&cfg, &t, &perf));
	ut_asserteq(259200000, perf.core_hz);
	ut_asserteq(622080, perf.avg_kbps);
	ut_asserteq(800000, perf.peak_kbps);

	/* SC7280 has one memory path and needs at least 24 prefill lines. */
	cfg.num_mem = 1;
	cfg.clk_factor = 105;
	cfg.min_dram_ib = 1600000;
	cfg.min_prefill_lines = 24;
	t.pixelclock.typ = 148500000;
	t.hactive.typ = 1920;
	t.hfront_porch.typ = 88;
	t.hsync_len.typ = 44;
	t.hback_porch.typ = 148;
	t.vactive.typ = 1080;
	t.vfront_porch.typ = 2;
	t.vsync_len.typ = 5;
	t.vback_porch.typ = 5;
	ut_assertok(dpu_calc_perf(&cfg, &t, &perf));
	ut_asserteq(136080000, perf.core_hz);
	ut_asserteq(1244160, perf.avg_kbps);
	ut_asserteq(1600000, perf.peak_kbps);
	cfg.max_bw = 1000000;
	ut_asserteq(-ERANGE, dpu_calc_perf(&cfg, &t, &perf));

	return 0;
}

DM_TEST(dm_test_qcom_dpu_perf, 0);
