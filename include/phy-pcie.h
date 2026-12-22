/* SPDX-License-Identifier: GPL-2.0+ */

#ifndef __PHY_PCIE_H
#define __PHY_PCIE_H

/**
 * struct phy_configure_opts_pcie - PCI Express PHY configuration
 * @lanes: Number of lanes assigned to the controller
 */
struct phy_configure_opts_pcie {
	unsigned int lanes;
};

#endif /* __PHY_PCIE_H */
