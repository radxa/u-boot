// SPDX-License-Identifier: GPL-2.0-only
/*
 * DisplayPort on the SC7280 QMP USB3/DP combo PHY.
 * Based on Linux drivers/phy/qualcomm/phy-qcom-qmp-combo.c.
 * Copyright (c) 2017, The Linux Foundation. All rights reserved.
 */

#include <dm.h>
#include <dm/device_compat.h>
#include <phy-dp.h>
#include <asm/io.h>
#include <linux/delay.h>
#include <linux/iopoll.h>

#include "phy-qcom-qmp-common.h"
#include "phy-qcom-qmp-combo-dp.h"
#include "phy-qcom-dp-pll.h"
#include "phy-qcom-qmp-qserdes-txrx-v4.h"

#define DP_PHY_CFG		0x010
#define DP_PHY_CFG_1		0x014
#define DP_PHY_PD_CTL		0x018
#define DP_PHY_PWRDN		BIT(0)
#define DP_PHY_PSR_PWRDN	BIT(1)
#define DP_PHY_AUX_PWRDN	BIT(2)
#define DP_PHY_LANE_0_1_PWRDN	BIT(3)
#define DP_PHY_PLL_PWRDN	BIT(5)
#define DP_PHY_CLAMP_EN		BIT(6)
#define DP_PHY_MODE		0x01c
#define DP_PHY_AUX_CFG(n)	(0x020 + (n) * 4)
#define DP_PHY_AUX_IRQ_MASK	0x054
#define DP_PHY_VCO_DIV		0x070
#define DP_PHY_TX0_TX1_LANE_CTL	0x078
#define DP_PHY_TX2_TX3_LANE_CTL	0x09c
#define DP_PHY_STATUS		0x0dc
#define DP_PHY_READY		BIT(1)
#define DP_TX_MUX_EN		BIT(5)

static const struct qmp_phy_init_tbl qmp_v4_dp_serdes_tbl[] = {
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_SVS_MODE_CLK_SEL, 0x05),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_SYSCLK_EN_SEL, 0x3b),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_SYS_CLK_CTRL, 0x02),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_CLK_ENABLE1, 0x0c),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_SYSCLK_BUF_ENABLE, 0x06),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_CLK_SELECT, 0x30),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_PLL_IVCO, 0x0f),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_PLL_CCTRL_MODE0, 0x36),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_PLL_RCTRL_MODE0, 0x16),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_CP_CTRL_MODE0, 0x06),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_CMN_CONFIG, 0x02),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_INTEGLOOP_GAIN0_MODE0, 0x3f),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_INTEGLOOP_GAIN1_MODE0, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_VCO_TUNE_MAP, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_DIV_FRAC_START1_MODE0, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_BG_TIMER, 0x0a),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_CORECLK_DIV_MODE0, 0x0a),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_VCO_TUNE_CTRL, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_BIAS_EN_CLKBUFLR_EN, 0x17),
	QMP_PHY_INIT_CFG(QSERDES_V4_COM_CORE_CLK_EN, 0x1f),
};

static const struct qmp_phy_init_tbl qmp_v4_dp_tx_tbl[] = {
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_VMODE_CTRL1, 0x40),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_PRE_STALL_LDO_BOOST_EN, 0x30),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_INTERFACE_SELECT, 0x3b),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_CLKBUF_ENABLE, 0x0f),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_RESET_TSYNC_EN, 0x03),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_TRAN_DRVR_EMP_EN, 0x0f),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_PARRATE_REC_DETECT_IDLE_EN, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_TX_INTERFACE_MODE, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_RES_CODE_LANE_OFFSET_TX, 0x11),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_RES_CODE_LANE_OFFSET_RX, 0x11),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_TX_BAND, 0x4),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_TX_POL_INV, 0x0a),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_TX_DRV_LVL, 0x2a),
	QMP_PHY_INIT_CFG(QSERDES_V4_TX_TX_EMP_POST1_LVL, 0x20),
};

void qmp_dp_aux_init(struct qmp_combo_dp *dp)
{
	static const u8 aux[] = {
		0x00, 0x13, 0xa4, 0x00, 0x0a, 0x26, 0x0a, 0x03, 0xb7, 0x03,
	};
	int i;

	writel(DP_PHY_PWRDN | DP_PHY_PSR_PWRDN | DP_PHY_AUX_PWRDN |
	       DP_PHY_PLL_PWRDN | DP_PHY_CLAMP_EN, dp->phy + DP_PHY_PD_CTL);
	writel(0x17, dp->pll + QSERDES_V4_COM_BIAS_EN_CLKBUFLR_EN);
	for (i = 0; i < ARRAY_SIZE(aux); i++)
		writel(aux[i], dp->phy + DP_PHY_AUX_CFG(i));
	writel(GENMASK(4, 0), dp->phy + DP_PHY_AUX_IRQ_MASK);
}

static int qmp_dp_set_levels(struct qmp_combo_dp *dp, u32 voltage, u32 pre)
{
	static const u8 swing[][4][4] = { {
		{ 0x08, 0x0f, 0x16, 0x1f },
		{ 0x11, 0x1e, 0x1f },
		{ 0x19, 0x1f },
		{ 0x1f },
	}, {
		{ 0x02, 0x12, 0x16, 0x1a },
		{ 0x09, 0x19, 0x1f },
		{ 0x10, 0x1f },
		{ 0x1f },
	} };
	static const u8 emphasis[][4][4] = { {
		{ 0x00, 0x0c, 0x14, 0x19 },
		{ 0x00, 0x0b, 0x12 },
		{ 0x00, 0x0b },
		{ 0x04 },
	}, {
		{ 0x00, 0x0c, 0x15, 0x1a },
		{ 0x02, 0x0e, 0x16 },
		{ 0x02, 0x11 },
		{ 0x04 },
	} };
	bool high = dp->cfg->rate >= 5400;
	int i;

	if (voltage > 3 || pre > 3 - voltage)
		return -EINVAL;

	for (i = 0; i < ARRAY_SIZE(dp->tx); i++) {
		writel(DP_TX_MUX_EN | swing[high][voltage][pre],
		       dp->tx[i] + QSERDES_V4_TX_TX_DRV_LVL);
		writel(DP_TX_MUX_EN | emphasis[high][voltage][pre],
		       dp->tx[i] + QSERDES_V4_TX_TX_EMP_POST1_LVL);
	}

	return 0;
}

int qmp_dp_configure(struct qmp_combo_dp *dp, const struct phy_configure_opts_dp *opts)
{
	const struct qcom_dp_pll *cfg;

	if ((opts->lanes != 1 && opts->lanes != 2) || opts->ssc)
		return -EINVAL;

	if (opts->set_voltages) {
		if (!dp->powered)
			return -EINVAL;
		if (opts->lanes != dp->lanes)
			return -EINVAL;
		if (dp->lanes == 1)
			return qmp_dp_set_levels(dp, opts->voltage[0], opts->pre[0]);

		return qmp_dp_set_levels(dp, max(opts->voltage[0], opts->voltage[1]),
					 max(opts->pre[0], opts->pre[1]));
	}

	if (dp->powered)
		return -EBUSY;

	cfg = qcom_dp_pll_find(opts->link_rate);
	if (!cfg)
		return -EINVAL;

	dp->lanes = opts->lanes;
	dp->cfg = cfg;

	return 0;
}

void qmp_dp_power_off(struct qmp_combo_dp *dp)
{
	writel(DP_PHY_PSR_PWRDN, dp->phy + DP_PHY_PD_CTL);
	dp->powered = false;
}

static int qmp_dp_start_pll(struct qmp_combo_dp *dp)
{
	void __iomem *phy = dp->phy;
	u32 val;
	int ret;

	writel(0x0f, phy + DP_PHY_CFG_1);
	/* Fixed two-lane DP on TX0/TX1, USB3 on the other pair. */
	writel(DP_PHY_PWRDN | DP_PHY_AUX_PWRDN | DP_PHY_LANE_0_1_PWRDN |
	       DP_PHY_PLL_PWRDN | DP_PHY_CLAMP_EN, phy + DP_PHY_PD_CTL);
	writel(0x4c, phy + DP_PHY_MODE);
	writel(0x13, phy + DP_PHY_AUX_CFG(1));
	writel(0xa4, phy + DP_PHY_AUX_CFG(2));
	writel(0x05, phy + DP_PHY_TX0_TX1_LANE_CTL);
	writel(0x05, phy + DP_PHY_TX2_TX3_LANE_CTL);
	writel(dp->cfg->vco_div, phy + DP_PHY_VCO_DIV);
	writel(0x01, phy + DP_PHY_CFG);
	writel(0x05, phy + DP_PHY_CFG);
	writel(0x01, phy + DP_PHY_CFG);
	writel(0x09, phy + DP_PHY_CFG);
	writel(0x20, dp->pll + QSERDES_V4_COM_RESETSM_CNTRL);

	ret = readl_poll_sleep_timeout(dp->pll + QSERDES_V4_COM_C_READY_STATUS,
				       val, val & BIT(0), 500, 10000);
	if (ret)
		return ret;
	ret = readl_poll_sleep_timeout(dp->pll + QSERDES_V4_COM_CMN_STATUS,
				       val, (val & 3) == 3, 500, 10000);
	if (ret)
		return ret;

	writel(0x19, phy + DP_PHY_CFG);

	return readl_poll_sleep_timeout(phy + DP_PHY_STATUS, val, (val & 3) == 3,
					500, 10000);
}

int qmp_dp_power_on(struct udevice *dev, struct qmp_combo_dp *dp)
{
	u32 val;
	int i, ret;

	if (!dp->cfg)
		return -EINVAL;

	qmp_configure(dev, dp->pll, qmp_v4_dp_serdes_tbl, ARRAY_SIZE(qmp_v4_dp_serdes_tbl));
	qcom_dp_pll_program(dp->pll, dp->cfg);
	writel(dp->cfg->rate == 1620 ? 0x04 : 0x08, dp->pll + QSERDES_V4_COM_LOCK_CMP_EN);
	for (i = 0; i < ARRAY_SIZE(dp->tx); i++)
		qmp_configure(dev, dp->tx[i], qmp_v4_dp_tx_tbl, ARRAY_SIZE(qmp_v4_dp_tx_tbl));
	qmp_dp_set_levels(dp, 0, 0);

	ret = qmp_dp_start_pll(dp);
	if (ret) {
		dev_err(dev, "DP PLL or PHY failed to lock\n");
		goto power_off;
	}

	for (i = 0; i < ARRAY_SIZE(dp->tx); i++) {
		u32 bias = dp->lanes == 1 ? 0x3e : 0x3f;
		u32 highz = dp->lanes == 1 ? 0x13 : 0x10;

		writel(i ? 0x10 : highz, dp->tx[i] + QSERDES_V4_TX_HIGHZ_DRVR_EN);
		writel(i ? 0x15 : bias, dp->tx[i] + QSERDES_V4_TX_TRANSCEIVER_BIAS_EN);
	}

	writel(0x18, dp->phy + DP_PHY_CFG);
	udelay(2000);
	writel(0x19, dp->phy + DP_PHY_CFG);
	ret = readl_poll_sleep_timeout(dp->phy + DP_PHY_STATUS, val,
				       val & DP_PHY_READY, 500, 10000);
	if (ret)
		goto power_off;

	dp->powered = true;

	return 0;

power_off:
	qmp_dp_power_off(dp);
	return ret;
}
