// SPDX-License-Identifier: GPL-2.0-only
/*
 * SC7280 display clocks. Based on the Linux SC7280 DISPCC driver.
 * The DSI PHY supplies byte and pixel clocks at the final rates.
 */

#include <clk-uclass.h>
#include <dm.h>
#include <dt-bindings/clock/qcom,dispcc-sc7280.h>

#include "dispcc.h"

#define XO_RATE			19200000

#define MDSS_GDSCR		0x1004
#define MDSS_PCLK0_CMD_RCGR	0x1078
#define MDSS_MDP_CMD_RCGR	0x1090
#define MDSS_VSYNC_CMD_RCGR	0x10c0
#define MDSS_BYTE0_CMD_RCGR	0x10d8
#define MDSS_BYTE0_DIV		0x10f0
#define MDSS_ESC0_CMD_RCGR	0x10f4
#define MDSS_DP_AUX_CMD_RCGR	0x1158
#define MDSS_AHB_CMD_RCGR	0x1170
#define DISP_CC_XO_CBCR		0x5008
#define SRC_DSI_PHY		1
#define SRC_GPLL0		4

static const struct gate_clk sc7280_gates[] = {
	GATE_CLK_POLLED(DISP_CC_MDSS_AHB_CLK, 0x1050, BIT(0), 0x1050),
	GATE_CLK_POLLED(DISP_CC_MDSS_BYTE0_CLK, 0x1030, BIT(0), 0x1030),
	GATE_CLK_POLLED(DISP_CC_MDSS_BYTE0_INTF_CLK, 0x1034, BIT(0), 0x1034),
	GATE_CLK_POLLED(DISP_CC_MDSS_DP_AUX_CLK, 0x104c, BIT(0), 0x104c),
	GATE_CLK_POLLED(DISP_CC_MDSS_DP_LINK_CLK, 0x103c, BIT(0), 0x103c),
	GATE_CLK_POLLED(DISP_CC_MDSS_DP_LINK_INTF_CLK, 0x1040, BIT(0), 0x1040),
	GATE_CLK_POLLED(DISP_CC_MDSS_DP_PIXEL_CLK, 0x1048, BIT(0), 0x1048),
	GATE_CLK_POLLED(DISP_CC_MDSS_ESC0_CLK, 0x1038, BIT(0), 0x1038),
	GATE_CLK_POLLED(DISP_CC_MDSS_MDP_CLK, 0x1014, BIT(0), 0x1014),
	GATE_CLK_POLLED(DISP_CC_MDSS_MDP_LUT_CLK, 0x1024, BIT(0), 0x1024),
	GATE_CLK_POLLED(DISP_CC_MDSS_PCLK0_CLK, 0x1010, BIT(0), 0x1010),
	GATE_CLK_POLLED(DISP_CC_MDSS_VSYNC_CLK, 0x102c, BIT(0), 0x102c),
};

struct sc7280_dispcc {
	unsigned int users[ARRAY_SIZE(sc7280_gates)];
};

static const struct dispcc_pll pll0 = {
	.l = 0x4f, .alpha = 0x2aaa, /* 1520 MHz */
	.config_hi1 = 0x329a299c,
	.user = 1,
};

static const struct dispcc_mdp_rate mdp_rates[] = {
	{ 200000000, SRC_GPLL0, 6 },
	{ 300000000, SRC_GPLL0, 4 },
	{ 380000000, SRC_PLL0_MAIN, 8 },
	{ 506666667, SRC_PLL0_MAIN, 6 },
	{ 608000000, SRC_PLL0_MAIN, 5 },
};

/* DISPCC inputs 4 and 5 are the DP link and divided VCO clocks. */
static const struct dispcc_dp_clk dp_link = {
	.cmd = 0x110c,
	.src = 1,
	.parent = 4,
};

static const struct dispcc_dp_clk dp_pixel = {
	.cmd = 0x1140,
	.src = 2,
	.parent = 5,
	.pixel = true,
};

static ulong sc7280_dispcc_set_rate(struct clk *clk, ulong rate)
{
	switch (clk->id) {
	/* Fixed roots are programmed when their branches are enabled. */
	case DISP_CC_MDSS_AHB_CLK:
	case DISP_CC_MDSS_VSYNC_CLK:
	case DISP_CC_MDSS_DP_AUX_CLK:
	case DISP_CC_MDSS_ESC0_CLK:
		return rate == XO_RATE ? rate : -EINVAL;
	case DISP_CC_MDSS_MDP_CLK:
	case DISP_CC_MDSS_MDP_LUT_CLK:
		return dispcc_set_mdp_rate(clk, rate, MDSS_MDP_CMD_RCGR, mdp_rates,
					   ARRAY_SIZE(mdp_rates), &pll0);
	case DISP_CC_MDSS_DP_LINK_CLK:
		return dispcc_set_dp_rate(clk, rate, &dp_link);
	case DISP_CC_MDSS_DP_PIXEL_CLK:
		return dispcc_set_dp_rate(clk, rate, &dp_pixel);
	default:
		return -ENOENT;
	}
}

static int sc7280_configure_root(phys_addr_t base, ulong id, const unsigned int *users)
{
	switch (id) {
	case DISP_CC_MDSS_AHB_CLK:
		return dispcc_set_shared_rcg(base + MDSS_AHB_CMD_RCGR, SRC_XO, 1);
	case DISP_CC_MDSS_MDP_CLK:
	case DISP_CC_MDSS_MDP_LUT_CLK:
		if (users[DISP_CC_MDSS_MDP_CLK] || users[DISP_CC_MDSS_MDP_LUT_CLK])
			return 0;
		/* GPLL0 / 3 gives 200 MHz without reprogramming a shared PLL. */
		return dispcc_set_shared_rcg(base + MDSS_MDP_CMD_RCGR, SRC_GPLL0, 3);
	case DISP_CC_MDSS_DP_AUX_CLK:
		return dispcc_set_rcg(base + MDSS_DP_AUX_CMD_RCGR, SRC_XO, 1, 0, 0);
	case DISP_CC_MDSS_VSYNC_CLK:
		return dispcc_set_rcg(base + MDSS_VSYNC_CMD_RCGR, SRC_XO, 1, 0, 0);
	case DISP_CC_MDSS_ESC0_CLK:
		return dispcc_set_rcg(base + MDSS_ESC0_CMD_RCGR, SRC_XO, 1, 0, 0);
	case DISP_CC_MDSS_BYTE0_CLK:
		return dispcc_set_rcg(base + MDSS_BYTE0_CMD_RCGR, SRC_DSI_PHY, 1, 0, 0);
	case DISP_CC_MDSS_BYTE0_INTF_CLK:
		/* The v4.1 PHY requires byte_intf at half the byte rate. */
		clrsetbits_le32(base + MDSS_BYTE0_DIV, GENMASK(3, 0), 1);
		return 0;
	case DISP_CC_MDSS_PCLK0_CLK:
		return dispcc_set_rcg(base + MDSS_PCLK0_CMD_RCGR, SRC_DSI_PHY, 1, 0, 0);
	default:
		return 0;
	}
}

static int sc7280_dispcc_enable(struct clk *clk)
{
	struct sc7280_dispcc *cc = dev_get_priv(dev_get_parent(clk->dev));

	return dispcc_enable_branch(clk, cc->users, sc7280_configure_root);
}

static int sc7280_dispcc_disable(struct clk *clk)
{
	struct sc7280_dispcc *cc = dev_get_priv(dev_get_parent(clk->dev));

	return dispcc_disable_branch(clk, cc->users);
}

static int sc7280_dispcc_probe(struct udevice *dev)
{
	void __iomem *base = dev_read_addr_ptr(dev);
	struct clk gpll;
	int ret;

	if (!base)
		return -EINVAL;
	ret = clk_get_by_name(dev, "gcc_disp_gpll0_clk", &gpll);
	if (ret)
		return ret;
	ret = clk_enable(&gpll);
	if (ret)
		return ret;

	setbits_le32(base + DISP_CC_XO_CBCR, BIT(0));
	dispcc_init_gdsc(base + MDSS_GDSCR);

	return 0;
}

static const struct qcom_reset_map sc7280_resets[] = {
	[DISP_CC_MDSS_CORE_BCR] = { 0x1000 },
};

static const struct qcom_power_map sc7280_domains[] = {
	[DISP_CC_MDSS_CORE_GDSC] = { .reg = MDSS_GDSCR },
};

static const struct msm_clk_data sc7280_dispcc_data = {
	.clks = sc7280_gates,
	.num_clks = ARRAY_SIZE(sc7280_gates),
	.resets = sc7280_resets,
	.num_resets = ARRAY_SIZE(sc7280_resets),
	.power_domains = sc7280_domains,
	.num_power_domains = ARRAY_SIZE(sc7280_domains),
	.set_rate = sc7280_dispcc_set_rate,
	.enable = sc7280_dispcc_enable,
	.disable = sc7280_dispcc_disable,
};

static const struct udevice_id sc7280_dispcc_ids[] = {
	{ .compatible = "qcom,sc7280-dispcc", .data = (ulong)&sc7280_dispcc_data },
	{ }
};

U_BOOT_DRIVER(dispcc_sc7280) = {
	.name = "dispcc_sc7280",
	.id = UCLASS_NOP,
	.of_match = sc7280_dispcc_ids,
	.bind = qcom_cc_bind,
	.probe = sc7280_dispcc_probe,
	.priv_auto = sizeof(struct sc7280_dispcc),
};
