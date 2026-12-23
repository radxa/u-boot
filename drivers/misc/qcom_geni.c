// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2025 Qualcomm Innovation Center, Inc. All rights reserved.
 * Copyright (c) 2025, Linaro Ltd.
 */

#define pr_fmt(fmt) "GENI-SE: " fmt

#include <blk.h>
#include <part.h>
#include <asm/global_data.h>
#include <dm/device.h>
#include <dm/read.h>
#include <soc/qcom/scm.h>
#include <dm/device-internal.h>
#include <dm/lists.h>
#include <dm/uclass-internal.h>
#include <elf.h>
#include <linux/bitfield.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <misc.h>
#include <linux/printk.h>
#include <soc/qcom/geni-se.h>
#include <soc/qcom/qup-fw-load.h>
#include <soc/qcom/minicore.h>
#include <dm/device_compat.h>

DECLARE_GLOBAL_DATA_PTR;

struct qup_se_rsc {
	phys_addr_t base;
	phys_addr_t wrapper_base;
	struct udevice *dev;

	enum geni_se_xfer_mode mode;
	enum geni_se_protocol_type protocol;
};

struct geni_se_plat {
	bool need_child_probe;
	bool need_firmware_image;
	const void *fw;
	size_t fw_size;
};

/**
 * geni_enable_interrupts() Enable interrupts.
 * @rsc: Pointer to a structure representing SE-related resources.
 *
 * Enable the required interrupts during the firmware load process.
 *
 * Return: None.
 */
static void geni_enable_interrupts(struct qup_se_rsc *rsc)
{
	u32 reg_value;

	/* Enable required interrupts. */
	writel_relaxed(M_COMMON_GENI_M_IRQ_EN, rsc->base + GENI_M_IRQ_ENABLE);

	reg_value = S_CMD_OVERRUN_EN | S_ILLEGAL_CMD_EN |
				S_CMD_CANCEL_EN | S_CMD_ABORT_EN |
				S_GP_IRQ_0_EN | S_GP_IRQ_1_EN |
				S_GP_IRQ_2_EN | S_GP_IRQ_3_EN |
				S_RX_FIFO_WR_ERR_EN | S_RX_FIFO_RD_ERR_EN;
	writel_relaxed(reg_value, rsc->base + GENI_S_IRQ_ENABLE);

	/* DMA mode configuration. */
	reg_value = DMA_TX_IRQ_EN_SET_RESET_DONE_EN_SET_BMSK |
		    DMA_TX_IRQ_EN_SET_SBE_EN_SET_BMSK |
		    DMA_TX_IRQ_EN_SET_DMA_DONE_EN_SET_BMSK;
	writel_relaxed(reg_value, rsc->base + DMA_TX_IRQ_EN_SET);
	reg_value = DMA_RX_IRQ_EN_SET_FLUSH_DONE_EN_SET_BMSK |
		    DMA_RX_IRQ_EN_SET_RESET_DONE_EN_SET_BMSK |
		    DMA_RX_IRQ_EN_SET_SBE_EN_SET_BMSK |
		    DMA_RX_IRQ_EN_SET_DMA_DONE_EN_SET_BMSK;
	writel_relaxed(reg_value, rsc->base + DMA_RX_IRQ_EN_SET);
}

/**
 * geni_flash_fw_revision() - Flash the firmware revision.
 * @rsc: Pointer to a structure representing SE-related resources.
 * @hdr: Pointer to the ELF header of the Serial Engine.
 *
 * Flash the firmware revision and protocol into the respective register.
 *
 * Return: None.
 */
static void geni_flash_fw_revision(struct qup_se_rsc *rsc, const struct elf_se_hdr *hdr)
{
	u32 reg_value;

	/* Flash firmware revision register. */
	reg_value = (hdr->serial_protocol << FW_REV_PROTOCOL_SHFT) |
		    (hdr->fw_version & 0xFF << FW_REV_VERSION_SHFT);
	writel_relaxed(reg_value, rsc->base + SE_GENI_FW_REVISION);

	reg_value = (hdr->serial_protocol << FW_REV_PROTOCOL_SHFT) |
		    (hdr->fw_version & 0xFF << FW_REV_VERSION_SHFT);

	writel_relaxed(reg_value, rsc->base + SE_S_FW_REVISION);
}

/**
 * geni_configure_xfer_mode() - Set the transfer mode.
 * @rsc: Pointer to a structure representing SE-related resources.
 *
 * Set the transfer mode to either FIFO or DMA according to the mode specified by the protocol
 * driver.
 *
 * Return: 0 if successful, otherwise return an error value.
 */
static int geni_configure_xfer_mode(struct qup_se_rsc *rsc)
{
	/* Configure SE FIFO, DMA or GSI mode. */
	switch (rsc->mode) {
	case GENI_GPI_DMA:
		geni_setbits32(rsc->base + QUPV3_SE_GENI_DMA_MODE_EN,
			       GENI_DMA_MODE_EN_GENI_DMA_MODE_EN_BMSK);
		writel_relaxed(0x0, rsc->base + SE_IRQ_EN);
		writel_relaxed(SE_GSI_EVENT_EN_BMSK, rsc->base + SE_GSI_EVENT_EN);
		break;

	case GENI_SE_FIFO:
		geni_clrbits32(rsc->base + QUPV3_SE_GENI_DMA_MODE_EN,
			       GENI_DMA_MODE_EN_GENI_DMA_MODE_EN_BMSK);
		writel_relaxed(SE_IRQ_EN_RMSK, rsc->base + SE_IRQ_EN);
		writel_relaxed(0x0, rsc->base + SE_GSI_EVENT_EN);
		break;

	case GENI_SE_DMA:
		geni_setbits32(rsc->base + QUPV3_SE_GENI_DMA_MODE_EN,
			       GENI_DMA_MODE_EN_GENI_DMA_MODE_EN_BMSK);
		writel_relaxed(SE_IRQ_EN_RMSK, rsc->base + SE_IRQ_EN);
		writel_relaxed(0x0, rsc->base + SE_GSI_EVENT_EN);
		break;

	default:
		dev_err(rsc->dev, "invalid se mode: %d\n", rsc->mode);
		return -EINVAL;
	}
	return 0;
}

/**
 * geni_config_common_control() - Configure common CGC and disable high priority interrupt.
 * @rsc: Pointer to a structure representing SE-related resources.
 *
 * Configure the common CGC and disable high priority interrupts until the current low priority
 * interrupts are handled.
 *
 * Return: None.
 */
static void geni_config_common_control(struct qup_se_rsc *rsc)
{
	/*
	 * Disable high priority interrupt until current low priority interrupts are handled.
	 */
	geni_setbits32(rsc->wrapper_base + QUPV3_COMMON_CFG,
		       FAST_SWITCH_TO_HIGH_DISABLE_BMASK);

	/*
	 * Set AHB_M_CLK_CGC_ON to indicate hardware controls se-wrapper cgc clock.
	 */
	geni_setbits32(rsc->wrapper_base + QUPV3_SE_AHB_M_CFG,
		       AHB_M_CLK_CGC_ON_BMASK);

	/* Let hardware to control common cgc. */
	geni_setbits32(rsc->wrapper_base + QUPV3_COMMON_CGC_CTRL,
		       COMMON_CSR_SLV_CLK_CGC_ON_BMASK);
}

static int load_se_firmware(struct qup_se_rsc *rsc, const struct elf_se_hdr *hdr)
{
	struct elf_se_hdr tmp_hdr;
	const u32 *fw_val_arr, *cfg_val_arr;
	const u8 *cfg_idx_arr;
	u32 i, reg_value, mask;
	int ret;

	if (hdr) {
		fw_val_arr = (const u32 *)((const u8 *)hdr + hdr->fw_offset);
		cfg_idx_arr = (const u8 *)hdr + hdr->cfg_idx_offset;
		cfg_val_arr = (const u32 *)((const u8 *)hdr + hdr->cfg_val_offset);
	} else if (IS_ENABLED(CONFIG_QCOM_GENI_MINICORE)) {
		/*
		 * Minicore controllers come with pre-configured functionality
		 * and don't need a firmware download and just need the register
		 * configuration. Hence, skipping the firmware part and setting
		 * up just the register configuration related information.
		 */
		const struct qup_mini_core_info *qmc = qup_mini_cores;

		for (; qmc->serial_protocol != GENI_SE_INVALID_PROTO; qmc++)
			if (qmc->serial_protocol == rsc->protocol)
				break;

		if (qmc->serial_protocol == GENI_SE_INVALID_PROTO) {
			dev_err(rsc->dev, "Invalid MINICORE protocol (%d)\n",
				rsc->protocol);
			return -EINVAL;
		}

		tmp_hdr.magic = MAGIC_NUM_SE;
		tmp_hdr.version = 1;
		tmp_hdr.serial_protocol = rsc->protocol;
		tmp_hdr.fw_version = qmc->fw_version;
		tmp_hdr.cfg_version = qmc->cfg_version;
		tmp_hdr.fw_size_in_items = qmc->cfg_ram_count;
		tmp_hdr.cfg_size_in_items = qmc->cfg_count;
		hdr = &tmp_hdr;
		fw_val_arr = (const u32 *)qmc->cfg_ram;
		cfg_idx_arr = (const u8 *)qmc->cfg_idx;
		cfg_val_arr = (const u32 *)qmc->cfg_val;
	} else {
		dev_err(rsc->dev, "Neither fw nor register settings found\n");
		return -EINVAL;
	}

	if (ALIGN(hdr->fw_size_in_items, 2) >= MAX_GENI_CFG_RAMn_CNT) {
		dev_err(rsc->dev, "firmware size is too large\n");
		return -EINVAL;
	}

	geni_config_common_control(rsc);

	/* Allows to drive corresponding data according to hardware value. */
	writel_relaxed(0x0, rsc->base + GENI_OUTPUT_CTRL);

	/* Set SCLK and HCLK to program RAM */
	geni_setbits32(rsc->base + GENI_CGC_CTRL, GENI_CGC_CTRL_PROG_RAM_SCLK_OFF_BMSK |
		       GENI_CGC_CTRL_PROG_RAM_HCLK_OFF_BMSK);
	writel_relaxed(0x0, rsc->base + SE_GENI_CLK_CTRL);
	geni_clrbits32(rsc->base + GENI_CGC_CTRL, GENI_CGC_CTRL_PROG_RAM_SCLK_OFF_BMSK |
		       GENI_CGC_CTRL_PROG_RAM_HCLK_OFF_BMSK);

	/* Enable required clocks for DMA CSR, TX and RX. */
	reg_value = DMA_GENERAL_CFG_AHB_SEC_SLV_CLK_CGC_ON_BMSK |
		DMA_GENERAL_CFG_DMA_AHB_SLV_CLK_CGC_ON_BMSK |
		DMA_GENERAL_CFG_DMA_TX_CLK_CGC_ON_BMSK |
		DMA_GENERAL_CFG_DMA_RX_CLK_CGC_ON_BMSK;

	geni_setbits32(rsc->base + DMA_GENERAL_CFG, reg_value);

	/* Let hardware control CGC by default. */
	writel_relaxed(DEFAULT_CGC_EN, rsc->base + GENI_CGC_CTRL);

	/* Set version of the configuration register part of firmware. */
	writel_relaxed(hdr->cfg_version, rsc->base + GENI_INIT_CFG_REVISION);
	writel_relaxed(hdr->cfg_version, rsc->base + GENI_S_INIT_CFG_REVISION);

	/* Configure GENI primitive table. */
	for (i = 0; i < hdr->cfg_size_in_items; i++)
		writel_relaxed(cfg_val_arr[i],
			       rsc->base + GENI_CFG_REG0 + (cfg_idx_arr[i] * sizeof(u32)));

	/* Configure condition for assertion of RX_RFR_WATERMARK condition. */
	reg_value = readl_relaxed(rsc->base + QUPV3_SE_HW_PARAM_1);
	mask = (reg_value >> RX_FIFO_WIDTH_BIT) & RX_FIFO_WIDTH_MASK;
	writel_relaxed(mask - 2, rsc->base + GENI_RX_RFR_WATERMARK_REG);

	/* Let hardware control CGC */
	geni_setbits32(rsc->base + GENI_OUTPUT_CTRL, DEFAULT_IO_OUTPUT_CTRL_MSK);

	ret = geni_configure_xfer_mode(rsc);
	if (ret) {
		dev_err(rsc->dev, "failed to configure xfer mode: %d\n", ret);
		return ret;
	}

	geni_enable_interrupts(rsc);

	geni_flash_fw_revision(rsc, hdr);

	/* Program RAM address space. */
	for (i = 0; i < hdr->fw_size_in_items; i++)
		writel_relaxed(fw_val_arr[i], rsc->base + SE_GENI_CFG_RAMN + i * sizeof(u32));

	/* Put default values on GENI's output pads. */
	writel_relaxed(0x1, rsc->base + GENI_FORCE_DEFAULT_REG);

	/* High to low SCLK and HCLK to finish RAM. */
	geni_setbits32(rsc->base + GENI_CGC_CTRL, GENI_CGC_CTRL_PROG_RAM_SCLK_OFF_BMSK |
			GENI_CGC_CTRL_PROG_RAM_HCLK_OFF_BMSK);
	geni_setbits32(rsc->base + SE_GENI_CLK_CTRL, GENI_CLK_CTRL_SER_CLK_SEL_BMSK);
	geni_clrbits32(rsc->base + GENI_CGC_CTRL, GENI_CGC_CTRL_PROG_RAM_SCLK_OFF_BMSK |
			GENI_CGC_CTRL_PROG_RAM_HCLK_OFF_BMSK);

	/* Serial engine DMA interface is enabled. */
	geni_setbits32(rsc->base + SE_DMA_IF_EN, DMA_IF_EN_DMA_IF_EN_BMSK);

	/* Enable or disable FIFO interface of the serial engine. */
	if (rsc->mode == GENI_SE_FIFO)
		geni_clrbits32(rsc->base + SE_FIFO_IF_DISABLE, FIFO_IF_DISABLE);
	else
		geni_setbits32(rsc->base + SE_FIFO_IF_DISABLE, FIFO_IF_DISABLE);

	return 0;
}

/**
 * elf_phdr_valid() - Validate an ELF header.
 * @phdr: Pointer to the ELF header.
 *
 * Validate the ELF header by comparing the fields stored in p_flags and the payload type.
 *
 * Return: true if the validation is successful, false otherwise.
 */
static bool elf_phdr_valid(const Elf32_Phdr *phdr)
{
	if (phdr->p_type != PT_LOAD || !phdr->p_memsz)
		return false;

	if (MI_PBT_PAGE_MODE_VALUE(phdr->p_flags) == MI_PBT_NON_PAGED_SEGMENT &&
	    MI_PBT_SEGMENT_TYPE_VALUE(phdr->p_flags) != MI_PBT_HASH_SEGMENT &&
	    MI_PBT_ACCESS_TYPE_VALUE(phdr->p_flags) != MI_PBT_NOTUSED_SEGMENT &&
	    MI_PBT_ACCESS_TYPE_VALUE(phdr->p_flags) != MI_PBT_SHARED_SEGMENT)
		return true;

	return false;
}

/**
 * valid_seg_size() - Validate the segment size.
 * @pelfseg: Pointer to the ELF header.
 * @p_filesz: Pointer to the file size.
 *
 * Validate the ELF segment size by comparing the file size.
 *
 * Return: true if the segment is valid, false if the segment is invalid.
 */
static bool valid_seg_size(const struct elf_se_hdr *pelfseg, Elf32_Word p_filesz)
{
	if (!pelfseg->fw_size_in_items || pelfseg->fw_offset < sizeof(*pelfseg) ||
	    !IS_ALIGNED(pelfseg->fw_offset, sizeof(u32)) ||
	    !IS_ALIGNED(pelfseg->cfg_val_offset, sizeof(u32)))
		return false;

	if (pelfseg->cfg_size_in_items &&
	    (pelfseg->cfg_idx_offset < sizeof(*pelfseg) ||
	     pelfseg->cfg_val_offset < sizeof(*pelfseg)))
		return false;

	return p_filesz >= pelfseg->fw_offset + pelfseg->fw_size_in_items * sizeof(u32) &&
	       p_filesz >= pelfseg->cfg_idx_offset + pelfseg->cfg_size_in_items * sizeof(u8) &&
	       p_filesz >= pelfseg->cfg_val_offset + pelfseg->cfg_size_in_items * sizeof(u32);
}

/* Validate the ELF program table before following any segment offsets. */
static int read_elf(const struct geni_se_plat *plat, enum geni_se_protocol_type protocol,
		    const struct elf_se_hdr **hdr)
{
	const Elf32_Ehdr *ehdr = plat->fw;
	const Elf32_Phdr *phdr;
	size_t size = plat->fw_size;
	int i;

	if (size < sizeof(*ehdr) || !IS_ELF(*ehdr) ||
	    ehdr->e_ident[EI_CLASS] != ELFCLASS32 ||
	    ehdr->e_ident[EI_DATA] != ELFDATA2LSB ||
	    ehdr->e_ident[EI_VERSION] != EV_CURRENT ||
	    ehdr->e_ehsize != sizeof(*ehdr) ||
	    ehdr->e_phentsize != sizeof(*phdr) || ehdr->e_phnum < 2 ||
	    ehdr->e_phoff < sizeof(*ehdr) || ehdr->e_phoff > size ||
	    !IS_ALIGNED(ehdr->e_phoff, sizeof(u32)) ||
	    ehdr->e_phnum > (size - ehdr->e_phoff) / sizeof(*phdr))
		return -EINVAL;

	phdr = plat->fw + ehdr->e_phoff;
	for (i = 0; i < ehdr->e_phnum; i++, phdr++) {
		const struct elf_se_hdr *se;

		if (!elf_phdr_valid(phdr))
			continue;

		if (phdr->p_offset > size || phdr->p_filesz > size - phdr->p_offset ||
		    phdr->p_filesz > phdr->p_memsz ||
		    !IS_ALIGNED(phdr->p_offset, sizeof(u32)))
			return -EINVAL;
		if (phdr->p_filesz < sizeof(*se))
			continue;

		se = plat->fw + phdr->p_offset;
		if (se->magic == MAGIC_NUM_SE && se->version == 1 &&
		    se->serial_protocol == protocol && valid_seg_size(se, phdr->p_filesz)) {
			*hdr = se;
			return 0;
		}
	}

	return -EINVAL;
}

static u32 geni_se_protocol(phys_addr_t base)
{
	return FIELD_GET(FW_REV_PROTOCOL_MSK, readl(base + GENI_FW_REVISION_RO));
}

static bool geni_se_is_minicore(phys_addr_t base)
{
	return readl(base + SE_HW_PARAM_2) & GENI_USE_MINICORES;
}

static int load_qupfw(struct udevice *wrapper, bool nor_only);

int qcom_geni_load_firmware(phys_addr_t qup_base,
			    struct udevice *dev)
{
	const struct geni_se_plat *plat = dev_get_plat(dev->parent);
	const struct elf_se_hdr *hdr = NULL;
	struct qup_se_rsc rsc;
	bool minicore;
	int ret;

	rsc.dev = dev;
	rsc.base = qup_base;
	rsc.wrapper_base = dev_read_addr(dev->parent);

	/* FIXME: GSI DMA mode if device has property qcom,gsi-dma-allowed */
	rsc.mode = GENI_SE_FIFO;

	switch (device_get_uclass_id(dev)) {
	case UCLASS_I2C:
		rsc.protocol = GENI_SE_I2C;
		break;
	case UCLASS_SPI:
		rsc.protocol = GENI_SE_SPI;
		break;
	case UCLASS_SERIAL:
		rsc.protocol = GENI_SE_UART;
		break;
	default:
		return -EINVAL;
	}

	/* Minicores and programmable engines can share the same wrapper. */
	minicore = geni_se_is_minicore(rsc.base);
	if (!plat->fw && (!minicore || IS_ENABLED(CONFIG_QCOM_GENI_FW_PAS))) {
		/* PCI power sequencing can need I2C before EVT_LAST_STAGE_INIT. */
		if (!(gd->flags & GD_FLG_RELOC))
			return -ENOENT;

		ret = load_qupfw(dev->parent, true);
		if (ret)
			return ret;
	}

	/* PAS may have programmed and protected this engine. */
	if (IS_ENABLED(CONFIG_QCOM_GENI_FW_PAS)) {
		u32 proto = geni_se_protocol(rsc.base);

		if (proto != GENI_SE_INVALID_PROTO)
			return proto == rsc.protocol ? 0 : -ENXIO;
	}

	if (!minicore) {
		ret = read_elf(plat, rsc.protocol, &hdr);
		if (ret) {
			dev_err(dev, "Failed to read ELF: %d\n", ret);
			return ret;
		}
	}

	dev_info(dev, "Loading QUP firmware...\n");

	return load_se_firmware(&rsc, hdr);
}

/*
 * We need to determine if firmware loading is necessary. Best way to do that is to check the FW
 * revision of each QUP and see if it has already been loaded.
 */
static int geni_se_of_to_plat(struct udevice *dev)
{
	ofnode child;
	struct resource res;
	struct geni_se_plat *plat = dev_get_plat(dev);

	plat->need_child_probe = false;
	/* PAS starts GSI even when XBL has already loaded every engine. */
	plat->need_firmware_image = IS_ENABLED(CONFIG_QCOM_GENI_FW_PAS);

	dev_for_each_subnode(child, dev) {
		if (!ofnode_is_enabled(child))
			continue;

		if (ofnode_read_resource(child, 0, &res))
			continue;

		if (geni_se_protocol(res.start) != GENI_SE_INVALID_PROTO)
			continue;

		plat->need_child_probe = true;
		if (!geni_se_is_minicore(res.start))
			plat->need_firmware_image = true;
	}

	return 0;
}

#define QUPFW_PART_TYPE_GUID "21d1219f-2ed1-4ab4-930a-41a16ae75f7f"

static int qupfw_partition(struct udevice *dev, struct disk_partition *part)
{
	struct blk_desc *desc = dev_get_uclass_plat(dev);
	int i;

	if (!desc || desc->part_type == PART_TYPE_UNKNOWN)
		return -ENOENT;

	for (i = 1; !part_get_info(desc, i, part); i++) {
		if (!strcmp(part->type_guid, QUPFW_PART_TYPE_GUID))
			return 0;
	}

	return -ENOENT;
}

static int find_qupfw_part(struct udevice **blk_dev, struct disk_partition *part,
			   bool nor_only)
{
	struct udevice *storage;
	int ret;

	/*
	 * When the boot NOR is present, take QUP firmware from that device.
	 * The order of the other block devices depends on probe order.
	 */
	if (IS_ENABLED(CONFIG_QCOM_TZ_STORAGE) &&
	    !uclass_find_device_by_name(UCLASS_FIRMWARE, "tz-storage", &storage)) {
		ret = device_probe(storage);
		if (ret)
			return ret;

		ret = blk_get_from_parent(storage, blk_dev);
		if (ret)
			return ret;

		return qupfw_partition(*blk_dev, part);
	}

	/* Probing arbitrary block devices here could recurse into PCI or I2C. */
	if (nor_only)
		return -ENOENT;

	uclass_foreach_dev_probe(UCLASS_BLK, *blk_dev) {
		if (!qupfw_partition(*blk_dev, part))
			return 0;
	}

	return -ENOENT;
}

static void probe_children_load_firmware(struct udevice *dev)
{
	ofnode child;
	struct udevice *child_dev;
	struct resource res;
	int ret;

	dev_for_each_subnode(child, dev) {
		if (!ofnode_is_enabled(child))
			continue;

		if (ofnode_read_resource(child, 0, &res))
			continue;

		if (geni_se_protocol(res.start) != GENI_SE_INVALID_PROTO)
			continue;

		ret = 0;
		/* Find the device for this ofnode, or bind it */
		if (device_find_global_by_ofnode(child, &child_dev))
			ret = lists_bind_fdt(dev, child, &child_dev, NULL, false);
		if (ret) {
			/* Skip nodes that don't have drivers */
			debug("Failed to probe child %s: %d\n", ofnode_get_name(child), ret);
			continue;
		}
		debug("Probing child %s for fw loading\n", child_dev->name);
		device_probe(child_dev);
	}
}

#define MAX_FW_BUF_SIZE (128 * 1024)

static int load_qupfw(struct udevice *wrapper, bool nor_only)
{
	struct disk_partition part;
	struct udevice *blk_dev, *dev;
	void *buf;
	size_t len;
	int ret;

	ret = find_qupfw_part(&blk_dev, &part, nor_only);
	if (ret)
		return ret;

	if (!part.size || !part.blksz || part.size > MAX_FW_BUF_SIZE / part.blksz)
		return -EINVAL;

	len = part.size * part.blksz;
	buf = malloc(len);
	if (!buf)
		return -ENOMEM;

	if (blk_read(blk_dev, part.start, part.size, buf) != part.size) {
		free(buf);
		return -EIO;
	}

	/* PAS starts the GSI and may also initialise individual engines. */
	if (IS_ENABLED(CONFIG_QCOM_GENI_FW_PAS)) {
		ret = qcom_pas_load(QCOM_PAS_ID_QUPV3FW, buf, len, true);
		if (ret) {
			free(buf);
			return ret;
		}
	}

	/* All wrappers use the same image. Load and authenticate it only once. */
	uclass_foreach_dev(dev, wrapper->uclass) {
		struct geni_se_plat *plat;

		if (dev->driver != wrapper->driver)
			continue;

		plat = dev_get_plat(dev);
		plat->fw = buf;
		plat->fw_size = len;
	}

	return 0;
}

static int qcom_geni_fw_initialise(void)
{
	struct udevice *dev;
	int ret = 0;

	uclass_foreach_dev_probe(UCLASS_MISC, dev) {
		struct geni_se_plat *plat;

		if (dev->driver != DM_DRIVER_GET(geni_se_qup))
			continue;

		plat = dev_get_plat(dev);
		if (plat->need_firmware_image && !plat->fw) {
			if (ret)
				continue;
			ret = load_qupfw(dev, false);
			if (ret) {
				dev_err(dev, "Failed to load QUP firmware: %d\n", ret);
				continue;
			}
		}

		if (plat->need_child_probe)
			probe_children_load_firmware(dev);
	}

	return 0;
}

EVENT_SPY_SIMPLE(EVT_LAST_STAGE_INIT, qcom_geni_fw_initialise);

static const struct udevice_id geni_ids[] = {
	{ .compatible = "qcom,geni-se-qup" },
	{}
};

U_BOOT_DRIVER(geni_se_qup) = {
	.name = "geni-se-qup",
	.id = UCLASS_MISC,
	.of_match = geni_ids,
	.of_to_plat = geni_se_of_to_plat,
	.plat_auto = sizeof(struct geni_se_plat),
	.flags = DM_FLAG_DEFAULT_PD_CTRL_OFF,
};
