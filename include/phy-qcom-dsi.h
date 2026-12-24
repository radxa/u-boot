/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __PHY_QCOM_DSI_H
#define __PHY_QCOM_DSI_H

#include <linux/types.h>

/**
 * struct qcom_dsi_phy_config - link parameters for generic_phy_configure()
 * @bit_rate: requested bit rate per data lane in Hz
 * @pixel_div: ratio of lane bit rate to pixel clock
 * @clk_pre: clock lane lead time returned by the PHY, in pairs of byte clocks
 * @clk_post: clock lane hold time returned by the PHY, in pairs of byte clocks
 */
struct qcom_dsi_phy_config {
	u32 bit_rate;
	u8 pixel_div;
	u8 clk_pre;
	u8 clk_post;
};

#endif
