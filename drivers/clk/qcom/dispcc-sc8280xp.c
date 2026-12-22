// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm SC8280XP primary display clock controller
 *
 * Derived from the Linux SC8280XP DISPCC driver:
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022, Linaro Ltd.
 */

#include <clk-uclass.h>
#include <div64.h>
#include <dm.h>
#include <power-domain.h>
#include <asm/io.h>
#include <dt-bindings/clock/qcom,dispcc-sc8280xp.h>
#include <linux/bitfield.h>
#include <linux/err.h>
#include <linux/iopoll.h>
#include <linux/rational.h>

#include "clock-qcom.h"

#define PLL1_BASE			0x1000
#define PLL_MODE			0x00
#define PLL_OUTCTRL			BIT(0)
#define PLL_RESET_N			BIT(2)
#define PLL_UPDATE_BYPASS		BIT(23)
#define PLL_LOCK_DET			BIT(31)
#define PLL_L_VAL			0x04
#define PLL_CAL_L_VAL			0x08
#define PLL_USER_CTL			0x0c
#define PLL_OUT_MASK			GENMASK(2, 0)
#define PLL_USER_CTL_HI			0x10
#define PLL_CONFIG_CTL			0x18
#define PLL_CONFIG_CTL_HI		0x1c
#define PLL_CONFIG_CTL_HI1		0x20
#define PLL_TEST_CTL_HI1		0x2c
#define PLL_OPMODE			0x38
#define PLL_RUN				BIT(0)
#define PLL_ALPHA_VAL			0x40

#define MDSS_MDP_CMD_RCGR		0x20f4
#define MDSS_VSYNC_CMD_RCGR		0x2124
#define MDSS_DPTX2_PIXEL0_CMD_RCGR	0x2208
#define MDSS_DPTX2_LINK_CMD_RCGR	0x2284
#define MDSS_DPTX2_AUX_CMD_RCGR		0x22e8
#define MDSS_AHB_CMD_RCGR		0x2364
#define CMD_UPDATE			BIT(0)
#define CMD_ROOT_EN			BIT(1)
#define CMD_ROOT_OFF			BIT(31)
#define CFG_SRC_DIV			GENMASK(4, 0)
#define CFG_SRC_SEL			GENMASK(10, 8)
#define CFG_MODE			GENMASK(13, 12)
#define CFG_DUAL_EDGE			2
#define CFG_HW_CLK_CTRL			BIT(20)
#define SRC_XO				0
#define SRC_DP2_PHY_LINK		3
#define SRC_PLL1_MAIN			4
#define SRC_DP2_PHY_VCO_DIV		6
#define MND_MASK			GENMASK(15, 0)

#define MDSS_GDSCR			0x3000
#define GDSC_HW_CONTROL			BIT(1)
#define GDSC_SW_OVERRIDE		BIT(2)
#define GDSC_RETAIN_FF			BIT(11)
#define GDSC_CLK_DIS_WAIT		GENMASK(15, 12)
#define GDSC_EN_FEW_WAIT		GENMASK(19, 16)
#define GDSC_EN_REST_WAIT		GENMASK(23, 20)
#define DISP_CC_XO_CBCR			0x605c

#define XO_RATE				19200000
#define MDP_RATE			200000000

/* Indices in the clocks property of the display clock controller. */
enum {
	DT_IFACE = 0,
	DT_DP2_PHY_LINK = 7,
	DT_DP2_PHY_VCO_DIV = 8,
};

static const struct gate_clk dispcc_clks[] = {
	GATE_CLK_POLLED(DISP_CC_MDSS_AHB_CLK, 0x20bc, BIT(0), 0x20bc),
	GATE_CLK_POLLED(DISP_CC_MDSS_DPTX2_AUX_CLK, 0x20a4, BIT(0), 0x20a4),
	GATE_CLK_POLLED(DISP_CC_MDSS_DPTX2_LINK_CLK, 0x2090, BIT(0), 0x2090),
	GATE_CLK_POLLED(DISP_CC_MDSS_DPTX2_LINK_INTF_CLK, 0x2094, BIT(0), 0x2094),
	GATE_CLK_POLLED(DISP_CC_MDSS_DPTX2_PIXEL0_CLK, 0x207c, BIT(0), 0x207c),
	GATE_CLK_POLLED(DISP_CC_MDSS_MDP_CLK, 0x200c, BIT(0), 0x200c),
	GATE_CLK_POLLED(DISP_CC_MDSS_MDP_LUT_CLK, 0x202c, BIT(0), 0x202c),
	GATE_CLK_POLLED(DISP_CC_MDSS_VSYNC_CLK, 0x203c, BIT(0), 0x203c),
};

struct dispcc_priv {
	struct power_domain mmcx;
	/* The DP controller, PHY and DPU share the AHB and AUX clocks. */
	unsigned int users[ARRAY_SIZE(dispcc_clks)];
};

static int dispcc_enable_pll1(phys_addr_t base)
{
	phys_addr_t pll = base + PLL1_BASE;
	u32 val;
	int ret;

	/* Never stop a running PLL with potentially active consumers. */
	if ((readl(pll + PLL_OPMODE) & PLL_RUN) && (readl(pll + PLL_MODE) & PLL_OUTCTRL)) {
		if (readl(pll + PLL_L_VAL) != 0x1f || readl(pll + PLL_ALPHA_VAL) != 0x4000)
			return -EBUSY;
	} else {
		/* Lucid 5LPE PLL1: 19.2 MHz x (31 + 0x4000 / 65536) = 600 MHz. */
		writel(0x1f, pll + PLL_L_VAL);
		writel(0x44, pll + PLL_CAL_L_VAL);
		writel(0x4000, pll + PLL_ALPHA_VAL);
		writel(0x20485699, pll + PLL_CONFIG_CTL);
		writel(0x00002261, pll + PLL_CONFIG_CTL_HI);
		writel(0x2a9a699c, pll + PLL_CONFIG_CTL_HI1);
		writel(0x100, pll + PLL_USER_CTL);
		writel(0x805, pll + PLL_USER_CTL_HI);
		writel(0x01800000, pll + PLL_TEST_CTL_HI1);
		clrsetbits_le32(pll + PLL_MODE, PLL_OUTCTRL, PLL_UPDATE_BYPASS);
		writel(0, pll + PLL_OPMODE);
		setbits_le32(pll + PLL_MODE, PLL_RESET_N);
		writel(PLL_RUN, pll + PLL_OPMODE);
	}

	ret = readl_poll_timeout(pll + PLL_MODE, val, val & PLL_LOCK_DET, 1000);
	if (ret)
		return ret;

	setbits_le32(pll + PLL_USER_CTL, PLL_OUT_MASK);
	setbits_le32(pll + PLL_MODE, PLL_OUTCTRL);

	return 0;
}

static int dispcc_set_rcg(phys_addr_t cmd, u32 src, u32 div, u32 m, u32 n)
{
	u32 cfg, val;

	cfg = FIELD_PREP(CFG_SRC_SEL, src) | FIELD_PREP(CFG_SRC_DIV, 2 * div - 1);
	if (n) {
		/* Dual-edge mode stores ~(N - M) and the complement of 2D. */
		writel(m, cmd + RCG_M_REG);
		writel(~(n - m) & MND_MASK, cmd + RCG_N_REG);
		writel(~min(n, 2 * (n - m)) & MND_MASK, cmd + RCG_D_REG);
		cfg |= FIELD_PREP(CFG_MODE, CFG_DUAL_EDGE);
	}

	clrsetbits_le32(cmd + RCG_CFG_REG, CFG_SRC_SEL | CFG_SRC_DIV | CFG_MODE |
			CFG_HW_CLK_CTRL, cfg);
	setbits_le32(cmd, CMD_UPDATE);

	return readl_poll_timeout(cmd, val, !(val & CMD_UPDATE), 1000);
}

/* Keep shared roots running across the switch regardless of branch votes. */
static int dispcc_set_shared_rcg(phys_addr_t cmd, u32 src, u32 div)
{
	bool forced = readl(cmd) & CMD_ROOT_EN;
	u32 val;
	int ret;

	setbits_le32(cmd, CMD_ROOT_EN);
	ret = readl_poll_timeout(cmd, val, !(val & CMD_ROOT_OFF), 500);
	if (!ret)
		ret = dispcc_set_rcg(cmd, src, div, 0, 0);
	if (!forced)
		clrbits_le32(cmd, CMD_ROOT_EN);

	return ret;
}

static ulong dispcc_set_dp_rate(struct clk *clk, ulong rate)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	bool link = clk->id == DISP_CC_MDSS_DPTX2_LINK_CLK;
	ulong parent_rate, m, n;
	struct clk parent;
	int ret;

	/* The PHY provides both clocks once the link PLL has locked. */
	ret = clk_get_by_index(clk->dev, link ? DT_DP2_PHY_LINK : DT_DP2_PHY_VCO_DIV, &parent);
	if (ret)
		return ret;

	parent_rate = clk_get_rate(&parent);
	if (IS_ERR_VALUE(parent_rate))
		return parent_rate;
	if (!rate || rate > parent_rate)
		return -EINVAL;

	if (link) {
		if (rate != parent_rate)
			return -EINVAL;
		ret = dispcc_set_rcg(priv->base + MDSS_DPTX2_LINK_CMD_RCGR,
				     SRC_DP2_PHY_LINK, 1, 0, 0);
	} else {
		rational_best_approximation(parent_rate, rate, MND_MASK, MND_MASK, &n, &m);
		if (!m || !n || m >= n)
			return -EINVAL;
		ret = dispcc_set_rcg(priv->base + MDSS_DPTX2_PIXEL0_CMD_RCGR,
				     SRC_DP2_PHY_VCO_DIV, 1, m, n);
		rate = DIV_ROUND_CLOSEST_ULL((u64)parent_rate * m, n);
	}

	return ret ? ret : rate;
}

static ulong dispcc_set_rate(struct clk *clk, ulong rate)
{
	switch (clk->id) {
	case DISP_CC_MDSS_AHB_CLK:
	case DISP_CC_MDSS_VSYNC_CLK:
	case DISP_CC_MDSS_DPTX2_AUX_CLK:
		return rate == XO_RATE ? rate : -EINVAL;
	case DISP_CC_MDSS_MDP_CLK:
	case DISP_CC_MDSS_MDP_LUT_CLK:
		return rate == MDP_RATE ? rate : -EINVAL;
	case DISP_CC_MDSS_DPTX2_LINK_CLK:
	case DISP_CC_MDSS_DPTX2_PIXEL0_CLK:
		return dispcc_set_dp_rate(clk, rate);
	default:
		return -ENOENT;
	}
}

static int dispcc_enable(struct clk *clk)
{
	struct dispcc_priv *cc = dev_get_priv(dev_get_parent(clk->dev));
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	phys_addr_t base = priv->base;
	int ret = 0;

	if (clk->id >= ARRAY_SIZE(dispcc_clks) || !dispcc_clks[clk->id].reg)
		return -ENOENT;

	/* A handle may also be released after a partial clk_get_bulk(). */
	if (cc->users[clk->id])
		goto enabled;

	switch (clk->id) {
	case DISP_CC_MDSS_AHB_CLK:
		ret = dispcc_set_shared_rcg(base + MDSS_AHB_CMD_RCGR, SRC_XO, 1);
		break;
	case DISP_CC_MDSS_DPTX2_AUX_CLK:
		ret = dispcc_set_rcg(base + MDSS_DPTX2_AUX_CMD_RCGR, SRC_XO, 1, 0, 0);
		break;
	case DISP_CC_MDSS_VSYNC_CLK:
		ret = dispcc_set_rcg(base + MDSS_VSYNC_CMD_RCGR, SRC_XO, 1, 0, 0);
		break;
	case DISP_CC_MDSS_MDP_CLK:
	case DISP_CC_MDSS_MDP_LUT_CLK:
		if (cc->users[DISP_CC_MDSS_MDP_CLK] || cc->users[DISP_CC_MDSS_MDP_LUT_CLK])
			break;
		ret = dispcc_enable_pll1(base);
		if (ret)
			return ret;
		ret = dispcc_set_shared_rcg(base + MDSS_MDP_CMD_RCGR, SRC_PLL1_MAIN, 3);
		break;
	}
	if (ret)
		return ret;

	ret = qcom_gate_clk_en(priv, clk->id);
	if (ret) {
		clrbits_le32(base + dispcc_clks[clk->id].reg, BIT(0));
		return ret;
	}

enabled:
	clk->data++;
	cc->users[clk->id]++;
	return 0;
}

static int dispcc_disable(struct clk *clk)
{
	struct dispcc_priv *cc = dev_get_priv(dev_get_parent(clk->dev));
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);

	if (clk->id >= ARRAY_SIZE(dispcc_clks) || !dispcc_clks[clk->id].reg)
		return -ENOENT;

	if (!clk->data)
		return 0;

	clk->data--;
	if (!--cc->users[clk->id])
		clrbits_le32(priv->base + dispcc_clks[clk->id].reg, BIT(0));

	return 0;
}

static int dispcc_probe(struct udevice *dev)
{
	struct dispcc_priv *cc = dev_get_priv(dev);
	void __iomem *base = dev_read_addr_ptr(dev);
	struct clk iface;
	int ret;

	if (!base)
		return -EINVAL;

	ret = clk_get_by_index(dev, DT_IFACE, &iface);
	if (ret)
		return ret;

	/* An absent power domain is fatal here. Never access an unpowered CC. */
	ret = power_domain_get(dev, &cc->mmcx);
	if (ret)
		return ret;
	ret = power_domain_on(&cc->mmcx);
	if (ret)
		goto free_pd;
	ret = clk_enable(&iface);
	if (ret)
		goto disable_pd;

	setbits_le32(base + DISP_CC_XO_CBCR, BIT(0));

	/* Leave GDSC under software control while U-Boot drives the display. */
	clrsetbits_le32(base + MDSS_GDSCR, GDSC_HW_CONTROL | GDSC_SW_OVERRIDE |
			GDSC_CLK_DIS_WAIT | GDSC_EN_FEW_WAIT | GDSC_EN_REST_WAIT,
			FIELD_PREP(GDSC_CLK_DIS_WAIT, 15) | FIELD_PREP(GDSC_EN_FEW_WAIT, 2) |
			FIELD_PREP(GDSC_EN_REST_WAIT, 2) | GDSC_RETAIN_FF);

	return 0;

disable_pd:
	power_domain_off(&cc->mmcx);
free_pd:
	power_domain_free(&cc->mmcx);
	return ret;
}

static int dispcc_remove(struct udevice *dev)
{
	struct dispcc_priv *cc = dev_get_priv(dev);
	int ret;

	ret = power_domain_off(&cc->mmcx);
	if (ret)
		return ret;

	return power_domain_free(&cc->mmcx);
}

static const struct qcom_reset_map dispcc_resets[] = {
	[DISP_CC_MDSS_CORE_BCR] = { 0x2000 },
	[DISP_CC_MDSS_RSCC_BCR] = { 0x4000 },
};

static const struct qcom_power_map dispcc_gdscs[] = {
	[MDSS_GDSC] = { .reg = MDSS_GDSCR },
};

static struct msm_clk_data dispcc_data = {
	.clks = dispcc_clks,
	.num_clks = ARRAY_SIZE(dispcc_clks),
	.resets = dispcc_resets,
	.num_resets = ARRAY_SIZE(dispcc_resets),
	.power_domains = dispcc_gdscs,
	.num_power_domains = ARRAY_SIZE(dispcc_gdscs),
	.enable = dispcc_enable,
	.disable = dispcc_disable,
	.set_rate = dispcc_set_rate,
};

static const struct udevice_id dispcc_sc8280xp_ids[] = {
	{ .compatible = "qcom,sc8280xp-dispcc0", .data = (ulong)&dispcc_data },
	{ }
};

U_BOOT_DRIVER(dispcc_sc8280xp) = {
	.name = "dispcc_sc8280xp",
	.id = UCLASS_NOP,
	.of_match = dispcc_sc8280xp_ids,
	.bind = qcom_cc_bind,
	.probe = dispcc_probe,
	.remove = dispcc_remove,
	.priv_auto = sizeof(struct dispcc_priv),
	.flags = DM_FLAG_DEFAULT_PD_CTRL_OFF,
};
