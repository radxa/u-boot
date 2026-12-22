// SPDX-License-Identifier: GPL-2.0
/*
 * Toshiba TC956x GPIO controller, exposed by PCI function 0.
 *
 * Based on the Linux TC956x GPIO driver.
 * Copyright (C) 2026 by RISCstar Solutions Corporation. All rights reserved.
 */

#include <dm.h>
#include <pci.h>
#include <asm/gpio.h>
#include <asm/io.h>

#define TC956X_GPIO_BASE	0x1200
#define TC956X_GPIO_COUNT	37
#define TC956X_GPIO_INPUT_ONLY	(GENMASK_ULL(24, 22) | GENMASK_ULL(28, 27) | \
				 BIT_ULL(31) | BIT_ULL(34))

struct tc956x_gpio_regs {
	u32 in[2];
	u32 dir[2];
	u32 out[2];
};

struct tc956x_gpio_priv {
	struct tc956x_gpio_regs *regs;
};

static int tc956x_gpio_request(struct udevice *dev, unsigned int offset,
			       const char *label)
{
	/* The PCI power controller owns PERST# on 2 and 3. */
	if (offset == 2 || offset == 3)
		return -EBUSY;
	if (offset == 20 || offset == 21)
		return -EINVAL;

	return 0;
}

static int tc956x_gpio_get_value(struct udevice *dev, unsigned int offset)
{
	struct tc956x_gpio_priv *priv = dev_get_priv(dev);

	return !!(readl(&priv->regs->in[offset / 32]) & BIT(offset % 32));
}

static int tc956x_gpio_set_value(struct udevice *dev, unsigned int offset,
				 int value)
{
	struct tc956x_gpio_priv *priv = dev_get_priv(dev);
	u32 mask = BIT(offset % 32);

	if (TC956X_GPIO_INPUT_ONLY & BIT_ULL(offset))
		return -EINVAL;

	clrsetbits_le32(&priv->regs->out[offset / 32], mask, value ? mask : 0);

	return 0;
}

static int tc956x_gpio_set_flags(struct udevice *dev, unsigned int offset,
				 ulong flags)
{
	struct tc956x_gpio_priv *priv = dev_get_priv(dev);
	u32 *dir = &priv->regs->dir[offset / 32];
	int ret;

	if (flags & (GPIOD_PULL_UP | GPIOD_PULL_DOWN | GPIOD_OPEN_DRAIN |
		     GPIOD_OPEN_SOURCE))
		return -EINVAL;

	if (flags & GPIOD_IS_OUT) {
		/* Set the level before driving a PHY reset line. */
		ret = tc956x_gpio_set_value(dev, offset, flags & GPIOD_IS_OUT_ACTIVE);
		if (ret)
			return ret;
		clrbits_le32(dir, BIT(offset % 32));
	} else if (flags & GPIOD_IS_IN) {
		setbits_le32(dir, BIT(offset % 32));
	}

	return 0;
}

static int tc956x_gpio_get_function(struct udevice *dev, unsigned int offset)
{
	struct tc956x_gpio_priv *priv = dev_get_priv(dev);

	if ((TC956X_GPIO_INPUT_ONLY & BIT_ULL(offset)) ||
	    (readl(&priv->regs->dir[offset / 32]) & BIT(offset % 32)))
		return GPIOF_INPUT;

	return GPIOF_OUTPUT;
}

static int tc956x_gpio_probe(struct udevice *dev)
{
	struct gpio_dev_priv *uc_priv = dev_get_uclass_priv(dev);
	struct tc956x_gpio_priv *priv = dev_get_priv(dev);

	priv->regs = dm_pci_map_bar(dev_get_parent(dev), PCI_BASE_ADDRESS_4,
				    TC956X_GPIO_BASE, sizeof(*priv->regs),
				    PCI_REGION_TYPE, PCI_REGION_MEM);
	if (!priv->regs)
		return -ENOMEM;

	uc_priv->gpio_count = TC956X_GPIO_COUNT;
	uc_priv->bank_name = dev_get_parent(dev)->name;

	return 0;
}

static const struct dm_gpio_ops tc956x_gpio_ops = {
	.request = tc956x_gpio_request,
	.get_value = tc956x_gpio_get_value,
	.set_value = tc956x_gpio_set_value,
	.set_flags = tc956x_gpio_set_flags,
	.get_function = tc956x_gpio_get_function,
};

U_BOOT_DRIVER(tc956x_gpio) = {
	.name = "tc956x_gpio",
	.id = UCLASS_GPIO,
	.ops = &tc956x_gpio_ops,
	.probe = tc956x_gpio_probe,
	.priv_auto = sizeof(struct tc956x_gpio_priv),
	/* Both Ethernet functions release their PHY reset lines on removal. */
	.flags = DM_FLAG_VITAL,
};
