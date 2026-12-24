// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm display clock controller helpers
 *
 * Derived from the Linux SC8280XP DISPCC driver:
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022, Linaro Ltd.
 */

#include <clk.h>
#include <div64.h>
#include <dm.h>
#include <asm/io.h>
#include <linux/bitfield.h>
#include <linux/iopoll.h>
#include <linux/rational.h>

#include "dispcc.h"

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

#define CMD_UPDATE			BIT(0)
#define CMD_ROOT_EN			BIT(1)
#define CMD_ROOT_OFF			BIT(31)
#define CFG_SRC_DIV			GENMASK(4, 0)
#define CFG_SRC_SEL			GENMASK(10, 8)
#define CFG_MODE			GENMASK(13, 12)
#define CFG_DUAL_EDGE			2
#define CFG_HW_CLK_CTRL			BIT(20)

#define GDSC_HW_CONTROL			BIT(1)
#define GDSC_SW_OVERRIDE		BIT(2)
#define GDSC_RETAIN_FF			BIT(11)
#define GDSC_CLK_DIS_WAIT		GENMASK(15, 12)
#define GDSC_EN_FEW_WAIT		GENMASK(19, 16)
#define GDSC_EN_REST_WAIT		GENMASK(23, 20)

int dispcc_enable_pll(phys_addr_t pll, const struct dispcc_pll *cfg)
{
	u32 val;
	int ret;

	/* Never stop a running PLL with potentially active consumers. */
	if ((readl(pll + PLL_OPMODE) & PLL_RUN) && (readl(pll + PLL_MODE) & PLL_OUTCTRL)) {
		if (readl(pll + PLL_L_VAL) != cfg->l || readl(pll + PLL_ALPHA_VAL) != cfg->alpha)
			return -EBUSY;
	} else {
		writel(cfg->l, pll + PLL_L_VAL);
		writel(0x44, pll + PLL_CAL_L_VAL);
		writel(cfg->alpha, pll + PLL_ALPHA_VAL);
		writel(0x20485699, pll + PLL_CONFIG_CTL);
		writel(0x00002261, pll + PLL_CONFIG_CTL_HI);
		writel(cfg->config_hi1, pll + PLL_CONFIG_CTL_HI1);
		writel(cfg->user, pll + PLL_USER_CTL);
		writel(0x805, pll + PLL_USER_CTL_HI);
		if (cfg->test_hi1)
			writel(cfg->test_hi1, pll + PLL_TEST_CTL_HI1);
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

static int dispcc_update_rcg(phys_addr_t cmd, u32 src, u32 div2, u32 m, u32 n)
{
	u32 cfg, val;

	cfg = FIELD_PREP(CFG_SRC_SEL, src) | FIELD_PREP(CFG_SRC_DIV, div2 - 1);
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

int dispcc_set_rcg(phys_addr_t cmd, u32 src, u32 div, u32 m, u32 n)
{
	return dispcc_update_rcg(cmd, src, 2 * div, m, n);
}

ulong dispcc_set_dp_rate(struct clk *clk, ulong rate, const struct dispcc_dp_clk *cfg)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	ulong parent_rate, m, n;
	struct clk parent;
	int ret;

	/* The PHY provides both clocks once the link PLL has locked. */
	ret = clk_get_by_index(clk->dev, cfg->parent, &parent);
	if (ret)
		return ret;

	parent_rate = clk_get_rate(&parent);
	if (IS_ERR_VALUE(parent_rate))
		return parent_rate;
	if (!rate || rate > parent_rate)
		return -EINVAL;

	if (!cfg->pixel) {
		if (rate != parent_rate)
			return -EINVAL;
		ret = dispcc_set_rcg(priv->base + cfg->cmd, cfg->src, 1, 0, 0);
	} else {
		rational_best_approximation(parent_rate, rate, MND_MASK, MND_MASK, &n, &m);
		if (!m || !n || m >= n)
			return -EINVAL;
		ret = dispcc_set_rcg(priv->base + cfg->cmd, cfg->src, 1, m, n);
		rate = DIV_ROUND_CLOSEST_ULL((u64)parent_rate * m, n);
	}

	return ret ? ret : rate;
}

/* Keep shared roots running across the switch regardless of branch votes. */
static int dispcc_update_shared_rcg(phys_addr_t cmd, u32 src, u32 div2)
{
	bool forced = readl(cmd) & CMD_ROOT_EN;
	u32 val;
	int ret;

	setbits_le32(cmd, CMD_ROOT_EN);
	ret = readl_poll_timeout(cmd, val, !(val & CMD_ROOT_OFF), 500);
	if (!ret)
		ret = dispcc_update_rcg(cmd, src, div2, 0, 0);
	if (!forced)
		clrbits_le32(cmd, CMD_ROOT_EN);

	return ret;
}

int dispcc_set_shared_rcg(phys_addr_t cmd, u32 src, u32 div)
{
	return dispcc_update_shared_rcg(cmd, src, 2 * div);
}

/* MDSS holds the shared MDP root at 200 MHz before DPU modesetting. */
ulong dispcc_set_mdp_rate(struct clk *clk, ulong rate, u32 cmd,
			  const struct dispcc_mdp_rate *rates, size_t count,
			  const struct dispcc_pll *pll0)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	int ret;

	while (count && rates->rate != rate) {
		rates++;
		count--;
	}
	if (!count)
		return -EINVAL;

	if (rates->src == SRC_PLL0_MAIN) {
		ret = dispcc_enable_pll(priv->base, pll0);
		if (ret)
			return ret;
	}

	ret = dispcc_update_shared_rcg(priv->base + cmd, rates->src, rates->div2);
	if (ret)
		return ret;

	return rate;
}

void dispcc_init_gdsc(void __iomem *gdsc)
{
	/* Keep the display power domain under software control. */
	clrsetbits_le32(gdsc, GDSC_HW_CONTROL | GDSC_SW_OVERRIDE | GDSC_CLK_DIS_WAIT |
			GDSC_EN_FEW_WAIT | GDSC_EN_REST_WAIT, FIELD_PREP(GDSC_CLK_DIS_WAIT, 15) |
			FIELD_PREP(GDSC_EN_FEW_WAIT, 2) | FIELD_PREP(GDSC_EN_REST_WAIT, 2) |
			GDSC_RETAIN_FF);
}

/* The DPU, PHY and output may hold independent handles to the same gate. */
int dispcc_enable_branch(struct clk *clk, unsigned int *users,
			 int (*configure)(phys_addr_t base, ulong id, const unsigned int *users))
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	const struct gate_clk *gate;
	ulong id = clk->id;
	int ret;

	if (id >= priv->data->num_clks || !priv->data->clks[id].reg)
		return -ENOENT;

	if (!users[id]) {
		ret = configure(priv->base, id, users);
		if (ret)
			return ret;
		ret = qcom_gate_clk_en(priv, id);
		if (ret) {
			gate = &priv->data->clks[id];
			clrbits_le32(priv->base + gate->reg, gate->en_val);
			return ret;
		}
	}
	users[id]++;
	clk->data++;

	return 0;
}

int dispcc_disable_branch(struct clk *clk, unsigned int *users)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	const struct gate_clk *gate;

	/* A handle may be released after a partial clk_get_bulk(). */
	if (!clk->data)
		return 0;

	gate = &priv->data->clks[clk->id];
	clk->data--;
	if (!--users[clk->id])
		clrbits_le32(priv->base + gate->reg, gate->en_val);

	return 0;
}
