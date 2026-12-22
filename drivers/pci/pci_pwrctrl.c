// SPDX-License-Identifier: GPL-2.0+
/*
 * Power sequencing for devices described below a PCIe root port.
 */

#include <dm.h>
#include <pci_pwrctrl.h>
#include <pwrseq.h>
#include <dm/device-internal.h>
#include <dm/uclass-internal.h>

/*
 * Keep these matches separate from the drivers' of_match tables. After
 * link training, the PCI core must still bind the actual PCI function
 * described by this same node, including the bridge driver for a switch.
 */
static const struct driver *pci_pwrctrl_driver(ofnode node)
{
	if (CONFIG_IS_ENABLED(PCI_PWRCTRL_TC9563) &&
	    ofnode_device_is_compatible(node, "pci1179,0623"))
		return DM_DRIVER_GET(tc9563_pwrctrl);

	return NULL;
}

int pci_pwrctrl_power_on(struct udevice *host, ofnode port, struct udevice **seqp)
{
	const struct driver *drv;
	struct udevice *seq;
	ofnode node;
	int ret;

	*seqp = NULL;
	if (!ofnode_valid(port) || !ofnode_is_enabled(port))
		return 0;

	ofnode_for_each_subnode(node, port) {
		if (!ofnode_is_enabled(node))
			continue;

		drv = pci_pwrctrl_driver(node);
		if (!drv)
			continue;

		/* A child of the host would occupy a PCI device/function. */
		ret = uclass_find_device_by_ofnode(UCLASS_PWRSEQ, node, &seq);
		if (ret == -ENODEV)
			ret = device_bind(dev_get_parent(host), drv, drv->name,
					  NULL, node, &seq);
		if (ret)
			return ret;

		ret = device_probe(seq);
		if (ret)
			return ret;

		ret = pwrseq_set_power(seq, true);
		if (ret)
			return ret;

		*seqp = seq;
		break;
	}

	return 0;
}

int pci_pwrctrl_power_off(struct udevice *seq)
{
	return seq ? pwrseq_set_power(seq, false) : 0;
}
