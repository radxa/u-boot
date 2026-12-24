/* SPDX-License-Identifier: GPL-2.0-only */
/* QSERDES v4 DP link PLL settings shared by standalone and combo PHYs. */
#ifndef QCOM_DP_PLL_H
#define QCOM_DP_PLL_H

#include "phy-qcom-qmp-qserdes-com-v4.h"

struct qcom_dp_pll {
	u32 rate;
	u8 hsclk;
	u8 dec;
	u8 frac2;
	u8 frac3;
	u8 cmp1;
	u8 cmp2;
	u8 vco_div;
};

static inline const struct qcom_dp_pll *qcom_dp_pll_find(u32 rate)
{
	static const struct qcom_dp_pll rates[] = {
		{ 1620, 5, 0x69, 0x80, 0x07, 0x6f, 0x08, 1 },
		{ 2700, 3, 0x69, 0x80, 0x07, 0x0f, 0x0e, 1 },
		{ 5400, 1, 0x8c, 0x00, 0x0a, 0x1f, 0x1c, 2 },
		{ 8100, 0, 0x69, 0x80, 0x07, 0x2f, 0x2a, 0 },
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(rates); i++)
		if (rates[i].rate == rate)
			return &rates[i];

	return NULL;
}

static inline void qcom_dp_pll_program(void __iomem *pll, const struct qcom_dp_pll *cfg)
{
	writel(cfg->hsclk, pll + QSERDES_V4_COM_HSCLK_SEL);
	writel(cfg->dec, pll + QSERDES_V4_COM_DEC_START_MODE0);
	writel(cfg->frac2, pll + QSERDES_V4_COM_DIV_FRAC_START2_MODE0);
	writel(cfg->frac3, pll + QSERDES_V4_COM_DIV_FRAC_START3_MODE0);
	writel(cfg->cmp1, pll + QSERDES_V4_COM_LOCK_CMP1_MODE0);
	writel(cfg->cmp2, pll + QSERDES_V4_COM_LOCK_CMP2_MODE0);
}

static inline ulong qcom_dp_vco_rate(const struct qcom_dp_pll *cfg)
{
	/* Divide the lane bit rate by 2, 2, 4 or 6, respectively. */
	return cfg->rate == 1620 ? 810000000UL : 1350000000UL;
}

#endif
