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
