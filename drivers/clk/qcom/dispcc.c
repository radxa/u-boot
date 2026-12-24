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

int dispcc_set_rcg(phys_addr_t cmd, u32 src, u32 div, u32 m, u32 n)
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
int dispcc_set_shared_rcg(phys_addr_t cmd, u32 src, u32 div)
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
