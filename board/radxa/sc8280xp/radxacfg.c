// SPDX-License-Identifier: GPL-2.0+
/*
 * Radxa XBL EarlyConfig on SC8280XP
 *
 * Copyright (c) 2026 Radxa Computer (Shenzhen) Co., Ltd.
 */

#include <blk.h>
#include <command.h>
#include <dm.h>
#include <malloc.h>
#include <part.h>
#include <linux/sizes.h>
#include <u-boot/crc.h>

#include "sc8280xp.h"

#define ECFG_GUID	"e1cc492b-9f8d-455f-8311-576db1d51e40"
#define ECFG_MAGIC	0x47464345	/* ECFG */
#define ECFG_VERSION	1
#define ECFG_SLOT_SIZE	SZ_16K
#define ECFG_MAX_ITEMS	128
#define ECFG_EUD	0x30445545	/* EUD0 */

struct ecfg_entry {
	__le32 key;
	__le32 offset;
	__le32 size;
	__le32 flags;
};

struct ecfg_slot {
	__le32 magic;
	__le16 version;
	__le16 header_size;
	__le32 slot_size;
	__le32 sequence;
	__le32 count;
	__le32 used;
	__le32 crc;
	__le32 reserved[4];
	struct ecfg_entry entries[];
};

static_assert(sizeof(struct ecfg_slot) == 44);
static_assert(sizeof(struct ecfg_entry) == 16);

/* The CRC covers the used part of the slot, with the CRC field zeroed. */
static u32 ecfg_crc(struct ecfg_slot *slot)
{
	__le32 saved = slot->crc;
	u32 crc;

	slot->crc = 0;
	crc = crc32(0, (u8 *)slot, le32_to_cpu(slot->used));
	slot->crc = saved;

	return crc;
}

static int ecfg_validate(struct ecfg_slot *slot)
{
	u32 count = le32_to_cpu(slot->count);
	u32 used = le32_to_cpu(slot->used);
	u32 start, i, j;

	if (slot->magic != cpu_to_le32(ECFG_MAGIC))
		return -EBADMSG;
	if (slot->version != cpu_to_le16(ECFG_VERSION))
		return -EPROTONOSUPPORT;
	if (slot->header_size != cpu_to_le16(sizeof(*slot)) ||
	    slot->slot_size != cpu_to_le32(ECFG_SLOT_SIZE) ||
	    count > ECFG_MAX_ITEMS || used > ECFG_SLOT_SIZE)
		return -EBADMSG;

	start = sizeof(*slot) + count * sizeof(struct ecfg_entry);
	if (used < start || ecfg_crc(slot) != le32_to_cpu(slot->crc))
		return -EBADMSG;

	for (i = 0; i < count; i++) {
		const struct ecfg_entry *entry = &slot->entries[i];
		u32 offset = le32_to_cpu(entry->offset);
		u32 size = le32_to_cpu(entry->size);

		if (!entry->key || entry->flags || !size || !IS_ALIGNED(offset, 4) ||
		    offset < start || offset > used || size > used - offset)
			return -EBADMSG;
		for (j = 0; j < i; j++) {
			if (entry->key == slot->entries[j].key)
				return -EBADMSG;
		}
	}

	return 0;
}

/* XBL compares sequence numbers modulo 2^32 and breaks ties in favour of slot 0. */
static int ecfg_active(void *buf)
{
	struct ecfg_slot *a = buf, *b = buf + ECFG_SLOT_SIZE;
	int ret_a = ecfg_validate(a);
	int ret_b = ecfg_validate(b);

	if (ret_a == -EPROTONOSUPPORT || ret_b == -EPROTONOSUPPORT)
		return -EPROTONOSUPPORT;
	if (!ret_a && !ret_b)
		return (s32)(le32_to_cpu(b->sequence) - le32_to_cpu(a->sequence)) > 0;
	if (!ret_a)
		return 0;
	if (!ret_b)
		return 1;

	/* Initialise only an empty partition. Leave corrupt data intact. */
	if (memchr_inv(buf, 0xff, 2 * ECFG_SLOT_SIZE) &&
	    memchr_inv(buf, 0, 2 * ECFG_SLOT_SIZE))
		return -EBADMSG;

	memset(b, 0, ECFG_SLOT_SIZE);

	return 1;
}

/* Repack all the other keys, including those unknown to U-Boot. */
static int ecfg_build(struct ecfg_slot *dst, const struct ecfg_slot *src,
		      u32 index, bool enable)
{
	u32 count = le32_to_cpu(src->count);
	u32 used, i;

	if (index == count)
		count++;
	if (count > ECFG_MAX_ITEMS)
		return -ENOSPC;

	memset(dst, 0, ECFG_SLOT_SIZE);
	dst->magic = cpu_to_le32(ECFG_MAGIC);
	dst->version = cpu_to_le16(ECFG_VERSION);
	dst->header_size = cpu_to_le16(sizeof(*dst));
	dst->slot_size = cpu_to_le32(ECFG_SLOT_SIZE);
	dst->sequence = cpu_to_le32(le32_to_cpu(src->sequence) + 1);
	dst->count = cpu_to_le32(count);
	used = sizeof(*dst) + count * sizeof(struct ecfg_entry);

	for (i = 0; i < count; i++) {
		struct ecfg_entry *entry = &dst->entries[i];
		__le32 value = cpu_to_le32(enable);
		const void *data;
		u32 size;

		if (i == index) {
			entry->key = cpu_to_le32(ECFG_EUD);
			data = &value;
			size = sizeof(value);
		} else {
			const struct ecfg_entry *old = &src->entries[i];

			entry->key = old->key;
			data = (const u8 *)src + le32_to_cpu(old->offset);
			size = le32_to_cpu(old->size);
		}
		if (size > ECFG_SLOT_SIZE - used)
			return -ENOSPC;

		entry->offset = cpu_to_le32(used);
		entry->size = cpu_to_le32(size);
		memcpy((u8 *)dst + used, data, size);
		used = ALIGN(used + size, 4);
	}
	dst->used = cpu_to_le32(used);
	dst->crc = cpu_to_le32(ecfg_crc(dst));

	return 0;
}

static int ecfg_access(struct blk_desc *desc, lbaint_t start, void *buf,
		       bool *enabled, const bool *request)
{
	struct ecfg_slot *slots[] = { buf, buf + ECFG_SLOT_SIZE };
	struct ecfg_slot *src, *dst;
	uint blocks = ECFG_SLOT_SIZE / desc->blksz;
	int active, ret;
	u32 i;

	if (blk_dread(desc, start, 2 * blocks, buf) != 2 * blocks)
		return -EIO;

	active = ecfg_active(buf);
	if (active < 0)
		return active;

	src = slots[active];
	*enabled = false;
	for (i = 0; i < le32_to_cpu(src->count); i++) {
		const struct ecfg_entry *entry = &src->entries[i];
		__le32 value;

		if (entry->key != cpu_to_le32(ECFG_EUD))
			continue;
		if (le32_to_cpu(entry->size) != sizeof(value))
			return -EBADMSG;
		memcpy(&value, (u8 *)src + le32_to_cpu(entry->offset), sizeof(value));
		if (le32_to_cpu(value) > 1)
			return -EBADMSG;
		*enabled = le32_to_cpu(value);
		break;
	}
	if (!request || *request == *enabled)
		return 0;

	/* Never erase the last good copy. Reuse its RAM for verification. */
	dst = slots[!active];
	ret = ecfg_build(dst, src, i, *request);
	if (ret)
		return ret;
	if (active == 0)
		start += blocks;
	if (blk_dwrite(desc, start, blocks, dst) != blocks ||
	    blk_dread(desc, start, blocks, src) != blocks ||
	    memcmp(dst, src, ECFG_SLOT_SIZE))
		return -EIO;

	return 0;
}

static int radxa_eud(bool *enabled, const bool *request)
{
	struct udevice *storage, *bdev;
	struct disk_partition part;
	struct blk_desc *desc;
	void *buf;
	int ret;

	ret = uclass_get_device_by_name(UCLASS_FIRMWARE, "tz-storage", &storage);
	if (ret)
		return ret;
	ret = blk_get_from_parent(storage, &bdev);
	if (ret)
		return ret;
	desc = dev_get_uclass_plat(bdev);
	ret = part_get_info_by_name(desc, "earlyconfig", &part);
	if (ret < 0)
		return ret;
	if (strcmp(part.type_guid, ECFG_GUID) || !desc->blksz ||
	    ECFG_SLOT_SIZE % desc->blksz || part.size != 2 * ECFG_SLOT_SIZE / desc->blksz ||
	    part.start >= desc->lba || part.size > desc->lba - part.start)
		return -EINVAL;

	buf = malloc(2 * ECFG_SLOT_SIZE);
	if (!buf)
		return -ENOMEM;
	ret = ecfg_access(desc, part.start, buf, enabled, request);
	free(buf);

	return ret;
}

bool radxa_eud_enabled(void)
{
	bool enabled;
	int ret;

	ret = radxa_eud(&enabled, NULL);
	if (ret) {
		log_debug("Cannot read EarlyConfig (%d)\n", ret);
		return false;
	}

	return enabled;
}

static int do_radxacfg(struct cmd_tbl *cmdtp, int flag, int argc, char *const argv[])
{
	bool enabled, request;
	int ret;

	if (argc < 2 || strcmp(argv[1], "eud"))
		return CMD_RET_USAGE;
	if (argc == 3) {
		if (!strcmp(argv[2], "on"))
			request = true;
		else if (!strcmp(argv[2], "off"))
			request = false;
		else
			return CMD_RET_USAGE;
	}

	ret = radxa_eud(&enabled, argc == 3 ? &request : NULL);
	if (ret) {
		printf("Cannot %s EarlyConfig (%d)\n", argc == 3 ? "update" : "read", ret);
		return CMD_RET_FAILURE;
	}
	if (argc == 3 && request != enabled)
		printf("EUD saved as %s. Reset to apply.\n", request ? "on" : "off");
	else
		printf("EUD is %s in EarlyConfig\n", enabled ? "on" : "off");

	return CMD_RET_SUCCESS;
}

U_BOOT_CMD(radxacfg, 3, 0, do_radxacfg,
	   "manage Radxa XBL settings",
	   "eud [on|off] - show or change the EUD setting for the next boot");
