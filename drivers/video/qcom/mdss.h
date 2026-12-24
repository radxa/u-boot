/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef __QCOM_MDSS_H
#define __QCOM_MDSS_H

#include <dm/uclass-id.h>
#include <linux/types.h>

struct udevice;

struct qcom_video_limits {
	u32 max_width;
	u32 max_active_rate; /* Active pixels per second including vertical blanking */
	u32 max_pixel_hz;    /* Exclusive link limit including horizontal blanking */
	u32 max_pixels;      /* Framebuffer capacity, zero if unconstrained */
};

void qcom_mdss_get_limits(struct udevice *dev, struct qcom_video_limits *limits);
int qcom_mdss_get_sink(struct udevice *dev, enum uclass_id id, unsigned int lanes,
		       struct udevice **sink);

#endif
