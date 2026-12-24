// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm reference generator shared by the DSI and USB PHYs. */

#include <dm.h>
#include <asm/io.h>
#include <power/regulator.h>

#define REFGEN_POWER_CTRL	0x80
#define REFGEN_ENABLE		BIT(0)

struct qcom_refgen {
	void __iomem *base;
	unsigned int users;
	bool inherited;
};

static int refgen_get_enable(struct udevice *dev)
{
	struct qcom_refgen *priv = dev_get_priv(dev);

	return !!(readl(priv->base + REFGEN_POWER_CTRL) & REFGEN_ENABLE);
}

static int refgen_set_enable(struct udevice *dev, bool enable)
{
	struct qcom_refgen *priv = dev_get_priv(dev);

	if (enable) {
		if (!priv->users++)
			setbits_le32(priv->base + REFGEN_POWER_CTRL, REFGEN_ENABLE);
	} else if (priv->users && !--priv->users && !priv->inherited) {
		clrbits_le32(priv->base + REFGEN_POWER_CTRL, REFGEN_ENABLE);
	}

	return 0;
}

static int refgen_probe(struct udevice *dev)
{
	struct qcom_refgen *priv = dev_get_priv(dev);

	priv->base = dev_read_addr_ptr(dev);
	if (!priv->base)
		return -EINVAL;
	priv->inherited = refgen_get_enable(dev);

	return 0;
}

static const struct dm_regulator_ops refgen_ops = {
	.get_enable = refgen_get_enable,
	.set_enable = refgen_set_enable,
};

static const struct udevice_id refgen_ids[] = {
	{ .compatible = "qcom,sm8250-refgen-regulator" },
	{ }
};

U_BOOT_DRIVER(qcom_refgen) = {
	.name = "qcom_refgen",
	.id = UCLASS_REGULATOR,
	.of_match = refgen_ids,
	.ops = &refgen_ops,
	.probe = refgen_probe,
	.priv_auto = sizeof(struct qcom_refgen),
};
