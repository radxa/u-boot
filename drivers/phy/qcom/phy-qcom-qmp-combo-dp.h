/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QCOM_QMP_COMBO_DP_H
#define QCOM_QMP_COMBO_DP_H

struct phy_configure_opts_dp;

struct qmp_combo_dp {
	void __iomem *phy;
	void __iomem *pll;
	void __iomem *tx[2];
	const struct qcom_dp_pll *cfg;
	u8 lanes;
	bool powered;
};

void qmp_dp_aux_init(struct qmp_combo_dp *dp);
int qmp_dp_configure(struct qmp_combo_dp *dp, const struct phy_configure_opts_dp *opts);
int qmp_dp_power_on(struct udevice *dev, struct qmp_combo_dp *dp);
void qmp_dp_power_off(struct qmp_combo_dp *dp);

#endif
