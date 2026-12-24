/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __QCOM_DP_H
#define __QCOM_DP_H

#include <clk.h>
#include <fdtdec.h>
#include <generic-phy.h>
#include <phy-dp.h>
#include <soc/qcom/rpmhpd.h>

#include "mdss.h"

#define DP_MAX_LANES	4
#define DP_BW_UNIT_HZ	27000000U

struct qcom_dp {
	void __iomem *ahb;
	void __iomem *aux;
	void __iomem *link;
	void __iomem *p0;
	struct phy phy;
	struct clk iface;
	struct clk aux_clk;
	struct clk link_clk;
	struct clk link_iface;
	struct clk pixel;
	struct rpmhpd_vote vote;
	u8 lanes;
	u8 bandwidth; /* DPCD LINK_BW_SET in units of 27 MHz */
	u8 caps[16];
	bool trained;
	bool streaming;
};

struct qcom_dp_tu {
	u32 size;
	u32 valid;
	u32 delay;
	u32 upper_count;
	u32 lower_count;
};

int qcom_dp_aux_init(struct qcom_dp *dp);
void qcom_dp_aux_exit(struct qcom_dp *dp);
int qcom_dp_read_edid(struct udevice *dev, u8 *buf, int size);
int qcom_dp_read(struct qcom_dp *dp, u32 addr, u8 *buf, int len);
int qcom_dp_write(struct qcom_dp *dp, u32 addr, const u8 *buf, int len);
int qcom_dp_calc_tu(u32 pixel_hz, u8 lanes, u8 bw, struct qcom_dp_tu *tu);
int qcom_dp_train(struct qcom_dp *dp);
void qcom_dp_choose_mode(u8 *edid, int size, const struct qcom_video_limits *limits,
			 struct display_timing *timing);
int qcom_dp_start(struct qcom_dp *dp, const struct display_timing *timing);
void qcom_dp_stop(struct qcom_dp *dp);

#endif
