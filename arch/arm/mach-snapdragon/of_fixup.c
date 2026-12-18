// SPDX-License-Identifier: GPL-2.0+
/*
 * OF_LIVE devicetree fixup.
 *
 * This file implements runtime fixups for Qualcomm DT to improve
 * compatibility with U-Boot. This includes adjusting the USB nodes
 * to only use USB high-speed if SSPHY driver is not available.
 *
 * We use OF_LIVE for this rather than early FDT fixup for a couple
 * of reasons: it has a much nicer API, is most likely more efficient,
 * and our changes are only applied to U-Boot. This allows us to use a
 * DT designed for Linux, run U-Boot with a modified version, and then
 * boot Linux with the original FDT.
 *
 * Copyright (c) 2024 Linaro Ltd.
 *   Author: Casey Connolly <casey.connolly@linaro.org>
 */

#define pr_fmt(fmt) "of_fixup: " fmt

#include <asm/io.h>
#include <dt-bindings/input/linux-event-codes.h>
#include <dm/of_access.h>
#include <dm/of.h>
#include <dm/device.h>
#include <dm/lists.h>
#include <event.h>
#include <fdt_support.h>
#include <linux/bitops.h>
#include <linux/ctype.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linker_lists.h>
#include <stdlib.h>
#include <tee/optee.h>
#include <time.h>

/**
 * find_ssphy_node() - Find the super-speed PHY node referenced by DWC3
 * @dwc3: DWC3 device node
 *
 * Returns: Pointer to SS-PHY node if found, NULL otherwise
 */
static struct device_node *find_ssphy_node(struct device_node *dwc3)
{
	const __be32 *phandles;
	const char *phy_name;
	int len, i, ret;

	phandles = of_get_property(dwc3, "phys", &len);
	if (!phandles)
		return NULL;

	len /= sizeof(*phandles);

	/* Iterate through PHY phandles to find the SS-PHY */
	for (i = 0; i < len; i++) {
		ret = of_property_read_string_index(dwc3, "phy-names", i, &phy_name);
		if (ret)
			continue;

		/* Check if this is the super-speed PHY */
		if (!strncmp("usb3-phy", phy_name, strlen("usb3-phy")) ||
		    !strncmp("usb3_phy", phy_name, strlen("usb3_phy"))) {
			return of_find_node_by_phandle(NULL, be32_to_cpu(phandles[i]));
		}
	}

	return NULL;
}

/**
 * has_driver_for_node() - Check if any PHY driver can bind to this node
 * @np: Device node to check
 *
 * Returns: true if a PHY driver with matching compatible string exists, false otherwise
 */
static bool has_driver_for_node(struct device_node *np)
{
	struct driver *driver = ll_entry_start(struct driver, driver);
	const int n_ents = ll_entry_count(struct driver, driver);
	const char *compat_list, *compat;
	int compat_length, i;
	struct driver *entry;

	if (!np)
		return false;

	/* Get compatible strings from the node */
	compat_list = of_get_property(np, "compatible", &compat_length);
	if (!compat_list)
		return false;

	/* Check each compatible string against PHY drivers only */
	for (i = 0; i < compat_length; i += strlen(compat) + 1) {
		compat = compat_list + i;

		/* Iterate through all registered drivers */
		for (entry = driver; entry != driver + n_ents; entry++) {
			const struct udevice_id *of_match = entry->of_match;

			/* Skip non-PHY drivers to improve performance */
			if (entry->id != UCLASS_PHY)
				continue;

			if (!of_match)
				continue;

			while (of_match->compatible) {
				if (!strcmp(of_match->compatible, compat)) {
					debug("Found PHY driver '%s' for SS-PHY compatible '%s'\n",
					      entry->name, compat);
					return true;
				}
				of_match++;
			}
		}
	}

	return false;
}

#define QCOM_DWC3_MP_MAX_PHYS	8

/*
 * Multiport controllers: drop every super-speed PHY which has no driver and
 * keep all the high-speed ones. If anything was dropped the whole controller
 * is limited to high-speed, as the pipe clock mux is shared by all ports.
 */
static int fixup_qcom_dwc3_mp(struct device_node *glue_np,
			      struct device_node *dwc3)
{
	const int names_size = QCOM_DWC3_MP_MAX_PHYS * 8;
	int len, i, ret, count = 0, names_len = 0;
	__be32 *new_phys;
	char *new_names;
	const __be32 *phandles;
	const char *name;

	phandles = of_get_property(dwc3, "phys", &len);
	if (!phandles)
		return 0;
	len /= sizeof(*phandles);
	if (len > QCOM_DWC3_MP_MAX_PHYS)
		return -E2BIG;

	/* The live tree keeps pointers to the property values: never freed */
	new_phys = calloc(QCOM_DWC3_MP_MAX_PHYS, sizeof(*new_phys));
	new_names = calloc(1, names_size);
	if (!new_phys || !new_names)
		return -ENOMEM;

	for (i = 0; i < len; i++) {
		ret = of_property_read_string_index(dwc3, "phy-names", i, &name);
		if (ret)
			return ret;

		if (!strncmp(name, "usb3-", 5) &&
		    !has_driver_for_node(of_find_node_by_phandle(NULL, be32_to_cpu(phandles[i]))))
			continue;

		if (names_len + strlen(name) + 1 > names_size)
			return -E2BIG;

		new_phys[count++] = phandles[i];
		strcpy(new_names + names_len, name);
		names_len += strlen(name) + 1;
	}

	if (count == len)
		return 0;

	debug("Applying USB high-speed fixup to multiport %s\n", dwc3->name);

	ret = of_write_prop(dwc3, "phys", count * sizeof(*new_phys), new_phys);
	if (ret)
		return ret;

	ret = of_write_prop(dwc3, "phy-names", names_len, new_names);
	if (ret)
		return ret;

	ret = of_write_prop(glue_np, "qcom,select-utmi-as-pipe-clk", 0, NULL);
	if (ret)
		return ret;

	return of_write_prop(dwc3, "maximum-speed", strlen("high-speed") + 1, "high-speed");
}

static int fixup_qcom_dwc3(struct device_node *root, struct device_node *glue_np, bool flat)
{
	struct device_node *dwc3, *ssphy_np;
	int ret, len, hsphy_idx = 1;
	const __be32 *phandles;
	const char *second_phy_name;

	/* New DT flattens the glue and controller into a single node. */
	if (flat) {
		dwc3 = glue_np;
		debug("%s uses flat DT\n", glue_np->name);
	} else {
		/* Find the DWC3 node itself */
		dwc3 = of_find_compatible_node(glue_np, NULL, "snps,dwc3");
		if (!dwc3) {
			log_err("Failed to find dwc3 node\n");
			return -ENOENT;
		}
	}

	debug("Checking USB configuration for %s\n", dwc3->name);

	phandles = of_get_property(dwc3, "phys", &len);
	len /= sizeof(*phandles);
	if (len == 1) {
		debug("Only one phy, not a superspeed controller\n");
		return 0;
	}

	/* Multiport controllers name their PHYs "usb2-N" and "usb3-N" */
	if (!of_property_read_string_index(dwc3, "phy-names", 0, &second_phy_name) &&
	    !strncmp(second_phy_name, "usb2-", 5) && isdigit(second_phy_name[5]))
		return fixup_qcom_dwc3_mp(glue_np, dwc3);

	/* Figure out if the superspeed phy is present */
	ret = of_property_read_string_index(dwc3, "phy-names", 1, &second_phy_name);
	if (ret == -ENODATA) {
		debug("Only one phy, not a super-speed controller\n");
		return 0;
	} else if (ret) {
		log_err("Failed to read second phy name: %d\n", ret);
		return ret;
	}

	/* Find the super-speed PHY node and check if a driver is available */
	ssphy_np = find_ssphy_node(dwc3);
	if (ssphy_np && has_driver_for_node(ssphy_np)) {
		debug("Skipping USB fixup for %s (SS-PHY driver available)\n",
		      dwc3->name);
		return 0;
	}

	/* No driver available - apply the fixup */
	debug("Applying USB high-speed fixup to %s\n", dwc3->name);

	/* Tell the glue driver to configure the wrapper for high-speed only operation */
	ret = of_write_prop(glue_np, "qcom,select-utmi-as-pipe-clk", 0, NULL);
	if (ret) {
		log_err("Failed to add property 'qcom,select-utmi-as-pipe-clk': %d\n", ret);
		return ret;
	}

	/*
	 * Determine which phy is the superspeed phy by checking the name of the second phy
	 * since it is typically the superspeed one.
	 */
	if (!strncmp("usb3-phy", second_phy_name, strlen("usb3-phy")))
		hsphy_idx = 0;

	/* Overwrite the "phys" property to only contain the high-speed phy */
	ret = of_write_prop(dwc3, "phys", sizeof(*phandles), phandles + hsphy_idx);
	if (ret) {
		log_err("Failed to overwrite 'phys' property: %d\n", ret);
		return ret;
	}

	/* Overwrite "phy-names" to only contain a single entry */
	ret = of_write_prop(dwc3, "phy-names", strlen("usb2-phy") + 1, "usb2-phy");
	if (ret) {
		log_err("Failed to overwrite 'phy-names' property: %d\n", ret);
		return ret;
	}

	ret = of_write_prop(dwc3, "maximum-speed", strlen("high-speed") + 1, "high-speed");
	if (ret) {
		log_err("Failed to set 'maximum-speed' property: %d\n", ret);
		return ret;
	}

	return 0;
}

static void fixup_usb_nodes(struct device_node *root)
{
	struct device_node *glue_np = root, *tmp;
	int ret;
	bool flat;

	while (true) {
		flat = false;
		/* First check for the old DT format with glue node then the new flattened format */
		tmp = of_find_compatible_node(glue_np, NULL, "qcom,dwc3");
		if (!tmp) {
			tmp = of_find_compatible_node(glue_np, NULL, "qcom,snps-dwc3");
			flat = !!tmp;
		}
		if (!tmp)
			break;
		glue_np = tmp;

		if (!of_device_is_available(glue_np))
			continue;
		ret = fixup_qcom_dwc3(root, glue_np, flat);
		if (ret)
			log_warning("Failed to fixup node %s: %d\n", glue_np->name, ret);
	}
}

static void add_optee_node(struct device_node *root)
{
	struct device_node *fw = NULL, *optee = NULL;
	int ret;

	fw = of_find_node_by_path("/firmware");
	if (!fw) {
		log_err("Failed to find /firmware node\n");
		return;
	}

	ret = of_add_subnode(fw, "optee", strlen("optee") + 1, &optee);
	if (ret) {
		log_err("Failed to add 'optee' subnode: %d\n", ret);
		return;
	}

	ret = of_write_prop(optee, "compatible", strlen("linaro,optee-tz") + 1,
			    "linaro,optee-tz");
	if (ret) {
		log_err("Failed to add optee 'compatible' property: %d\n", ret);
		return;
	}

	ret = of_write_prop(optee, "method", strlen("smc") + 1, "smc");
	if (ret) {
		log_err("Failed to add optee 'method' property: %d\n", ret);
		return;
	}
}

/*
 * Radxa SC8280XP boards have a socketed UFS module. Its presence is signalled
 * on TLMM GPIO 10, which the module ties to ground. The vendor firmware checks
 * the same pin before bringing up UFS. Without a module the host controller
 * and PHY are disabled so that we don't waste time (and print errors) trying
 * to bring up a link.
 */
#define SC8280XP_TLMM_BASE		0x0f100000
#define TLMM_GPIO_CFG(n)		(SC8280XP_TLMM_BASE + (n) * 0x1000)
#define TLMM_GPIO_IN_OUT(n)		(SC8280XP_TLMM_BASE + (n) * 0x1000 + 0x4)
#define TLMM_GPIO_CFG_PULL_UP		3
#define RADXA_Q8_UFS_DET_GPIO		10

static const char * const radxa_q8_ufs_nodes[] = {
	"/soc@0/ufshc@1d84000",
	"/soc@0/phy@1d87000",
};

static void fixup_radxa_q8_ufs(struct device_node *root)
{
	struct device_node *np;
	int i, ret;

	if (!of_device_is_compatible(root, "radxa,dragon-q8b", NULL, NULL))
		return;

	/* GPIO function, input, 2mA, pull-up */
	writel(TLMM_GPIO_CFG_PULL_UP, TLMM_GPIO_CFG(RADXA_Q8_UFS_DET_GPIO));
	udelay(100);
	if (!(readl(TLMM_GPIO_IN_OUT(RADXA_Q8_UFS_DET_GPIO)) & BIT(0))) {
		debug("UFS module present\n");
		return;
	}

	debug("No UFS module, disabling UFS\n");
	for (i = 0; i < ARRAY_SIZE(radxa_q8_ufs_nodes); i++) {
		np = of_find_node_by_path(radxa_q8_ufs_nodes[i]);
		if (!np)
			continue;
		ret = of_write_prop(np, "status", strlen("disabled") + 1, "disabled");
		if (ret)
			log_warning("Failed to disable %s: %d\n", np->name, ret);
	}
}

#define time_call(func, ...) \
	do { \
		u64 start = timer_get_us(); \
		func(__VA_ARGS__); \
		debug(#func " took %lluus\n", timer_get_us() - start); \
	} while (0)

static int qcom_of_fixup_nodes(void * __maybe_unused ctx, struct event *event)
{
	struct device_node *root = event->data.of_live_built.root;

	time_call(fixup_usb_nodes, root);
	time_call(fixup_radxa_q8_ufs, root);

	if (IS_ENABLED(CONFIG_OPTEE) && is_optee_smc_api())
		time_call(add_optee_node, root);

	return 0;
}

EVENT_SPY_FULL(EVT_OF_LIVE_BUILT, qcom_of_fixup_nodes);
