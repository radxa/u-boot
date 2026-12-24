// SPDX-License-Identifier: GPL-2.0-only
/*
 * Radxa Display 10FHD AD003
 * Based on Linux panel-orisetech-ota7290b.c.
 * Copyright (c) 2025 Radxa Computer (Shenzhen) Co., Ltd.
 */

#include <backlight.h>
#include <dm.h>
#include <mipi_dsi.h>
#include <panel.h>
#include <asm/gpio.h>
#include <linux/delay.h>
#include <power/regulator.h>

struct radxa_panel {
	struct udevice *vccio;
	struct udevice *vdd;
	struct udevice *backlight;
	struct gpio_desc reset;
	bool enabled;
};

static int radxa_panel_timing(struct udevice *dev, struct display_timing *timing)
{
	*timing = (struct display_timing) {
		.pixelclock.typ = 160000000,
		.hactive.typ = 1200,
		.hfront_porch.typ = 80,
		.hsync_len.typ = 60,
		.hback_porch.typ = 4,
		.vactive.typ = 1920,
		.vfront_porch.typ = 35,
		.vsync_len.typ = 25,
		.vback_porch.typ = 4,
	};

	return 0;
}

static void radxa_panel_power_off(struct radxa_panel *panel)
{
	dm_gpio_set_value(&panel->reset, 0);
	regulator_set_enable_if_allowed(panel->vdd, false);
	regulator_set_enable_if_allowed(panel->vccio, false);
}

static int radxa_panel_enable(struct udevice *dev)
{
	struct mipi_dsi_panel_plat *plat = dev_get_plat(dev);
	struct radxa_panel *panel = dev_get_priv(dev);
	int i, ret;

	if (!plat->device)
		return -ENODEV;
	if (panel->enabled)
		return 0;

	ret = regulator_set_enable_if_allowed(panel->vccio, true);
	if (ret)
		return ret;
	ret = regulator_set_enable_if_allowed(panel->vdd, true);
	if (ret) {
		regulator_set_enable_if_allowed(panel->vccio, false);
		return ret;
	}

	/* The controller requires a high-low-high pulse after power-up. */
	for (i = 0; i < 3; i++) {
		ret = dm_gpio_set_value(&panel->reset, i != 1);
		if (ret)
			goto power_off;
		mdelay(100);
	}

	ret = mipi_dsi_dcs_exit_sleep_mode(plat->device);
	if (ret)
		goto power_off;
	mdelay(120);
	ret = mipi_dsi_dcs_set_display_on(plat->device);
	if (ret)
		goto power_off;
	mdelay(100);

	ret = backlight_enable(panel->backlight);
	if (ret)
		goto power_off;
	panel->enabled = true;

	return 0;

power_off:
	radxa_panel_power_off(panel);
	return ret;
}

static int radxa_panel_remove(struct udevice *dev)
{
	struct radxa_panel *panel = dev_get_priv(dev);

	if (panel->enabled) {
		backlight_set_brightness(panel->backlight, BACKLIGHT_OFF);
		radxa_panel_power_off(panel);
		panel->enabled = false;
	}

	return dm_gpio_free(dev, &panel->reset);
}

static int radxa_panel_probe(struct udevice *dev)
{
	struct mipi_dsi_panel_plat *plat = dev_get_plat(dev);
	struct radxa_panel *panel = dev_get_priv(dev);
	int ret;

	plat->lanes = 4;
	plat->format = MIPI_DSI_FMT_RGB888;
	/* U-Boot names the flag for disabling EoT MIPI_DSI_MODE_EOT_PACKET. */
	plat->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
			   MIPI_DSI_MODE_EOT_PACKET | MIPI_DSI_MODE_LPM;
	ret = device_get_supply_regulator(dev, "vccio-supply", &panel->vccio);
	if (ret)
		return ret;
	ret = device_get_supply_regulator(dev, "vdd-supply", &panel->vdd);
	if (ret)
		return ret;
	ret = uclass_get_device_by_phandle(UCLASS_PANEL_BACKLIGHT, dev, "backlight",
					   &panel->backlight);
	if (ret)
		return ret;

	return gpio_request_by_name(dev, "reset-gpios", 0, &panel->reset, GPIOD_IS_OUT);
}

static const struct panel_ops radxa_panel_ops = {
	.enable_backlight = radxa_panel_enable,
	.get_display_timing = radxa_panel_timing,
};

static const struct udevice_id radxa_panel_ids[] = {
	{ .compatible = "radxa,display-10fhd-ad003" },
	{ }
};

U_BOOT_DRIVER(radxa_10fhd) = {
	.name = "radxa_10fhd",
	.id = UCLASS_PANEL,
	.of_match = radxa_panel_ids,
	.probe = radxa_panel_probe,
	.remove = radxa_panel_remove,
	.ops = &radxa_panel_ops,
	.plat_auto = sizeof(struct mipi_dsi_panel_plat),
	.priv_auto = sizeof(struct radxa_panel),
};
