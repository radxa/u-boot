// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm standalone D-PHY v4.1 and DSI PLL.
 * Based on Linux drivers/gpu/drm/msm/dsi/phy/{dsi_phy,dsi_phy_7nm}.c
 * Copyright (c) 2018, The Linux Foundation
 */

#include <clk-uclass.h>
#include <dm.h>
#include <generic-phy.h>
#include <phy-qcom-dsi.h>
#include <asm/io.h>
#include <dm/lists.h>
#include <dt-bindings/clock/qcom,dsi-phy-28nm.h>
#include <linux/iopoll.h>
#include <power/regulator.h>

#define PHY_REVISION_ID0			0x000
#define PHY_CLK_CFG0				0x010
#define PHY_CLK_CFG1				0x014
#define PHY_RBUF_CTRL				0x01c
#define PHY_VREG_CTRL_0				0x020
#define PHY_CTRL_0				0x024
#define PHY_CTRL_2				0x02c
#define PHY_CTRL_3				0x030
#define PHY_LANE_CFG0				0x034
#define PHY_LANE_CFG1				0x038
#define PHY_PLL_CNTRL				0x03c
#define PHY_LANE_CTRL0				0x0a0
#define PHY_LANE_CTRL1				0x0a4
#define PHY_TIMING_CTRL_0			0x0b4
#define PHY_GLBL_HSTX_STR_CTRL_0		0x0ec
#define PHY_GLBL_RESCODE_OFFSET_TOP_CTRL	0x0f4
#define PHY_GLBL_RESCODE_OFFSET_BOT_CTRL	0x0f8
#define PHY_GLBL_LPTX_STR_CTRL			0x100
#define PHY_GLBL_PEMPH_CTRL_0			0x104
#define PHY_GLBL_STR_SWI_CAL_SEL_CTRL		0x10c
#define PHY_VREG_CTRL_1				0x110
#define PHY_CTRL_4				0x114
#define PHY_GLBL_DIGTOP_SPARE4			0x128
#define PHY_STATUS				0x140

#define LN_CFG0					0x000
#define LN_CFG1					0x004
#define LN_CFG2					0x008
#define LN_PIN_SWAP				0x010
#define LN_LPRX_CTRL				0x014
#define LN_TX_DCTRL				0x018

#define PLL_ANALOG_CONTROLS_TWO			0x004
#define PLL_ANALOG_CONTROLS_THREE		0x010
#define PLL_ANALOG_CONTROLS_FIVE		0x018
#define PLL_DSM_DIVIDER				0x020
#define PLL_FEEDBACK_DIVIDER			0x024
#define PLL_SYSTEM_MUXES			0x028
#define PLL_CALIBRATION_SETTINGS		0x044
#define PLL_BAND_SEL_CAL_SETTINGS_THREE		0x068
#define PLL_FREQ_DETECT_SETTINGS_ONE		0x078
#define PLL_PFILT				0x090
#define PLL_IFILT				0x094
#define PLL_OUTDIV				0x0a8
#define PLL_CORE_OVERRIDE			0x0b8
#define PLL_CORE_INPUT_OVERRIDE			0x0bc
#define PLL_DIGITAL_TIMERS_TWO			0x0c8
#define PLL_DECIMAL_DIV_START_1			0x0e0
#define PLL_FRAC_DIV_START_LOW_1		0x0e4
#define PLL_FRAC_DIV_START_MID_1		0x0e8
#define PLL_FRAC_DIV_START_HIGH_1		0x0ec
#define PLL_OUTDIV_RATE				0x154
#define PLL_LOCKDET_RATE_1			0x158
#define PLL_PROP_GAIN_RATE_1			0x160
#define PLL_BAND_SEL_RATE_1			0x168
#define PLL_INT_GAIN_IFILT_BAND_1		0x170
#define PLL_FL_INT_GAIN_PFILT_BAND_1		0x178
#define PLL_LOCK_OVERRIDE			0x190
#define PLL_LOCK_DELAY				0x194
#define PLL_COMMON_STATUS_ONE			0x1b0
#define PLL_VCO_CONFIG_1			0x240
#define PLL_CLOCK_INVERTERS_1			0x248
#define PLL_CMODE_1				0x250
#define PLL_ANALOG_CONTROLS_FIVE_1		0x258
#define PLL_PERF_OPTIMIZE			0x260

#define PHY_TIMING(n)		(PHY_TIMING_CTRL_0 + 4 * (n))
#define PHY_CLK_EN		BIT(5)
#define PHY_CLK_EN_SEL		BIT(4)
#define PHY_FORCE_CLK		(BIT(5) | BIT(6))
#define LANE_STRIDE		0x80

struct dsi_phy {
	void __iomem *base;
	void __iomem *lanes;
	void __iomem *pll;
	struct udevice *vdds;
	struct clk iface;
	u32 bit_rate;
	u8 pixel_div;
};

static u32 interpolate(u32 low, u32 high, u32 percent)
{
	return low + DIV_ROUND_UP((high - low) * percent, 100);
}

/* Times are in ps. One byte clock spans eight unit intervals (UI). */
static void dsi_phy_timing(void __iomem *base, struct qcom_dsi_phy_config *cfg)
{
	u32 ui = 1000000000000ULL / cfg->bit_rate;
	u32 byte = 8 * ui;
	u32 clk_prepare, clk_zero, clk_trail, hs_prepare, hs_zero, hs_trail;
	u32 low;

	clk_prepare = interpolate(DIV_ROUND_UP(38000, byte), 95000 / byte, 50);
	low = DIV_ROUND_UP(300000, byte) - clk_prepare - 1;
	clk_zero = interpolate(low, 255, 2);
	clk_trail = interpolate(DIV_ROUND_UP(60000 + 3 * ui, byte),
				(85000 + 15 * ui) / byte, 30);
	hs_prepare = interpolate(DIV_ROUND_UP(40000 + 4 * ui, byte),
				 (85000 + 6 * ui) / byte, 50);
	low = DIV_ROUND_UP(145000 + 10 * ui, byte) - hs_prepare - 1;
	hs_zero = interpolate(low, 255, 10);
	hs_trail = interpolate(DIV_ROUND_UP(60000 + 4 * ui, byte) - 1,
			       (85000 + 12 * ui) / byte - 1, 30);

	/* CLK_PRE and CLK_POST count pairs of byte clocks. */
	low = DIV_ROUND_UP(106000 + (clk_prepare + clk_zero + 1) * byte, 2 * byte) - 1;
	cfg->clk_pre = low + DIV_ROUND_UP(255 - low, 80);
	low = DIV_ROUND_UP(60000 + 52 * ui + (hs_trail + 1) * byte, 2 * byte) - 1;
	cfg->clk_post = interpolate(low, 255, 5);

	writel(0, base + PHY_TIMING(0));
	writel(clk_zero, base + PHY_TIMING(1));
	writel(clk_prepare, base + PHY_TIMING(2));
	writel(clk_trail, base + PHY_TIMING(3));
	writel(interpolate(DIV_ROUND_UP(100000, byte) - 1, 255, 10), base + PHY_TIMING(4));
	writel(hs_zero, base + PHY_TIMING(5));
	writel(hs_prepare, base + PHY_TIMING(6));
	writel(hs_trail, base + PHY_TIMING(7));
	writel(DIV_ROUND_UP(50000, byte) - 1, base + PHY_TIMING(8));
	writel(2, base + PHY_TIMING(9));
	writel(4, base + PHY_TIMING(10));
	writel(0, base + PHY_TIMING(11));
	writel(cfg->clk_pre, base + PHY_TIMING(12));
	writel(cfg->clk_post, base + PHY_TIMING(13));
}

static void dsi_phy_pll_setup(struct dsi_phy *dphy)
{
	void __iomem *pll = dphy->pll;
	/* 18 fractional bits, 19.2 MHz reference with the doubler enabled. */
	u32 div = ((u64)dphy->bit_rate << 18) / 38400000;

	writel(0x12, pll + PLL_CORE_INPUT_OVERRIDE);
	writel(div >> 18, pll + PLL_DECIMAL_DIV_START_1);
	writel(div & 0xff, pll + PLL_FRAC_DIV_START_LOW_1);
	writel((div >> 8) & 0xff, pll + PLL_FRAC_DIV_START_MID_1);
	writel((div >> 16) & 3, pll + PLL_FRAC_DIV_START_HIGH_1);
	writel(0x40, pll + PLL_LOCKDET_RATE_1);
	writel(6, pll + PLL_LOCK_DELAY);
	writel(0x10, pll + PLL_CMODE_1);
	writel(dphy->bit_rate <= 1000000000 ? 0xa0 : 0x20, pll + PLL_CLOCK_INVERTERS_1);

	/* V4.1 analog trim and loop filter sequence for VCO <= 1.5 GHz. */
	writel(0x01, pll + PLL_ANALOG_CONTROLS_FIVE_1);
	writel(0x08, pll + PLL_VCO_CONFIG_1);
	writel(0x01, pll + PLL_ANALOG_CONTROLS_FIVE);
	writel(0x03, pll + PLL_ANALOG_CONTROLS_TWO);
	writel(0x00, pll + PLL_ANALOG_CONTROLS_THREE);
	writel(0x00, pll + PLL_DSM_DIVIDER);
	writel(0x4e, pll + PLL_FEEDBACK_DIVIDER);
	writel(0x40, pll + PLL_CALIBRATION_SETTINGS);
	writel(0xba, pll + PLL_BAND_SEL_CAL_SETTINGS_THREE);
	writel(0x0c, pll + PLL_FREQ_DETECT_SETTINGS_ONE);
	writel(0x00, pll + PLL_OUTDIV);
	writel(0x00, pll + PLL_CORE_OVERRIDE);
	writel(0x08, pll + PLL_DIGITAL_TIMERS_TWO);
	writel(0x0a, pll + PLL_PROP_GAIN_RATE_1);
	writel(0xc0, pll + PLL_BAND_SEL_RATE_1);
	writel(0x84, pll + PLL_INT_GAIN_IFILT_BAND_1);
	writel(0x82, pll + PLL_INT_GAIN_IFILT_BAND_1);
	writel(0x4c, pll + PLL_FL_INT_GAIN_PFILT_BAND_1);
	writel(0x80, pll + PLL_LOCK_OVERRIDE);
	writel(0x29, pll + PLL_PFILT);
	writel(0x2f, pll + PLL_PFILT);
	writel(0x2a, pll + PLL_IFILT);
	writel(0x3f, pll + PLL_IFILT);
	writel(0x22, pll + PLL_PERF_OPTIMIZE);

	/* Use the VCO directly as the lane clock. */
	writel(0, pll + PLL_OUTDIV_RATE);
	writel(dphy->pixel_div << 4 | 1, dphy->base + PHY_CLK_CFG0);
	writel(0, dphy->base + PHY_CLK_CFG1);
}

static int dsi_phy_init(struct phy *phy)
{
	struct dsi_phy *dphy = dev_get_priv(phy->dev);
	int ret;

	ret = regulator_set_enable_if_allowed(dphy->vdds, true);
	if (ret)
		return ret;
	ret = clk_enable(&dphy->iface);
	if (ret)
		regulator_set_enable_if_allowed(dphy->vdds, false);

	return ret;
}

static int dsi_phy_configure(struct phy *phy, void *params)
{
	static const u8 drive[] = { 0x40, 0x40, 0x40, 0x46, 0x41 };
	struct qcom_dsi_phy_config *cfg = params;
	struct dsi_phy *dphy = dev_get_priv(phy->dev);
	void __iomem *base = dphy->base;
	u32 val;
	int ret, i;

	if (!cfg->pixel_div || cfg->pixel_div > 15 ||
	    cfg->bit_rate < 600000000 || cfg->bit_rate > 1500000000)
		return -ERANGE;

	ret = readl_poll_timeout(base + PHY_STATUS, val, val & BIT(0), 1000);
	if (ret)
		return ret;

	dphy->bit_rate = cfg->bit_rate;
	dphy->pixel_div = cfg->pixel_div;
	writel(BIT(6) | BIT(5), base + PHY_CTRL_0);
	writel(0, base + PHY_PLL_CNTRL);
	writel(0, base + PHY_RBUF_CTRL);
	if ((readl(base + PHY_REVISION_ID0) & 0xf0) == 0x20)
		writel(4, base + PHY_CTRL_4);
	writel(0x21, base + PHY_LANE_CFG0);
	writel(0x84, base + PHY_LANE_CFG1);
	writel(0x53, base + PHY_VREG_CTRL_0);
	writel(0x5c, base + PHY_VREG_CTRL_1);
	writel(0, base + PHY_CTRL_3);
	writel(0, base + PHY_GLBL_STR_SWI_CAL_SEL_CTRL);
	writel(0x88, base + PHY_GLBL_HSTX_STR_CTRL_0);
	writel(0, base + PHY_GLBL_PEMPH_CTRL_0);
	writel(0x3d, base + PHY_GLBL_RESCODE_OFFSET_TOP_CTRL);
	writel(0x39, base + PHY_GLBL_RESCODE_OFFSET_BOT_CTRL);
	writel(0x55, base + PHY_GLBL_LPTX_STR_CTRL);
	writel(0x7f, base + PHY_CTRL_0);
	writel(0x1f, base + PHY_LANE_CTRL0);
	writel(0x40, base + PHY_CTRL_2);
	dsi_phy_timing(base, cfg);

	for (i = 0; i < ARRAY_SIZE(drive); i++) {
		void __iomem *lane = dphy->lanes + i * LANE_STRIDE;

		writel(i ? 0 : 3, lane + LN_LPRX_CTRL);
		writel(0, lane + LN_PIN_SWAP);
		writel(0, lane + LN_CFG0);
		writel(0, lane + LN_CFG1);
		writel(i == 4 ? 0x8a : 0x0a, lane + LN_CFG2);
		writel(drive[i], lane + LN_TX_DCTRL);
	}
	dsi_phy_pll_setup(dphy);

	return 0;
}

static int dsi_phy_power_on(struct phy *phy)
{
	struct dsi_phy *dphy = dev_get_priv(phy->dev);
	void __iomem *base = dphy->base;
	u32 val;
	int ret;

	writel(1, base + PHY_PLL_CNTRL);
	ret = readl_poll_timeout(dphy->pll + PLL_COMMON_STATUS_ONE, val, val & BIT(0), 5000);
	if (ret) {
		writel(0, base + PHY_PLL_CNTRL);
		return ret;
	}

	writel(1, base + PHY_GLBL_DIGTOP_SPARE4);
	writel(0, base + PHY_GLBL_DIGTOP_SPARE4);
	writel(4, base + PHY_CTRL_3);
	setbits_le32(base + PHY_CLK_CFG1, PHY_CLK_EN | PHY_CLK_EN_SEL);
	writel(1, base + PHY_RBUF_CTRL);
	setbits_le32(base + PHY_LANE_CTRL1, PHY_FORCE_CLK);

	return 0;
}

static int dsi_phy_power_off(struct phy *phy)
{
	struct dsi_phy *dphy = dev_get_priv(phy->dev);

	clrbits_le32(dphy->base + PHY_LANE_CTRL1, PHY_FORCE_CLK);
	clrbits_le32(dphy->base + PHY_CLK_CFG1, PHY_CLK_EN);
	writel(0, dphy->base + PHY_PLL_CNTRL);
	writel(0, dphy->base + PHY_RBUF_CTRL);

	return 0;
}

static int dsi_phy_exit(struct phy *phy)
{
	struct dsi_phy *dphy = dev_get_priv(phy->dev);

	writel(0, dphy->lanes + LN_LPRX_CTRL);
	writel(0, dphy->base + PHY_LANE_CTRL0);
	writel(0, dphy->pll + PLL_SYSTEM_MUXES);
	writel(0, dphy->base + PHY_CTRL_0);
	dphy->bit_rate = 0;
	clk_disable(&dphy->iface);

	return regulator_set_enable_if_allowed(dphy->vdds, false);
}

static const struct phy_ops dsi_phy_ops = {
	.init = dsi_phy_init,
	.configure = dsi_phy_configure,
	.power_on = dsi_phy_power_on,
	.power_off = dsi_phy_power_off,
	.exit = dsi_phy_exit,
};

static ulong dsi_phy_get_rate(struct clk *clk)
{
	struct dsi_phy *dphy = dev_get_priv(dev_get_parent(clk->dev));

	switch (clk->id) {
	case DSI_BYTE_PLL_CLK:
		return dphy->bit_rate / 8;
	case DSI_PIXEL_PLL_CLK:
		return dphy->pixel_div ? dphy->bit_rate / dphy->pixel_div : 0;
	default:
		return -EINVAL;
	}
}

static const struct clk_ops dsi_phy_clk_ops = {
	.get_rate = dsi_phy_get_rate,
};

U_BOOT_DRIVER(qcom_dsi_phy_clk) = {
	.name = "qcom_dsi_phy_clk",
	.id = UCLASS_CLK,
	.ops = &dsi_phy_clk_ops,
};

static int dsi_phy_bind(struct udevice *dev)
{
	return device_bind_driver_to_node(dev, "qcom_dsi_phy_clk", dev->name,
					  dev_ofnode(dev), NULL);
}

static int dsi_phy_probe(struct udevice *dev)
{
	struct dsi_phy *dphy = dev_get_priv(dev);
	int ret;

	dphy->base = dev_remap_addr_index(dev, 0);
	dphy->lanes = dev_remap_addr_index(dev, 1);
	dphy->pll = dev_remap_addr_index(dev, 2);
	if (!dphy->base || !dphy->lanes || !dphy->pll)
		return -EINVAL;

	ret = device_get_supply_regulator(dev, "vdds-supply", &dphy->vdds);
	if (ret)
		return ret;

	return clk_get_by_name(dev, "iface", &dphy->iface);
}

static const struct udevice_id dsi_phy_ids[] = {
	{ .compatible = "qcom,sc7280-dsi-phy-7nm" },
	{ }
};

U_BOOT_DRIVER(qcom_dsi_phy) = {
	.name = "qcom_dsi_phy",
	.id = UCLASS_PHY,
	.of_match = dsi_phy_ids,
	.bind = dsi_phy_bind,
	.probe = dsi_phy_probe,
	.ops = &dsi_phy_ops,
	.priv_auto = sizeof(struct dsi_phy),
};
