// SPDX-License-Identifier: GPL-2.0+
/*
 * SC8280XP specific setup when U-Boot replaces the vendor UEFI (XBL Core)
 */

#define LOG_CATEGORY LOGC_BOARD
#define pr_fmt(fmt) "QCOM: " fmt

#include <dm/ofnode.h>
#include <dm/of_extra.h>
#include <errno.h>
#include <fdtdec.h>
#include <event.h>
#include <log.h>
#include <asm/io.h>
#include <asm/system.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <soc/qcom/scm.h>

/*
 * DMA from PCIe endpoints goes through an SMMUv3 which, when the Qualcomm
 * hypervisor (QHEE) is present, is owned by it and only paravirtualised to us
 * through SCM calls. It powers up with an empty stream table, so the first
 * transaction of any endpoint raises C_BAD_STREAMID, which the secure world
 * treats as fatal.
 *
 * Under TF-A there is no QHEE and U-Boot runs at EL2, so we talk to the
 * SMMUv3 hardware directly: disable the SMMU (CR0.SMMUEN=0) and make sure
 * GBPA.ABORT is clear, which puts every stream into bypass.
 *
 * The vendor UEFI attaches a stage 1 context per endpoint while it runs and
 * switches every stream to stage 1 bypass on ExitBootServices, which is the
 * state operating systems rely on: there is no node for this SMMU in the
 * devicetree. We don't need DMA isolation in U-Boot, so go to bypass right
 * away.
 */
#define SC8280XP_PCIE_SMMUV3_BASE	0x14f80000
#define SMMU_CR0			0x20
#define SMMU_CR0ACK			0x24
#define SMMU_GBPA			0x44
#define SMMU_GBPA_UPDATE		BIT(31)
#define SMMU_GBPA_ABORT			BIT(20)

static int smmuv3_poll(void __iomem *reg, u32 mask, u32 val)
{
	int i;

	for (i = 0; i < 1000; i++) {
		if ((readl(reg) & mask) == val)
			return 0;
		udelay(1);
	}

	return -ETIMEDOUT;
}

static int sc8280xp_smmuv3_direct_bypass(void)
{
	void __iomem *base = (void __iomem *)SC8280XP_PCIE_SMMUV3_BASE;
	u32 gbpa;
	int ret;

	ret = smmuv3_poll(base + SMMU_GBPA, SMMU_GBPA_UPDATE, 0);
	if (ret)
		return ret;

	gbpa = readl(base + SMMU_GBPA);
	gbpa &= ~SMMU_GBPA_ABORT;
	writel(gbpa | SMMU_GBPA_UPDATE, base + SMMU_GBPA);
	ret = smmuv3_poll(base + SMMU_GBPA, SMMU_GBPA_UPDATE, 0);
	if (ret)
		return ret;

	/* Disable the SMMU: with GBPA.ABORT=0 all streams bypass it. */
	writel(0, base + SMMU_CR0);
	return smmuv3_poll(base + SMMU_CR0ACK, 0xffffffff, 0);
}

static int sc8280xp_smmuv3_bypass(void)
{
	int ret = 0;

	if (!ofnode_device_is_compatible(ofnode_root(), "qcom,sc8280xp"))
		return 0;

	if (current_el() > 1) {
		ret = sc8280xp_smmuv3_direct_bypass();
	} else {
#if IS_ENABLED(CONFIG_QCOM_SCM)
		ret = qcom_scm_smmuv3_all_s1_bypass(SC8280XP_PCIE_SMMUV3_BASE);
#endif
	}

	if (ret)
		log_warning("Failed to put the PCIe SMMUv3 into bypass: %d\n", ret);

	return 0;
}
EVENT_SPY_SIMPLE(EVT_DM_POST_INIT_R, sc8280xp_smmuv3_bypass);
