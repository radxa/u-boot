// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Client for the Qualcomm "uefisecapp" trusted application
 *
 * The request and response formats follow the Linux driver
 * (drivers/firmware/qcom/qcom_qseecom_uefisecapp.c, Copyright (C) 2023
 * Maximilian Luz). On top of that this client does what the vendor UEFI does
 * for an operating system: start the application and point it at its storage.
 */

#define LOG_CATEGORY LOGC_EFI

#include <blk.h>
#include <charset.h>
#include <dm.h>
#include <efi.h>
#include <fs.h>
#include <log.h>
#include <malloc.h>
#include <part.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <soc/qcom/scm.h>
#include <soc/qcom/uefisecapp.h>

#define QCUEFI_APP_NAME			"qcom.tz.uefisecapp"

/* Maximum length of a variable name including the terminator */
#define QSEE_MAX_NAME_LEN		1024

#define QSEE_CMD_UEFI(x)		(0x8000 | (x))
#define QSEE_CMD_UEFI_GET_VARIABLE	QSEE_CMD_UEFI(0)
#define QSEE_CMD_UEFI_SET_VARIABLE	QSEE_CMD_UEFI(1)
#define QSEE_CMD_UEFI_GET_NEXT_VARIABLE	QSEE_CMD_UEFI(2)
#define QSEE_CMD_UEFI_QUERY_VARIABLE_INFO QSEE_CMD_UEFI(3)
#define QSEE_CMD_UEFI_INITIALIZE	QSEE_CMD_UEFI(6)
#define QSEE_CMD_UEFI_EXIT_BOOT_SERVICES QSEE_CMD_UEFI(10)
#define QSEE_CMD_UEFI_SYNC_VAR_TABLES	QSEE_CMD_UEFI(11)

struct qsee_req_uefi_get_variable {
	u32 command_id;
	u32 length;
	u32 name_offset;
	u32 name_size;
	u32 guid_offset;
	u32 guid_size;
	u32 data_size;
} __packed;

struct qsee_rsp_uefi_get_variable {
	u32 command_id;
	u32 length;
	u32 status;
	u32 attributes;
	u32 data_offset;
	u32 data_size;
} __packed;

struct qsee_req_uefi_set_variable {
	u32 command_id;
	u32 length;
	u32 name_offset;
	u32 name_size;
	u32 guid_offset;
	u32 guid_size;
	u32 attributes;
	u32 data_offset;
	u32 data_size;
} __packed;

struct qsee_rsp_uefi_set_variable {
	u32 command_id;
	u32 length;
	u32 status;
	u32 table_id;
	u32 sync_size;
} __packed;

struct qsee_req_uefi_get_next_variable {
	u32 command_id;
	u32 length;
	u32 guid_offset;
	u32 guid_size;
	u32 name_offset;
	u32 name_size;
} __packed;

struct qsee_rsp_uefi_get_next_variable {
	u32 command_id;
	u32 length;
	u32 status;
	u32 guid_offset;
	u32 guid_size;
	u32 name_offset;
	u32 name_size;
} __packed;

struct qsee_req_uefi_query_variable_info {
	u32 command_id;
	u32 length;
	u32 attributes;
} __packed;

struct qsee_rsp_uefi_query_variable_info {
	u32 command_id;
	u32 length;
	u32 status;
	u32 _pad;
	u64 storage_space;
	u64 remaining_space;
	u64 max_variable_size;
} __packed;

/* Storage devices as numbered by the secure OS */
#define QSEE_STOR_SPINOR_ALL		0xb

/* Variable tables, each lives in a "soft partition" of the variable store */
enum {
	QCUEFI_TABLE_RESERVED,
	QCUEFI_TABLE_BS_NV_S,		/* unused */
	QCUEFI_TABLE_BS_NV_NS,
	QCUEFI_TABLE_RT_NV_S,
	QCUEFI_TABLE_RT_NV_NS,
	QCUEFI_TABLE_RESERVED_FTPM,	/* unused */
	QCUEFI_TABLE_RT_NV_NS_HR,
	QCUEFI_TABLE_COUNT,
};

#define QCUEFI_INIT_PARAMS_REVISION	0x00010002

struct qsee_uefi_table_info {
	u32 device_id;
	efi_guid_t partition_guid;
	u32 partition_type;
} __packed;

struct qsee_uefi_init_params {
	u32 version;
	u32 table_info_count;
	struct qsee_uefi_table_info table_info[QCUEFI_TABLE_COUNT];
	u32 policy_flags;
} __packed;

struct qsee_req_uefi_initialize {
	u32 command_id;
	u32 length;
	u32 init_params_offset;
	u32 init_params_size;
} __packed;

struct qsee_req_uefi_simple {
	u32 command_id;
	u32 length;
	u32 table_id;	/* only for QSEE_CMD_UEFI_SYNC_VAR_TABLES */
} __packed;

struct qsee_rsp_uefi_simple {
	u32 command_id;
	u32 length;
	u32 status;
} __packed;

/* GPT type of the partition holding the variable tables */
#define QCUEFI_VARSTORE_PARTITION_GUID \
	EFI_GUID(0x165bd6bc, 0x9250, 0x4ac8, \
		 0x95, 0xa7, 0xa9, 0x3f, 0x4a, 0x44, 0x00, 0x66)

/* Request and response each get half of the shared buffer */
#define QCUEFI_BUF_SIZE			SZ_128K
#define QCUEFI_MSG_SIZE			(QCUEFI_BUF_SIZE / 2)

static struct {
	bool tried;
	int err;
	u32 app_id;
	void *req;
	void *rsp;
} qcuefi;

static efi_status_t qsee_uefi_status_to_efi(u32 status)
{
	u64 category = status & 0xf0000000;
	u64 code = status & 0x0fffffff;

	return category << 32 | code;
}

static int qcuefi_send(size_t req_size, size_t rsp_size)
{
	return qcom_qseecom_app_send(qcuefi.app_id, qcuefi.req, req_size,
				     qcuefi.rsp, rsp_size);
}

/* Commands which only return a status */
static efi_status_t qcuefi_simple(u32 cmd, u32 table_id, size_t req_size)
{
	struct qsee_req_uefi_simple *req = qcuefi.req;
	struct qsee_rsp_uefi_simple *rsp = qcuefi.rsp;

	memset(req, 0, sizeof(*req));
	memset(rsp, 0, sizeof(*rsp));
	req->command_id = cmd;
	req->length = req_size;
	req->table_id = table_id;

	if (qcuefi_send(req_size, sizeof(*rsp)))
		return EFI_DEVICE_ERROR;
	if (rsp->command_id != cmd || rsp->length != sizeof(*rsp))
		return EFI_DEVICE_ERROR;

	return qsee_uefi_status_to_efi(rsp->status);
}

/*
 * Tell the application where its tables live. With the boot flash owned by
 * TrustZone the application reads and writes the variable store partition
 * itself, no storage services are needed from the normal world.
 */
static int qcuefi_initialize(void)
{
	static const u8 table_has_partition[QCUEFI_TABLE_COUNT] = {
		[QCUEFI_TABLE_BS_NV_NS] = 1,
		[QCUEFI_TABLE_RT_NV_S] = 1,
		[QCUEFI_TABLE_RT_NV_NS] = 1,
		[QCUEFI_TABLE_RT_NV_NS_HR] = 1,
	};
	const efi_guid_t varstore = QCUEFI_VARSTORE_PARTITION_GUID;
	struct qsee_req_uefi_initialize *req = qcuefi.req;
	struct qsee_rsp_uefi_simple *rsp = qcuefi.rsp;
	struct qsee_uefi_init_params *params;
	int i;

	memset(req, 0, sizeof(*req) + sizeof(*params));
	memset(rsp, 0, sizeof(*rsp));

	req->command_id = QSEE_CMD_UEFI_INITIALIZE;
	req->init_params_offset = sizeof(*req);
	req->init_params_size = sizeof(*params);
	req->length = sizeof(*req) + sizeof(*params);

	params = (void *)(req + 1);
	params->version = QCUEFI_INIT_PARAMS_REVISION;
	params->table_info_count = QCUEFI_TABLE_COUNT;
	for (i = 0; i < QCUEFI_TABLE_COUNT; i++) {
		params->table_info[i].device_id = CONFIG_QCOM_UEFISECAPP_STORAGE_ID;
		params->table_info[i].partition_type = i;
		if (table_has_partition[i])
			params->table_info[i].partition_guid = varstore;
	}

	if (qcuefi_send(req->length, sizeof(*rsp)))
		return -EIO;
	if (rsp->command_id != QSEE_CMD_UEFI_INITIALIZE)
		return -EIO;
	if (rsp->status) {
		log_err("uefisecapp: table initialisation failed: %#x\n", rsp->status);
		return -EIO;
	}

	return 0;
}

/* Read the application image from the firmware partition and start it */
static int qcuefi_load_app(void)
{
	struct disk_partition info;
	struct blk_desc *desc;
	struct udevice *dev;
	loff_t size, actread;
	void *image;
	int part, ret;

	if (IS_ENABLED(CONFIG_QCOM_TZ_STORAGE))
		uclass_probe_all(UCLASS_FIRMWARE);

	uclass_foreach_dev_probe(UCLASS_BLK, dev) {
		desc = dev_get_uclass_plat(dev);
		if (!desc || desc->part_type == PART_TYPE_UNKNOWN)
			continue;
		part = part_get_info_by_name(desc, CONFIG_QCOM_UEFISECAPP_PARTITION, &info);
		if (part > 0)
			goto found;
	}

	log_debug("uefisecapp: no partition \"%s\"\n", CONFIG_QCOM_UEFISECAPP_PARTITION);

	return -ENOENT;

found:
	ret = fs_set_blk_dev_with_part(desc, part);
	if (!ret)
		ret = fs_size(CONFIG_QCOM_UEFISECAPP_FILE, &size);
	if (ret || !size || size > SZ_8M) {
		log_debug("uefisecapp: %s not found\n", CONFIG_QCOM_UEFISECAPP_FILE);
		return -ENOENT;
	}

	image = malloc(size);
	if (!image)
		return -ENOMEM;

	ret = fs_set_blk_dev_with_part(desc, part);
	if (!ret)
		ret = fs_read(CONFIG_QCOM_UEFISECAPP_FILE, (ulong)image, 0, size, &actread);
	if (ret || actread != size) {
		ret = -EIO;
		goto out;
	}

	/* The secure OS needs somewhere to put applications first */
	ret = qcom_qseecom_app_region_notify(CONFIG_QCOM_QSEECOM_APP_REGION_BASE,
					     CONFIG_QCOM_QSEECOM_APP_REGION_SIZE);
	if (ret)
		log_debug("uefisecapp: application region rejected: %d\n", ret);

	ret = qcom_qseecom_app_load(image, size, &qcuefi.app_id);
out:
	free(image);

	return ret;
}

int qcuefi_init(void)
{
	bool loaded = false;
	int ret;

	if (qcuefi.tried)
		return qcuefi.err;
	qcuefi.tried = true;

	qcuefi.req = qcom_qseecom_alloc(QCUEFI_BUF_SIZE);
	if (!qcuefi.req) {
		ret = -ENOMEM;
		goto out;
	}
	qcuefi.rsp = qcuefi.req + QCUEFI_MSG_SIZE;

	/* An earlier boot stage may have started (and set up) the application */
	ret = qcom_qseecom_app_get_id(QCUEFI_APP_NAME, &qcuefi.app_id);
	if (ret == -ENOENT) {
		ret = qcuefi_load_app();
		loaded = !ret;
	}
	if (ret) {
		log_err("uefisecapp: not available: %d\n", ret);
		goto out;
	}

	if (loaded)
		ret = qcuefi_initialize();
out:
	qcuefi.err = ret;

	return ret;
}

efi_status_t qcuefi_get_variable(const u16 *name, const efi_guid_t *guid,
				 u32 *attributes, efi_uintn_t *data_size,
				 void *data)
{
	struct qsee_req_uefi_get_variable *req;
	struct qsee_rsp_uefi_get_variable *rsp;
	efi_uintn_t buffer_size = *data_size;
	size_t name_len, name_offs, guid_offs, req_size, rsp_size;
	efi_status_t status;

	if (!name || !guid || (buffer_size && !data))
		return EFI_INVALID_PARAMETER;
	if (qcuefi_init())
		return EFI_DEVICE_ERROR;

	name_len = u16_strnlen(name, QSEE_MAX_NAME_LEN) + 1;
	if (name_len > QSEE_MAX_NAME_LEN)
		return EFI_INVALID_PARAMETER;

	req = qcuefi.req;
	rsp = qcuefi.rsp;

	name_offs = ALIGN(sizeof(*req), __alignof__(u16));
	guid_offs = ALIGN(name_offs + name_len * sizeof(u16), __alignof__(u32));
	req_size = guid_offs + sizeof(*guid);
	rsp_size = sizeof(*rsp) + buffer_size;
	if (rsp_size > QCUEFI_MSG_SIZE) {
		/* More than any variable can hold, ask for what fits */
		buffer_size = QCUEFI_MSG_SIZE - sizeof(*rsp);
		rsp_size = QCUEFI_MSG_SIZE;
	}

	memset(req, 0, req_size);
	memset(rsp, 0, sizeof(*rsp));
	req->command_id = QSEE_CMD_UEFI_GET_VARIABLE;
	req->data_size = buffer_size;
	req->name_offset = name_offs;
	req->name_size = name_len * sizeof(u16);
	req->guid_offset = guid_offs;
	req->guid_size = sizeof(*guid);
	req->length = req_size;
	memcpy((void *)req + name_offs, name, name_len * sizeof(u16));
	memcpy((void *)req + guid_offs, guid, sizeof(*guid));

	if (qcuefi_send(req_size, rsp_size))
		return EFI_DEVICE_ERROR;
	if (rsp->command_id != QSEE_CMD_UEFI_GET_VARIABLE ||
	    rsp->length < sizeof(*rsp))
		return EFI_DEVICE_ERROR;

	if (rsp->status) {
		status = qsee_uefi_status_to_efi(rsp->status);
		if (status == EFI_BUFFER_TOO_SMALL) {
			*data_size = rsp->data_size;
			if (attributes)
				*attributes = rsp->attributes;
		}
		return status;
	}

	if (rsp->length > rsp_size ||
	    rsp->data_offset + rsp->data_size > rsp->length)
		return EFI_DEVICE_ERROR;

	*data_size = rsp->data_size;
	if (attributes)
		*attributes = rsp->attributes;

	if (!buffer_size && !data)
		return EFI_SUCCESS;
	if (buffer_size < rsp->data_size)
		return EFI_BUFFER_TOO_SMALL;

	memcpy(data, (void *)rsp + rsp->data_offset, rsp->data_size);

	return EFI_SUCCESS;
}

efi_status_t qcuefi_set_variable(const u16 *name, const efi_guid_t *guid,
				 u32 attributes, efi_uintn_t data_size,
				 const void *data)
{
	struct qsee_req_uefi_set_variable *req;
	struct qsee_rsp_uefi_set_variable *rsp;
	size_t name_len, name_offs, guid_offs, data_offs, req_size;

	if (!name || !guid || (data_size && !data))
		return EFI_INVALID_PARAMETER;
	if (qcuefi_init())
		return EFI_DEVICE_ERROR;

	name_len = u16_strnlen(name, QSEE_MAX_NAME_LEN) + 1;
	if (name_len > QSEE_MAX_NAME_LEN)
		return EFI_INVALID_PARAMETER;

	req = qcuefi.req;
	rsp = qcuefi.rsp;

	name_offs = ALIGN(sizeof(*req), __alignof__(u16));
	guid_offs = ALIGN(name_offs + name_len * sizeof(u16), __alignof__(u32));
	data_offs = guid_offs + sizeof(*guid);
	req_size = data_offs + data_size;
	if (req_size > QCUEFI_MSG_SIZE)
		return EFI_OUT_OF_RESOURCES;

	memset(req, 0, data_offs);
	memset(rsp, 0, sizeof(*rsp));
	req->command_id = QSEE_CMD_UEFI_SET_VARIABLE;
	req->attributes = attributes;
	req->name_offset = name_offs;
	req->name_size = name_len * sizeof(u16);
	req->guid_offset = guid_offs;
	req->guid_size = sizeof(*guid);
	req->data_offset = data_offs;
	req->data_size = data_size;
	req->length = req_size;
	memcpy((void *)req + name_offs, name, name_len * sizeof(u16));
	memcpy((void *)req + guid_offs, guid, sizeof(*guid));
	if (data_size)
		memcpy((void *)req + data_offs, data, data_size);

	if (qcuefi_send(req_size, sizeof(*rsp)))
		return EFI_DEVICE_ERROR;
	if (rsp->command_id != QSEE_CMD_UEFI_SET_VARIABLE ||
	    rsp->length != sizeof(*rsp))
		return EFI_DEVICE_ERROR;

	return qsee_uefi_status_to_efi(rsp->status);
}

efi_status_t qcuefi_get_next_variable(efi_uintn_t *name_size, u16 *name,
				      efi_guid_t *guid)
{
	struct qsee_req_uefi_get_next_variable *req;
	struct qsee_rsp_uefi_get_next_variable *rsp;
	size_t guid_offs, name_offs, req_size, rsp_size, name_chars;
	efi_status_t status;

	if (!name_size || !name || !guid || !*name_size)
		return EFI_INVALID_PARAMETER;
	if (qcuefi_init())
		return EFI_DEVICE_ERROR;

	req = qcuefi.req;
	rsp = qcuefi.rsp;

	name_chars = *name_size / sizeof(u16);
	guid_offs = ALIGN(sizeof(*req), __alignof__(u32));
	name_offs = ALIGN(guid_offs + sizeof(*guid), __alignof__(u16));
	req_size = name_offs + name_chars * sizeof(u16);
	rsp_size = ALIGN(sizeof(*rsp), __alignof__(u32)) + sizeof(*guid) +
		   name_chars * sizeof(u16);
	if (req_size > QCUEFI_MSG_SIZE || rsp_size > QCUEFI_MSG_SIZE)
		return EFI_INVALID_PARAMETER;

	memset(req, 0, req_size);
	memset(rsp, 0, sizeof(*rsp));
	req->command_id = QSEE_CMD_UEFI_GET_NEXT_VARIABLE;
	req->guid_offset = guid_offs;
	req->guid_size = sizeof(*guid);
	req->name_offset = name_offs;
	req->name_size = *name_size;
	req->length = req_size;
	memcpy((void *)req + guid_offs, guid, sizeof(*guid));
	memcpy((void *)req + name_offs, name,
	       (u16_strnlen(name, name_chars - 1) + 1) * sizeof(u16));

	if (qcuefi_send(req_size, rsp_size))
		return EFI_DEVICE_ERROR;
	if (rsp->command_id != QSEE_CMD_UEFI_GET_NEXT_VARIABLE ||
	    rsp->length < sizeof(*rsp))
		return EFI_DEVICE_ERROR;

	if (rsp->status) {
		status = qsee_uefi_status_to_efi(rsp->status);
		if (status == EFI_BUFFER_TOO_SMALL)
			*name_size = rsp->name_size;
		return status;
	}

	if (rsp->length > rsp_size ||
	    rsp->name_offset + rsp->name_size > rsp->length ||
	    rsp->guid_offset + rsp->guid_size > rsp->length ||
	    rsp->guid_size != sizeof(*guid))
		return EFI_DEVICE_ERROR;

	if (rsp->name_size > *name_size) {
		*name_size = rsp->name_size;
		return EFI_BUFFER_TOO_SMALL;
	}

	memcpy(guid, (void *)rsp + rsp->guid_offset, sizeof(*guid));
	memcpy(name, (void *)rsp + rsp->name_offset, rsp->name_size);
	name[name_chars - 1] = 0;
	*name_size = rsp->name_size;

	return EFI_SUCCESS;
}

efi_status_t qcuefi_query_variable_info(u32 attributes, u64 *storage_space,
					u64 *remaining_space,
					u64 *max_variable_size)
{
	struct qsee_req_uefi_query_variable_info *req;
	struct qsee_rsp_uefi_query_variable_info *rsp;

	if (qcuefi_init())
		return EFI_DEVICE_ERROR;

	req = qcuefi.req;
	rsp = qcuefi.rsp;

	memset(rsp, 0, sizeof(*rsp));
	req->command_id = QSEE_CMD_UEFI_QUERY_VARIABLE_INFO;
	req->attributes = attributes;
	req->length = sizeof(*req);

	if (qcuefi_send(sizeof(*req), sizeof(*rsp)))
		return EFI_DEVICE_ERROR;
	if (rsp->command_id != QSEE_CMD_UEFI_QUERY_VARIABLE_INFO ||
	    rsp->length != sizeof(*rsp))
		return EFI_DEVICE_ERROR;
	if (rsp->status)
		return qsee_uefi_status_to_efi(rsp->status);

	if (storage_space)
		*storage_space = rsp->storage_space;
	if (remaining_space)
		*remaining_space = rsp->remaining_space;
	if (max_variable_size)
		*max_variable_size = rsp->max_variable_size;

	return EFI_SUCCESS;
}

efi_status_t qcuefi_sync(void)
{
	if (qcuefi_init())
		return EFI_DEVICE_ERROR;

	/* The reserved table ID stands for all tables */
	return qcuefi_simple(QSEE_CMD_UEFI_SYNC_VAR_TABLES, QCUEFI_TABLE_RESERVED,
			     sizeof(struct qsee_req_uefi_simple));
}

efi_status_t qcuefi_exit_boot_services(void)
{
	/* Nothing to tell an application which was never used */
	if (!qcuefi.tried || qcuefi.err)
		return EFI_SUCCESS;

	return qcuefi_simple(QSEE_CMD_UEFI_EXIT_BOOT_SERVICES, 0,
			     offsetof(struct qsee_req_uefi_simple, table_id));
}
