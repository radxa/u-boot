// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (c) 2026 Radxa Computer (Shenzhen) Co., Ltd.
 */

#include <dm.h>
#include <dm/device-internal.h>
#include <dm/ofnode.h>
#include <dm/uclass-internal.h>
#include <env.h>
#include <errno.h>
#include <gzip.h>
#include <image.h>
#include <lmb.h>
#include <asm/global_data.h>
#include <asm/system.h>
#include <linux/sizes.h>
#include <soc/qcom/smem.h>
#include <soc/qcom/socinfo.h>

#include "sc8280xp.h"

DECLARE_GLOBAL_DATA_PTR;

#define SC8280XP_SMEM_BASE	0x80900000
#define OS_FDT_SIZE		SZ_2M

/* XBL Loader translates the SKU in the carrier EEPROM to a CDT subtype. */
static const char *radxa_board_name(void)
{
	const struct socinfo *info;
	size_t len;
	u32 fmt;

	/* SMEM is common to all SC8280XP boards, including recovery. */
	if (!qcom_smem_is_available() &&
	    qcom_smem_init_region(SC8280XP_SMEM_BASE, SZ_2M))
		return NULL;

	info = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_HW_SW_BUILD_ID, &len);
	if (IS_ERR(info) ||
	    len < offsetof(struct socinfo, hw_plat_subtype) + sizeof(info->hw_plat_subtype))
		return NULL;

	fmt = le32_to_cpu(info->fmt);
	if (SOCINFO_MAJOR(fmt) || SOCINFO_MINOR(fmt) < 6)
		return NULL;

	switch (le32_to_cpu(info->hw_plat_subtype)) {
	case 0x20:
		return "sc8280xp-radxa-dragon-q8b";
	case 0x21:
		return "sc8280xp-radxa-dragonstation-6";
	case 0x22:
		return "sc8280xp-radxa-dragonbay-4-pro";
	default:
		return NULL;
	}
}

int board_fit_config_name_match(const char *name)
{
	const char *board = radxa_board_name();

	/* The first (default) FIT configuration is the serial recovery DT. */
	return board && !strcmp(name, board) ? 0 : -ENOENT;
}

static int radxa_load_os_fdt(const char *compat, void *dest)
{
	size_t size = os_dtbs_end - os_dtbs;
	const void *fit = os_dtbs;
	const void *data;
	const char *algo;
	int conf, node, hash, ret;
	ulong len;
	u8 comp;

	if (size < sizeof(struct fdt_header))
		return -ENOENT;

	ret = fit_check_format(fit, size);
	if (ret)
		return ret;

	conf = fit_conf_get_node(fit, compat);
	if (conf < 0)
		return -ENOENT;

	node = fit_conf_get_prop_node(fit, conf, FIT_FDT_PROP, IH_PHASE_NONE);
	if (node < 0 || !fit_image_check_type(fit, node, IH_TYPE_FLATDT) ||
	    fit_image_get_comp(fit, node, &comp) || comp != IH_COMP_GZIP ||
	    fit_image_get_emb_data(fit, node, &data, &len))
		return -EINVAL;

	hash = fdt_subnode_offset(fit, node, "hash-1");
	if (hash < 0 || fit_image_hash_get_algo(fit, hash, &algo) || strcmp(algo, "sha256"))
		return -EBADMSG;

	printf("OS DTB: %s ", compat);
	ret = fit_image_verify_with_data(fit, node, gd_fdt_blob(), data, len);
	putc('\n');
	if (!ret)
		return -EBADMSG;

	if (gunzip(dest, OS_FDT_SIZE, (u8 *)data, &len) ||
	    fdt_check_full(dest, len) || fdt_node_check_compatible(dest, 0, compat))
		return -EINVAL;

	return 0;
}

/* XBL latches EUD at boot. Leave the gadget bound for use through its hub. */
static void radxa_reserve_eud_port(void)
{
	ofnode node = ofnode_get_aliases_node("eud-usb");
	struct udevice *host;
	int ret;

	if (!ofnode_valid(node) || !radxa_eud_enabled())
		return;

	ret = uclass_find_device_by_ofnode(UCLASS_USB, node, &host);
	if (!ret && device_unbind(host))
		log_warning("Could not reserve USB0 for EUD\n");
}

void qcom_late_init(void)
{
	const char *compat = ofnode_read_string(ofnode_root(), "compatible");
	const char *name = radxa_board_name();
	char filename[96];
	phys_addr_t addr;
	int ret;

	/* A saved address from another boot cannot identify this allocation. */
	env_set("fdt_addr", NULL);
	if (!name || !compat || !strcmp(compat, "radxa,sc8280xp-recovery")) {
		printf("Unknown Radxa board, entering serial recovery\n");
		env_set("bootdelay", "-1");
		env_set("fdtfile", NULL);
		return;
	}

	if (IS_ENABLED(CONFIG_CMD_RADXACFG) && IS_ENABLED(CONFIG_USB_DWC3_QCOM_SMB2351))
		radxa_reserve_eud_port();

	/* The EL2 variant gives Linux ownership of the PCIe SMMU. */
	if (current_el() == 2) {
		snprintf(filename, sizeof(filename), "qcom/%s-el2.dtb", name);
		env_set("fdtfile", filename);
	}

	/* Keep the firmware default intact across failed loads at fdt_addr_r. */
	ret = lmb_alloc_mem(LMB_MEM_ALLOC_ANY, SZ_2M, &addr, OS_FDT_SIZE, LMB_NONE);
	if (ret)
		goto err;

	ret = radxa_load_os_fdt(compat, (void *)addr);
	if (!ret)
		ret = env_set_hex("fdt_addr", addr);
	if (!ret)
		return;

	lmb_free(addr, OS_FDT_SIZE, LMB_NONE);
err:
	printf("No firmware DTB for %s (%d), supply an OS DTB\n", compat, ret);
}
