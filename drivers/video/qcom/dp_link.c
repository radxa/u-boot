// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm DP SST main link, based on Linux drivers/gpu/drm/msm/dp/
 * Copyright (c) 2017-2020, The Linux Foundation. All rights reserved.
 */

#include <linux/iopoll.h>
#include "../logicore_dp_dpcd.h"
#include "dp.h"

#define MAINLINK_CTRL		0x000
#define MAINLINK_ENABLE		BIT(0)
#define MAINLINK_RESET		BIT(1)
#define FLUSH_SDE_PERIPH	GENMASK(24, 23)
#define FB_BOUNDARY_SEL		BIT(25)
#define STATE_CTRL		0x004
#define SEND_VIDEO		BIT(7)
#define PUSH_IDLE		BIT(8)
#define DP_CONFIG_CTRL		0x008
#define SYNC_CLOCK		BIT(0)
#define STATIC_MVID		BIT(1)
#define PROGRESSIVE		BIT(2)
#define LANE_COUNT(n)		(((n) - 1) << 4)
#define ENHANCED_FRAME		BIT(6)
#define BPC_8			BIT(8)
#define LSCLK_DIV_4		(2 << 13)
#define SOFTWARE_MVID		0x010
#define SOFTWARE_NVID		0x018
#define TOTAL_HOR_VER		0x01c
#define START_FROM_SYNC		0x020
#define SYNC_WIDTH_POLARITY	0x024
#define ACTIVE_HOR_VER		0x028
#define MISC1_MISC0		0x02c
#define MISC_RGB_8BPC_SYNC	(BIT(5) | BIT(0))
#define VALID_BOUNDARY		0x030
#define VALID_BOUNDARY_2	0x034
#define LANE_MAPPING		0x038
#define MAINLINK_READY		0x040
#define READY_FOR_VIDEO		BIT(0)
#define IDLE_PATTERNS_SENT	BIT(1)
#define TRAINING_ACTIVE(n)	BIT((n) + 2)
#define TU_SIZE			0x04c

#define P0_INTF_CONFIG		0x014
#define DATABUS_WIDEN		BIT(4)
#define P0_DSC_DTO		0x07c
#define OVERRIDE_ACK		BIT(1)

static int dp_set_levels(struct qcom_dp *dp, unsigned int swing, unsigned int pre)
{
	struct phy_configure_opts_dp opts = {
		.set_voltages = true,
		.lanes = dp->lanes,
	};
	u8 lane[DP_MAX_LANES];
	u8 setting = swing | (pre << DPCD_TRAINING_LANEX_SET_PE_SHIFT);
	int i, ret;

	if (swing == 3)
		setting |= DPCD_TRAINING_LANEX_SET_MAX_VS_MASK;
	if (pre == 3 - swing)
		setting |= DPCD_TRAINING_LANEX_SET_MAX_PE_MASK;

	for (i = 0; i < dp->lanes; i++) {
		opts.voltage[i] = swing;
		opts.pre[i] = pre;
		lane[i] = setting;
	}

	ret = generic_phy_configure(&dp->phy, &opts);
	if (ret)
		return ret;

	return qcom_dp_write(dp, DPCD_TRAINING_LANE0_SET, lane, dp->lanes);
}

/* The PHY applies one common setting to all active lanes. */
static int dp_adjust_levels(struct qcom_dp *dp, const u8 *request)
{
	unsigned int swing = 0, pre = 0;
	int i;

	for (i = 0; i < dp->lanes; i++) {
		unsigned int level = request[i / 2] >> (4 * (i % 2));

		swing = max(swing, level & 3);
		pre = max(pre, (level >> 2) & 3);
	}

	return dp_set_levels(dp, swing, min(pre, 3 - swing));
}

static void dp_training_delay(struct qcom_dp *dp, bool cr)
{
	u8 interval = dp->caps[DPCD_TRAIN_AUX_RD_INTERVAL] & 0x7f;

	if (interval && interval <= 4 && (!cr || dp->caps[DPCD_REV] < 0x14))
		udelay(interval * 4000);
	else
		udelay(cr ? 100 : 400);
}

static int dp_train_phase(struct qcom_dp *dp, int pattern)
{
	/* TPS4 uses DPCD encoding 7 and requires scrambling. */
	u8 value = pattern == 4 ? 7 : pattern | DPCD_TP_SET_SCRAMB_DIS_MASK;
	u8 status[6];
	u8 cr = dp->lanes == 1 ? 0x01 : 0x11;
	u8 eq = dp->lanes == 1 ? 0x07 : 0x77;
	int ret, i;
	u32 val;

	/* Deassert the previous request before selecting a new pattern. */
	writel(0, dp->link + STATE_CTRL);
	writel(BIT(pattern - 1), dp->link + STATE_CTRL);
	ret = readl_poll_timeout(dp->link + MAINLINK_READY, val,
				 val & TRAINING_ACTIVE(pattern), 10000);
	if (ret)
		return ret;

	ret = qcom_dp_write(dp, DPCD_TP_SET, &value, 1);
	if (ret)
		return ret;
	if (pattern == 1) {
		ret = dp_set_levels(dp, 0, 0);
		if (ret)
			return ret;
	}

	for (i = 0; i < 5; i++) {
		dp_training_delay(dp, pattern == 1);
		ret = qcom_dp_read(dp, DPCD_STATUS_LANE_0_1, status, sizeof(status));
		if (ret)
			return ret;

		/* Each lane reports CR_DONE, CHANNEL_EQ_DONE and SYMBOL_LOCKED. */
		val = status[0];
		if (dp->lanes == 4)
			val &= status[1];
		if (pattern == 1 && (val & cr) == cr)
			return 0;
		if (pattern != 1) {
			if ((val & cr) != cr)
				return -EAGAIN;
			if ((val & eq) == eq && (status[2] & BIT(0)))
				return 0;
		}

		if (i == 4)
			break;
		ret = dp_adjust_levels(dp, status + 4);
		if (ret)
			return ret;
	}

	return -ETIMEDOUT;
}

int qcom_dp_train(struct qcom_dp *dp)
{
	u8 link[] = { dp->bandwidth, dp->lanes };
	u8 encoding[] = { 0, 1 }; /* SSC disabled, ANSI 8b/10b */
	u32 cfg = SYNC_CLOCK | STATIC_MVID | PROGRESSIVE | LANE_COUNT(dp->lanes) |
		  BPC_8 | LSCLK_DIV_4;
	u8 off = 0, eq = 2;
	int ret, err, i;

	if (dp->caps[DPCD_MAX_LANE_COUNT] & DPCD_ENHANCED_FRAME_SUPPORT_MASK) {
		link[1] |= DPCD_ENHANCED_FRAME_EN_MASK;
		cfg |= ENHANCED_FRAME;
	}

	writel(0, dp->link + MAINLINK_CTRL);
	writel(MAINLINK_RESET, dp->link + MAINLINK_CTRL);
	writel(0, dp->link + MAINLINK_CTRL);
	writel(MAINLINK_ENABLE | FB_BOUNDARY_SEL, dp->link + MAINLINK_CTRL);
	writel(0xe4, dp->link + LANE_MAPPING); /* straight through, lanes 0..3 */
	writel(cfg, dp->link + DP_CONFIG_CTRL);

	ret = qcom_dp_write(dp, DPCD_LINK_BW_SET, link, sizeof(link));
	if (ret)
		return ret;
	ret = qcom_dp_write(dp, DPCD_DOWNSPREAD_CTRL, encoding, sizeof(encoding));
	if (ret)
		return ret;

	if (dp->caps[DPCD_REV] >= 0x14 &&
	    (dp->caps[DPCD_MAX_DOWNSPREAD] & DPCD_TPS4_SUPPORT_MASK))
		eq = 4;
	else if (dp->caps[DPCD_REV] >= 0x12 &&
		 (dp->caps[DPCD_MAX_LANE_COUNT] & DPCD_TPS3_SUPPORT_MASK))
		eq = 3;

	/* If equalization loses clock recovery, restart once from TPS1. */
	for (i = 0; i < 2; i++) {
		ret = dp_train_phase(dp, 1);
		if (ret)
			break;
		ret = dp_train_phase(dp, eq);
		if (ret != -EAGAIN)
			break;
	}

	writel(0, dp->link + STATE_CTRL);
	err = qcom_dp_write(dp, DPCD_TP_SET, &off, 1);
	dp_training_delay(dp, false);

	return ret ?: err;
}

static void dp_timing(struct qcom_dp *dp, const struct display_timing *t)
{
	u32 hsync = t->hsync_len.typ, vsync = t->vsync_len.typ;
	u32 hstart = hsync + t->hback_porch.typ;
	u32 vstart = vsync + t->vback_porch.typ;
	u32 htotal = hstart + t->hactive.typ + t->hfront_porch.typ;
	u32 vtotal = vstart + t->vactive.typ + t->vfront_porch.typ;

	if (t->flags & DISPLAY_FLAGS_HSYNC_LOW)
		hsync |= BIT(15);
	if (t->flags & DISPLAY_FLAGS_VSYNC_LOW)
		vsync |= BIT(15);

	writel(MISC_RGB_8BPC_SYNC, dp->link + MISC1_MISC0);
	writel(vtotal << 16 | htotal, dp->link + TOTAL_HOR_VER);
	writel(vstart << 16 | hstart, dp->link + START_FROM_SYNC);
	writel(vsync << 16 | hsync, dp->link + SYNC_WIDTH_POLARITY);
	writel(t->vactive.typ << 16 | t->hactive.typ, dp->link + ACTIVE_HOR_VER);
	setbits_le32(dp->p0 + P0_INTF_CONFIG, DATABUS_WIDEN);
}

static int dp_transfer_unit(struct qcom_dp *dp, u32 pixel_hz)
{
	struct qcom_dp_tu tu;
	u32 mod = 0;
	int ret;

	ret = qcom_dp_calc_tu(pixel_hz, dp->lanes, dp->bandwidth, &tu);
	if (ret)
		return ret;

	if (tu.upper_count)
		mod = BIT(0) | (tu.valid - 1) << 1 | tu.upper_count << 16 | tu.lower_count << 20;

	writel(tu.size - 1, dp->link + TU_SIZE);
	writel(tu.valid | tu.delay << 16, dp->link + VALID_BOUNDARY);
	writel(mod, dp->link + VALID_BOUNDARY_2);

	return 0;
}

int qcom_dp_start(struct qcom_dp *dp, const struct display_timing *timing)
{
	u32 pixel = timing->pixelclock.typ;
	int ret;
	u32 val;

	setbits_le32(dp->link + MAINLINK_CTRL, FLUSH_SDE_PERIPH);
	dp_timing(dp, timing);
	/* The pixel and symbol clocks share a PLL. kHz gives an exact M/N. */
	writel(pixel / 1000, dp->link + SOFTWARE_MVID);
	writel(dp->bandwidth * (DP_BW_UNIT_HZ / 1000), dp->link + SOFTWARE_NVID);

	ret = dp_transfer_unit(dp, pixel);
	if (ret)
		return ret;

	/*
	 * At reset the transmitter forces NACK towards the DPU, even for
	 * uncompressed streams. Release it before requesting video.
	 */
	writel(0, dp->p0 + P0_DSC_DTO);
	writel(SEND_VIDEO, dp->link + STATE_CTRL);

	return readl_poll_timeout(dp->link + MAINLINK_READY, val, val & READY_FOR_VIDEO, 50000);
}

void qcom_dp_stop(struct qcom_dp *dp)
{
	u32 val;

	if (dp->streaming) {
		writel(0, dp->link + STATE_CTRL);
		writel(PUSH_IDLE, dp->link + STATE_CTRL);
		readl_poll_timeout(dp->link + MAINLINK_READY, val, val & IDLE_PATTERNS_SENT,
				   50000);
		writel(OVERRIDE_ACK, dp->p0 + P0_DSC_DTO);
	}
	writel(0, dp->link + STATE_CTRL);
	writel(0, dp->link + MAINLINK_CTRL);
}
