// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (c) 2026 Radxa Computer (Shenzhen) Co., Ltd.
 */

#include <dm.h>
#include <nvmem.h>
#include <smbios_def.h>
#include <sysinfo.h>
#include <dm/device_compat.h>
#include <linux/crc16.h>
#include <linux/ctype.h>
#include <soc/qcom/smem.h>
#include <soc/qcom/socinfo.h>
#include <u-boot/sha1.h>

/* RADX v1. Each atom's length includes its CRC, but excludes its header. */
struct radxa_atom {
	__le16 type;
	__le16 index;
	__le32 length;
} __packed;

struct radxa_eeprom {
	char magic[4];
	u8 version;
	u8 reserved;
	__le16 count;
	__le32 size;
	struct {
		struct radxa_atom header;
		u8 uuid[16];
		__le16 pid;
		__le16 revision;
		u8 vendor_len;
		u8 sku_len;
		char vendor[32];
		char sku[32];
		__le16 crc;
	} __packed product;
	struct {
		struct radxa_atom header;
		__le16 version;
		char revision[8];
		__le16 crc;
	} __packed bom;
	struct {
		struct radxa_atom header;
		__le16 version;
		char serial[20];
		u8 mac[10][6];
		u8 reserved[36];
		__le16 crc;
	} __packed factory;
} __packed;

static_assert(sizeof(struct radxa_eeprom) == 256);

struct radxa_sysinfo {
	struct radxa_eeprom eeprom;
	u8 uuid[16];
	bool valid;
	bool has_uuid;
};

static bool radxa_atom_valid(const struct radxa_atom *atom, u16 type, u16 index,
			     size_t size, __le16 crc)
{
	return le16_to_cpu(atom->type) == type &&
	       le16_to_cpu(atom->index) == index &&
	       le32_to_cpu(atom->length) == size - sizeof(*atom) &&
	       crc16(0, (const u8 *)atom, size - sizeof(crc)) == le16_to_cpu(crc);
}

static int radxa_read_eeprom(struct udevice *dev, struct radxa_eeprom *ee)
{
	struct nvmem_cell cell;
	int ret;

	ret = nvmem_cell_get_by_name(dev, "board-info", &cell);
	if (ret)
		return ret;

	ret = nvmem_cell_read(&cell, ee, sizeof(*ee));
	if (ret)
		return ret;

	if (memcmp(ee->magic, "RADX", 4) || ee->version != 1 || ee->reserved ||
	    le16_to_cpu(ee->count) != 3 || le32_to_cpu(ee->size) != sizeof(*ee))
		return -EINVAL;

	if (!radxa_atom_valid(&ee->product.header, 1, 1, sizeof(ee->product),
			      ee->product.crc) ||
	    !radxa_atom_valid(&ee->bom.header, 4, 2, sizeof(ee->bom),
			      ee->bom.crc) ||
	    !radxa_atom_valid(&ee->factory.header, 5, 3, sizeof(ee->factory),
			      ee->factory.crc))
		return -EBADMSG;

	if (ee->product.vendor_len != sizeof(ee->product.vendor) ||
	    ee->product.sku_len != sizeof(ee->product.sku))
		return -EINVAL;

	return 0;
}

/* Match GetUUIDfromMSM() in Qualcomm's QcomLib, including the byte order. */
static bool radxa_system_uuid(u8 *uuid)
{
	u8 digest[SHA1_SUM_LEN];
	const struct socinfo *info;
	__le32 serial[4] = {};
	size_t len;
	u32 fmt;

	info = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_HW_SW_BUILD_ID, &len);
	if (IS_ERR(info) ||
	    len < offsetof(struct socinfo, serial_num) + sizeof(info->serial_num))
		return false;

	fmt = le32_to_cpu(info->fmt);
	if (SOCINFO_MAJOR(fmt) || SOCINFO_MINOR(fmt) < 10 || !info->serial_num)
		return false;

	serial[0] = info->serial_num;
	sha1_csum_wd((u8 *)serial, sizeof(serial), digest, SHA1_DEF_CHUNK_SZ);
	memcpy(uuid, digest + sizeof(digest) - sizeof(serial), sizeof(serial));

	return true;
}

static int radxa_detect(struct udevice *dev)
{
	struct radxa_sysinfo *priv = dev_get_priv(dev);
	int ret;

	priv->has_uuid = radxa_system_uuid(priv->uuid);
	ret = radxa_read_eeprom(dev, &priv->eeprom);
	priv->valid = !ret;
	if (ret)
		dev_warn(dev, "Cannot read board information: %d\n", ret);

	/* The control DT and SMEM are independent of the EEPROM read. */
	return 0;
}

static int radxa_get_data(struct udevice *dev, int id, void **data, size_t *size)
{
	struct radxa_sysinfo *priv = dev_get_priv(dev);

	if (id != SYSID_SM_SYSTEM_UUID || !priv->has_uuid)
		return -ENOENT;

	*data = priv->uuid;
	*size = sizeof(priv->uuid);

	return 0;
}

static int radxa_get_str(struct udevice *dev, int id, size_t size, char *val)
{
	struct radxa_sysinfo *priv = dev_get_priv(dev);
	const struct radxa_eeprom *ee = &priv->eeprom;
	const char *str;
	size_t len, i;

	switch (id) {
	case SYSID_SM_SYSTEM_MANUFACTURER:
	case SYSID_SM_BASEBOARD_MANUFACTURER:
	case SYSID_SM_ENCLOSURE_MANUFACTURER:
		str = "Radxa Computer (Shenzhen) Co., Ltd.";
		break;
	case SYSID_SM_SYSTEM_FAMILY:
		str = "Dragon";
		break;
	case SYSID_SM_PROCESSOR_MANUFACT:
		str = "Qualcomm Technologies Inc";
		break;
	case SYSID_SM_PROCESSOR_VERSION:
		str = "Snapdragon (TM) 8cx Gen 3";
		break;
	default:
		str = NULL;
	}
	if (str)
		return strlcpy(val, str, size) < size ? 0 : -ENOSPC;

	if (!priv->valid)
		return -ENOENT;

	/* EEPROM strings may occupy the entire field without a trailing NUL. */
	switch (id) {
	case SYSID_SM_SYSTEM_SKU:
	case SYSID_SM_BASEBOARD_PRODUCT:
		str = ee->product.sku;
		len = sizeof(ee->product.sku);
		break;
	case SYSID_SM_SYSTEM_VERSION:
	case SYSID_SM_BASEBOARD_VERSION:
	case SYSID_SM_ENCLOSURE_VERSION:
		str = ee->bom.revision;
		len = sizeof(ee->bom.revision);
		break;
	case SYSID_SM_SYSTEM_SERIAL:
	case SYSID_SM_BASEBOARD_SERIAL:
	case SYSID_SM_ENCLOSURE_SERIAL:
		str = ee->factory.serial;
		len = sizeof(ee->factory.serial);
		break;
	default:
		return -ENOENT;
	}

	len = strnlen(str, len);
	if (!len || len >= size)
		return -EINVAL;
	for (i = 0; i < len; i++) {
		if (!isprint(str[i]))
			return -EINVAL;
	}
	memcpy(val, str, len);
	val[len] = '\0';

	return 0;
}

static int radxa_get_int(struct udevice *dev, int id, int *val)
{
	switch (id) {
	case SYSID_SM_BASEBOARD_FEATURE:
		*val = SMBIOS_BOARD_FEAT_HOST_BOARD;
		break;
	case SYSID_SM_BASEBOARD_TYPE:
		*val = SMBIOS_BOARD_TYPE_MOTHERBOARD;
		break;
	case SYSID_SM_PROCESSOR_TYPE:
		*val = SMBIOS_PROCESSOR_TYPE_CENTRAL;
		break;
	case SYSID_SM_PROCESSOR_FAMILY:
		*val = SMBIOS_PROCESSOR_FAMILY_EXT;
		break;
	case SYSID_SM_PROCESSOR_FAMILY2:
		*val = SMBIOS_PROCESSOR_FAMILY_ARMV8;
		break;
	case SYSID_SM_PROCESSOR_CORE_CNT:
	case SYSID_SM_PROCESSOR_CORE_EN:
	case SYSID_SM_PROCESSOR_THREAD_CNT:
		*val = 8;
		break;
	case SYSID_SM_PROCESSOR_CHARA:
		*val = SMBIOS_PROCESSOR_64BIT | SMBIOS_PROCESSOR_MULTICORE |
		       SMBIOS_PROCESSOR_EXEC_PROT;
		break;
	case SYSID_SM_PROCESSOR_STATUS:
		*val = BIT(6) | SMBIOS_PROCESSOR_STATUS_ENABLED; /* Populated */
		break;
	case SYSID_SM_PROCESSOR_UPGRADE:
		*val = SMBIOS_PROCESSOR_UPGRADE_NONE;
		break;
	default:
		return -ENOENT;
	}

	return 0;
}

static const struct sysinfo_ops radxa_ops = {
	.detect = radxa_detect,
	.get_str = radxa_get_str,
	.get_data = radxa_get_data,
	.get_int = radxa_get_int,
};

static const struct udevice_id radxa_ids[] = {
	{ .compatible = "radxa,sc8280xp-sysinfo" },
	{ }
};

U_BOOT_DRIVER(radxa_sysinfo) = {
	.name = "radxa_sysinfo",
	.id = UCLASS_SYSINFO,
	.of_match = radxa_ids,
	.ops = &radxa_ops,
	.priv_auto = sizeof(struct radxa_sysinfo),
};
