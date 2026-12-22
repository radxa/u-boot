// SPDX-License-Identifier: GPL-2.0
/*
 * Toshiba TC956x PCIe Ethernet
 *
 * Based on Linux tc956x_pci.c, dwmac-tc956x.c and pcs-xpcs.c.
 * Copyright (C) 2026 by RISCstar Solutions Corporation. All rights reserved.
 * Copyright (C) 2025 Toshiba Electronic Devices & Storage Corporation
 * Copyright (C) 2011-2012 Vayavya Labs Pvt Ltd
 * Copyright (c) 2020 Synopsys, Inc. and/or its affiliates.
 */

#define LOG_CATEGORY UCLASS_ETH

#include <clk.h>
#include <dm.h>
#include <net.h>
#include <pci.h>
#include <phy.h>
#include <reset.h>
#include <wait_bit.h>
#include <asm/io.h>
#include <dm/device-internal.h>
#include <dm/lists.h>
#include <linux/bitfield.h>
#include <linux/sizes.h>

#include "dwc_eth_xgmac.h"

#define PCI_DEVICE_ID_TOSHIBA_TC956X	0x0220

/* BAR 0, AXI slave to PCIe address translation tables */
#define TC956X_ATR_BASE			0x800
#define TC956X_ATR_STRIDE		0x20
#define TC956X_ATR_COUNT		4
#define TC956X_ATR_SRC_LO		0x00
#define TC956X_ATR_SRC_HI		0x04
#define TC956X_ATR_DST_LO		0x08
#define TC956X_ATR_DST_HI		0x0c
#define TC956X_ATR_PARAM		0x10
#define TC956X_ATR_ENABLE		BIT(0)
#define TC956X_ATR_SIZE			GENMASK(6, 1)
#define TC956X_DMA_BITS			36
#define TC956X_DMA_BASE			BIT_ULL(36)

/* BAR 4, system registers shared between PCI functions */
#define TC956X_CLK_CTRL(n)		(0x1004 + (n) * 8)
#define TC956X_CLK_TX			BIT(7)
#define TC956X_CLK_RX			BIT(14)
#define TC956X_CLK_RMII			BIT(15)
#define TC956X_CLK_ALL			BIT(31)
#define TC956X_RST_CTRL(n)		(0x1008 + (n) * 8)
#define TC956X_RST_MAC			BIT(7)
#define TC956X_RST_PMA			BIT(30)
#define TC956X_RST_XPCS			BIT(31)
#define TC956X_RST_ALL			(TC956X_RST_MAC | TC956X_RST_PMA | TC956X_RST_XPCS)
#define TC956X_EMAC_CTRL(n)		(0x1070 + (n) * 4)
#define TC956X_SPEED			GENMASK(3, 0)
#define TC956X_SPEED_2500		4
#define TC956X_SPEED_1000		5
#define TC956X_SPEED_100		6
#define TC956X_SPEED_10			7
#define TC956X_PHY_SEL			GENMASK(5, 4)
#define TC956X_PCS_CLK_PHY		1
#define TC956X_INVERT_SIGNAL		BIT(6)
#define TC956X_LPI_CLK_EN		BIT(8)
#define TC956X_INIT_DONE		BIT(21)
#define TC956X_MAC_BASE(n)		(0x40000 + (n) * 0x8000)

/* Within each MAC window, XPCS uses an indirect Clause 45 register file. */
#define TC956X_XPCS_BASE		0x3a00
#define XPCS_VIEWPORT			0xff
#define XPCS_DIG_CTRL1			0x8000
#define XPCS_MAC_AUTO_SW		BIT(9)
#define XPCS_2G5_EN			BIT(2)
#define XPCS_AN_CTRL			0x8001
#define XPCS_PCS_MODE			GENMASK(2, 1)
#define XPCS_MODE_SGMII			2
#define XPCS_TX_CONFIG			BIT(3)

#define TC956X_PMA_BASE			0x4000
#define PMA_CML_GL_PM_CFG0		0x01b8
#define PMA_REFCK_R_EN(n)		(0x1080 + (n) * 0x14)
#define PMA_REFCK_TERM_EN(n)		(0x1090 + (n) * 0x14)
#define PMA_COMM_CFG(n)			(0x1888 + (n) * 8)
#define PMA_COMM_MASK			GENMASK(16, 9)
#define PMA_COMM_EN			BIT(8)
#define PMA_COMM_DATA			GENMASK(7, 0)
#define PMA_NUM_REFCK			5

struct tc956x_priv {
	struct xgmac_priv xgmac;
	void *mac;
	void *clk;
	void *rst;
	void *ctrl;
	u32 clocks;
	int speed;
};

static int tc956x_init_bridge(struct udevice *dev)
{
	void *atr;
	int i;

	atr = dm_pci_map_bar(dev, PCI_BASE_ADDRESS_0, TC956X_ATR_BASE,
			     TC956X_ATR_COUNT * TC956X_ATR_STRIDE,
			     PCI_REGION_TYPE, PCI_REGION_MEM);
	if (!atr)
		return -ENOMEM;

	/* Use only table 0. Enable translation after programming both ends. */
	for (i = 0; i < TC956X_ATR_COUNT; i++)
		writel(0, atr + i * TC956X_ATR_STRIDE + TC956X_ATR_SRC_LO);

	writel(upper_32_bits(TC956X_DMA_BASE), atr + TC956X_ATR_SRC_HI);
	writel(0, atr + TC956X_ATR_DST_LO);
	writel(0, atr + TC956X_ATR_DST_HI);
	writel(0, atr + TC956X_ATR_PARAM);
	writel(FIELD_PREP(TC956X_ATR_SIZE, TC956X_DMA_BITS - 1) |
	       TC956X_ATR_ENABLE, atr + TC956X_ATR_SRC_LO);

	return 0;
}

static int tc956x_get_dma_addr(struct udevice *dev, void *buf, size_t len,
			       dma_addr_t *addr)
{
	pci_addr_t bus;

	bus = dm_pci_phys_to_bus(dev, virt_to_phys(buf), len, PCI_REGION_TYPE,
				 PCI_REGION_MEM);
	if (!bus || bus > BIT_ULL(TC956X_DMA_BITS) - len)
		return -ERANGE;

	*addr = TC956X_DMA_BASE + bus;
	return 0;
}

static int tc956x_init_pma(struct tc956x_priv *priv)
{
	void *pma = priv->mac + TC956X_PMA_BASE;
	u32 val;
	int i;

	setbits_le32(priv->rst, TC956X_RST_PMA);
	writel(0, pma + PMA_CML_GL_PM_CFG0);

	/* Switch all reference clock inputs from C0_REFCK to CLK_REF_I. */
	val = FIELD_PREP(PMA_COMM_MASK, 0xf7) | PMA_COMM_EN |
	      FIELD_PREP(PMA_COMM_DATA, 0x04);
	for (i = 0; i < PMA_NUM_REFCK; i++) {
		writel(0, pma + PMA_REFCK_R_EN(i));
		writel(0, pma + PMA_REFCK_TERM_EN(i));
		writel(val, pma + PMA_COMM_CFG(i));
	}
	clrbits_le32(priv->rst, TC956X_RST_PMA);

	return wait_for_bit_le32(priv->ctrl, TC956X_INIT_DONE, true, 1000, false);
}

/* A viewport selects a page of 256 word-spaced XPCS registers. */
static void *tc956x_xpcs_reg(struct tc956x_priv *priv, u32 mmd, u16 reg)
{
	u32 *base = priv->mac + TC956X_XPCS_BASE;

	writel((mmd << 8) | (reg >> 8), &base[XPCS_VIEWPORT]);

	return &base[reg & 0xff];
}

static int tc956x_config_xpcs(struct tc956x_priv *priv, int speed)
{
	void *reg;
	u32 ctrl = BMCR_FULLDPLX;
	int ret;

	reg = tc956x_xpcs_reg(priv, MDIO_MMD_VEND2, MII_BMCR);
	writel(BMCR_RESET, reg);
	ret = wait_for_bit_le32(reg, BMCR_RESET, false, 1000, false);
	if (ret)
		return ret;

	/* Override the 10GBASE-R power-on mode on multi-rate XPCS blocks. */
	reg = tc956x_xpcs_reg(priv, MDIO_MMD_PCS, MDIO_STAT2);
	if (readl(reg) & MDIO_PCS_STAT2_10GBR) {
		reg = tc956x_xpcs_reg(priv, MDIO_MMD_PCS, MDIO_CTRL2);
		/* Select a mode outside the 10GBASE-R encodings. */
		writel(MDIO_PCS_CTRL2_TYPE + 1, reg);
	}

	reg = tc956x_xpcs_reg(priv, MDIO_MMD_VEND2, MII_BMCR);
	clrbits_le32(reg, BMCR_ANENABLE);
	reg = tc956x_xpcs_reg(priv, MDIO_MMD_VEND2, XPCS_DIG_CTRL1);
	if (speed == SPEED_2500) {
		/* 2500BASE-X uses a fixed rate with the 1G speed encoding. */
		clrsetbits_le32(reg, XPCS_MAC_AUTO_SW, XPCS_2G5_EN);
		ctrl |= BMCR_SPEED1000;
	} else {
		clrbits_le32(reg, XPCS_MAC_AUTO_SW | XPCS_2G5_EN);
		reg = tc956x_xpcs_reg(priv, MDIO_MMD_VEND2, XPCS_AN_CTRL);
		clrsetbits_le32(reg, XPCS_PCS_MODE | XPCS_TX_CONFIG,
				FIELD_PREP(XPCS_PCS_MODE, XPCS_MODE_SGMII));
		ctrl |= BMCR_ANENABLE;
		if (speed == SPEED_1000)
			ctrl |= BMCR_SPEED1000;
		else if (speed == SPEED_100)
			ctrl |= BMCR_SPEED100;
	}

	reg = tc956x_xpcs_reg(priv, MDIO_MMD_VEND2, MII_BMCR);
	writel(ctrl, reg);

	return 0;
}

static int tc956x_set_speed(struct udevice *dev, int speed)
{
	struct tc956x_priv *priv = dev_get_priv(dev);
	void *status;
	u32 sel;
	int ret;

	if (priv->speed == speed)
		goto wait_link;

	switch (speed) {
	case SPEED_2500:
		sel = TC956X_SPEED_2500;
		break;
	case SPEED_1000:
		sel = TC956X_SPEED_1000;
		break;
	case SPEED_100:
		sel = TC956X_SPEED_100;
		break;
	case SPEED_10:
		sel = TC956X_SPEED_10;
		break;
	default:
		return -EINVAL;
	}

	priv->speed = 0;
	ret = tc956x_config_xpcs(priv, speed);
	if (ret)
		return ret;

	clrsetbits_le32(priv->ctrl, TC956X_SPEED, FIELD_PREP(TC956X_SPEED, sel));
	ret = tc956x_init_pma(priv);
	if (ret)
		return ret;

wait_link:
	/* The copper link can come up before the MAC-side PCS is ready. */
	status = tc956x_xpcs_reg(priv, MDIO_MMD_VEND2, MII_BMSR);
	ret = wait_for_bit_le32(status, BMSR_LSTATUS, true, 1000, true);
	priv->speed = ret ? 0 : speed;

	return ret;
}

static int tc956x_stop_clks(struct udevice *dev)
{
	struct tc956x_priv *priv = dev_get_priv(dev);

	setbits_le32(priv->rst, TC956X_RST_ALL);
	clrbits_le32(priv->clk, priv->clocks);

	return 0;
}

static int tc956x_start_clks(struct udevice *dev)
{
	struct tc956x_priv *priv = dev_get_priv(dev);
	struct udevice *phy;
	int ret;

	setbits_le32(priv->rst, TC956X_RST_ALL);
	setbits_le32(priv->clk, priv->clocks);
	clrsetbits_le32(priv->ctrl, TC956X_INVERT_SIGNAL | TC956X_PHY_SEL |
			TC956X_SPEED, TC956X_LPI_CLK_EN |
			FIELD_PREP(TC956X_PHY_SEL, TC956X_PCS_CLK_PHY) |
			FIELD_PREP(TC956X_SPEED, TC956X_SPEED_2500));
	clrbits_le32(priv->rst, TC956X_RST_MAC);

	ret = tc956x_init_pma(priv);
	if (ret)
		goto err;

	clrbits_le32(priv->rst, TC956X_RST_XPCS);

	/* The PHY uclass owns the reset GPIO and its board-specific delays. */
	ret = uclass_get_device_by_phandle(UCLASS_ETH_PHY, dev, "phy-handle", &phy);
	if (ret)
		goto err;

	return 0;

err:
	tc956x_stop_clks(dev);
	return ret;
}

static int tc956x_start_dma(struct udevice *dev)
{
	struct tc956x_priv *priv = dev_get_priv(dev);
	int ret;

	ret = dm_pci_clrset_config16(dev, PCI_COMMAND, 0, PCI_COMMAND_MASTER);
	if (ret)
		return ret;

	setbits_le32(&priv->xgmac.dma_regs->mode, XGMAC_DMA_MODE_SWR);

	return 0;
}

static int tc956x_stop_dma(struct udevice *dev)
{
	return dm_pci_clrset_config16(dev, PCI_COMMAND, PCI_COMMAND_MASTER, 0);
}

static struct xgmac_ops tc956x_ops = {
	.xgmac_get_dma_addr = tc956x_get_dma_addr,
	.xgmac_inval_desc = xgmac_inval_desc_generic,
	.xgmac_flush_desc = xgmac_flush_desc_generic,
	.xgmac_inval_buffer = xgmac_inval_buffer_generic,
	.xgmac_flush_buffer = xgmac_flush_buffer_generic,
	.xgmac_probe_resources = xgmac_null_ops,
	.xgmac_remove_resources = xgmac_null_ops,
	.xgmac_start_clks = tc956x_start_clks,
	.xgmac_stop_clks = tc956x_stop_clks,
	.xgmac_start_resets = tc956x_start_dma,
	.xgmac_stop_resets = tc956x_stop_dma,
	.xgmac_set_speed = tc956x_set_speed,
	.xgmac_calibrate_pads = xgmac_null_ops,
	.xgmac_disable_calibration = xgmac_null_ops,
	.xgmac_get_enetaddr = xgmac_null_ops,
};

static const struct xgmac_config tc956x_config = {
	.reg_access_always_ok = true,
	.config_phy_on_probe = true,
	.swr_wait = 100,
	.config_mac = XGMAC_MAC_RXQ_CTRL0_RXQ0EN_ENABLED_DCB,
	.config_mac_mdio = XGMAC_MAC_MDIO_ADDRESS_CR_100_150,
	.axi_bus_width = XGMAC_AXI_WIDTH_128,
	.max_fifo_size = SZ_8K,
	.interface = dev_read_phy_mode,
	.ops = &tc956x_ops,
};

static int tc956x_bind(struct udevice *dev)
{
	char name[MDIO_NAME_LEN];
	int ret;

	snprintf(name, sizeof(name), "tc956x-%d", dev_seq(dev));
	ret = device_set_name(dev, name);
	if (ret)
		return ret;

	if (!dev_read_bool(dev, "gpio-controller"))
		return 0;

	return device_bind_driver_to_node(dev, "tc956x_gpio", "tc956x-gpio",
					  dev_ofnode(dev), NULL);
}

static int tc956x_probe(struct udevice *dev)
{
	struct tc956x_priv *priv = dev_get_priv(dev);
	pci_dev_t bdf = dm_pci_get_bdf(dev);
	unsigned int port = PCI_FUNC(bdf);
	struct udevice *peer;
	void *sfr;
	int ret;

	if (port > 1 || dev_read_phy_mode(dev) != PHY_INTERFACE_MODE_SGMII)
		return -EOPNOTSUPP;

	ret = dm_pci_clrset_config16(dev, PCI_COMMAND, PCI_COMMAND_MASTER,
				     PCI_COMMAND_MEMORY);
	if (ret)
		return ret;

	/* Function 0 owns the shared address translation tables and GPIOs. */
	if (port) {
		ret = pci_bus_find_devfn(dev_get_parent(dev),
					 PCI_DEVFN(PCI_DEV(bdf), 0), &peer);
		if (ret)
			return ret;
		if (peer->driver != dev->driver)
			return -ENODEV;
		ret = device_probe(peer);
	} else {
		ret = tc956x_init_bridge(dev);
	}
	if (ret)
		return ret;

	sfr = dm_pci_map_bar(dev, PCI_BASE_ADDRESS_4, 0, SZ_2M,
			     PCI_REGION_TYPE, PCI_REGION_MEM);
	if (!sfr)
		return -ENOMEM;

	priv->mac = sfr + TC956X_MAC_BASE(port);
	priv->clk = sfr + TC956X_CLK_CTRL(port);
	priv->rst = sfr + TC956X_RST_CTRL(port);
	priv->ctrl = sfr + TC956X_EMAC_CTRL(port);
	priv->clocks = TC956X_CLK_TX | TC956X_CLK_RX | TC956X_CLK_ALL;
	if (port)
		priv->clocks |= TC956X_CLK_RMII;

	return xgmac_probe(dev, priv->mac, &tc956x_config);
}

U_BOOT_DRIVER(tc956x_eth) = {
	.name = "tc956x_eth",
	.id = UCLASS_ETH,
	.bind = tc956x_bind,
	.probe = tc956x_probe,
	.remove = xgmac_remove,
	.ops = &xgmac_ops,
	.priv_auto = sizeof(struct tc956x_priv),
	.plat_auto = sizeof(struct eth_pdata),
	.flags = DM_FLAG_ACTIVE_DMA,
};

static struct pci_device_id tc956x_ids[] = {
	{ PCI_DEVICE(PCI_VENDOR_ID_TOSHIBA, PCI_DEVICE_ID_TOSHIBA_TC956X) },
	{ }
};

U_BOOT_PCI_DEVICE(tc956x_eth, tc956x_ids);
