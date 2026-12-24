/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __SOC_QCOM_RPMHPD_H__
#define __SOC_QCOM_RPMHPD_H__

#include <linux/types.h>

struct udevice;
struct rpmhpd;

struct rpmhpd_vote {
	struct rpmhpd *domain;
	unsigned int corner;
};

/*
 * Hold the required power level for the lowest OPP at or above min_hz.
 * Pass a zero-initialized vote and optionally receive the OPP rate in hz.
 * Release the vote after the consumer has lowered or stopped its clock.
 */
int rpmhpd_get_opp(struct udevice *dev, struct rpmhpd_vote *vote, u32 min_hz, u32 *hz);
int rpmhpd_put_opp(struct rpmhpd_vote *vote);

#endif
