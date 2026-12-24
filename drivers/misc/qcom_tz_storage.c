// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm TrustZone storage service
 *
 * On some platforms the boot SPI NOR flash is owned by TrustZone: the QSPI
 * controller isn't accessible from the non-secure world and all accesses go
 * through the storage SIP service instead. The flash is exposed as a block
 * device using the native block size reported by TrustZone, which is also
 * the sector size of the GPT stored on it. The block interface is called
 * "tzflash".
 */

#define LOG_CATEGORY UCLASS_BLK

#include <blk.h>
#include <cpu_func.h>
#include <asm/cache.h>
#include <dm.h>
#include <event.h>
#include <dm/device_compat.h>
#include <dm/device-internal.h>
#include <dm/lists.h>
#include <lmb.h>
#include <log.h>
#include <malloc.h>
#include <memalign.h>
#include <part.h>
#include <linux/sizes.h>
#include <soc/qcom/scm.h>

#define QCOM_SCM_SVC_STORAGE		0x1a
#define QCOM_SCM_STORAGE_CMD		0x01

#define TZ_STORAGE_TYPE_SPINOR		1

enum tz_storage_cmd {
	TZ_STORAGE_INIT,
	TZ_STORAGE_READ,
	TZ_STORAGE_WRITE,
	TZ_STORAGE_ERASE,
	TZ_STORAGE_GET_INFO,
	TZ_STORAGE_DEINIT,
};

struct tz_storage_cmd_hdr {
	__le64 storage_type;
	__le64 slot_num;
	__le64 lun;
	__le64 guid_ptr;
	__le64 storage_cmd;
} __packed;

struct tz_storage_cmd_details {
	__le64 lba;
	__le64 length;
	__le64 data_buffer_ptr;
	__le64 data_buffer_size;
} __packed;

struct tz_storage_info {
	__le64 total_blocks;
	__le32 block_size;
	__le32 page_size;
	__le32 num_physical;
	__le64 manufacturer_id;
	__le64 serial_num;
	char fw_version[32];
	char memory_type[5];
	char product_name[32];
} __packed;

/* The command structures each get a cache line (or more) of their own */
#define TZ_STORAGE_CMD_ALIGN		ARCH_DMA_MINALIGN

/* Largest transfer handed to TrustZone in one call */
#define TZ_STORAGE_MAX_XFER		SZ_256K

/* One page for the command structures followed by the bounce buffer */
#define TZ_STORAGE_SHARED_SIZE		(SZ_4K + TZ_STORAGE_MAX_XFER)

struct qcom_tz_storage_priv {
	/* Command structures and bounce buffer, shared with TrustZone */
	struct tz_storage_cmd_hdr *hdr;
	struct tz_storage_cmd_details *details;
	void *bounce;
	u32 block_size;
	u64 total_blocks;
};

static int qcom_tz_storage_cmd(struct qcom_tz_storage_priv *priv,
			       enum tz_storage_cmd cmd, u64 lba, u64 len,
			       void *buf)
{
	struct qcom_scm_desc desc = {
		.svc = QCOM_SCM_SVC_STORAGE,
		.cmd = QCOM_SCM_STORAGE_CMD,
		.arginfo = QCOM_SCM_ARGS(4, QCOM_SCM_RO, QCOM_SCM_VAL,
					 QCOM_SCM_RW, QCOM_SCM_VAL),
		.args[0] = (ulong)priv->hdr,
		.args[1] = sizeof(*priv->hdr),
		.args[2] = (ulong)priv->details,
		.args[3] = sizeof(*priv->details),
	};
	struct qcom_scm_res res;
	int ret;

	memset(priv->hdr, 0, sizeof(*priv->hdr));
	priv->hdr->storage_type = cpu_to_le64(TZ_STORAGE_TYPE_SPINOR);
	priv->hdr->storage_cmd = cpu_to_le64(cmd);

	memset(priv->details, 0, sizeof(*priv->details));
	priv->details->lba = cpu_to_le64(lba);
	priv->details->length = cpu_to_le64(len);
	priv->details->data_buffer_ptr = cpu_to_le64((ulong)buf);

	/*
	 * TrustZone accesses the command and the data through its own,
	 * uncached view of the memory: nothing may be left in our data cache
	 * before the call, and nothing stale may be read from it afterwards.
	 */
	flush_dcache_range((ulong)priv->hdr, (ulong)priv->hdr + TZ_STORAGE_CMD_ALIGN);
	flush_dcache_range((ulong)priv->details, (ulong)priv->details + TZ_STORAGE_CMD_ALIGN);
	if (buf)
		flush_dcache_range((ulong)buf, ALIGN((ulong)buf + len, ARCH_DMA_MINALIGN));

	ret = qcom_scm_call(&desc, &res);

	if (buf)
		invalidate_dcache_range((ulong)buf, ALIGN((ulong)buf + len, ARCH_DMA_MINALIGN));
	log_debug("cmd %d lba %llu len %llu: %d (%llx %llx %llx)\n", cmd, lba,
		  len, ret, res.result[0], res.result[1], res.result[2]);
	if (ret)
		return ret;

	/* The first result is the storage result code, zero on success */
	if (res.result[0]) {
		log_debug("storage command %d failed: %llu\n", cmd, res.result[0]);
		return -EIO;
	}

	return 0;
}

static ulong qcom_tz_storage_xfer(struct udevice *dev, enum tz_storage_cmd cmd,
				  lbaint_t start, lbaint_t blkcnt, void *buf)
{
	struct qcom_tz_storage_priv *priv = dev_get_priv(dev->parent);
	lbaint_t done = 0, max = TZ_STORAGE_MAX_XFER / priv->block_size;
	int ret;

	while (done < blkcnt) {
		lbaint_t n = min(blkcnt - done, max);
		size_t len = n * priv->block_size;
		void *p = buf + done * priv->block_size;

		if (cmd == TZ_STORAGE_WRITE)
			memcpy(priv->bounce, p, len);

		ret = qcom_tz_storage_cmd(priv, cmd, start + done, len,
					  cmd == TZ_STORAGE_ERASE ? NULL : priv->bounce);
		if (ret) {
			log_err("TZ storage command %d failed at block %llu: %d\n",
				cmd, (u64)(start + done), ret);
			break;
		}

		if (cmd == TZ_STORAGE_READ)
			memcpy(p, priv->bounce, len);

		done += n;
	}

	return done;
}

static ulong qcom_tz_storage_read(struct udevice *dev, lbaint_t start,
				  lbaint_t blkcnt, void *buf)
{
	return qcom_tz_storage_xfer(dev, TZ_STORAGE_READ, start, blkcnt, buf);
}

static ulong qcom_tz_storage_write(struct udevice *dev, lbaint_t start,
				   lbaint_t blkcnt, const void *buf)
{
	return qcom_tz_storage_xfer(dev, TZ_STORAGE_WRITE, start, blkcnt,
				    (void *)buf);
}

static ulong qcom_tz_storage_erase(struct udevice *dev, lbaint_t start,
				   lbaint_t blkcnt)
{
	return qcom_tz_storage_xfer(dev, TZ_STORAGE_ERASE, start, blkcnt, NULL);
}

static const struct blk_ops qcom_tz_storage_blk_ops = {
	.read = qcom_tz_storage_read,
	.write = qcom_tz_storage_write,
	.erase = qcom_tz_storage_erase,
};

U_BOOT_DRIVER(qcom_tz_storage_blk) = {
	.name = "qcom_tz_storage_blk",
	.id = UCLASS_BLK,
	.ops = &qcom_tz_storage_blk_ops,
};

static int qcom_tz_storage_probe(struct udevice *dev)
{
	struct qcom_tz_storage_priv *priv = dev_get_priv(dev);
	struct tz_storage_info *info;
	struct blk_desc *desc;
	struct udevice *bdev;
	phys_addr_t shared;
	int ret;

	/*
	 * Everything shared with TrustZone has to live below 4GiB: the flash
	 * controller is driven with 32-bit DMA addresses. U-Boot itself (and
	 * its heap) usually sits at the top of a much larger DRAM.
	 */
	shared = SZ_4G;
	ret = lmb_alloc_mem(LMB_MEM_ALLOC_MAX, SZ_4K, &shared,
			    TZ_STORAGE_SHARED_SIZE, LMB_NONE);
	if (ret)
		return ret;

	priv->hdr = (void *)shared;
	priv->details = (void *)shared + TZ_STORAGE_CMD_ALIGN;
	priv->bounce = (void *)shared + SZ_4K;

	info = priv->bounce;
	memset(info, 0, sizeof(*info));
	ret = qcom_tz_storage_cmd(priv, TZ_STORAGE_GET_INFO, 0, sizeof(*info), info);
	if (ret) {
		dev_dbg(dev, "no TrustZone storage: %d\n", ret);
		goto free_shared;
	}

	priv->block_size = le32_to_cpu(info->block_size);
	priv->total_blocks = le64_to_cpu(info->total_blocks);
	if (!priv->block_size || !priv->total_blocks ||
	    priv->block_size > TZ_STORAGE_MAX_XFER) {
		ret = -EINVAL;
		goto free_shared;
	}

	ret = blk_create_devicef(dev, "qcom_tz_storage_blk", "blk", UCLASS_FIRMWARE,
				 -1, priv->block_size, priv->total_blocks, &bdev);
	if (ret)
		goto free_shared;

	desc = dev_get_uclass_plat(bdev);
	snprintf(desc->vendor, sizeof(desc->vendor), "Qualcomm TZ");
	snprintf(desc->product, sizeof(desc->product), "%.*s",
		 (int)sizeof(info->product_name), info->product_name);
	snprintf(desc->revision, sizeof(desc->revision), "%.*s",
		 (int)sizeof(desc->revision) - 1, info->fw_version);

	ret = blk_probe_or_unbind(bdev);
	if (!ret)
		return 0;

free_shared:
	lmb_free(shared, TZ_STORAGE_SHARED_SIZE, LMB_NONE);
	return ret;
}

/*
 * The block layer finds devices of an interface type through the uclass of
 * their parent, hence UCLASS_FIRMWARE: it is what "tzflash" is registered for.
 */
U_BOOT_DRIVER(qcom_tz_storage) = {
	.name = "qcom_tz_storage",
	.id = UCLASS_FIRMWARE,
	.probe = qcom_tz_storage_probe,
	.priv_auto = sizeof(struct qcom_tz_storage_priv),
};

/*
 * Nothing refers to the storage service, so it would never get probed and its
 * block device would never show up. Probe it once the system is up: U-Boot
 * looks for partitions (environment, firmware, boot targets) on any block
 * device.
 */
static int qcom_tz_storage_init(void)
{
	struct udevice *dev;

	uclass_get_device_by_name(UCLASS_FIRMWARE, "tz-storage", &dev);

	return 0;
}
EVENT_SPY_SIMPLE(EVT_LAST_STAGE_INIT, qcom_tz_storage_init);

/*
 * There is no devicetree node for the storage service. It hangs off the SCM
 * firmware node of the platforms known to route their boot flash through
 * TrustZone.
 */
static int qcom_tz_storage_scm_bind(struct udevice *dev)
{
	return device_bind_driver(dev, "qcom_tz_storage", "tz-storage", NULL);
}

static const struct udevice_id qcom_tz_storage_scm_ids[] = {
	{ .compatible = "qcom,scm-sc7280" },
	{ .compatible = "qcom,scm-sc8280xp" },
	{ }
};

U_BOOT_DRIVER(qcom_tz_storage_scm) = {
	.name = "qcom_tz_storage_scm",
	.id = UCLASS_FIRMWARE,
	.of_match = qcom_tz_storage_scm_ids,
	.bind = qcom_tz_storage_scm_bind,
};
