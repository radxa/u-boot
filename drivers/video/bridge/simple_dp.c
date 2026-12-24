// SPDX-License-Identifier: GPL-2.0+
/* Autonomous DisplayPort to HDMI bridges */

#include <dm.h>
#include <video_bridge.h>
#include <power/regulator.h>

static int simple_dp_attach(struct udevice *dev)
{
	struct udevice *supply;
	int ret;

	/* The RA620 only needs the default HPD pin state applied at probe. */
	if (!dev_get_driver_data(dev))
		return 0;

	/* The bridge has to be powered even to propagate hot plug detect. */
	ret = device_get_supply_regulator(dev, "vdd-supply", &supply);
	if (ret)
		return ret;

	if (regulator_get_enable(supply) > 0)
		return 0;

	return regulator_set_enable_if_allowed(supply, true);
}

static const struct video_bridge_ops simple_dp_ops = {
	.attach = simple_dp_attach,
};

static const struct udevice_id simple_dp_ids[] = {
	{ .compatible = "chrontel,ch7218a", .data = 1 },
	{ .compatible = "radxa,ra620" },
	{ }
};

U_BOOT_DRIVER(simple_dp) = {
	.name = "simple_dp",
	.id = UCLASS_VIDEO_BRIDGE,
	.of_match = simple_dp_ids,
	.ops = &simple_dp_ops,
};
