/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef __QCOM_MDSS_H
#define __QCOM_MDSS_H

#include <dm/uclass-id.h>

struct udevice;

int qcom_mdss_get_sink(struct udevice *dev, enum uclass_id id, unsigned int lanes,
		       struct udevice **sink);

#endif
