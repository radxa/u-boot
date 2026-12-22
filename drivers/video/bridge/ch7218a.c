// SPDX-License-Identifier: GPL-2.0+
/* Chrontel CH7218A in standalone mode */

#include <dm.h>
#include <video_bridge.h>
#include <power/regulator.h>

static int ch7218a_attach(struct udevice *dev)
{
	struct udevice *supply;
	int ret;

	/* The bridge has to be powered even to propagate hot plug detect. */
	ret = device_get_supply_regulator(dev, "vdd-supply", &supply);
	if (ret)
		return ret;

	if (regulator_get_enable(supply) > 0)
		return 0;

	return regulator_set_enable_if_allowed(supply, true);
}

static const struct video_bridge_ops ch7218a_ops = {
	.attach = ch7218a_attach,
};

static const struct udevice_id ch7218a_ids[] = {
	{ .compatible = "chrontel,ch7218a" },
	{ }
};

U_BOOT_DRIVER(ch7218a) = {
	.name = "ch7218a",
	.id = UCLASS_VIDEO_BRIDGE,
	.of_match = ch7218a_ids,
	.ops = &ch7218a_ops,
};
