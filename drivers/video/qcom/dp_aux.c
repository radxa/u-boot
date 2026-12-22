// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm DP AUX, based on Linux drivers/gpu/drm/msm/dp/dp_aux.c
 * Copyright (c) 2017-2020, The Linux Foundation. All rights reserved.
 */

#include <dm.h>
#include <edid.h>
#include <linux/iopoll.h>
#include "dp.h"

/* AHB status, acknowledge and mask form a triplet for each event. */
#define DP_INTR_STATUS		0x020
#define AUX_DONE		BIT(3)
#define AUX_TIMEOUT		BIT(9)
#define AUX_NACK_DEFER		BIT(12)
#define AUX_I2C_NACK		BIT(18)
#define AUX_I2C_DEFER		BIT(21)
#define AUX_EVENTS		(AUX_DONE | BIT(6) | AUX_TIMEOUT | AUX_NACK_DEFER | \
				 BIT(15) | AUX_I2C_NACK | AUX_I2C_DEFER | BIT(27))

#define HPD_CTRL		0x000
#define HPD_ENABLE		BIT(0)
#define HPD_STATUS		0x004
#define HPD_STATE		GENMASK(31, 29)
#define HPD_CONNECTED		BIT(30)
#define HPD_REFTIMER		0x018
#define HPD_REFTIMER_ENABLE	BIT(16)
#define AUX_CTRL		0x030
#define AUX_ENABLE		BIT(0)
#define AUX_RESET		BIT(1)
#define AUX_DATA		0x034
#define AUX_DATA_READ		BIT(0)
#define AUX_INDEX_WRITE		BIT(31)
#define AUX_TRANS_CTRL		0x038
#define AUX_I2C			BIT(8)
#define AUX_GO			BIT(9)
#define AUX_NO_ADDR		BIT(10)
#define AUX_NO_STOP		BIT(11)
#define AUX_TIMEOUT_COUNT	0x03c
#define AUX_LIMITS		0x040
#define AUX_PHY_CLEAR		0x04c
#define AUX_PHY_STATUS		0x0bc
#define AUX_MAX_PAYLOAD		16

static void dp_aux_reset(struct qcom_dp *dp)
{
	writel(0, dp->aux + AUX_TRANS_CTRL);
	writel(AUX_RESET, dp->aux + AUX_CTRL);
	udelay(1000);
	writel(AUX_ENABLE, dp->aux + AUX_CTRL);
}

int qcom_dp_aux_init(struct qcom_dp *dp)
{
	u32 val;
	int ret;

	dp_aux_reset(dp);
	setbits_le32(dp->aux + HPD_REFTIMER, HPD_REFTIMER_ENABLE);
	writel(0xffff, dp->aux + AUX_TIMEOUT_COUNT);
	writel(0xffff, dp->aux + AUX_LIMITS);
	writel(HPD_ENABLE, dp->aux + HPD_CTRL);

	/* Allow the autonomous bridge to boot and sample its HDMI sink. */
	ret = readl_poll_sleep_timeout(dp->aux + HPD_STATUS, val,
				       (val & HPD_STATE) == HPD_CONNECTED, 1000, 500000);

	return ret ? -ENOTCONN : 0;
}

void qcom_dp_aux_exit(struct qcom_dp *dp)
{
	writel(AUX_EVENTS << 1, dp->ahb + DP_INTR_STATUS);
	writel(0, dp->aux + HPD_CTRL);
	writel(0, dp->aux + AUX_CTRL);
	clrbits_le32(dp->aux + HPD_REFTIMER, HPD_REFTIMER_ENABLE);
}

static int dp_aux_transfer(struct qcom_dp *dp, u32 addr, const u8 *tx, u8 *rx,
			   int len, bool i2c)
{
	u32 val, ctrl = AUX_GO;
	int i, ret;

	/* Command FIFO: R/W, 20-bit address, length minus one, payload. */
	val = (addr >> 16) | (rx ? BIT(4) : 0);
	writel(AUX_INDEX_WRITE | (val << 8), dp->aux + AUX_DATA);
	writel(addr & 0xff00, dp->aux + AUX_DATA);
	writel((addr & 0xff) << 8, dp->aux + AUX_DATA);
	writel((len - 1) << 8, dp->aux + AUX_DATA);
	if (tx) {
		for (i = 0; i < len; i++)
			writel(tx[i] << 8, dp->aux + AUX_DATA);
	}

	writel(0, dp->aux + AUX_TRANS_CTRL);
	/* Clear the latched PHY errors before each transaction. */
	readl(dp->aux + AUX_PHY_STATUS);
	writel(0x1f, dp->aux + AUX_PHY_CLEAR);
	writel(0x9f, dp->aux + AUX_PHY_CLEAR);
	writel(0, dp->aux + AUX_PHY_CLEAR);
	writel((AUX_EVENTS << 1) | (AUX_EVENTS << 2), dp->ahb + DP_INTR_STATUS);
	if (i2c)
		ctrl |= AUX_I2C | AUX_NO_ADDR | (tx ? AUX_NO_STOP : 0);
	writel(ctrl, dp->aux + AUX_TRANS_CTRL);

	ret = readl_poll_timeout(dp->ahb + DP_INTR_STATUS, val, val & AUX_EVENTS, 10000);
	writel(ctrl & ~AUX_GO, dp->aux + AUX_TRANS_CTRL);
	val &= AUX_EVENTS;
	writel(val << 1, dp->ahb + DP_INTR_STATUS);
	if (ret || (val & AUX_TIMEOUT)) {
		dp_aux_reset(dp);
		return -ETIMEDOUT;
	}
	/* DONE combined with I2C DEFER indicates a NACK. */
	if ((val & AUX_I2C_NACK) || val == (AUX_I2C_DEFER | AUX_DONE))
		return -EREMOTEIO;
	if (val & (AUX_NACK_DEFER | AUX_I2C_DEFER))
		return -EAGAIN;
	if (val != AUX_DONE)
		return -EIO;
	if (!rx)
		return 0;

	writel(AUX_INDEX_WRITE | AUX_DATA_READ, dp->aux + AUX_DATA);
	readl(dp->aux + AUX_DATA); /* skip the reply header */
	for (i = 0; i < len; i++) {
		val = readl(dp->aux + AUX_DATA);
		if (((val >> 16) & 0xff) != i)
			return -EIO;
		rx[i] = val >> 8;
	}

	return 0;
}

static int dp_aux_xfer(struct qcom_dp *dp, u32 addr, const u8 *tx, u8 *rx,
		       int len, bool i2c)
{
	int i, ret;

	if (addr > 0xfffff || len < 1 || len > AUX_MAX_PAYLOAD || (!tx && !rx))
		return -EINVAL;

	for (i = 0; i < 7; i++) {
		if (i)
			udelay(400);
		if ((readl(dp->aux + HPD_STATUS) & HPD_STATE) != HPD_CONNECTED)
			return -ENOTCONN;

		ret = dp_aux_transfer(dp, addr, tx, rx, len, i2c);
		if (ret != -EAGAIN)
			return ret;
	}

	return -ETIMEDOUT;
}

int qcom_dp_read(struct qcom_dp *dp, u32 addr, u8 *buf, int len)
{
	return dp_aux_xfer(dp, addr, NULL, buf, len, false);
}

int qcom_dp_write(struct qcom_dp *dp, u32 addr, const u8 *buf, int len)
{
	return dp_aux_xfer(dp, addr, buf, NULL, len, false);
}

static int dp_read_edid_block(struct qcom_dp *dp, u8 *buf, int offset)
{
	int i, ret;

	for (i = 0; i < EDID_SIZE; i += AUX_MAX_PAYLOAD) {
		u8 pos = offset + i;

		/* Each read ends with STOP, so always restore the byte offset. */
		ret = dp_aux_xfer(dp, EDID_ADDR, &pos, NULL, 1, true);
		if (ret)
			return ret;
		ret = dp_aux_xfer(dp, EDID_ADDR, NULL, buf + i, AUX_MAX_PAYLOAD, true);
		if (ret)
			return ret;
	}

	if (edid_check_checksum(buf) || (!offset && edid_check_info((void *)buf)))
		return -EBADMSG;

	return 0;
}

int qcom_dp_read_edid(struct udevice *dev, u8 *buf, int size)
{
	struct qcom_dp *dp = dev_get_priv(dev);
	const struct edid1_info *base = (const void *)buf;
	int offset, ret;

	if (!buf || size < EDID_SIZE)
		return -EINVAL;

	size = min(size, EDID_EXT_SIZE);
	for (offset = 0; offset + EDID_SIZE <= size; offset += EDID_SIZE) {
		if (offset && !base->extension_flag)
			break;

		/* The bridge may assert HPD before its downstream EDID is ready. */
		ret = dp_read_edid_block(dp, buf + offset, offset);
		if (ret && ret != -ENOTCONN) {
			mdelay(10);
			ret = dp_read_edid_block(dp, buf + offset, offset);
		}
		if (ret == -ENOTCONN)
			return ret;
		if (ret)
			return offset ?: ret;
	}

	return offset;
}
