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

int dispcc_set_rcg(phys_addr_t cmd, u32 src, u32 div, u32 m, u32 n);
int dispcc_set_shared_rcg(phys_addr_t cmd, u32 src, u32 div);
void dispcc_init_gdsc(void __iomem *gdsc);
int dispcc_enable_branch(struct clk *clk, unsigned int *users,
			 int (*configure)(phys_addr_t base, ulong id, const unsigned int *users));
int dispcc_disable_branch(struct clk *clk, unsigned int *users);

#endif
