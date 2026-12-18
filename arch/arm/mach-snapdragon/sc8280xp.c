// SPDX-License-Identifier: GPL-2.0+
/*
 * SC8280XP specific setup when U-Boot replaces the vendor UEFI (XBL Core)
 */

#define LOG_CATEGORY LOGC_BOARD
#define pr_fmt(fmt) "QCOM: " fmt

#include <dm/ofnode.h>
#include <dm/of_extra.h>
#include <fdtdec.h>
#include <event.h>
#include <log.h>
#include <soc/qcom/scm.h>

/*
 * DMA from PCIe endpoints goes through an SMMUv3 which is owned by the
 * hypervisor and only paravirtualised to us through SCM calls. It powers up
 * with an empty stream table, so the first transaction of any endpoint raises
 * C_BAD_STREAMID, which the secure world treats as fatal.
 *
 * The vendor UEFI attaches a stage 1 context per endpoint while it runs and
 * switches every stream to stage 1 bypass on ExitBootServices, which is the
 * state operating systems rely on: there is no node for this SMMU in the
 * devicetree. We don't need DMA isolation in U-Boot, so go to bypass right
 * away.
 */
#define SC8280XP_PCIE_SMMUV3_BASE	0x14f80000

static int sc8280xp_smmuv3_bypass(void)
{
	int ret;

	if (!ofnode_device_is_compatible(ofnode_root(), "qcom,sc8280xp"))
		return 0;

	ret = qcom_scm_smmuv3_all_s1_bypass(SC8280XP_PCIE_SMMUV3_BASE);
	if (ret)
		log_warning("Failed to put the PCIe SMMUv3 into bypass: %d\n", ret);

	return 0;
}
EVENT_SPY_SIMPLE(EVT_DM_POST_INIT_R, sc8280xp_smmuv3_bypass);
