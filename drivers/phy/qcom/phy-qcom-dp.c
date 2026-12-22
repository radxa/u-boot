// SPDX-License-Identifier: GPL-2.0
/*
 * Qualcomm standalone DisplayPort PHY
 *
 * Based on drivers/phy/qualcomm/phy-qcom-edp.c in Linux.
 * Copyright (c) 2017, 2020, The Linux Foundation. All rights reserved.
 * Copyright (c) 2021, Linaro Ltd.
 */

#define LOG_CATEGORY UCLASS_PHY

#include <clk.h>
#include <clk-uclass.h>
#include <dm.h>
#include <generic-phy.h>
#include <phy-dp.h>
#include <dm/device_compat.h>
#include <dm/lists.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <power/regulator.h>

#include "phy-qcom-qmp-qserdes-com-v4.h"

#define DP_PHY_CFG			0x010
#define DP_PHY_CFG_1			0x014
#define DP_PHY_PD_CTL			0x01c
#define  DP_PHY_PWRDN			BIT(0)
#define  DP_PHY_PSR_PWRDN		BIT(1)
#define  DP_PHY_AUX_PWRDN		BIT(2)
#define  DP_PHY_LANE_0_1_PWRDN		BIT(3)
#define  DP_PHY_LANE_2_3_PWRDN		BIT(4)
#define  DP_PHY_PLL_PWRDN		BIT(5)
#define  DP_PHY_CLAMP_EN		BIT(6)
#define DP_PHY_MODE			0x020
#define DP_PHY_AUX_CFG(n)		(0x024 + 4 * (n))
#define DP_PHY_AUX_INTERRUPT_MASK	0x058
#define  DP_PHY_AUX_ERRORS		GENMASK(4, 0)
#define DP_PHY_VCO_DIV			0x074
#define DP_PHY_TX0_TX1_LANE_CTL		0x07c
#define DP_PHY_TX2_TX3_LANE_CTL		0x0a0
#define DP_PHY_STATUS			0x0e0
#define  DP_PHY_READY			BIT(1)

#define TX_CLKBUF_ENABLE		0x000
#define TX_EMP_POST1_LVL		0x004
#define TX_DRV_LVL			0x014
#define TX_DRV_LVL_OFFSET		0x018
#define TX_RESET_TSYNC_EN		0x01c
#define TX_BAND				0x028
#define TX_RES_CODE_LANE_OFFSET_TX0	0x044
#define TX_RES_CODE_LANE_OFFSET_TX1	0x048
#define TX_TRANSCEIVER_BIAS_EN		0x054
#define TX_HIGHZ_DRVR_EN		0x058
#define TX_POL_INV			0x05c
#define TX_LANE_MODE_1			0x064
#define TX_TRAN_DRVR_EMP_EN		0x078
#define TX_LDO_CONFIG			0x084

struct qcom_dp_phy {
	void __iomem *base;
	void __iomem *tx[2];
	void __iomem *pll;
	struct clk_bulk clks;
	struct udevice *supplies[2];
	bool enabled[2];
	unsigned int link_rate;
	unsigned int lanes;
	bool ssc;
	bool powered;
};

static void qcom_dp_phy_start(struct qcom_dp_phy *dp)
{
	writel(DP_PHY_PWRDN | DP_PHY_AUX_PWRDN | DP_PHY_LANE_0_1_PWRDN |
	       DP_PHY_LANE_2_3_PWRDN | DP_PHY_PLL_PWRDN | DP_PHY_CLAMP_EN,
	       dp->base + DP_PHY_PD_CTL);
	writel(0xfc, dp->base + DP_PHY_MODE);
}

static void qcom_dp_phy_disable_supplies(struct qcom_dp_phy *dp)
{
	int i;

	for (i = ARRAY_SIZE(dp->supplies) - 1; i >= 0; i--) {
		if (dp->enabled[i]) {
			regulator_disable(dp->supplies[i]);
			dp->enabled[i] = false;
		}
	}
}

/* Bring up AUX separately so the controller can discover sink capabilities. */
static int qcom_dp_phy_init(struct phy *phy)
{
	static const u8 aux_cfg[] = {
		0x00, 0x13, 0x24, 0x00, 0x0a, 0x26, 0x0a,
		0x03, 0xb7, 0x03, 0x02, 0x02, 0x00,
	};
	struct qcom_dp_phy *dp = dev_get_priv(phy->dev);
	int i, ret;

	/* Leave rails already in use by other devices enabled on exit. */
	for (i = 0; i < ARRAY_SIZE(dp->supplies); i++) {
		if (regulator_get_enable(dp->supplies[i]) > 0)
			continue;

		ret = regulator_enable(dp->supplies[i]);
		if (ret)
			goto err_supplies;
		dp->enabled[i] = true;
	}

	for (i = 0; i < dp->clks.count; i++) {
		ret = clk_enable(&dp->clks.clks[i]);
		if (ret)
			goto err_clks;
	}

	writel(DP_PHY_PWRDN | DP_PHY_AUX_PWRDN | DP_PHY_PLL_PWRDN |
	       DP_PHY_CLAMP_EN, dp->base + DP_PHY_PD_CTL);
	writel(0x17, dp->pll + QSERDES_V4_COM_BIAS_EN_CLKBUFLR_EN);
	writel(DP_PHY_PSR_PWRDN, dp->base + DP_PHY_PD_CTL);
	mdelay(20);

	qcom_dp_phy_start(dp);
	for (i = 0; i < ARRAY_SIZE(aux_cfg); i++)
		writel(aux_cfg[i], dp->base + DP_PHY_AUX_CFG(i));
	writel(DP_PHY_AUX_ERRORS, dp->base + DP_PHY_AUX_INTERRUPT_MASK);
	mdelay(20);

	return 0;

err_clks:
	while (i--)
		clk_disable(&dp->clks.clks[i]);
err_supplies:
	qcom_dp_phy_disable_supplies(dp);

	return ret;
}

static int qcom_dp_phy_set_voltages(struct qcom_dp_phy *dp,
				    const struct phy_configure_opts_dp *opts)
{
	static const u8 swing[4][4] = {
		{ 0x07, 0x0f, 0x16, 0x1f },
		{ 0x11, 0x1e, 0x1f },
		{ 0x16, 0x1f },
		{ 0x1f },
	};
	static const u8 emphasis[4][4] = {
		{ 0x00, 0x0e, 0x15, 0x1a },
		{ 0x00, 0x0e, 0x15 },
		{ 0x00, 0x0e },
		{ 0x04 },
	};
	unsigned int voltage = 0, pre = 0;
	int i;

	/* All active lanes use the same swing and pre-emphasis settings. */
	for (i = 0; i < dp->lanes; i++) {
		voltage = max(voltage, opts->voltage[i]);
		pre = max(pre, opts->pre[i]);
	}

	if (voltage > 3 || pre > 3 - voltage)
		return -EINVAL;

	for (i = 0; i < ARRAY_SIZE(dp->tx); i++) {
		writel(0, dp->tx[i] + TX_LDO_CONFIG);
		writel(swing[voltage][pre], dp->tx[i] + TX_DRV_LVL);
		writel(emphasis[voltage][pre], dp->tx[i] + TX_EMP_POST1_LVL);
	}

	return 0;
}

static int qcom_dp_phy_configure(struct phy *phy, void *params)
{
	const struct phy_configure_opts_dp *opts = params;
	struct qcom_dp_phy *dp = dev_get_priv(phy->dev);

	if (opts->set_voltages) {
		if (!dp->powered)
			return -EINVAL;

		return qcom_dp_phy_set_voltages(dp, opts);
	}

	if (dp->powered)
		return -EBUSY;
	if (opts->link_rate != 1620 && opts->link_rate != 2700)
		return -EINVAL;
	if (opts->lanes != 1 && opts->lanes != 2 && opts->lanes != 4)
		return -EINVAL;

	dp->link_rate = opts->link_rate;
	dp->lanes = opts->lanes;
	dp->ssc = opts->ssc;

	return 0;
}

static void qcom_dp_phy_configure_pll(struct qcom_dp_phy *dp)
{
	void __iomem *pll = dp->pll;
	bool rbr = dp->link_rate == 1620;

	writel(dp->ssc, pll + QSERDES_V4_COM_SSC_EN_CENTER);
	if (dp->ssc) {
		writel(0x00, pll + QSERDES_V4_COM_SSC_ADJ_PER1);
		writel(0x36, pll + QSERDES_V4_COM_SSC_PER1);
		writel(0x01, pll + QSERDES_V4_COM_SSC_PER2);
		writel(0x45, pll + QSERDES_V4_COM_SSC_STEP_SIZE1_MODE0);
		writel(0x06, pll + QSERDES_V4_COM_SSC_STEP_SIZE2_MODE0);
	}

	writel(0x01, pll + QSERDES_V4_COM_SVS_MODE_CLK_SEL);
	writel(0x0b, pll + QSERDES_V4_COM_SYSCLK_EN_SEL);
	writel(0x02, pll + QSERDES_V4_COM_SYS_CLK_CTRL);
	writel(0x0c, pll + QSERDES_V4_COM_CLK_ENABLE1);
	writel(0x06, pll + QSERDES_V4_COM_SYSCLK_BUF_ENABLE);
	writel(0x30, pll + QSERDES_V4_COM_CLK_SELECT);
	writel(rbr ? 0x05 : 0x03, pll + QSERDES_V4_COM_HSCLK_SEL);
	writel(0x0f, pll + QSERDES_V4_COM_PLL_IVCO);
	writel(0x08, pll + QSERDES_V4_COM_LOCK_CMP_EN);
	writel(0x36, pll + QSERDES_V4_COM_PLL_CCTRL_MODE0);
	writel(0x16, pll + QSERDES_V4_COM_PLL_RCTRL_MODE0);
	writel(0x06, pll + QSERDES_V4_COM_CP_CTRL_MODE0);
	writel(0x69, pll + QSERDES_V4_COM_DEC_START_MODE0);
	writel(0x00, pll + QSERDES_V4_COM_DIV_FRAC_START1_MODE0);
	writel(0x80, pll + QSERDES_V4_COM_DIV_FRAC_START2_MODE0);
	writel(0x07, pll + QSERDES_V4_COM_DIV_FRAC_START3_MODE0);
	writel(0x02, pll + QSERDES_V4_COM_CMN_CONFIG);
	writel(0x3f, pll + QSERDES_V4_COM_INTEGLOOP_GAIN0_MODE0);
	writel(0x00, pll + QSERDES_V4_COM_INTEGLOOP_GAIN1_MODE0);
	writel(0x00, pll + QSERDES_V4_COM_VCO_TUNE_MAP);
	writel(rbr ? 0x6f : 0x0f, pll + QSERDES_V4_COM_LOCK_CMP1_MODE0);
	writel(rbr ? 0x08 : 0x0e, pll + QSERDES_V4_COM_LOCK_CMP2_MODE0);

	writel(0x0a, pll + QSERDES_V4_COM_BG_TIMER);
	writel(0x14, pll + QSERDES_V4_COM_CORECLK_DIV_MODE0);
	writel(0x00, pll + QSERDES_V4_COM_VCO_TUNE_CTRL);
	writel(0x17, pll + QSERDES_V4_COM_BIAS_EN_CLKBUFLR_EN);
	writel(0x0f, pll + QSERDES_V4_COM_CORE_CLK_EN);
	writel(0xa0, pll + QSERDES_V4_COM_VCO_TUNE1_MODE0);
	writel(0x03, pll + QSERDES_V4_COM_VCO_TUNE2_MODE0);
}

static void qcom_dp_phy_init_tx(void __iomem *tx)
{
	writel(0x03, tx + TX_TRANSCEIVER_BIAS_EN);
	writel(0x0f, tx + TX_CLKBUF_ENABLE);
	writel(0x03, tx + TX_RESET_TSYNC_EN);
	writel(0x01, tx + TX_TRAN_DRVR_EMP_EN);
	writel(0x04, tx + TX_BAND);
}

static void qcom_dp_phy_enable_tx(void __iomem *tx, u32 lanes)
{
	writel(0x1f, tx + TX_HIGHZ_DRVR_EN);
	writel(0x04, tx + TX_HIGHZ_DRVR_EN);
	writel(0x00, tx + TX_POL_INV);
	writel(0x10, tx + TX_DRV_LVL_OFFSET);
	writel(0x11, tx + TX_RES_CODE_LANE_OFFSET_TX0);
	writel(0x11, tx + TX_RES_CODE_LANE_OFFSET_TX1);
	writel(0x10, tx + TX_EMP_POST1_LVL);
	writel(0x1f, tx + TX_DRV_LVL);

	/* Keep the unused lanes of this pair in high impedance. */
	writel(0x07 & ~lanes, tx + TX_HIGHZ_DRVR_EN);
	writel(lanes, tx + TX_TRANSCEIVER_BIAS_EN);
}

static int qcom_dp_phy_power_off(struct phy *phy)
{
	struct qcom_dp_phy *dp = dev_get_priv(phy->dev);

	writel(DP_PHY_PSR_PWRDN, dp->base + DP_PHY_PD_CTL);
	dp->powered = false;

	return 0;
}

static int qcom_dp_phy_power_on(struct phy *phy)
{
	struct qcom_dp_phy *dp = dev_get_priv(phy->dev);
	u32 lanes, val;
	int i, ret;

	if (!dp->lanes)
		return -EINVAL;

	qcom_dp_phy_start(dp);
	ret = readl_poll_sleep_timeout(dp->pll + QSERDES_V4_COM_CMN_STATUS,
				       val, val & BIT(7), 5, 200);
	if (ret) {
		dev_err(phy->dev, "PHY common block not ready\n");
		goto err_power_off;
	}

	for (i = 0; i < ARRAY_SIZE(dp->tx); i++) {
		writel(0x00, dp->tx[i] + TX_LDO_CONFIG);
		writel(0x00, dp->tx[i] + TX_LANE_MODE_1);
	}

	qcom_dp_phy_configure_pll(dp);

	writel(0x05, dp->base + DP_PHY_TX0_TX1_LANE_CTL);
	writel(0x05, dp->base + DP_PHY_TX2_TX3_LANE_CTL);
	for (i = 0; i < ARRAY_SIZE(dp->tx); i++)
		qcom_dp_phy_init_tx(dp->tx[i]);

	/* Both RBR and HBR use the divide-by-two pixel clock parent. */
	writel(0x01, dp->base + DP_PHY_VCO_DIV);
	writel(0x01, dp->base + DP_PHY_CFG);
	writel(0x05, dp->base + DP_PHY_CFG);
	writel(0x01, dp->base + DP_PHY_CFG);
	writel(0x09, dp->base + DP_PHY_CFG);

	writel(0x20, dp->pll + QSERDES_V4_COM_RESETSM_CNTRL);
	ret = readl_poll_sleep_timeout(dp->pll + QSERDES_V4_COM_C_READY_STATUS,
				       val, val & BIT(0), 500, 10000);
	if (ret) {
		dev_err(phy->dev, "PLL failed to lock\n");
		goto err_power_off;
	}

	writel(0x19, dp->base + DP_PHY_CFG);
	lanes = BIT(dp->lanes) - 1;
	qcom_dp_phy_enable_tx(dp->tx[0], lanes & 0x3);
	qcom_dp_phy_enable_tx(dp->tx[1], lanes >> 2);
	writel(lanes, dp->base + DP_PHY_CFG_1);

	writel(0x18, dp->base + DP_PHY_CFG);
	udelay(100);
	writel(0x19, dp->base + DP_PHY_CFG);
	ret = readl_poll_sleep_timeout(dp->base + DP_PHY_STATUS, val,
				       val & DP_PHY_READY, 500, 10000);
	if (ret) {
		dev_err(phy->dev, "PHY not ready\n");
		goto err_power_off;
	}

	dp->powered = true;

	return 0;

err_power_off:
	qcom_dp_phy_power_off(phy);

	return ret;
}

static int qcom_dp_phy_exit(struct phy *phy)
{
	struct qcom_dp_phy *dp = dev_get_priv(phy->dev);

	qcom_dp_phy_power_off(phy);
	clk_disable_bulk(&dp->clks);
	qcom_dp_phy_disable_supplies(dp);

	return 0;
}

static const struct phy_ops qcom_dp_phy_ops = {
	.init = qcom_dp_phy_init,
	.configure = qcom_dp_phy_configure,
	.power_on = qcom_dp_phy_power_on,
	.power_off = qcom_dp_phy_power_off,
	.exit = qcom_dp_phy_exit,
};

static ulong qcom_dp_phy_clk_get_rate(struct clk *clk)
{
	struct qcom_dp_phy *dp = dev_get_priv(dev_get_parent(clk->dev));

	if (!dp->powered)
		return 0;

	switch (clk->id) {
	case 0: /* Link clock */
		return dp->link_rate * 100000UL;
	case 1: /* VCO divided clock */
		return dp->link_rate * 500000UL;
	default:
		return -EINVAL;
	}
}

static const struct clk_ops qcom_dp_phy_clk_ops = {
	.get_rate = qcom_dp_phy_clk_get_rate,
};

U_BOOT_DRIVER(qcom_dp_phy_clk) = {
	.name = "qcom_dp_phy_clk",
	.id = UCLASS_CLK,
	.ops = &qcom_dp_phy_clk_ops,
	.flags = DM_FLAG_DEFAULT_PD_CTRL_OFF,
};

static int qcom_dp_phy_bind(struct udevice *dev)
{
	return device_bind_driver_to_node(dev, "qcom_dp_phy_clk", dev->name,
					  dev_ofnode(dev), NULL);
}

static int qcom_dp_phy_probe(struct udevice *dev)
{
	static const char * const supplies[] = {
		"vdda-phy-supply", "vdda-pll-supply",
	};
	struct qcom_dp_phy *dp = dev_get_priv(dev);
	int i, ret;

	dp->base = dev_remap_addr_index(dev, 0);
	dp->tx[0] = dev_remap_addr_index(dev, 1);
	dp->tx[1] = dev_remap_addr_index(dev, 2);
	dp->pll = dev_remap_addr_index(dev, 3);
	if (!dp->base || !dp->tx[0] || !dp->tx[1] || !dp->pll)
		return -EINVAL;

	for (i = 0; i < ARRAY_SIZE(supplies); i++) {
		ret = device_get_supply_regulator(dev, supplies[i], &dp->supplies[i]);
		if (ret)
			return ret;
	}

	return clk_get_bulk(dev, &dp->clks);
}

static const struct udevice_id qcom_dp_phy_ids[] = {
	{ .compatible = "qcom,sc8280xp-dp-phy" },
	{ }
};

U_BOOT_DRIVER(qcom_dp_phy) = {
	.name = "qcom_dp_phy",
	.id = UCLASS_PHY,
	.of_match = qcom_dp_phy_ids,
	.bind = qcom_dp_phy_bind,
	.probe = qcom_dp_phy_probe,
	.ops = &qcom_dp_phy_ops,
	.priv_auto = sizeof(struct qcom_dp_phy),
};
