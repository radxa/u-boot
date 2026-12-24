/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm display clock controller helpers
 *
 * Derived from the Linux SC8280XP DISPCC driver:
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022, Linaro Ltd.
 */

#ifndef __QCOM_DISPCC_H
#define __QCOM_DISPCC_H

#include "clock-qcom.h"

#define SRC_XO		0
#define MND_MASK	GENMASK(15, 0)

#define SRC_PLL0_MAIN	1

struct dispcc_pll {
	u32 l;
	u32 alpha;
	u32 config_hi1;
	u32 test_hi1;
	u32 user;
};

struct dispcc_mdp_rate {
	u32 rate;
	u8 src;
	u8 div2; /* Twice the divisor, including half steps. */
};

int dispcc_enable_pll(phys_addr_t pll, const struct dispcc_pll *cfg);
ulong dispcc_set_mdp_rate(struct clk *clk, ulong rate, u32 cmd,
			  const struct dispcc_mdp_rate *rates, size_t count,
			  const struct dispcc_pll *pll0);

struct dispcc_dp_clk {
	u16 cmd;
	u8 src;
	u8 parent;
	bool pixel;
};

ulong dispcc_set_dp_rate(struct clk *clk, ulong rate, const struct dispcc_dp_clk *cfg);
int dispcc_set_rcg(phys_addr_t cmd, u32 src, u32 div, u32 m, u32 n);
int dispcc_set_shared_rcg(phys_addr_t cmd, u32 src, u32 div);
void dispcc_init_gdsc(void __iomem *gdsc);
int dispcc_enable_branch(struct clk *clk, unsigned int *users,
			 int (*configure)(phys_addr_t base, ulong id, const unsigned int *users));
int dispcc_disable_branch(struct clk *clk, unsigned int *users);

#endif
