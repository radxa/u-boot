// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (c) 2026 Radxa Computer (Shenzhen) Co., Ltd.
 *
 * OS device tree fixups for Radxa Snapdragon boards.
 */

#include <efi_loader.h>
#include <event.h>
#include <fdt_support.h>
#include <log.h>
#include <asm/arch/radxa.h>
#include <asm/global_data.h>
#include <asm/system.h>
#include <dm/device.h>
#include <linux/sizes.h>

DECLARE_GLOBAL_DATA_PTR;

/* Each PCIe root complex contributes the upper bits of the stream ID. */
static const struct {
	const char *path;
	u32 sid_base;
} pcie_ports[] = {
	{ "/soc@0/pcie@1c20000", 0x20000 },
	{ "/soc@0/pcie@1c18000", 0x30000 },
	{ "/soc@0/pcie@1c10000", 0x40000 },
	{ "/soc@0/pcie@1c08000", 0x50000 },
	{ "/soc@0/pcie@1c00000", 0x60000 },
};

static int fixup_pcie(void *fdt)
{
	fdt32_t map[] = { 0, 0, 0, cpu_to_fdt32(SZ_64K) };
	int node, ret;
	unsigned int i;
	u32 phandle;

	node = fdt_path_offset(fdt, "/soc@0/iommu@14f80000");
	if (node < 0)
		return node == -FDT_ERR_NOTFOUND ? 0 : node;

	phandle = fdt_create_phandle(fdt, node);
	if (!phandle)
		return -FDT_ERR_BADPHANDLE;

	ret = fdt_status_okay(fdt, node);
	if (ret)
		return ret;

	map[1] = cpu_to_fdt32(phandle);
	for (i = 0; i < ARRAY_SIZE(pcie_ports); i++) {
		node = fdt_path_offset(fdt, pcie_ports[i].path);
		if (node == -FDT_ERR_NOTFOUND)
			continue;
		if (node < 0)
			return node;

		map[2] = cpu_to_fdt32(pcie_ports[i].sid_base);
		ret = fdt_setprop(fdt, node, "iommu-map", map, sizeof(map));
		if (ret)
			return ret;
	}

	return 0;
}

/* The firmware stream uses SID 0x2a02 with bit 10 masked. */
static int fixup_iris(void *fdt)
{
	fdt32_t iommus[] = { 0, cpu_to_fdt32(0x2a02), cpu_to_fdt32(0x400) };
	int node, smmu;
	u32 phandle;

	smmu = fdt_path_offset(fdt, "/soc@0/iommu@15000000");
	if (smmu < 0)
		return smmu == -FDT_ERR_NOTFOUND ? 0 : smmu;

	phandle = fdt_create_phandle(fdt, smmu);
	if (!phandle)
		return -FDT_ERR_BADPHANDLE;

	node = fdt_path_offset(fdt, "/soc@0/video-codec@aa00000");
	if (node < 0)
		return node == -FDT_ERR_NOTFOUND ? 0 : node;

	/* Linux loads the firmware through the apps SMMU instead of PAS. */
	node = fdt_find_or_add_subnode(fdt, node, "video-firmware");
	if (node < 0)
		return node;

	iommus[0] = cpu_to_fdt32(phandle);
	return fdt_setprop(fdt, node, "iommus", iommus, sizeof(iommus));
}

static int fixup_el2(void *fdt)
{
	int node, ret;

	ret = fixup_pcie(fdt);
	if (ret)
		return ret;

	ret = fixup_iris(fdt);
	if (ret)
		return ret;

	/* At EL2 the GPU can leave secure mode without the zap shader. */
	node = fdt_path_offset(fdt, "/soc@0/gpu@3d00000/zap-shader");
	if (node == -FDT_ERR_NOTFOUND)
		return 0;

	return fdt_status_disabled(fdt, node);
}

static bool needs_el2_fixup(const void *fdt)
{
	return current_el() == 2 && of_machine_is_compatible("qcom,sc8280xp") &&
	       !fdt_node_check_compatible(fdt, 0, "qcom,sc8280xp");
}

int ft_board_setup(void *fdt, struct bd_info *bd)
{
	int node, present, ret;

	if (needs_el2_fixup(fdt)) {
		ret = fixup_el2(fdt);
		if (ret)
			return ret;
	}

	present = radxa_ufs_present(fdt);
	if (present < 0)
		return 0;

	node = fdt_path_offset(fdt, RADXA_UFS_HOST_PATH);
	if (node < 0)
		return node == -FDT_ERR_NOTFOUND ? 0 : node;

	return present ? fdt_status_okay(fdt, node) : fdt_status_disabled(fdt, node);
}

/*
 * GRUB's devicetree command can replace the firmware DT directly via
 * InstallConfigurationTable(), bypassing EFI_DT_FIXUP_PROTOCOL. The caller
 * owns that buffer and need not leave any space for new properties.
 */
static void EFIAPI fdt_changed(struct efi_event *event, void *context)
{
	static void *installed;
	efi_status_t status;
	void *fdt, *copy;
	u32 size;
	int ret;

	EFI_ENTRY();
	fdt = efi_get_configuration_table(&efi_guid_fdt);
	if (fdt == installed)
		goto out;

	/* Release only our own copy when the table is replaced or removed. */
	if (installed) {
		efi_free_pool(installed);
		installed = NULL;
	}

	if (!fdt || fdt_check_header(fdt) || fdt_totalsize(fdt) > SZ_2M ||
	    fdt_check_full(fdt, fdt_totalsize(fdt)) ||
	    (!needs_el2_fixup(fdt) && radxa_ufs_present(fdt) < 0))
		goto out;

	size = min_t(u32, fdt_totalsize(fdt) + CONFIG_SYS_FDT_PAD, SZ_2M);
	status = efi_allocate_pool(EFI_ACPI_RECLAIM_MEMORY, size, &copy);
	if (status != EFI_SUCCESS) {
		log_err("Cannot allocate EFI device tree\n");
		goto out;
	}

	ret = fdt_open_into(fdt, copy, size);
	if (!ret)
		ret = ft_board_setup(copy, gd->bd);
	if (!ret)
		ret = fdt_pack(copy);
	if (ret) {
		log_err("OS device tree fixup failed: %s\n", fdt_strerror(ret));
		goto free;
	}

	/* Keep the original table if ft_board_setup() already fixed it. */
	size = fdt_size_dt_struct(copy);
	if (size == fdt_size_dt_struct(fdt) &&
	    !memcmp(fdt_offset_ptr(copy, 0, size), fdt_offset_ptr(fdt, 0, size), size))
		goto free;

	installed = copy;
	status = efi_install_configuration_table(&efi_guid_fdt, copy);
	if (status == EFI_SUCCESS)
		goto out;

	installed = NULL;
	log_err("Cannot install OS device tree: %lx\n", status);
free:
	efi_free_pool(copy);
out:
	EFI_EXIT(EFI_SUCCESS);
}

static int register_fdt_fixup(void)
{
	struct efi_event *event;
	efi_status_t status;

	if (!IS_ENABLED(CONFIG_EFI_LOADER))
		return 0;

	status = efi_create_event(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, fdt_changed,
				  NULL, &efi_guid_fdt, &event);
	if (status != EFI_SUCCESS)
		log_err("Cannot register EFI device tree fixup: %lx\n", status);

	return 0;
}

EVENT_SPY_SIMPLE(EVT_LAST_STAGE_INIT, register_fdt_fixup);
