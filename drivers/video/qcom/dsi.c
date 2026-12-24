// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm 6G DSI host, single-link video mode.
 * Based on Linux drivers/gpu/drm/msm/dsi/dsi_host.c.
 */

#define LOG_CATEGORY UCLASS_DISPLAY

#include <clk.h>
#include <cpu_func.h>
#include <display.h>
#include <dm.h>
#include <generic-phy.h>
#include <lmb.h>
#include <mipi_display.h>
#include <mipi_dsi.h>
#include <panel.h>
#include <phy-qcom-dsi.h>
#include <asm/cache.h>
#include <asm/io.h>
#include <dm/device_compat.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/sizes.h>
#include <power/regulator.h>

#include "mdss.h"

#define DSI_LANES			4

/* 6G has an extra version register before CTRL. */
#define DSI_CTRL			0x004
#define CTRL_ENABLE			BIT(0)
#define CTRL_VIDEO			BIT(1)
#define CTRL_CMD			BIT(2)
#define CTRL_FOUR_LANES			GENMASK(7, 4)
#define CTRL_CLOCK			BIT(8)
#define DSI_VID_CFG0			0x010
#define VID_RGB888			(3 << 4)
#define VID_BURST			(2 << 8)
#define VID_BLLP_POWER_STOP		BIT(12)
#define VID_EOF_BLLP_POWER_STOP		BIT(15)
#define DSI_VID_CFG1			0x020
#define DSI_ACTIVE_H			0x024
#define DSI_ACTIVE_V			0x028
#define DSI_TOTAL			0x02c
#define DSI_ACTIVE_HSYNC		0x030
#define DSI_ACTIVE_VSYNC_HPOS		0x034
#define DSI_ACTIVE_VSYNC_VPOS		0x038
#define DSI_CMD_DMA_CTRL		0x03c
#define DMA_LOW_POWER			BIT(26)
#define DMA_FROM_MEMORY			BIT(28)
#define DSI_DMA_BASE			0x048
#define DSI_DMA_LEN			0x04c
#define DSI_TRIG_CTRL			0x084
#define TRIG_SW				4
#define TRIG_BLOCK_WITHIN_FRAME		BIT(12)
#define TRIG_TE				BIT(31)
#define DSI_TRIG_DMA			0x090
#define DSI_LANE_CTRL			0x0ac
#define FORCE_CLOCK_HS			BIT(28)
#define DSI_LANE_SWAP_CTRL		0x0b0
#define DSI_CLKOUT_TIMING		0x0c4
#define DSI_EOT_PACKET_CTRL		0x0cc
#define DSI_ERR_INT_MASK0		0x10c
#define DSI_INTR_CTRL			0x110
#define INTR_DMA_DONE			BIT(0)
#define INTR_DMA_MASK			BIT(1)
#define INTR_ERROR			BIT(24)
#define DSI_RESET			0x118
#define DSI_CLK_CTRL			0x11c
#define CLK_ENABLE_ALL			(BIT(9) | GENMASK(5, 0))
#define DSI_PHY_RESET			0x12c
#define DMA_LAST_PACKET			BIT(31)

enum dsi_clock {
	DSI_AHB,
	DSI_BUS,
	DSI_ESC,
	DSI_BYTE,
	DSI_BYTE_INTF,
	DSI_PIXEL,
	DSI_NUM_CLOCKS,
};

struct qcom_dsi {
	void __iomem *base;
	struct clk clocks[DSI_NUM_CLOCKS];
	struct udevice *vdda;
	struct udevice *refgen;
	struct udevice *panel;
	struct phy phy;
	struct mipi_dsi_host host;
	struct mipi_dsi_device peripheral;
	phys_addr_t cmd;
	bool streaming;
};

static void dsi_reset(void __iomem *base)
{
	writel(0, base + DSI_CTRL);
	writel(CLK_ENABLE_ALL, base + DSI_CLK_CTRL);
	writel(1, base + DSI_RESET);
	mdelay(20);
	writel(0, base + DSI_RESET);
}

static ssize_t dsi_transfer(struct mipi_dsi_host *host, const struct mipi_dsi_msg *msg)
{
	struct qcom_dsi *dsi = container_of(host, struct qcom_dsi, host);
	const u8 *data = msg->tx_buf;
	void __iomem *base = dsi->base;
	u32 packet, status;
	int ret;

	if (!dsi->cmd || msg->channel || msg->rx_len ||
	    !(msg->flags & MIPI_DSI_MSG_USE_LPM) || !data ||
	    !((msg->type == MIPI_DSI_DCS_SHORT_WRITE && msg->tx_len == 1) ||
	      (msg->type == MIPI_DSI_DCS_SHORT_WRITE_PARAM && msg->tx_len == 2)))
		return -EOPNOTSUPP;

	/* Qualcomm DMA packets store parameters before the data type. */
	packet = DMA_LAST_PACKET | msg->type << 16 | data[0];
	if (msg->tx_len == 2)
		packet |= data[1] << 8;
	*(u32 *)dsi->cmd = cpu_to_le32(packet);
	flush_dcache_range(dsi->cmd, dsi->cmd + ARCH_DMA_MINALIGN);

	writel(INTR_DMA_DONE | INTR_ERROR | INTR_DMA_MASK, base + DSI_INTR_CTRL);
	writel(dsi->cmd, base + DSI_DMA_BASE);
	writel(sizeof(packet), base + DSI_DMA_LEN);
	writel(1, base + DSI_TRIG_DMA);
	ret = readl_poll_sleep_timeout(base + DSI_INTR_CTRL, status,
				       status & (INTR_DMA_DONE | INTR_ERROR), 10, 50000);
	writel(INTR_DMA_DONE | INTR_ERROR, base + DSI_INTR_CTRL);
	if (ret || (status & INTR_ERROR)) {
		dev_err(dsi->peripheral.dev, "DCS %#x failed, status %#x\n", data[0], status);
		return ret ? ret : -EIO;
	}

	return msg->tx_len;
}

static const struct mipi_dsi_host_ops dsi_host_ops = {
	.transfer = dsi_transfer,
};

static void dsi_setup(struct qcom_dsi *dsi, const struct display_timing *t,
		      const struct qcom_dsi_phy_config *cfg)
{
	void __iomem *base = dsi->base;
	u32 x = t->hsync_len.typ + t->hback_porch.typ;
	u32 y = t->vsync_len.typ + t->vback_porch.typ;
	u32 h = x + t->hactive.typ;
	u32 v = y + t->vactive.typ;

	/* DSI uses exclusive active ends and totals minus one. */
	writel(h << 16 | x, base + DSI_ACTIVE_H);
	writel(v << 16 | y, base + DSI_ACTIVE_V);
	writel((v + t->vfront_porch.typ - 1) << 16 | (h + t->hfront_porch.typ - 1),
	       base + DSI_TOTAL);
	writel(t->hsync_len.typ << 16, base + DSI_ACTIVE_HSYNC);
	writel(0, base + DSI_ACTIVE_VSYNC_HPOS);
	writel(t->vsync_len.typ << 16, base + DSI_ACTIVE_VSYNC_VPOS);
	writel(VID_BLLP_POWER_STOP | VID_EOF_BLLP_POWER_STOP | VID_BURST | VID_RGB888,
	       base + DSI_VID_CFG0);
	writel(0, base + DSI_VID_CFG1);
	writel(DMA_FROM_MEMORY | DMA_LOW_POWER, base + DSI_CMD_DMA_CTRL);
	writel(TRIG_TE | TRIG_BLOCK_WITHIN_FRAME | TRIG_SW, base + DSI_TRIG_CTRL);
	writel(cfg->clk_post << 8 | cfg->clk_pre, base + DSI_CLKOUT_TIMING);
	writel(!(dsi->peripheral.mode_flags & MIPI_DSI_MODE_EOT_PACKET),
	       base + DSI_EOT_PACKET_CTRL);
	writel(0x13ff3fe0, base + DSI_ERR_INT_MASK0);
	writel(0, base + DSI_LANE_SWAP_CTRL);
	writel(FORCE_CLOCK_HS, base + DSI_LANE_CTRL);
	writel(CTRL_CLOCK | CTRL_FOUR_LANES | CTRL_CMD | CTRL_ENABLE, base + DSI_CTRL);
}

static int dsi_read_timing(struct udevice *dev, struct display_timing *timing)
{
	struct qcom_dsi *dsi = dev_get_priv(dev);

	return panel_get_display_timing(dsi->panel, timing);
}

static void dsi_disable_clocks(struct qcom_dsi *dsi, int first, int end)
{
	while (end > first)
		clk_disable(&dsi->clocks[--end]);
}

static int dsi_enable_clocks(struct qcom_dsi *dsi, int first, int end)
{
	int i, ret;

	for (i = first; i < end; i++) {
		ret = clk_enable(&dsi->clocks[i]);
		if (ret) {
			dsi_disable_clocks(dsi, first, i);
			return ret;
		}
	}

	return 0;
}

static int dsi_power_on(struct qcom_dsi *dsi, struct qcom_dsi_phy_config *cfg)
{
	int ret;

	ret = regulator_set_enable_if_allowed(dsi->vdda, true);
	if (ret)
		return ret;
	ret = regulator_set_enable(dsi->refgen, true);
	if (ret)
		goto disable_vdda;
	ret = dsi_enable_clocks(dsi, DSI_AHB, DSI_BYTE);
	if (ret)
		goto disable_refgen;
	ret = generic_phy_init(&dsi->phy);
	if (ret)
		goto disable_bus;

	writel(1, dsi->base + DSI_PHY_RESET);
	udelay(1000);
	writel(0, dsi->base + DSI_PHY_RESET);
	udelay(100);
	ret = generic_phy_configure(&dsi->phy, cfg);
	if (ret) {
		dev_err(dsi->peripheral.dev, "PHY configuration failed: %d\n", ret);
		goto exit_phy;
	}
	ret = generic_phy_power_on(&dsi->phy);
	if (ret) {
		dev_err(dsi->peripheral.dev, "PLL failed to lock: %d\n", ret);
		goto exit_phy;
	}
	ret = dsi_enable_clocks(dsi, DSI_BYTE, DSI_NUM_CLOCKS);
	if (ret)
		goto power_off;

	return 0;

power_off:
	generic_phy_power_off(&dsi->phy);
exit_phy:
	generic_phy_exit(&dsi->phy);
disable_bus:
	dsi_disable_clocks(dsi, DSI_AHB, DSI_BYTE);
disable_refgen:
	regulator_set_enable(dsi->refgen, false);
disable_vdda:
	regulator_set_enable_if_allowed(dsi->vdda, false);

	return ret;
}

static void dsi_power_off(struct qcom_dsi *dsi)
{
	dsi_disable_clocks(dsi, DSI_BYTE, DSI_NUM_CLOCKS);
	generic_phy_power_off(&dsi->phy);
	generic_phy_exit(&dsi->phy);
	dsi_disable_clocks(dsi, DSI_AHB, DSI_BYTE);
	regulator_set_enable(dsi->refgen, false);
	regulator_set_enable_if_allowed(dsi->vdda, false);
}

static int dsi_enable(struct udevice *dev, int bpp, const struct display_timing *timing)
{
	struct qcom_dsi *dsi = dev_get_priv(dev);
	struct qcom_dsi_phy_config cfg = { 0 };
	phys_addr_t cmd = SZ_4G;
	int ret;

	if (bpp != 24 || dsi->peripheral.lanes != DSI_LANES || !timing->pixelclock.typ)
		return -EINVAL;

	cfg.pixel_div = bpp / DSI_LANES;
	if (timing->pixelclock.typ > U32_MAX / cfg.pixel_div)
		return -ERANGE;
	cfg.bit_rate = timing->pixelclock.typ * cfg.pixel_div;
	ret = dsi_power_on(dsi, &cfg);
	if (ret)
		return ret;

	/* The command DMA engine has a 32-bit address register. */
	ret = lmb_alloc_mem(LMB_MEM_ALLOC_MAX, SZ_4K, &cmd, SZ_4K, LMB_NOOVERWRITE);
	if (ret)
		goto power_off;
	dsi->cmd = cmd;
	dsi_reset(dsi->base);
	dsi_setup(dsi, timing, &cfg);
	ret = panel_enable_backlight(dsi->panel);
	if (ret) {
		dsi_reset(dsi->base);
	} else {
		clrsetbits_le32(dsi->base + DSI_CTRL, CTRL_CMD, CTRL_VIDEO);
		dsi->streaming = true;
	}

	dsi->cmd = 0;
	lmb_free(cmd, SZ_4K, LMB_NOOVERWRITE);
	if (!ret)
		return 0;

power_off:
	dsi_power_off(dsi);
	return ret;
}

static int dsi_remove(struct udevice *dev)
{
	struct qcom_dsi *dsi = dev_get_priv(dev);

	if (!dsi->streaming)
		return 0;

	dsi_reset(dsi->base);
	dsi_power_off(dsi);
	dsi->streaming = false;

	return 0;
}

static int dsi_probe(struct udevice *dev)
{
	static const char * const names[DSI_NUM_CLOCKS] = {
		"iface", "bus", "core", "byte", "byte_intf", "pixel",
	};
	struct qcom_dsi *dsi = dev_get_priv(dev);
	struct mipi_dsi_panel_plat *plat;
	int i, ret;

	dsi->base = dev_read_addr_ptr(dev);
	if (!dsi->base)
		return -EINVAL;

	ret = device_get_supply_regulator(dev, "vdda-supply", &dsi->vdda);
	if (ret)
		return ret;
	ret = device_get_supply_regulator(dev, "refgen-supply", &dsi->refgen);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		ret = clk_get_by_name(dev, names[i], &dsi->clocks[i]);
		if (ret)
			return ret;
	}
	ret = generic_phy_get_by_index(dev, 0, &dsi->phy);
	if (ret)
		return ret;

	ret = qcom_mdss_get_sink(dev, UCLASS_PANEL, DSI_LANES, &dsi->panel);
	if (ret)
		return ret;
	plat = dev_get_plat(dsi->panel);
	if (!plat || plat->lanes != DSI_LANES || plat->format != MIPI_DSI_FMT_RGB888 ||
	    dev_read_u32_default(dsi->panel, "reg", ~0U) ||
	    (plat->mode_flags & ~(MIPI_DSI_MODE_LPM | MIPI_DSI_MODE_EOT_PACKET)) !=
	    (MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST))
		return -EOPNOTSUPP;

	dsi->host.ops = &dsi_host_ops;
	dsi->peripheral.host = &dsi->host;
	dsi->peripheral.dev = dev;
	dsi->peripheral.lanes = plat->lanes;
	dsi->peripheral.format = plat->format;
	dsi->peripheral.mode_flags = plat->mode_flags;
	plat->device = &dsi->peripheral;

	return 0;
}

static const struct dm_display_ops dsi_ops = {
	.read_timing = dsi_read_timing,
	.enable = dsi_enable,
};

static const struct udevice_id dsi_ids[] = {
	{ .compatible = "qcom,sc7280-dsi-ctrl" },
	{ }
};

U_BOOT_DRIVER(qcom_dsi) = {
	.name = "qcom_dsi",
	.id = UCLASS_DISPLAY,
	.of_match = dsi_ids,
	.bind = dm_scan_fdt_dev,
	.probe = dsi_probe,
	.remove = dsi_remove,
	.ops = &dsi_ops,
	.priv_auto = sizeof(struct qcom_dsi),
	.flags = DM_FLAG_DEFAULT_PD_CTRL_OFF,
};
