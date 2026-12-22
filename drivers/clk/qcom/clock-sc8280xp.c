// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clock driver for the Qualcomm SC8280XP global clock controller
 *
 * The clock, reset and power domain tables are derived from Linux
 * drivers/clk/qcom/gcc-sc8280xp.c:
 *
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022, Linaro Ltd.
 */

#include <clk-uclass.h>
#include <dm.h>
#include <linux/delay.h>
#include <errno.h>
#include <asm/io.h>
#include <linux/bug.h>
#include <linux/bitops.h>
#include <dt-bindings/clock/qcom,gcc-sc8280xp.h>

#include "clock-qcom.h"

#define GCC_APCS_GPLL_ENA_VOTE	0x52028
#define PLL_MODE_LOCK_DET	BIT(31)
#define PHY_MUX_MASK		GENMASK(1, 0)
#define RCG_CMD_UPDATE		BIT(0)
#define RCG_CFG_SRC_DIV_MASK	GENMASK(4, 0)
#define RCG_CFG_SRC_SEL_MASK	GENMASK(10, 8)

enum {
	PLL_GPLL0,
	PLL_GPLL2,
	PLL_GPLL4,
	PLL_GPLL7,
	PLL_GPLL8,
	PLL_GPLL9,
	PLL_NONE,
};

/* PLL_MODE register offset and bit in the APCS vote register */
static const struct {
	u32 mode_reg;
	u8 vote_bit;
} sc8280xp_plls[] = {
	[PLL_GPLL0] = { 0x0, 0 },
	[PLL_GPLL2] = { 0x2000, 2 },
	[PLL_GPLL4] = { 0x76000, 4 },
	[PLL_GPLL7] = { 0x1a000, 7 },
	[PLL_GPLL8] = { 0x1b000, 8 },
	[PLL_GPLL9] = { 0x1c000, 9 },
};

/* Like freq_tbl, plus the PLL which has to be running for the source */
struct sc8280xp_freq {
	uint freq;
	u16 src;
	u8 pre_div;
	u8 pll;
	u16 m;
	u16 n;
};

#define FP(f, s, h, m, n, p) { (f), (s) << 8, (2 * (h) - 1), (p), (m), (n) }

static const struct sc8280xp_freq ftbl_emac0_ptp_clk_src[] = {
	FP(75000000, 6, 4, 0, 0, PLL_GPLL0),
	FP(125000000, 2, 4, 0, 0, PLL_GPLL7),
	FP(230400000, 5, 3.5, 0, 0, PLL_GPLL4),
	{ }
};

static const struct sc8280xp_freq ftbl_emac0_rgmii_clk_src[] = {
	FP(50000000, 6, 6, 0, 0, PLL_GPLL0),
	FP(125000000, 2, 4, 0, 0, PLL_GPLL7),
	FP(250000000, 2, 2, 0, 0, PLL_GPLL7),
	{ }
};

static const struct sc8280xp_freq ftbl_emac0_rgmii_clk_src_1[] = {
	FP(50000000, 6, 6, 0, 0, PLL_GPLL0),
	FP(125000000, 2, 4, 0, 0, PLL_GPLL7),
	FP(250000000, 2, 2, 0, 0, PLL_GPLL7),
	{ }
};

static const struct sc8280xp_freq ftbl_gp1_clk_src[] = {
	FP(50000000, 6, 6, 0, 0, PLL_GPLL0),
	FP(100000000, 1, 6, 0, 0, PLL_GPLL0),
	FP(200000000, 1, 3, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_pcie_0_aux_clk_src[] = {
	FP(9600000, 0, 2, 0, 0, PLL_NONE),
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	{ }
};

static const struct sc8280xp_freq ftbl_pcie_0_phy_rchng_clk_src[] = {
	FP(100000000, 6, 3, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_pcie_1_aux_clk_src[] = {
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	{ }
};

static const struct sc8280xp_freq ftbl_pcie_1_aux_clk_src_1[] = {
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	{ }
};

static const struct sc8280xp_freq ftbl_pdm2_clk_src[] = {
	FP(60000000, 6, 5, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_qupv3_wrap0_s0_clk_src[] = {
	FP(7372800, 6, 1, 384, 15625, PLL_GPLL0),
	FP(14745600, 6, 1, 768, 15625, PLL_GPLL0),
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	FP(29491200, 6, 1, 1536, 15625, PLL_GPLL0),
	FP(32000000, 6, 1, 8, 75, PLL_GPLL0),
	FP(48000000, 6, 1, 4, 25, PLL_GPLL0),
	FP(64000000, 6, 1, 16, 75, PLL_GPLL0),
	FP(75000000, 6, 4, 0, 0, PLL_GPLL0),
	FP(80000000, 6, 1, 4, 15, PLL_GPLL0),
	FP(96000000, 6, 1, 8, 25, PLL_GPLL0),
	FP(100000000, 1, 6, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_qupv3_wrap0_s6_clk_src[] = {
	FP(7372800, 6, 1, 384, 15625, PLL_GPLL0),
	FP(14745600, 6, 1, 768, 15625, PLL_GPLL0),
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	FP(29491200, 6, 1, 1536, 15625, PLL_GPLL0),
	FP(32000000, 6, 1, 8, 75, PLL_GPLL0),
	FP(48000000, 6, 1, 4, 25, PLL_GPLL0),
	FP(64000000, 6, 1, 16, 75, PLL_GPLL0),
	FP(75000000, 6, 4, 0, 0, PLL_GPLL0),
	FP(80000000, 6, 1, 4, 15, PLL_GPLL0),
	FP(96000000, 6, 1, 8, 25, PLL_GPLL0),
	FP(120000000, 1, 5, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_sdcc2_apps_clk_src[] = {
	FP(400000, 0, 12, 1, 4, PLL_NONE),
	FP(25000000, 6, 12, 0, 0, PLL_GPLL0),
	FP(50000000, 6, 6, 0, 0, PLL_GPLL0),
	FP(100000000, 6, 3, 0, 0, PLL_GPLL0),
	FP(202000000, 2, 4, 0, 0, PLL_GPLL9),
	{ }
};

static const struct sc8280xp_freq ftbl_sdcc4_apps_clk_src[] = {
	FP(400000, 0, 12, 1, 4, PLL_NONE),
	FP(25000000, 6, 12, 0, 0, PLL_GPLL0),
	FP(100000000, 6, 3, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_ufs_card_axi_clk_src[] = {
	FP(25000000, 6, 12, 0, 0, PLL_GPLL0),
	FP(75000000, 6, 4, 0, 0, PLL_GPLL0),
	FP(150000000, 1, 4, 0, 0, PLL_GPLL0),
	FP(300000000, 1, 2, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_ufs_card_ice_core_clk_src[] = {
	FP(75000000, 6, 4, 0, 0, PLL_GPLL0),
	FP(150000000, 1, 4, 0, 0, PLL_GPLL0),
	FP(300000000, 1, 2, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_pcie_0_aux_clk_src_1[] = {
	FP(9600000, 0, 2, 0, 0, PLL_NONE),
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	{ }
};

static const struct sc8280xp_freq ftbl_usb30_mp_master_clk_src[] = {
	FP(66666667, 6, 4.5, 0, 0, PLL_GPLL0),
	FP(133333333, 1, 4.5, 0, 0, PLL_GPLL0),
	FP(200000000, 1, 3, 0, 0, PLL_GPLL0),
	FP(240000000, 1, 2.5, 0, 0, PLL_GPLL0),
	{ }
};

static const struct sc8280xp_freq ftbl_pcie_1_aux_clk_src_2[] = {
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	{ }
};

static const struct sc8280xp_freq ftbl_usb4_1_master_clk_src[] = {
	FP(175000000, 2, 4, 0, 0, PLL_GPLL8),
	FP(350000000, 2, 2, 0, 0, PLL_GPLL8),
	{ }
};

static const struct sc8280xp_freq ftbl_usb4_1_phy_pcie_pipe_clk_src[] = {
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	FP(125000000, 2, 4, 0, 0, PLL_GPLL7),
	FP(250000000, 2, 2, 0, 0, PLL_GPLL7),
	{ }
};

static const struct sc8280xp_freq ftbl_usb4_1_tmu_clk_src[] = {
	FP(19200000, 0, 1, 0, 0, PLL_NONE),
	FP(250000000, 2, 4, 0, 0, PLL_GPLL2),
	{ }
};

static const struct sc8280xp_rcg {
	u32 cmd_rcgr;
	u8 mnd_width;
	const struct sc8280xp_freq *freqs;
} sc8280xp_rcgs[] = {
	/*  0 gcc_emac0_ptp_clk_src */ { 0xaa020, 0, ftbl_emac0_ptp_clk_src },
	/*  1 gcc_emac0_rgmii_clk_src */ { 0xaa040, 8, ftbl_emac0_rgmii_clk_src },
	/*  2 gcc_emac1_ptp_clk_src */ { 0xba020, 0, ftbl_emac0_ptp_clk_src },
	/*  3 gcc_emac1_rgmii_clk_src */ { 0xba040, 8, ftbl_emac0_rgmii_clk_src_1 },
	/*  4 gcc_gp1_clk_src */ { 0x64004, 16, ftbl_gp1_clk_src },
	/*  5 gcc_gp2_clk_src */ { 0x65004, 16, ftbl_gp1_clk_src },
	/*  6 gcc_gp3_clk_src */ { 0x66004, 16, ftbl_gp1_clk_src },
	/*  7 gcc_gp4_clk_src */ { 0xc2004, 16, ftbl_gp1_clk_src },
	/*  8 gcc_gp5_clk_src */ { 0xc3004, 16, ftbl_gp1_clk_src },
	/*  9 gcc_pcie_0_aux_clk_src */ { 0xa4054, 16, ftbl_pcie_0_aux_clk_src },
	/* 10 gcc_pcie_0_phy_rchng_clk_src */ { 0xa403c, 0, ftbl_pcie_0_phy_rchng_clk_src },
	/* 11 gcc_pcie_1_aux_clk_src */ { 0x8d054, 16, ftbl_pcie_1_aux_clk_src },
	/* 12 gcc_pcie_1_phy_rchng_clk_src */ { 0x8d03c, 0, ftbl_pcie_0_phy_rchng_clk_src },
	/* 13 gcc_pcie_2a_aux_clk_src */ { 0x9d064, 16, ftbl_pcie_1_aux_clk_src },
	/* 14 gcc_pcie_2a_phy_rchng_clk_src */ { 0x9d044, 0, ftbl_pcie_0_phy_rchng_clk_src },
	/* 15 gcc_pcie_2b_aux_clk_src */ { 0x9e064, 16, ftbl_pcie_1_aux_clk_src },
	/* 16 gcc_pcie_2b_phy_rchng_clk_src */ { 0x9e044, 0, ftbl_pcie_0_phy_rchng_clk_src },
	/* 17 gcc_pcie_3a_aux_clk_src */ { 0xa0064, 16, ftbl_pcie_1_aux_clk_src },
	/* 18 gcc_pcie_3a_phy_rchng_clk_src */ { 0xa0044, 0, ftbl_pcie_0_phy_rchng_clk_src },
	/* 19 gcc_pcie_3b_aux_clk_src */ { 0xa2064, 16, ftbl_pcie_1_aux_clk_src },
	/* 20 gcc_pcie_3b_phy_rchng_clk_src */ { 0xa2044, 0, ftbl_pcie_0_phy_rchng_clk_src },
	/* 21 gcc_pcie_4_aux_clk_src */ { 0x6b064, 16, ftbl_pcie_0_aux_clk_src },
	/* 22 gcc_pcie_4_phy_rchng_clk_src */ { 0x6b044, 0, ftbl_pcie_0_phy_rchng_clk_src },
	/* 23 gcc_pcie_rscc_xo_clk_src */ { 0xae00c, 0, ftbl_pcie_1_aux_clk_src_1 },
	/* 24 gcc_pdm2_clk_src */ { 0x33010, 0, ftbl_pdm2_clk_src },
	/* 25 gcc_qupv3_wrap0_s0_clk_src */ { 0x17148, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 26 gcc_qupv3_wrap0_s1_clk_src */ { 0x17278, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 27 gcc_qupv3_wrap0_s2_clk_src */ { 0x173a8, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 28 gcc_qupv3_wrap0_s3_clk_src */ { 0x174d8, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 29 gcc_qupv3_wrap0_s4_clk_src */ { 0x17608, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 30 gcc_qupv3_wrap0_s5_clk_src */ { 0x17738, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 31 gcc_qupv3_wrap0_s6_clk_src */ { 0x17868, 16, ftbl_qupv3_wrap0_s6_clk_src },
	/* 32 gcc_qupv3_wrap0_s7_clk_src */ { 0x17998, 16, ftbl_qupv3_wrap0_s6_clk_src },
	/* 33 gcc_qupv3_wrap1_s0_clk_src */ { 0x18148, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 34 gcc_qupv3_wrap1_s1_clk_src */ { 0x18278, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 35 gcc_qupv3_wrap1_s2_clk_src */ { 0x183a8, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 36 gcc_qupv3_wrap1_s3_clk_src */ { 0x184d8, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 37 gcc_qupv3_wrap1_s4_clk_src */ { 0x18608, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 38 gcc_qupv3_wrap1_s5_clk_src */ { 0x18738, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 39 gcc_qupv3_wrap1_s6_clk_src */ { 0x18868, 16, ftbl_qupv3_wrap0_s6_clk_src },
	/* 40 gcc_qupv3_wrap1_s7_clk_src */ { 0x18998, 16, ftbl_qupv3_wrap0_s6_clk_src },
	/* 41 gcc_qupv3_wrap2_s0_clk_src */ { 0x1e148, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 42 gcc_qupv3_wrap2_s1_clk_src */ { 0x1e278, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 43 gcc_qupv3_wrap2_s2_clk_src */ { 0x1e3a8, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 44 gcc_qupv3_wrap2_s3_clk_src */ { 0x1e4d8, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 45 gcc_qupv3_wrap2_s4_clk_src */ { 0x1e608, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 46 gcc_qupv3_wrap2_s5_clk_src */ { 0x1e738, 16, ftbl_qupv3_wrap0_s0_clk_src },
	/* 47 gcc_qupv3_wrap2_s6_clk_src */ { 0x1e868, 16, ftbl_qupv3_wrap0_s6_clk_src },
	/* 48 gcc_qupv3_wrap2_s7_clk_src */ { 0x1e998, 16, ftbl_qupv3_wrap0_s6_clk_src },
	/* 49 gcc_sdcc2_apps_clk_src */ { 0x1400c, 8, ftbl_sdcc2_apps_clk_src },
	/* 50 gcc_sdcc4_apps_clk_src */ { 0x1600c, 8, ftbl_sdcc4_apps_clk_src },
	/* 51 gcc_ufs_card_axi_clk_src */ { 0x75024, 8, ftbl_ufs_card_axi_clk_src },
	/* 52 gcc_ufs_card_ice_core_clk_src */ { 0x7506c, 0, ftbl_ufs_card_ice_core_clk_src },
	/* 53 gcc_ufs_card_phy_aux_clk_src */ { 0x750a0, 0, ftbl_pcie_1_aux_clk_src_1 },
	/* 54 gcc_ufs_card_unipro_core_clk_src */ { 0x75084, 0, ftbl_ufs_card_ice_core_clk_src },
	/* 55 gcc_ufs_phy_axi_clk_src */ { 0x77024, 8, ftbl_ufs_card_axi_clk_src },
	/* 56 gcc_ufs_phy_ice_core_clk_src */ { 0x7706c, 0, ftbl_ufs_card_ice_core_clk_src },
	/* 57 gcc_ufs_phy_phy_aux_clk_src */ { 0x770a0, 0, ftbl_pcie_0_aux_clk_src_1 },
	/* 58 gcc_ufs_phy_unipro_core_clk_src */ { 0x77084, 0, ftbl_ufs_card_ice_core_clk_src },
	/* 59 gcc_usb30_mp_master_clk_src */ { 0xab020, 8, ftbl_usb30_mp_master_clk_src },
	/* 60 gcc_usb30_mp_mock_utmi_clk_src */ { 0xab038, 0, ftbl_pcie_1_aux_clk_src_2 },
	/* 61 gcc_usb30_prim_master_clk_src */ { 0xf020, 8, ftbl_usb30_mp_master_clk_src },
	/* 62 gcc_usb30_prim_mock_utmi_clk_src */ { 0xf038, 0, ftbl_pcie_1_aux_clk_src_2 },
	/* 63 gcc_usb30_sec_master_clk_src */ { 0x10020, 8, ftbl_usb30_mp_master_clk_src },
	/* 64 gcc_usb30_sec_mock_utmi_clk_src */ { 0x10038, 0, ftbl_pcie_1_aux_clk_src_2 },
	/* 65 gcc_usb3_mp_phy_aux_clk_src */ { 0xab06c, 0, ftbl_pcie_1_aux_clk_src },
	/* 66 gcc_usb3_prim_phy_aux_clk_src */ { 0xf068, 0, ftbl_pcie_1_aux_clk_src },
	/* 67 gcc_usb3_sec_phy_aux_clk_src */ { 0x10068, 0, ftbl_pcie_1_aux_clk_src },
	/* 68 gcc_usb4_1_master_clk_src */ { 0xb8018, 8, ftbl_usb4_1_master_clk_src },
	/* 69 gcc_usb4_1_phy_pcie_pipe_clk_src */ { 0xb80c4, 0, ftbl_usb4_1_phy_pcie_pipe_clk_src },
	/* 70 gcc_usb4_1_sb_if_clk_src */ { 0xb8070, 0, ftbl_pcie_1_aux_clk_src },
	/* 71 gcc_usb4_1_tmu_clk_src */ { 0xb8054, 0, ftbl_usb4_1_tmu_clk_src },
	/* 72 gcc_usb4_master_clk_src */ { 0x2a018, 8, ftbl_usb4_1_master_clk_src },
	/* 73 gcc_usb4_phy_pcie_pipe_clk_src */ { 0x2a0c4, 0, ftbl_usb4_1_phy_pcie_pipe_clk_src },
	/* 74 gcc_usb4_sb_if_clk_src */ { 0x2a070, 0, ftbl_pcie_1_aux_clk_src },
	/* 75 gcc_usb4_tmu_clk_src */ { 0x2a054, 0, ftbl_usb4_1_tmu_clk_src },
};

/* Clock ID (branch or source) -> index into sc8280xp_rcgs */
static const struct {
	u16 id;
	u8 rcg;
} sc8280xp_clk_rcg[] = {
	{ GCC_AGGRE_UFS_CARD_AXI_CLK, 51 },
	{ GCC_AGGRE_UFS_CARD_AXI_HW_CTL_CLK, 51 },
	{ GCC_AGGRE_UFS_PHY_AXI_CLK, 55 },
	{ GCC_AGGRE_UFS_PHY_AXI_HW_CTL_CLK, 55 },
	{ GCC_AGGRE_USB3_MP_AXI_CLK, 59 },
	{ GCC_AGGRE_USB3_PRIM_AXI_CLK, 61 },
	{ GCC_AGGRE_USB3_SEC_AXI_CLK, 63 },
	{ GCC_AGGRE_USB4_1_AXI_CLK, 68 },
	{ GCC_AGGRE_USB4_AXI_CLK, 72 },
	{ GCC_CFG_NOC_USB3_MP_AXI_CLK, 59 },
	{ GCC_CFG_NOC_USB3_PRIM_AXI_CLK, 61 },
	{ GCC_CFG_NOC_USB3_SEC_AXI_CLK, 63 },
	{ GCC_EMAC0_PTP_CLK, 0 },
	{ GCC_EMAC0_PTP_CLK_SRC, 0 },
	{ GCC_EMAC0_RGMII_CLK, 1 },
	{ GCC_EMAC0_RGMII_CLK_SRC, 1 },
	{ GCC_EMAC1_PTP_CLK, 2 },
	{ GCC_EMAC1_PTP_CLK_SRC, 2 },
	{ GCC_EMAC1_RGMII_CLK, 3 },
	{ GCC_EMAC1_RGMII_CLK_SRC, 3 },
	{ GCC_GP1_CLK, 4 },
	{ GCC_GP1_CLK_SRC, 4 },
	{ GCC_GP2_CLK, 5 },
	{ GCC_GP2_CLK_SRC, 5 },
	{ GCC_GP3_CLK, 6 },
	{ GCC_GP3_CLK_SRC, 6 },
	{ GCC_GP4_CLK, 7 },
	{ GCC_GP4_CLK_SRC, 7 },
	{ GCC_GP5_CLK, 8 },
	{ GCC_GP5_CLK_SRC, 8 },
	{ GCC_PCIE0_PHY_RCHNG_CLK, 10 },
	{ GCC_PCIE1_PHY_RCHNG_CLK, 12 },
	{ GCC_PCIE2A_PHY_RCHNG_CLK, 14 },
	{ GCC_PCIE2B_PHY_RCHNG_CLK, 16 },
	{ GCC_PCIE3A_PHY_RCHNG_CLK, 18 },
	{ GCC_PCIE3B_PHY_RCHNG_CLK, 20 },
	{ GCC_PCIE4_PHY_RCHNG_CLK, 22 },
	{ GCC_PCIE_0_AUX_CLK, 9 },
	{ GCC_PCIE_0_AUX_CLK_SRC, 9 },
	{ GCC_PCIE_0_PHY_RCHNG_CLK_SRC, 10 },
	{ GCC_PCIE_1_AUX_CLK, 11 },
	{ GCC_PCIE_1_AUX_CLK_SRC, 11 },
	{ GCC_PCIE_1_PHY_RCHNG_CLK_SRC, 12 },
	{ GCC_PCIE_2A_AUX_CLK, 13 },
	{ GCC_PCIE_2A_AUX_CLK_SRC, 13 },
	{ GCC_PCIE_2A_PHY_RCHNG_CLK_SRC, 14 },
	{ GCC_PCIE_2B_AUX_CLK, 15 },
	{ GCC_PCIE_2B_AUX_CLK_SRC, 15 },
	{ GCC_PCIE_2B_PHY_RCHNG_CLK_SRC, 16 },
	{ GCC_PCIE_3A_AUX_CLK, 17 },
	{ GCC_PCIE_3A_AUX_CLK_SRC, 17 },
	{ GCC_PCIE_3A_PHY_RCHNG_CLK_SRC, 18 },
	{ GCC_PCIE_3B_AUX_CLK, 19 },
	{ GCC_PCIE_3B_AUX_CLK_SRC, 19 },
	{ GCC_PCIE_3B_PHY_RCHNG_CLK_SRC, 20 },
	{ GCC_PCIE_4_AUX_CLK, 21 },
	{ GCC_PCIE_4_AUX_CLK_SRC, 21 },
	{ GCC_PCIE_4_PHY_RCHNG_CLK_SRC, 22 },
	{ GCC_PCIE_RSCC_XO_CLK, 23 },
	{ GCC_PCIE_RSCC_XO_CLK_SRC, 23 },
	{ GCC_PDM2_CLK, 24 },
	{ GCC_PDM2_CLK_SRC, 24 },
	{ GCC_QUPV3_WRAP0_QSPI0_CLK, 29 },
	{ GCC_QUPV3_WRAP0_S0_CLK, 25 },
	{ GCC_QUPV3_WRAP0_S0_CLK_SRC, 25 },
	{ GCC_QUPV3_WRAP0_S1_CLK, 26 },
	{ GCC_QUPV3_WRAP0_S1_CLK_SRC, 26 },
	{ GCC_QUPV3_WRAP0_S2_CLK, 27 },
	{ GCC_QUPV3_WRAP0_S2_CLK_SRC, 27 },
	{ GCC_QUPV3_WRAP0_S3_CLK, 28 },
	{ GCC_QUPV3_WRAP0_S3_CLK_SRC, 28 },
	{ GCC_QUPV3_WRAP0_S4_CLK, 29 },
	{ GCC_QUPV3_WRAP0_S4_CLK_SRC, 29 },
	{ GCC_QUPV3_WRAP0_S4_DIV_CLK_SRC, 29 },
	{ GCC_QUPV3_WRAP0_S5_CLK, 30 },
	{ GCC_QUPV3_WRAP0_S5_CLK_SRC, 30 },
	{ GCC_QUPV3_WRAP0_S6_CLK, 31 },
	{ GCC_QUPV3_WRAP0_S6_CLK_SRC, 31 },
	{ GCC_QUPV3_WRAP0_S7_CLK, 32 },
	{ GCC_QUPV3_WRAP0_S7_CLK_SRC, 32 },
	{ GCC_QUPV3_WRAP1_QSPI0_CLK, 37 },
	{ GCC_QUPV3_WRAP1_S0_CLK, 33 },
	{ GCC_QUPV3_WRAP1_S0_CLK_SRC, 33 },
	{ GCC_QUPV3_WRAP1_S1_CLK, 34 },
	{ GCC_QUPV3_WRAP1_S1_CLK_SRC, 34 },
	{ GCC_QUPV3_WRAP1_S2_CLK, 35 },
	{ GCC_QUPV3_WRAP1_S2_CLK_SRC, 35 },
	{ GCC_QUPV3_WRAP1_S3_CLK, 36 },
	{ GCC_QUPV3_WRAP1_S3_CLK_SRC, 36 },
	{ GCC_QUPV3_WRAP1_S4_CLK, 37 },
	{ GCC_QUPV3_WRAP1_S4_CLK_SRC, 37 },
	{ GCC_QUPV3_WRAP1_S4_DIV_CLK_SRC, 37 },
	{ GCC_QUPV3_WRAP1_S5_CLK, 38 },
	{ GCC_QUPV3_WRAP1_S5_CLK_SRC, 38 },
	{ GCC_QUPV3_WRAP1_S6_CLK, 39 },
	{ GCC_QUPV3_WRAP1_S6_CLK_SRC, 39 },
	{ GCC_QUPV3_WRAP1_S7_CLK, 40 },
	{ GCC_QUPV3_WRAP1_S7_CLK_SRC, 40 },
	{ GCC_QUPV3_WRAP2_QSPI0_CLK, 45 },
	{ GCC_QUPV3_WRAP2_S0_CLK, 41 },
	{ GCC_QUPV3_WRAP2_S0_CLK_SRC, 41 },
	{ GCC_QUPV3_WRAP2_S1_CLK, 42 },
	{ GCC_QUPV3_WRAP2_S1_CLK_SRC, 42 },
	{ GCC_QUPV3_WRAP2_S2_CLK, 43 },
	{ GCC_QUPV3_WRAP2_S2_CLK_SRC, 43 },
	{ GCC_QUPV3_WRAP2_S3_CLK, 44 },
	{ GCC_QUPV3_WRAP2_S3_CLK_SRC, 44 },
	{ GCC_QUPV3_WRAP2_S4_CLK, 45 },
	{ GCC_QUPV3_WRAP2_S4_CLK_SRC, 45 },
	{ GCC_QUPV3_WRAP2_S4_DIV_CLK_SRC, 45 },
	{ GCC_QUPV3_WRAP2_S5_CLK, 46 },
	{ GCC_QUPV3_WRAP2_S5_CLK_SRC, 46 },
	{ GCC_QUPV3_WRAP2_S6_CLK, 47 },
	{ GCC_QUPV3_WRAP2_S6_CLK_SRC, 47 },
	{ GCC_QUPV3_WRAP2_S7_CLK, 48 },
	{ GCC_QUPV3_WRAP2_S7_CLK_SRC, 48 },
	{ GCC_SDCC2_APPS_CLK, 49 },
	{ GCC_SDCC2_APPS_CLK_SRC, 49 },
	{ GCC_SDCC4_APPS_CLK, 50 },
	{ GCC_SDCC4_APPS_CLK_SRC, 50 },
	{ GCC_UFS_CARD_AXI_CLK, 51 },
	{ GCC_UFS_CARD_AXI_CLK_SRC, 51 },
	{ GCC_UFS_CARD_AXI_HW_CTL_CLK, 51 },
	{ GCC_UFS_CARD_ICE_CORE_CLK, 52 },
	{ GCC_UFS_CARD_ICE_CORE_CLK_SRC, 52 },
	{ GCC_UFS_CARD_ICE_CORE_HW_CTL_CLK, 52 },
	{ GCC_UFS_CARD_PHY_AUX_CLK, 53 },
	{ GCC_UFS_CARD_PHY_AUX_CLK_SRC, 53 },
	{ GCC_UFS_CARD_PHY_AUX_HW_CTL_CLK, 53 },
	{ GCC_UFS_CARD_UNIPRO_CORE_CLK, 54 },
	{ GCC_UFS_CARD_UNIPRO_CORE_CLK_SRC, 54 },
	{ GCC_UFS_CARD_UNIPRO_CORE_HW_CTL_CLK, 54 },
	{ GCC_UFS_PHY_AXI_CLK, 55 },
	{ GCC_UFS_PHY_AXI_CLK_SRC, 55 },
	{ GCC_UFS_PHY_AXI_HW_CTL_CLK, 55 },
	{ GCC_UFS_PHY_ICE_CORE_CLK, 56 },
	{ GCC_UFS_PHY_ICE_CORE_CLK_SRC, 56 },
	{ GCC_UFS_PHY_ICE_CORE_HW_CTL_CLK, 56 },
	{ GCC_UFS_PHY_PHY_AUX_CLK, 57 },
	{ GCC_UFS_PHY_PHY_AUX_CLK_SRC, 57 },
	{ GCC_UFS_PHY_PHY_AUX_HW_CTL_CLK, 57 },
	{ GCC_UFS_PHY_UNIPRO_CORE_CLK, 58 },
	{ GCC_UFS_PHY_UNIPRO_CORE_CLK_SRC, 58 },
	{ GCC_UFS_PHY_UNIPRO_CORE_HW_CTL_CLK, 58 },
	{ GCC_USB30_MP_MASTER_CLK, 59 },
	{ GCC_USB30_MP_MASTER_CLK_SRC, 59 },
	{ GCC_USB30_MP_MOCK_UTMI_CLK, 60 },
	{ GCC_USB30_MP_MOCK_UTMI_CLK_SRC, 60 },
	{ GCC_USB30_MP_MOCK_UTMI_POSTDIV_CLK_SRC, 60 },
	{ GCC_USB30_PRIM_MASTER_CLK, 61 },
	{ GCC_USB30_PRIM_MASTER_CLK_SRC, 61 },
	{ GCC_USB30_PRIM_MOCK_UTMI_CLK, 62 },
	{ GCC_USB30_PRIM_MOCK_UTMI_CLK_SRC, 62 },
	{ GCC_USB30_PRIM_MOCK_UTMI_POSTDIV_CLK_SRC, 62 },
	{ GCC_USB30_SEC_MASTER_CLK, 63 },
	{ GCC_USB30_SEC_MASTER_CLK_SRC, 63 },
	{ GCC_USB30_SEC_MOCK_UTMI_CLK, 64 },
	{ GCC_USB30_SEC_MOCK_UTMI_CLK_SRC, 64 },
	{ GCC_USB30_SEC_MOCK_UTMI_POSTDIV_CLK_SRC, 64 },
	{ GCC_USB3_MP_PHY_AUX_CLK, 65 },
	{ GCC_USB3_MP_PHY_AUX_CLK_SRC, 65 },
	{ GCC_USB3_MP_PHY_COM_AUX_CLK, 65 },
	{ GCC_USB3_PRIM_PHY_AUX_CLK, 66 },
	{ GCC_USB3_PRIM_PHY_AUX_CLK_SRC, 66 },
	{ GCC_USB3_PRIM_PHY_COM_AUX_CLK, 66 },
	{ GCC_USB3_SEC_PHY_AUX_CLK, 67 },
	{ GCC_USB3_SEC_PHY_AUX_CLK_SRC, 67 },
	{ GCC_USB3_SEC_PHY_COM_AUX_CLK, 67 },
	{ GCC_USB4_1_MASTER_CLK, 68 },
	{ GCC_USB4_1_MASTER_CLK_SRC, 68 },
	{ GCC_USB4_1_PHY_PCIE_PIPE_CLK_SRC, 69 },
	{ GCC_USB4_1_SB_IF_CLK, 70 },
	{ GCC_USB4_1_SB_IF_CLK_SRC, 70 },
	{ GCC_USB4_1_TMU_CLK, 71 },
	{ GCC_USB4_1_TMU_CLK_SRC, 71 },
	{ GCC_USB4_MASTER_CLK, 72 },
	{ GCC_USB4_MASTER_CLK_SRC, 72 },
	{ GCC_USB4_PHY_PCIE_PIPE_CLK_SRC, 73 },
	{ GCC_USB4_SB_IF_CLK, 74 },
	{ GCC_USB4_SB_IF_CLK_SRC, 74 },
	{ GCC_USB4_TMU_CLK, 75 },
	{ GCC_USB4_TMU_CLK_SRC, 75 },
};

/* Branch clocks sourced from a PHY through one or two muxes */
static const struct {
	u16 id;
	u32 mux[2];
} sc8280xp_phy_muxes[] = {
	{ GCC_PCIE_2A_PIPE_CLK, { 0x9d05c, 0 } },
	{ GCC_PCIE_2A_PIPEDIV2_CLK, { 0x9d05c, 0 } },
	{ GCC_PCIE_2B_PIPE_CLK, { 0x9e05c, 0 } },
	{ GCC_PCIE_2B_PIPEDIV2_CLK, { 0x9e05c, 0 } },
	{ GCC_PCIE_3A_PIPE_CLK, { 0xa005c, 0 } },
	{ GCC_PCIE_3A_PIPEDIV2_CLK, { 0xa005c, 0 } },
	{ GCC_PCIE_3B_PIPE_CLK, { 0xa205c, 0 } },
	{ GCC_PCIE_3B_PIPEDIV2_CLK, { 0xa205c, 0 } },
	{ GCC_PCIE_4_PIPE_CLK, { 0x6b05c, 0 } },
	{ GCC_PCIE_4_PIPEDIV2_CLK, { 0x6b05c, 0 } },
	{ GCC_UFS_CARD_RX_SYMBOL_0_CLK, { 0x75058, 0 } },
	{ GCC_UFS_CARD_RX_SYMBOL_1_CLK, { 0x750c8, 0 } },
	{ GCC_UFS_CARD_TX_SYMBOL_0_CLK, { 0x75048, 0 } },
	{ GCC_UFS_PHY_RX_SYMBOL_0_CLK, { 0x77058, 0 } },
	{ GCC_UFS_PHY_RX_SYMBOL_1_CLK, { 0x770c8, 0 } },
	{ GCC_UFS_PHY_TX_SYMBOL_0_CLK, { 0x77048, 0 } },
	{ GCC_USB3_MP_PHY_PIPE_0_CLK, { 0xab060, 0 } },
	{ GCC_USB3_MP_PHY_PIPE_1_CLK, { 0xab068, 0 } },
	{ GCC_USB3_PRIM_PHY_PIPE_CLK, { 0xf064, 0xf060 } },
	{ GCC_USB3_SEC_PHY_PIPE_CLK, { 0x10064, 0x10060 } },
};

static int sc8280xp_pll_enable(struct msm_clk_priv *priv, unsigned int pll)
{
	phys_addr_t mode = priv->base + sc8280xp_plls[pll].mode_reg;
	int i;

	if (readl(mode) & PLL_MODE_LOCK_DET)
		return 0;

	setbits_le32(priv->base + GCC_APCS_GPLL_ENA_VOTE,
		     BIT(sc8280xp_plls[pll].vote_bit));

	for (i = 0; i < 1000; i++) {
		if (readl(mode) & PLL_MODE_LOCK_DET)
			return 0;
		udelay(10);
	}

	log_err("gcc: GPLL @ %#x failed to lock\n", sc8280xp_plls[pll].mode_reg);

	return -ETIMEDOUT;
}

/*
 * RCGs without an MND counter only have the CMD and CFG registers, so the
 * common clk_rcg_set_rate_mnd() can't be used. @div is the register encoding
 * (2 * divider - 1) which allows half-integer dividers.
 */
static void sc8280xp_rcg_set_hid(struct msm_clk_priv *priv, u32 cmd_rcgr,
				 u32 div, u32 src)
{
	phys_addr_t cmd = priv->base + cmd_rcgr;
	int i;

	clrsetbits_le32(cmd + RCG_CFG_REG, RCG_CFG_SRC_SEL_MASK | RCG_CFG_SRC_DIV_MASK,
			src | div);
	setbits_le32(cmd, RCG_CMD_UPDATE);

	for (i = 0; i < 1000; i++) {
		if (!(readl(cmd) & RCG_CMD_UPDATE))
			return;
		udelay(10);
	}

	log_err("gcc: RCG @ %#x failed to update\n", cmd_rcgr);
}

static ulong sc8280xp_set_rate(struct clk *clk, ulong rate)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	const struct sc8280xp_freq *f;
	const struct sc8280xp_rcg *rcg = NULL;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(sc8280xp_clk_rcg); i++) {
		if (sc8280xp_clk_rcg[i].id == clk->id) {
			rcg = &sc8280xp_rcgs[sc8280xp_clk_rcg[i].rcg];
			break;
		}
	}

	/* Not rate configurable (or fed by a PHY): nothing to do */
	if (!rcg)
		return 0;

	/* Lowest table entry satisfying the request, else the fastest one */
	for (f = rcg->freqs; f->freq; f++)
		if (rate <= f->freq)
			break;
	if (!f->freq)
		f--;

	if (f->pll != PLL_NONE) {
		ret = sc8280xp_pll_enable(priv, f->pll);
		if (ret)
			return 0;
	}

	if (rcg->mnd_width)
		clk_rcg_set_rate_mnd(priv->base, rcg->cmd_rcgr, f->pre_div,
				     f->m, f->n, f->src, rcg->mnd_width);
	else
		sc8280xp_rcg_set_hid(priv, rcg->cmd_rcgr, f->pre_div, f->src);

	return f->freq;
}

/*
 * Only the UFS reference clock gates report a rate: the UFS core needs it to
 * program bRefClkFreq on the device. The pads are driven from the 38.4 MHz
 * crystal divided by two, the same 19.2 MHz the vendor firmware programs.
 */
static ulong sc8280xp_get_rate(struct clk *clk)
{
	switch (clk->id) {
	case GCC_UFS_REF_CLKREF_CLK:
	case GCC_UFS_CARD_CLKREF_CLK:
	case GCC_UFS_1_CARD_CLKREF_CLK:
		return 19200000;
	default:
		return -ENOSYS;
	}
}

static const struct gate_clk sc8280xp_clks[] = {
	GATE_CLK(GCC_AGGRE_NOC_PCIE0_TUNNEL_AXI_CLK, 0x52018, BIT(14)),
	GATE_CLK(GCC_AGGRE_NOC_PCIE1_TUNNEL_AXI_CLK, 0x52018, BIT(21)),
	GATE_CLK(GCC_AGGRE_NOC_PCIE_4_AXI_CLK, 0x52000, BIT(12)),
	GATE_CLK(GCC_AGGRE_NOC_PCIE_SOUTH_SF_AXI_CLK, 0x52018, BIT(13)),
	GATE_CLK(GCC_AGGRE_UFS_CARD_AXI_CLK, 0x750cc, BIT(0)),
	GATE_CLK(GCC_AGGRE_UFS_CARD_AXI_HW_CTL_CLK, 0x750cc, BIT(1)),
	GATE_CLK(GCC_AGGRE_UFS_PHY_AXI_CLK, 0x770cc, BIT(0)),
	GATE_CLK(GCC_AGGRE_UFS_PHY_AXI_HW_CTL_CLK, 0x770cc, BIT(1)),
	GATE_CLK(GCC_AGGRE_USB3_MP_AXI_CLK, 0xab084, BIT(0)),
	GATE_CLK(GCC_AGGRE_USB3_PRIM_AXI_CLK, 0xf080, BIT(0)),
	GATE_CLK(GCC_AGGRE_USB3_SEC_AXI_CLK, 0x10080, BIT(0)),
	GATE_CLK(GCC_AGGRE_USB4_1_AXI_CLK, 0xb80e4, BIT(0)),
	GATE_CLK(GCC_AGGRE_USB4_AXI_CLK, 0x2a0e4, BIT(0)),
	GATE_CLK(GCC_AGGRE_USB_NOC_AXI_CLK, 0x5d024, BIT(0)),
	GATE_CLK(GCC_AGGRE_USB_NOC_NORTH_AXI_CLK, 0x5d020, BIT(0)),
	GATE_CLK(GCC_AGGRE_USB_NOC_SOUTH_AXI_CLK, 0x5d01c, BIT(0)),
	GATE_CLK(GCC_AHB2PHY0_CLK, 0x6a004, BIT(0)),
	GATE_CLK(GCC_AHB2PHY2_CLK, 0x6a008, BIT(0)),
	GATE_CLK(GCC_BOOT_ROM_AHB_CLK, 0x52000, BIT(10)),
	GATE_CLK(GCC_CAMERA_HF_AXI_CLK, 0x26010, BIT(0)),
	GATE_CLK(GCC_CAMERA_SF_AXI_CLK, 0x26014, BIT(0)),
	GATE_CLK(GCC_CAMERA_THROTTLE_NRT_AXI_CLK, 0x2601c, BIT(0)),
	GATE_CLK(GCC_CAMERA_THROTTLE_RT_AXI_CLK, 0x26018, BIT(0)),
	GATE_CLK(GCC_CAMERA_THROTTLE_XO_CLK, 0x26024, BIT(0)),
	GATE_CLK(GCC_CFG_NOC_USB3_MP_AXI_CLK, 0xab088, BIT(0)),
	GATE_CLK(GCC_CFG_NOC_USB3_PRIM_AXI_CLK, 0xf084, BIT(0)),
	GATE_CLK(GCC_CFG_NOC_USB3_SEC_AXI_CLK, 0x10084, BIT(0)),
	GATE_CLK(GCC_CNOC_PCIE0_TUNNEL_CLK, 0x52020, BIT(8)),
	GATE_CLK(GCC_CNOC_PCIE1_TUNNEL_CLK, 0x52020, BIT(9)),
	GATE_CLK(GCC_CNOC_PCIE4_QX_CLK, 0x52020, BIT(10)),
	GATE_CLK(GCC_DDRSS_GPU_AXI_CLK, 0x7115c, BIT(0)),
	GATE_CLK(GCC_DDRSS_PCIE_SF_TBU_CLK, 0x52000, BIT(19)),
	GATE_CLK(GCC_DISP1_HF_AXI_CLK, 0xbb010, BIT(0)),
	GATE_CLK(GCC_DISP1_SF_AXI_CLK, 0xbb018, BIT(0)),
	GATE_CLK(GCC_DISP1_THROTTLE_NRT_AXI_CLK, 0xbb024, BIT(0)),
	GATE_CLK(GCC_DISP1_THROTTLE_RT_AXI_CLK, 0xbb020, BIT(0)),
	GATE_CLK_POLLED(GCC_DISP_AHB_CLK, 0x27004, BIT(0), 0x27004),
	GATE_CLK(GCC_DISP_HF_AXI_CLK, 0x27010, BIT(0)),
	GATE_CLK(GCC_DISP_SF_AXI_CLK, 0x27018, BIT(0)),
	GATE_CLK(GCC_DISP_THROTTLE_NRT_AXI_CLK, 0x27024, BIT(0)),
	GATE_CLK(GCC_DISP_THROTTLE_RT_AXI_CLK, 0x27020, BIT(0)),
	GATE_CLK_POLLED(GCC_DISP_XO_CLK, 0x27028, BIT(0), 0x27028),
	GATE_CLK(GCC_EMAC0_AXI_CLK, 0xaa010, BIT(0)),
	GATE_CLK(GCC_EMAC0_PTP_CLK, 0xaa01c, BIT(0)),
	GATE_CLK(GCC_EMAC0_RGMII_CLK, 0xaa038, BIT(0)),
	GATE_CLK(GCC_EMAC0_SLV_AHB_CLK, 0xaa018, BIT(0)),
	GATE_CLK(GCC_EMAC1_AXI_CLK, 0xba010, BIT(0)),
	GATE_CLK(GCC_EMAC1_PTP_CLK, 0xba01c, BIT(0)),
	GATE_CLK(GCC_EMAC1_RGMII_CLK, 0xba038, BIT(0)),
	GATE_CLK(GCC_EMAC1_SLV_AHB_CLK, 0xba018, BIT(0)),
	GATE_CLK(GCC_GP1_CLK, 0x64000, BIT(0)),
	GATE_CLK(GCC_GP2_CLK, 0x65000, BIT(0)),
	GATE_CLK(GCC_GP3_CLK, 0x66000, BIT(0)),
	GATE_CLK(GCC_GP4_CLK, 0xc2000, BIT(0)),
	GATE_CLK(GCC_GP5_CLK, 0xc3000, BIT(0)),
	GATE_CLK(GCC_GPU_GPLL0_CLK_SRC, 0x52000, BIT(15)),
	GATE_CLK(GCC_GPU_GPLL0_DIV_CLK_SRC, 0x52000, BIT(16)),
	GATE_CLK(GCC_GPU_IREF_EN, 0x8c014, BIT(0)),
	GATE_CLK(GCC_GPU_MEMNOC_GFX_CLK, 0x71010, BIT(0)),
	GATE_CLK(GCC_GPU_SNOC_DVM_GFX_CLK, 0x71020, BIT(0)),
	GATE_CLK(GCC_GPU_TCU_THROTTLE_AHB_CLK, 0x71008, BIT(0)),
	GATE_CLK(GCC_GPU_TCU_THROTTLE_CLK, 0x71018, BIT(0)),
	GATE_CLK(GCC_PCIE0_PHY_RCHNG_CLK, 0x52018, BIT(11)),
	GATE_CLK(GCC_PCIE1_PHY_RCHNG_CLK, 0x52000, BIT(23)),
	GATE_CLK(GCC_PCIE2A_PHY_RCHNG_CLK, 0x52010, BIT(15)),
	GATE_CLK(GCC_PCIE2B_PHY_RCHNG_CLK, 0x52010, BIT(22)),
	GATE_CLK(GCC_PCIE3A_PHY_RCHNG_CLK, 0x52010, BIT(29)),
	GATE_CLK(GCC_PCIE3B_PHY_RCHNG_CLK, 0x52018, BIT(4)),
	GATE_CLK(GCC_PCIE4_PHY_RCHNG_CLK, 0x52000, BIT(22)),
	GATE_CLK(GCC_PCIE_0_AUX_CLK, 0x52018, BIT(9)),
	GATE_CLK(GCC_PCIE_0_CFG_AHB_CLK, 0x52018, BIT(8)),
	GATE_CLK(GCC_PCIE_0_MSTR_AXI_CLK, 0x52018, BIT(7)),
	GATE_CLK(GCC_PCIE_0_PIPE_CLK, 0x52018, BIT(10)),
	GATE_CLK(GCC_PCIE_0_SLV_AXI_CLK, 0x52018, BIT(6)),
	GATE_CLK(GCC_PCIE_0_SLV_Q2A_AXI_CLK, 0x52018, BIT(5)),
	GATE_CLK(GCC_PCIE_1_AUX_CLK, 0x52000, BIT(29)),
	GATE_CLK(GCC_PCIE_1_CFG_AHB_CLK, 0x52000, BIT(28)),
	GATE_CLK(GCC_PCIE_1_MSTR_AXI_CLK, 0x52000, BIT(27)),
	GATE_CLK(GCC_PCIE_1_PIPE_CLK, 0x52000, BIT(30)),
	GATE_CLK(GCC_PCIE_1_SLV_AXI_CLK, 0x52000, BIT(26)),
	GATE_CLK(GCC_PCIE_1_SLV_Q2A_AXI_CLK, 0x52000, BIT(25)),
	GATE_CLK(GCC_PCIE_2A2B_CLKREF_CLK, 0x8c034, BIT(0)),
	GATE_CLK(GCC_PCIE_2A_AUX_CLK, 0x52010, BIT(13)),
	GATE_CLK(GCC_PCIE_2A_CFG_AHB_CLK, 0x52010, BIT(12)),
	GATE_CLK(GCC_PCIE_2A_MSTR_AXI_CLK, 0x52010, BIT(11)),
	GATE_CLK(GCC_PCIE_2A_PIPE_CLK, 0x52010, BIT(14)),
	GATE_CLK(GCC_PCIE_2A_PIPEDIV2_CLK, 0x52018, BIT(22)),
	GATE_CLK(GCC_PCIE_2A_SLV_AXI_CLK, 0x52010, BIT(10)),
	GATE_CLK(GCC_PCIE_2A_SLV_Q2A_AXI_CLK, 0x52018, BIT(12)),
	GATE_CLK(GCC_PCIE_2B_AUX_CLK, 0x52010, BIT(20)),
	GATE_CLK(GCC_PCIE_2B_CFG_AHB_CLK, 0x52010, BIT(19)),
	GATE_CLK(GCC_PCIE_2B_MSTR_AXI_CLK, 0x52010, BIT(18)),
	GATE_CLK(GCC_PCIE_2B_PIPE_CLK, 0x52010, BIT(21)),
	GATE_CLK(GCC_PCIE_2B_PIPEDIV2_CLK, 0x52018, BIT(23)),
	GATE_CLK(GCC_PCIE_2B_SLV_AXI_CLK, 0x52010, BIT(17)),
	GATE_CLK(GCC_PCIE_2B_SLV_Q2A_AXI_CLK, 0x52010, BIT(16)),
	GATE_CLK(GCC_PCIE_3A3B_CLKREF_CLK, 0x8c038, BIT(0)),
	GATE_CLK(GCC_PCIE_3A_AUX_CLK, 0x52010, BIT(27)),
	GATE_CLK(GCC_PCIE_3A_CFG_AHB_CLK, 0x52010, BIT(26)),
	GATE_CLK(GCC_PCIE_3A_MSTR_AXI_CLK, 0x52010, BIT(25)),
	GATE_CLK(GCC_PCIE_3A_PIPE_CLK, 0x52010, BIT(28)),
	GATE_CLK(GCC_PCIE_3A_PIPEDIV2_CLK, 0x52018, BIT(24)),
	GATE_CLK(GCC_PCIE_3A_SLV_AXI_CLK, 0x52010, BIT(24)),
	GATE_CLK(GCC_PCIE_3A_SLV_Q2A_AXI_CLK, 0x52010, BIT(23)),
	GATE_CLK(GCC_PCIE_3B_AUX_CLK, 0x52018, BIT(2)),
	GATE_CLK(GCC_PCIE_3B_CFG_AHB_CLK, 0x52018, BIT(1)),
	GATE_CLK(GCC_PCIE_3B_MSTR_AXI_CLK, 0x52018, BIT(0)),
	GATE_CLK(GCC_PCIE_3B_PIPE_CLK, 0x52018, BIT(3)),
	GATE_CLK(GCC_PCIE_3B_PIPEDIV2_CLK, 0x52018, BIT(25)),
	GATE_CLK(GCC_PCIE_3B_SLV_AXI_CLK, 0x52010, BIT(31)),
	GATE_CLK(GCC_PCIE_3B_SLV_Q2A_AXI_CLK, 0x52010, BIT(30)),
	GATE_CLK(GCC_PCIE_4_AUX_CLK, 0x52008, BIT(3)),
	GATE_CLK(GCC_PCIE_4_CFG_AHB_CLK, 0x52008, BIT(2)),
	GATE_CLK(GCC_PCIE_4_CLKREF_CLK, 0x8c030, BIT(0)),
	GATE_CLK(GCC_PCIE_4_MSTR_AXI_CLK, 0x52008, BIT(1)),
	GATE_CLK(GCC_PCIE_4_PIPE_CLK, 0x52008, BIT(4)),
	GATE_CLK(GCC_PCIE_4_PIPEDIV2_CLK, 0x52018, BIT(16)),
	GATE_CLK(GCC_PCIE_4_SLV_AXI_CLK, 0x52008, BIT(0)),
	GATE_CLK(GCC_PCIE_4_SLV_Q2A_AXI_CLK, 0x52008, BIT(5)),
	GATE_CLK(GCC_PCIE_RSCC_AHB_CLK, 0x52020, BIT(17)),
	GATE_CLK(GCC_PCIE_RSCC_XO_CLK, 0x52020, BIT(16)),
	GATE_CLK(GCC_PCIE_THROTTLE_CFG_CLK, 0x52020, BIT(15)),
	GATE_CLK(GCC_PDM2_CLK, 0x3300c, BIT(0)),
	GATE_CLK(GCC_PDM_AHB_CLK, 0x33004, BIT(0)),
	GATE_CLK(GCC_PDM_XO4_CLK, 0x33008, BIT(0)),
	GATE_CLK(GCC_QMIP_CAMERA_NRT_AHB_CLK, 0x26008, BIT(0)),
	GATE_CLK(GCC_QMIP_CAMERA_RT_AHB_CLK, 0x2600c, BIT(0)),
	GATE_CLK(GCC_QMIP_DISP1_AHB_CLK, 0xbb008, BIT(0)),
	GATE_CLK(GCC_QMIP_DISP1_ROT_AHB_CLK, 0xbb00c, BIT(0)),
	GATE_CLK(GCC_QMIP_DISP_AHB_CLK, 0x27008, BIT(0)),
	GATE_CLK(GCC_QMIP_DISP_ROT_AHB_CLK, 0x2700c, BIT(0)),
	GATE_CLK(GCC_QMIP_VIDEO_CVP_AHB_CLK, 0x28008, BIT(0)),
	GATE_CLK(GCC_QMIP_VIDEO_VCODEC_AHB_CLK, 0x2800c, BIT(0)),
	GATE_CLK(GCC_QUPV3_WRAP0_CORE_2X_CLK, 0x52008, BIT(9)),
	GATE_CLK(GCC_QUPV3_WRAP0_CORE_CLK, 0x52008, BIT(8)),
	GATE_CLK(GCC_QUPV3_WRAP0_QSPI0_CLK, 0x52020, BIT(0)),
	GATE_CLK(GCC_QUPV3_WRAP0_S0_CLK, 0x52008, BIT(10)),
	GATE_CLK(GCC_QUPV3_WRAP0_S1_CLK, 0x52008, BIT(11)),
	GATE_CLK(GCC_QUPV3_WRAP0_S2_CLK, 0x52008, BIT(12)),
	GATE_CLK(GCC_QUPV3_WRAP0_S3_CLK, 0x52008, BIT(13)),
	GATE_CLK(GCC_QUPV3_WRAP0_S4_CLK, 0x52008, BIT(14)),
	GATE_CLK(GCC_QUPV3_WRAP0_S5_CLK, 0x52008, BIT(15)),
	GATE_CLK(GCC_QUPV3_WRAP0_S6_CLK, 0x52008, BIT(16)),
	GATE_CLK(GCC_QUPV3_WRAP0_S7_CLK, 0x52008, BIT(17)),
	GATE_CLK(GCC_QUPV3_WRAP1_CORE_2X_CLK, 0x52008, BIT(18)),
	GATE_CLK(GCC_QUPV3_WRAP1_CORE_CLK, 0x52008, BIT(19)),
	GATE_CLK(GCC_QUPV3_WRAP1_QSPI0_CLK, 0x52020, BIT(2)),
	GATE_CLK(GCC_QUPV3_WRAP1_S0_CLK, 0x52008, BIT(22)),
	GATE_CLK(GCC_QUPV3_WRAP1_S1_CLK, 0x52008, BIT(23)),
	GATE_CLK(GCC_QUPV3_WRAP1_S2_CLK, 0x52008, BIT(24)),
	GATE_CLK(GCC_QUPV3_WRAP1_S3_CLK, 0x52008, BIT(25)),
	GATE_CLK(GCC_QUPV3_WRAP1_S4_CLK, 0x52008, BIT(26)),
	GATE_CLK(GCC_QUPV3_WRAP1_S5_CLK, 0x52008, BIT(27)),
	GATE_CLK(GCC_QUPV3_WRAP1_S6_CLK, 0x52018, BIT(27)),
	GATE_CLK(GCC_QUPV3_WRAP1_S7_CLK, 0x52018, BIT(28)),
	GATE_CLK(GCC_QUPV3_WRAP2_CORE_2X_CLK, 0x52010, BIT(3)),
	GATE_CLK(GCC_QUPV3_WRAP2_CORE_CLK, 0x52010, BIT(0)),
	GATE_CLK(GCC_QUPV3_WRAP2_QSPI0_CLK, 0x52020, BIT(4)),
	GATE_CLK(GCC_QUPV3_WRAP2_S0_CLK, 0x52010, BIT(4)),
	GATE_CLK(GCC_QUPV3_WRAP2_S1_CLK, 0x52010, BIT(5)),
	GATE_CLK(GCC_QUPV3_WRAP2_S2_CLK, 0x52010, BIT(6)),
	GATE_CLK(GCC_QUPV3_WRAP2_S3_CLK, 0x52010, BIT(7)),
	GATE_CLK(GCC_QUPV3_WRAP2_S4_CLK, 0x52010, BIT(8)),
	GATE_CLK(GCC_QUPV3_WRAP2_S5_CLK, 0x52010, BIT(9)),
	GATE_CLK(GCC_QUPV3_WRAP2_S6_CLK, 0x52018, BIT(29)),
	GATE_CLK(GCC_QUPV3_WRAP2_S7_CLK, 0x52018, BIT(30)),
	GATE_CLK(GCC_QUPV3_WRAP_0_M_AHB_CLK, 0x52008, BIT(6)),
	GATE_CLK(GCC_QUPV3_WRAP_0_S_AHB_CLK, 0x52008, BIT(7)),
	GATE_CLK(GCC_QUPV3_WRAP_1_M_AHB_CLK, 0x52008, BIT(20)),
	GATE_CLK(GCC_QUPV3_WRAP_1_S_AHB_CLK, 0x52008, BIT(21)),
	GATE_CLK(GCC_QUPV3_WRAP_2_M_AHB_CLK, 0x52010, BIT(2)),
	GATE_CLK(GCC_QUPV3_WRAP_2_S_AHB_CLK, 0x52010, BIT(1)),
	GATE_CLK(GCC_SDCC2_AHB_CLK, 0x14008, BIT(0)),
	GATE_CLK(GCC_SDCC2_APPS_CLK, 0x14004, BIT(0)),
	GATE_CLK(GCC_SDCC4_AHB_CLK, 0x16008, BIT(0)),
	GATE_CLK(GCC_SDCC4_APPS_CLK, 0x16004, BIT(0)),
	GATE_CLK(GCC_SYS_NOC_USB_AXI_CLK, 0x5d000, BIT(0)),
	GATE_CLK(GCC_UFS_1_CARD_CLKREF_CLK, 0x8c000, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_AHB_CLK, 0x75018, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_AXI_CLK, 0x75010, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_AXI_HW_CTL_CLK, 0x75010, BIT(1)),
	GATE_CLK(GCC_UFS_CARD_CLKREF_CLK, 0x8c054, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_ICE_CORE_CLK, 0x75064, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_ICE_CORE_HW_CTL_CLK, 0x75064, BIT(1)),
	GATE_CLK(GCC_UFS_CARD_PHY_AUX_CLK, 0x7509c, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_PHY_AUX_HW_CTL_CLK, 0x7509c, BIT(1)),
	GATE_CLK(GCC_UFS_CARD_RX_SYMBOL_0_CLK, 0x75020, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_RX_SYMBOL_1_CLK, 0x750b8, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_TX_SYMBOL_0_CLK, 0x7501c, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_UNIPRO_CORE_CLK, 0x7505c, BIT(0)),
	GATE_CLK(GCC_UFS_CARD_UNIPRO_CORE_HW_CTL_CLK, 0x7505c, BIT(1)),
	GATE_CLK(GCC_UFS_PHY_AHB_CLK, 0x77018, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_AXI_CLK, 0x77010, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_AXI_HW_CTL_CLK, 0x77010, BIT(1)),
	GATE_CLK(GCC_UFS_PHY_ICE_CORE_CLK, 0x77064, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_ICE_CORE_HW_CTL_CLK, 0x77064, BIT(1)),
	GATE_CLK(GCC_UFS_PHY_PHY_AUX_CLK, 0x7709c, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_PHY_AUX_HW_CTL_CLK, 0x7709c, BIT(1)),
	GATE_CLK(GCC_UFS_PHY_RX_SYMBOL_0_CLK, 0x77020, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_RX_SYMBOL_1_CLK, 0x770b8, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_TX_SYMBOL_0_CLK, 0x7701c, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_UNIPRO_CORE_CLK, 0x7705c, BIT(0)),
	GATE_CLK(GCC_UFS_PHY_UNIPRO_CORE_HW_CTL_CLK, 0x7705c, BIT(1)),
	GATE_CLK(GCC_UFS_REF_CLKREF_CLK, 0x8c058, BIT(0)),
	GATE_CLK(GCC_USB2_HS0_CLKREF_CLK, 0x8c044, BIT(0)),
	GATE_CLK(GCC_USB2_HS1_CLKREF_CLK, 0x8c048, BIT(0)),
	GATE_CLK(GCC_USB2_HS2_CLKREF_CLK, 0x8c04c, BIT(0)),
	GATE_CLK(GCC_USB2_HS3_CLKREF_CLK, 0x8c050, BIT(0)),
	GATE_CLK(GCC_USB30_MP_MASTER_CLK, 0xab010, BIT(0)),
	GATE_CLK(GCC_USB30_MP_MOCK_UTMI_CLK, 0xab01c, BIT(0)),
	GATE_CLK(GCC_USB30_MP_SLEEP_CLK, 0xab018, BIT(0)),
	GATE_CLK(GCC_USB30_PRIM_MASTER_CLK, 0xf010, BIT(0)),
	GATE_CLK(GCC_USB30_PRIM_MOCK_UTMI_CLK, 0xf01c, BIT(0)),
	GATE_CLK(GCC_USB30_PRIM_SLEEP_CLK, 0xf018, BIT(0)),
	GATE_CLK(GCC_USB30_SEC_MASTER_CLK, 0x10010, BIT(0)),
	GATE_CLK(GCC_USB30_SEC_MOCK_UTMI_CLK, 0x1001c, BIT(0)),
	GATE_CLK(GCC_USB30_SEC_SLEEP_CLK, 0x10018, BIT(0)),
	GATE_CLK(GCC_USB3_MP0_CLKREF_CLK, 0x8c03c, BIT(0)),
	GATE_CLK(GCC_USB3_MP1_CLKREF_CLK, 0x8c040, BIT(0)),
	GATE_CLK(GCC_USB3_MP_PHY_AUX_CLK, 0xab054, BIT(0)),
	GATE_CLK(GCC_USB3_MP_PHY_COM_AUX_CLK, 0xab058, BIT(0)),
	GATE_CLK(GCC_USB3_MP_PHY_PIPE_0_CLK, 0xab05c, BIT(0)),
	GATE_CLK(GCC_USB3_MP_PHY_PIPE_1_CLK, 0xab064, BIT(0)),
	GATE_CLK(GCC_USB3_PRIM_PHY_AUX_CLK, 0xf054, BIT(0)),
	GATE_CLK(GCC_USB3_PRIM_PHY_COM_AUX_CLK, 0xf058, BIT(0)),
	GATE_CLK(GCC_USB3_PRIM_PHY_PIPE_CLK, 0xf05c, BIT(0)),
	GATE_CLK(GCC_USB3_SEC_PHY_AUX_CLK, 0x10054, BIT(0)),
	GATE_CLK(GCC_USB3_SEC_PHY_COM_AUX_CLK, 0x10058, BIT(0)),
	GATE_CLK(GCC_USB3_SEC_PHY_PIPE_CLK, 0x1005c, BIT(0)),
	GATE_CLK(GCC_USB4_1_CFG_AHB_CLK, 0xb808c, BIT(0)),
	GATE_CLK(GCC_USB4_1_DP_CLK, 0xb8048, BIT(0)),
	GATE_CLK(GCC_USB4_1_MASTER_CLK, 0xb8010, BIT(0)),
	GATE_CLK(GCC_USB4_1_PHY_P2RR2P_PIPE_CLK, 0xb80b4, BIT(0)),
	GATE_CLK(GCC_USB4_1_PHY_PCIE_PIPE_CLK, 0x52020, BIT(19)),
	GATE_CLK(GCC_USB4_1_PHY_RX0_CLK, 0xb8094, BIT(0)),
	GATE_CLK(GCC_USB4_1_PHY_RX1_CLK, 0xb80a0, BIT(0)),
	GATE_CLK(GCC_USB4_1_PHY_USB_PIPE_CLK, 0xb8088, BIT(0)),
	GATE_CLK(GCC_USB4_1_SB_IF_CLK, 0xb8034, BIT(0)),
	GATE_CLK(GCC_USB4_1_SYS_CLK, 0xb8040, BIT(0)),
	GATE_CLK(GCC_USB4_1_TMU_CLK, 0xb806c, BIT(0)),
	GATE_CLK(GCC_USB4_CFG_AHB_CLK, 0x2a08c, BIT(0)),
	GATE_CLK(GCC_USB4_CLKREF_CLK, 0x8c010, BIT(0)),
	GATE_CLK(GCC_USB4_DP_CLK, 0x2a048, BIT(0)),
	GATE_CLK(GCC_USB4_EUD_CLKREF_CLK, 0x8c02c, BIT(0)),
	GATE_CLK(GCC_USB4_MASTER_CLK, 0x2a010, BIT(0)),
	GATE_CLK(GCC_USB4_PHY_P2RR2P_PIPE_CLK, 0x2a0b4, BIT(0)),
	GATE_CLK(GCC_USB4_PHY_PCIE_PIPE_CLK, 0x52020, BIT(18)),
	GATE_CLK(GCC_USB4_PHY_RX0_CLK, 0x2a094, BIT(0)),
	GATE_CLK(GCC_USB4_PHY_RX1_CLK, 0x2a0a0, BIT(0)),
	GATE_CLK(GCC_USB4_PHY_USB_PIPE_CLK, 0x2a088, BIT(0)),
	GATE_CLK(GCC_USB4_SB_IF_CLK, 0x2a034, BIT(0)),
	GATE_CLK(GCC_USB4_SYS_CLK, 0x2a040, BIT(0)),
	GATE_CLK(GCC_USB4_TMU_CLK, 0x2a06c, BIT(0)),
	GATE_CLK(GCC_VIDEO_AXI0_CLK, 0x28010, BIT(0)),
	GATE_CLK(GCC_VIDEO_AXI1_CLK, 0x28018, BIT(0)),
	GATE_CLK(GCC_VIDEO_CVP_THROTTLE_CLK, 0x28024, BIT(0)),
	GATE_CLK(GCC_VIDEO_VCODEC_THROTTLE_CLK, 0x28020, BIT(0)),
};

static int sc8280xp_enable(struct clk *clk)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);
	int i, j, ret;

	/* The display clock controller also needs its always-on XO input. */
	if (clk->id == GCC_DISP_AHB_CLK) {
		ret = qcom_gate_clk_en(priv, GCC_DISP_XO_CLK);
		if (ret)
			return ret;
	}

	for (i = 0; i < ARRAY_SIZE(sc8280xp_phy_muxes); i++) {
		if (sc8280xp_phy_muxes[i].id != clk->id)
			continue;
		/* Source 0 is the PHY for all of them */
		for (j = 0; j < 2; j++)
			if (sc8280xp_phy_muxes[i].mux[j])
				clrbits_le32(priv->base + sc8280xp_phy_muxes[i].mux[j],
					     PHY_MUX_MASK);
		break;
	}

	return qcom_gate_clk_en(priv, clk->id);
}

static const struct qcom_reset_map sc8280xp_gcc_resets[] = {
	[GCC_EMAC0_BCR] = { 0xaa000, 0 },
	[GCC_EMAC1_BCR] = { 0xba000, 0 },
	[GCC_PCIE_0_LINK_DOWN_BCR] = { 0x6c014, 0 },
	[GCC_PCIE_0_NOCSR_COM_PHY_BCR] = { 0x6c020, 0 },
	[GCC_PCIE_0_PHY_BCR] = { 0x6c01c, 0 },
	[GCC_PCIE_0_PHY_NOCSR_COM_PHY_BCR] = { 0x6c028, 0 },
	[GCC_PCIE_0_TUNNEL_BCR] = { 0xa4000, 0 },
	[GCC_PCIE_1_LINK_DOWN_BCR] = { 0x8e014, 0 },
	[GCC_PCIE_1_NOCSR_COM_PHY_BCR] = { 0x8e020, 0 },
	[GCC_PCIE_1_PHY_BCR] = { 0x8e01c, 0 },
	[GCC_PCIE_1_PHY_NOCSR_COM_PHY_BCR] = { 0x8e000, 0 },
	[GCC_PCIE_1_TUNNEL_BCR] = { 0x8d000, 0 },
	[GCC_PCIE_2A_BCR] = { 0x9d000, 0 },
	[GCC_PCIE_2A_LINK_DOWN_BCR] = { 0x9d13c, 0 },
	[GCC_PCIE_2A_NOCSR_COM_PHY_BCR] = { 0x9d148, 0 },
	[GCC_PCIE_2A_PHY_BCR] = { 0x9d144, 0 },
	[GCC_PCIE_2A_PHY_NOCSR_COM_PHY_BCR] = { 0x9d14c, 0 },
	[GCC_PCIE_2B_BCR] = { 0x9e000, 0 },
	[GCC_PCIE_2B_LINK_DOWN_BCR] = { 0x9e084, 0 },
	[GCC_PCIE_2B_NOCSR_COM_PHY_BCR] = { 0x9e090, 0 },
	[GCC_PCIE_2B_PHY_BCR] = { 0x9e08c, 0 },
	[GCC_PCIE_2B_PHY_NOCSR_COM_PHY_BCR] = { 0x9e094, 0 },
	[GCC_PCIE_3A_BCR] = { 0xa0000, 0 },
	[GCC_PCIE_3A_LINK_DOWN_BCR] = { 0xa00f0, 0 },
	[GCC_PCIE_3A_NOCSR_COM_PHY_BCR] = { 0xa00fc, 0 },
	[GCC_PCIE_3A_PHY_BCR] = { 0xa00e0, 0 },
	[GCC_PCIE_3A_PHY_NOCSR_COM_PHY_BCR] = { 0xa00e4, 0 },
	[GCC_PCIE_3B_BCR] = { 0xa2000, 0 },
	[GCC_PCIE_3B_LINK_DOWN_BCR] = { 0xa20e0, 0 },
	[GCC_PCIE_3B_NOCSR_COM_PHY_BCR] = { 0xa20ec, 0 },
	[GCC_PCIE_3B_PHY_BCR] = { 0xa20e8, 0 },
	[GCC_PCIE_3B_PHY_NOCSR_COM_PHY_BCR] = { 0xa20f0, 0 },
	[GCC_PCIE_4_BCR] = { 0x6b000, 0 },
	[GCC_PCIE_4_LINK_DOWN_BCR] = { 0x6b300, 0 },
	[GCC_PCIE_4_NOCSR_COM_PHY_BCR] = { 0x6b30c, 0 },
	[GCC_PCIE_4_PHY_BCR] = { 0x6b308, 0 },
	[GCC_PCIE_4_PHY_NOCSR_COM_PHY_BCR] = { 0x6b310, 0 },
	[GCC_PCIE_PHY_CFG_AHB_BCR] = { 0x6f00c, 0 },
	[GCC_PCIE_PHY_COM_BCR] = { 0x6f010, 0 },
	[GCC_PCIE_RSCC_BCR] = { 0xae000, 0 },
	[GCC_QUSB2PHY_HS0_MP_BCR] = { 0x12008, 0 },
	[GCC_QUSB2PHY_HS1_MP_BCR] = { 0x1200c, 0 },
	[GCC_QUSB2PHY_HS2_MP_BCR] = { 0x12010, 0 },
	[GCC_QUSB2PHY_HS3_MP_BCR] = { 0x12014, 0 },
	[GCC_QUSB2PHY_PRIM_BCR] = { 0x12000, 0 },
	[GCC_QUSB2PHY_SEC_BCR] = { 0x12004, 0 },
	[GCC_SDCC2_BCR] = { 0x14000, 0 },
	[GCC_SDCC4_BCR] = { 0x16000, 0 },
	[GCC_UFS_CARD_BCR] = { 0x75000, 0 },
	[GCC_UFS_PHY_BCR] = { 0x77000, 0 },
	[GCC_USB2_PHY_PRIM_BCR] = { 0x50028, 0 },
	[GCC_USB2_PHY_SEC_BCR] = { 0x5002c, 0 },
	[GCC_USB30_MP_BCR] = { 0xab000, 0 },
	[GCC_USB30_PRIM_BCR] = { 0xf000, 0 },
	[GCC_USB30_SEC_BCR] = { 0x10000, 0 },
	[GCC_USB3_DP_PHY_PRIM_BCR] = { 0x50008, 0 },
	[GCC_USB3_DP_PHY_SEC_BCR] = { 0x50014, 0 },
	[GCC_USB3_PHY_PRIM_BCR] = { 0x50000, 0 },
	[GCC_USB3_PHY_SEC_BCR] = { 0x5000c, 0 },
	[GCC_USB3_UNIPHY_MP0_BCR] = { 0x50018, 0 },
	[GCC_USB3_UNIPHY_MP1_BCR] = { 0x5001c, 0 },
	[GCC_USB3PHY_PHY_PRIM_BCR] = { 0x50004, 0 },
	[GCC_USB3PHY_PHY_SEC_BCR] = { 0x50010, 0 },
	[GCC_USB3UNIPHY_PHY_MP0_BCR] = { 0x50020, 0 },
	[GCC_USB3UNIPHY_PHY_MP1_BCR] = { 0x50024, 0 },
	[GCC_USB4_1_BCR] = { 0xb8000, 0 },
	[GCC_USB4_1_DP_PHY_PRIM_BCR] = { 0xb9020, 0 },
	[GCC_USB4_1_DPPHY_AUX_BCR] = { 0xb9024, 0 },
	[GCC_USB4_1_PHY_PRIM_BCR] = { 0xb9018, 0 },
	[GCC_USB4_BCR] = { 0x2a000, 0 },
	[GCC_USB4_DP_PHY_PRIM_BCR] = { 0x4a008, 0 },
	[GCC_USB4_DPPHY_AUX_BCR] = { 0x4a00c, 0 },
	[GCC_USB4_PHY_PRIM_BCR] = { 0x4a000, 0 },
	[GCC_USB4PHY_1_PHY_PRIM_BCR] = { 0xb901c, 0 },
	[GCC_USB4PHY_PHY_PRIM_BCR] = { 0x4a004, 0 },
	[GCC_USB_PHY_CFG_AHB2PHY_BCR] = { 0x6a000, 0 },
	[GCC_VIDEO_BCR] = { 0x28000, 0 },
};

static const struct qcom_power_map sc8280xp_gdscs[] = {
	[PCIE_0_TUNNEL_GDSC] = { .reg = 0xa4004, .flags = VOTABLE | RETAIN_FF_ENABLE },
	[PCIE_1_TUNNEL_GDSC] = { .reg = 0x8d004, .flags = VOTABLE | RETAIN_FF_ENABLE },
	[PCIE_2A_GDSC] = { .reg = 0x9d004, .flags = VOTABLE | RETAIN_FF_ENABLE },
	[PCIE_2B_GDSC] = { .reg = 0x9e004, .flags = VOTABLE | RETAIN_FF_ENABLE },
	[PCIE_3A_GDSC] = { .reg = 0xa0004, .flags = VOTABLE | RETAIN_FF_ENABLE },
	[PCIE_3B_GDSC] = { .reg = 0xa2004, .flags = VOTABLE | RETAIN_FF_ENABLE },
	[PCIE_4_GDSC] = { .reg = 0x6b004, .flags = VOTABLE | RETAIN_FF_ENABLE },
	[UFS_CARD_GDSC] = { .reg = 0x75004, .flags = RETAIN_FF_ENABLE },
	[UFS_PHY_GDSC] = { .reg = 0x77004, .flags = RETAIN_FF_ENABLE },
	[USB30_MP_GDSC] = { .reg = 0xab004, .flags = RETAIN_FF_ENABLE },
	[USB30_PRIM_GDSC] = { .reg = 0xf004, .flags = RETAIN_FF_ENABLE },
	[USB30_SEC_GDSC] = { .reg = 0x10004, .flags = RETAIN_FF_ENABLE },
	[EMAC_0_GDSC] = { .reg = 0xaa004, .flags = RETAIN_FF_ENABLE },
	[EMAC_1_GDSC] = { .reg = 0xba004, .flags = RETAIN_FF_ENABLE },
	[USB4_1_GDSC] = { .reg = 0xb8004, .flags = RETAIN_FF_ENABLE },
	[USB4_GDSC] = { .reg = 0x2a004, .flags = RETAIN_FF_ENABLE },
	[HLOS1_VOTE_MMNOC_MMU_TBU_HF0_GDSC] = { .reg = 0x7d050, .flags = VOTABLE },
	[HLOS1_VOTE_MMNOC_MMU_TBU_HF1_GDSC] = { .reg = 0x7d058, .flags = VOTABLE },
	[HLOS1_VOTE_MMNOC_MMU_TBU_SF0_GDSC] = { .reg = 0x7d054, .flags = VOTABLE },
	[HLOS1_VOTE_MMNOC_MMU_TBU_SF1_GDSC] = { .reg = 0x7d06c, .flags = VOTABLE },
	[HLOS1_VOTE_TURING_MMU_TBU0_GDSC] = { .reg = 0x7d05c, .flags = VOTABLE },
	[HLOS1_VOTE_TURING_MMU_TBU1_GDSC] = { .reg = 0x7d060, .flags = VOTABLE },
	[HLOS1_VOTE_TURING_MMU_TBU2_GDSC] = { .reg = 0x7d0a0, .flags = VOTABLE },
	[HLOS1_VOTE_TURING_MMU_TBU3_GDSC] = { .reg = 0x7d0a4, .flags = VOTABLE },
};

static struct msm_clk_data sc8280xp_gcc_data = {
	.resets = sc8280xp_gcc_resets,
	.num_resets = ARRAY_SIZE(sc8280xp_gcc_resets),
	.clks = sc8280xp_clks,
	.num_clks = ARRAY_SIZE(sc8280xp_clks),
	.power_domains = sc8280xp_gdscs,
	.num_power_domains = ARRAY_SIZE(sc8280xp_gdscs),

	.enable = sc8280xp_enable,
	.set_rate = sc8280xp_set_rate,
	.get_rate = sc8280xp_get_rate,
};

static const struct udevice_id gcc_sc8280xp_of_match[] = {
	{
		.compatible = "qcom,gcc-sc8280xp",
		.data = (ulong)&sc8280xp_gcc_data,
	},
	{ }
};

U_BOOT_DRIVER(gcc_sc8280xp) = {
	.name		= "gcc_sc8280xp",
	.id		= UCLASS_NOP,
	.of_match	= gcc_sc8280xp_of_match,
	.bind		= qcom_cc_bind,
	.flags		= DM_FLAG_PRE_RELOC | DM_FLAG_DEFAULT_PD_CTRL_OFF,
};
