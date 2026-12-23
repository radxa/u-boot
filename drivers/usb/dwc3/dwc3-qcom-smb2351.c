// SPDX-License-Identifier: GPL-2.0
/*
 * Type-C role detection for Qualcomm SMB2351 in autonomous mode.
 */

#include <dm.h>
#include <dm/ofnode_graph.h>
#include <power/pmic.h>

#include "dwc3-generic.h"

#define TYPEC_SNK_STATUS		0x06
#define TYPEC_SNK_RP			GENMASK(3, 1)
#define TYPEC_SRC_STATUS		0x08
#define TYPEC_SRC_RD_OPEN		BIT(3)
#define TYPEC_SRC_RD_RA			BIT(2)
#define TYPEC_MISC_STATUS		0x0b
#define TYPEC_SRC_MODE			BIT(6)
#define TYPEC_VBUS_DETECT		BIT(5)
#define TYPEC_VBUS_ERROR		BIT(4)
#define TYPEC_DEBOUNCE_DONE		BIT(3)
#define TYPEC_CC_ATTACHED		BIT(0)

int dwc3_qcom_smb2351_get_role(ofnode node)
{
	ofnode typec = ofnode_graph_get_remote_node(node, 0, -1);
	struct udevice *pmic;
	u32 base;
	int ret;

	if (!ofnode_valid(typec) ||
	    !ofnode_device_is_compatible(typec, "qcom,smb2351-typec"))
		return -ENODEV;

	ret = ofnode_read_u32(typec, "reg", &base);
	if (ret)
		return ret;
	ret = uclass_get_device_by_ofnode(UCLASS_PMIC, ofnode_get_parent(typec), &pmic);
	if (ret)
		return ret;

	/* The PMIC handles DRP toggling and VBUS while ADSP is offline. */
	ret = pmic_reg_read(pmic, base + TYPEC_MISC_STATUS);
	if (ret < 0)
		return ret;
	if (!(ret & TYPEC_CC_ATTACHED) || !(ret & TYPEC_DEBOUNCE_DONE) ||
	    (ret & TYPEC_VBUS_ERROR))
		return USB_DR_MODE_UNKNOWN;

	if (ret & TYPEC_SRC_MODE) {
		ret = pmic_reg_read(pmic, base + TYPEC_SRC_STATUS);
		if (ret < 0)
			return ret;
		if (ret & (TYPEC_SRC_RD_OPEN | TYPEC_SRC_RD_RA))
			return USB_DR_MODE_HOST;
	} else if (ret & TYPEC_VBUS_DETECT) {
		ret = pmic_reg_read(pmic, base + TYPEC_SNK_STATUS);
		if (ret < 0)
			return ret;
		if (ret & TYPEC_SNK_RP)
			return USB_DR_MODE_PERIPHERAL;
	}

	return USB_DR_MODE_UNKNOWN;
}
