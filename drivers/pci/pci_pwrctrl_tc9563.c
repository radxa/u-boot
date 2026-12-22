// SPDX-License-Identifier: GPL-2.0-only
/*
 * Toshiba TC9563 (QPS615) PCIe switch power sequencing
 *
 * Based on Linux drivers/pci/pwrctrl/pci-pwrctrl-tc9563.c
 * Copyright (c) 2024 Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include <dm.h>
#include <i2c.h>
#include <pci.h>
#include <pci_pwrctrl.h>
#include <pwrseq.h>
#include <asm/gpio.h>
#include <dm/device_compat.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <power/regulator.h>

#define TC9563_GPIO_CONFIG		0x801208
#define TC9563_RESET_GPIO		0x801210
#define TC9563_PERST_MASK		(BIT(2) | BIT(3))
#define TC9563_ETH_DELAY		0x8200d8
#define TC9563_ETH_L0S_MASK		GENMASK(17, 13)
#define TC9563_ETH_L1_MASK		GENMASK(27, 18)
#define TC9563_PORT_L0S_DELAY		0x82496c
#define TC9563_PORT_L1_DELAY		0x824970
#define TC9563_NFTS_GEN1		0x824978
#define TC9563_NFTS_GEN2		0x82497c
#define TC9563_LANE_ACCESS		0x828000
#define TC9563_RATE_OVERRIDE		0x828040
#define TC9563_RATE_CHANGE		0x828050
#define TC9563_TX_MARGIN		0x828234
#define TC9563_DFE_PD_MASK		0x828254
#define TC9563_DFE_ENABLE		0x828a04
#define TC9563_DFE_EQ0_MODE		0x828a08
#define TC9563_DFE_EQ1_MODE		0x828a0c
#define TC9563_DFE_EQ2_MODE		0x828a14
#define TC9563_POWER_CONTROL		0x82b09c
#define TC9563_POWER_OVERRIDE		0x82b2c8
#define TC9563_PORT_SELECT		0x82c02c
#define TC9563_PORT_ACCESS		0x82c030

#define TC9563_OSC_STABLE_MS		10
#define TC9563_DELAY_UNIT_NS		256
#define TC9563_TX_MIN_UV		400000
#define TC9563_TX_STEP_UV		3125

enum tc9563_port {
	TC9563_USP,
	TC9563_DSP1,
	TC9563_DSP2,
	TC9563_VDSP,
	TC9563_ETH,
};

/* The PHY selector differs from the port bit mask for DSP2. */
static const u8 tc9563_phy_sel[] = {
	[TC9563_USP] = BIT(0),
	[TC9563_DSP1] = BIT(1),
	[TC9563_DSP2] = BIT(3),
};

static const char *const tc9563_supplies[] = {
	"vddc-supply", "vdd18-supply", "vdd09-supply",
	"vddio1-supply", "vddio2-supply", "vddio18-supply",
};

struct tc9563 {
	struct udevice *supplies[ARRAY_SIZE(tc9563_supplies)];
	struct udevice *chip;
	struct gpio_desc *resx;
	bool powered;
};

struct tc9563_reg {
	u32 reg;
	u32 val;
};

/* The I2C offset is 24-bit big endian, register data is 32-bit little endian. */
static int tc9563_write(struct tc9563 *priv, u32 reg, u32 val)
{
	__le32 data = cpu_to_le32(val);

	return dm_i2c_write(priv->chip, reg, (const u8 *)&data, sizeof(data));
}

static int tc9563_write_seq(struct tc9563 *priv, const struct tc9563_reg *seq, int count)
{
	int i, ret;

	for (i = 0; i < count; i++) {
		ret = tc9563_write(priv, seq[i].reg, seq[i].val);
		if (ret)
			return ret;
	}

	return 0;
}

static int tc9563_reset_ports(struct tc9563 *priv, bool assert_reset)
{
	int ret;

	ret = tc9563_write(priv, TC9563_GPIO_CONFIG, (u32)~TC9563_PERST_MASK);
	if (ret)
		return ret;

	return tc9563_write(priv, TC9563_RESET_GPIO, assert_reset ? 0 : TC9563_PERST_MASK);
}

/* Vendor PHY power-down sequence for an unused external downstream port. */
static int tc9563_disable_port(struct tc9563 *priv, enum tc9563_port port)
{
	const struct tc9563_reg select[] = {
		{ TC9563_PORT_ACCESS, tc9563_phy_sel[port] },
		{ TC9563_LANE_ACCESS, port == TC9563_DSP1 ? 0x3 : 0x1 },
		{ TC9563_POWER_CONTROL, 0x014f4804 },
		{ TC9563_POWER_OVERRIDE, 0x1 },
		{ TC9563_PORT_ACCESS, port == TC9563_DSP1 ? 0x4 : 0x8 },
	};
	static const struct tc9563_reg power_down[] = {
		{ 0x82900c, 1 }, { 0x829010, 1 }, { 0x829018, 0 },
		{ 0x829020, 1 }, { 0x82902c, 1 }, { 0x829030, 1 },
		{ 0x82903c, 1 }, { 0x829058, 0 }, { 0x82905c, 1 },
		{ 0x829060, 1 }, { 0x8290cc, 1 }, { 0x8290d0, 1 },
		{ 0x8290d8, 1 }, { 0x8290e0, 1 }, { 0x8290e8, 1 },
		{ 0x8290ec, 1 }, { 0x8290f4, 1 }, { 0x82910c, 1 },
		{ 0x829110, 1 }, { 0x829114, 1 },
	};
	int ret;

	ret = tc9563_write_seq(priv, select, ARRAY_SIZE(select));
	if (ret)
		return ret;

	return tc9563_write_seq(priv, power_down, ARRAY_SIZE(power_down));
}

/* Both Ethernet functions share a delay register with unrelated fields. */
static int tc9563_eth_delays(struct tc9563 *priv, u32 l0s, u32 l1)
{
	__le32 data;
	u32 val;
	int ret;

	if (!FIELD_FIT(TC9563_ETH_L0S_MASK, l0s) || !FIELD_FIT(TC9563_ETH_L1_MASK, l1))
		return -ERANGE;

	ret = dm_i2c_read(priv->chip, TC9563_ETH_DELAY, (u8 *)&data, sizeof(data));
	if (ret)
		return ret;

	val = le32_to_cpu(data);
	if (l0s)
		val = u32_replace_bits(val, l0s, TC9563_ETH_L0S_MASK);
	if (l1)
		val = u32_replace_bits(val, l1, TC9563_ETH_L1_MASK);

	return tc9563_write(priv, TC9563_ETH_DELAY, val);
}

static int tc9563_set_delays(struct tc9563 *priv, ofnode node, enum tc9563_port port)
{
	u32 l0s, l1;
	int ret;

	l0s = ofnode_read_u32_default(node, "aspm-l0s-entry-delay-ns", 0);
	l1 = ofnode_read_u32_default(node, "aspm-l1-entry-delay-ns", 0);
	l0s /= TC9563_DELAY_UNIT_NS;
	l1 /= TC9563_DELAY_UNIT_NS;
	if (!l0s && !l1)
		return 0;

	if (port == TC9563_ETH)
		return tc9563_eth_delays(priv, l0s, l1);

	ret = tc9563_write(priv, TC9563_PORT_SELECT, BIT(port));
	if (ret)
		return ret;

	if (l0s) {
		ret = tc9563_write(priv, TC9563_PORT_L0S_DELAY, l0s);
		if (ret)
			return ret;
	}

	if (l1)
		return tc9563_write(priv, TC9563_PORT_L1_DELAY, l1);

	return 0;
}

static int tc9563_disable_dfe(struct tc9563 *priv, enum tc9563_port port)
{
	const struct tc9563_reg seq[] = {
		{ TC9563_PORT_ACCESS, tc9563_phy_sel[port] },
		{ TC9563_LANE_ACCESS, port == TC9563_DSP2 ? 1 : 3 },
		{ TC9563_DFE_ENABLE, 0 },
		{ TC9563_DFE_EQ0_MODE, 0x411 },
		{ TC9563_DFE_EQ1_MODE, 0x11 },
		{ TC9563_DFE_EQ2_MODE, 0x11 },
		{ TC9563_DFE_PD_MASK, 0x7 },
		{ TC9563_RATE_OVERRIDE, 0x10 },
		{ TC9563_RATE_CHANGE, port == TC9563_USP ? 0x1 : 0x21 },
		{ TC9563_RATE_CHANGE, 0 },
		{ TC9563_RATE_OVERRIDE, 0 },
	};

	return tc9563_write_seq(priv, seq, ARRAY_SIZE(seq));
}

static int tc9563_configure_port(struct tc9563 *priv, ofnode node, enum tc9563_port port)
{
	const u8 *nfts;
	int len, ret;
	u32 amp;

	if (!ofnode_is_enabled(node)) {
		if (port == TC9563_DSP1 || port == TC9563_DSP2)
			return tc9563_disable_port(priv, port);

		return 0;
	}

	ret = tc9563_set_delays(priv, node, port);
	if (ret)
		return ret;

	if (port == TC9563_VDSP) {
		ofnode child;

		ofnode_for_each_subnode(child, node) {
			if (ofnode_is_enabled(child))
				return tc9563_set_delays(priv, child, TC9563_ETH);
		}

		return 0;
	}

	amp = ofnode_read_u32_default(node, "toshiba,tx-amplitude-microvolt", 0);
	if (amp >= TC9563_TX_MIN_UV) {
		const struct tc9563_reg seq[] = {
			{ TC9563_PORT_ACCESS, tc9563_phy_sel[port] },
			{ TC9563_LANE_ACCESS, 0x3 },
			{ TC9563_TX_MARGIN, (amp - TC9563_TX_MIN_UV) / TC9563_TX_STEP_UV },
		};

		ret = tc9563_write_seq(priv, seq, ARRAY_SIZE(seq));
		if (ret)
			return ret;
	}

	nfts = ofnode_get_property(node, "n-fts", &len);
	if (nfts && len < 2)
		return -EINVAL;
	if (nfts && nfts[0]) {
		const struct tc9563_reg seq[] = {
			{ TC9563_PORT_SELECT, BIT(port) },
			{ TC9563_NFTS_GEN1, nfts[0] },
			{ TC9563_NFTS_GEN2, nfts[1] },
		};

		ret = tc9563_write_seq(priv, seq, ARRAY_SIZE(seq));
		if (ret)
			return ret;
	}

	if (ofnode_read_bool(node, "toshiba,no-dfe-support"))
		return tc9563_disable_dfe(priv, port);

	return 0;
}

static int tc9563_configure(struct udevice *dev)
{
	struct tc9563 *priv = dev_get_priv(dev);
	struct fdt_pci_addr addr;
	enum tc9563_port port;
	ofnode node;
	int ret;

	ret = tc9563_configure_port(priv, dev_ofnode(dev), TC9563_USP);
	if (ret)
		return ret;

	/* Use the PCI device number, even if ports are omitted or reordered. */
	dev_for_each_subnode(node, dev) {
		if (ofnode_read_pci_addr(node, FDT_PCI_SPACE_CONFIG, "reg", &addr, NULL))
			continue;

		port = PCI_DEV(addr.phys_hi);
		if (PCI_FUNC(addr.phys_hi) || port < TC9563_DSP1 || port > TC9563_VDSP)
			continue;

		ret = tc9563_configure_port(priv, node, port);
		if (ret)
			return ret;
	}

	return 0;
}

static int tc9563_power_off(struct udevice *dev, int count)
{
	struct tc9563 *priv = dev_get_priv(dev);
	int ret, err;

	ret = dm_gpio_set_value(priv->resx, 1);
	while (count) {
		err = regulator_disable(priv->supplies[--count]);
		if (!ret)
			ret = err;
	}
	priv->powered = false;

	return ret;
}

static int tc9563_set_power(struct udevice *dev, bool enable)
{
	struct tc9563 *priv = dev_get_priv(dev);
	int i, ret, err;
	ulong start;

	if (priv->powered == enable)
		return 0;

	if (!enable)
		return tc9563_power_off(dev, ARRAY_SIZE(priv->supplies));

	for (i = 0; i < ARRAY_SIZE(priv->supplies); i++) {
		ret = regulator_enable(priv->supplies[i]);
		if (ret)
			goto power_off;
	}

	start = timer_get_us();
	ret = dm_gpio_set_value(priv->resx, 0);
	if (ret)
		goto power_off;

	/* Wait for the internal oscillator after deasserting RESX#. */
	mdelay(TC9563_OSC_STABLE_MS);

	/* The first transfer out of reset can stall with SDA held low. */
	ret = tc9563_reset_ports(priv, true);
	if (ret) {
		dev_warn(dev, "First I2C access failed (%d), retrying\n", ret);
		ret = tc9563_reset_ports(priv, true);
	}
	if (ret)
		goto power_off;

	ret = tc9563_configure(dev);
	if (ret)
		goto power_off;

	pci_pwrctrl_wait_for_perst(start);
	ret = tc9563_reset_ports(priv, false);
	if (ret)
		goto power_off;

	priv->powered = true;

	return 0;

power_off:
	err = tc9563_power_off(dev, i);
	if (err)
		dev_warn(dev, "Failed to power off switch (%d)\n", err);

	return ret;
}

static int tc9563_probe(struct udevice *dev)
{
	struct tc9563 *priv = dev_get_priv(dev);
	struct ofnode_phandle_args args;
	struct udevice *bus;
	int i, ret;

	ret = dev_read_phandle_with_args(dev, "i2c-parent", NULL, 1, 0, &args);
	if (ret)
		return ret;
	if (args.args[0] > 0x7f)
		return -EINVAL;

	ret = uclass_get_device_by_ofnode(UCLASS_I2C, args.node, &bus);
	if (ret)
		return ret;

	ret = i2c_get_chip(bus, args.args[0], 3, &priv->chip);
	if (ret)
		return ret;

	/* A chip created earlier by an I2C command may use a different width. */
	ret = i2c_set_chip_offset_len(priv->chip, 3);
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(priv->supplies); i++) {
		ret = device_get_supply_regulator(dev, tc9563_supplies[i],
						  &priv->supplies[i]);
		if (ret)
			return ret;
	}

	priv->resx = devm_gpiod_get(dev, "resx", GPIOD_IS_OUT | GPIOD_IS_OUT_ACTIVE);

	return PTR_ERR_OR_ZERO(priv->resx);
}

static int tc9563_remove(struct udevice *dev)
{
	return tc9563_set_power(dev, false);
}

static const struct pwrseq_ops tc9563_ops = {
	.set_power = tc9563_set_power,
};

U_BOOT_DRIVER(tc9563_pwrctrl) = {
	.name		= "tc9563_pwrctrl",
	.id		= UCLASS_PWRSEQ,
	.ops		= &tc9563_ops,
	.probe		= tc9563_probe,
	.remove		= tc9563_remove,
	.priv_auto	= sizeof(struct tc9563),
};
