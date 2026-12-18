// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm Secure Channel Manager (SCM) calls
 *
 * Based on Linux drivers/firmware/qcom/qcom_scm-smc.c
 * Copyright (c) 2015,2019 The Linux Foundation. All rights reserved.
 */

#define LOG_CATEGORY LOGC_BOARD

#include <asm/byteorder.h>
#include <asm/cache.h>
#include <cpu_func.h>
#include <log.h>
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/sizes.h>
#include <soc/qcom/scm.h>

#define QCOM_SCM_FNID(s, c)		((((s) & 0xff) << 8) | ((c) & 0xff))

/* The first three arguments travel in registers, the rest in a buffer */
#define SCM_SMC_N_REG_ARGS		4
#define SCM_SMC_FIRST_EXT_IDX		(SCM_SMC_N_REG_ARGS - 1)
#define SCM_SMC_N_EXT_ARGS		(QCOM_SCM_MAX_ARGS - SCM_SMC_N_REG_ARGS + 1)

#define QCOM_SCM_INTERRUPTED		1
#define QCOM_SCM_V2_EBUSY		-12
#define QCOM_SCM_ENOMEM			-5
#define QCOM_SCM_EOPNOTSUPP		-4
#define QCOM_SCM_EINVAL_ADDR		-3
#define QCOM_SCM_EINVAL_ARG		-2
#define QCOM_SCM_ERROR			-1

#define QCOM_SCM_EBUSY_MAX_RETRY	20

static int qcom_scm_remap_error(long err)
{
	switch (err) {
	case QCOM_SCM_ERROR:
		return -EIO;
	case QCOM_SCM_EINVAL_ADDR:
	case QCOM_SCM_EINVAL_ARG:
		return -EINVAL;
	case QCOM_SCM_EOPNOTSUPP:
		return -EOPNOTSUPP;
	case QCOM_SCM_ENOMEM:
		return -ENOMEM;
	case QCOM_SCM_V2_EBUSY:
		return -EBUSY;
	}

	return -EINVAL;
}

int qcom_scm_call(const struct qcom_scm_desc *desc, struct qcom_scm_res *res)
{
	/* Additional arguments are read by the secure world from memory */
	static u64 ext_args[SCM_SMC_N_EXT_ARGS] __aligned(ARCH_DMA_MINALIGN);
	struct arm_smccc_quirk quirk = { .id = ARM_SMCCC_QUIRK_QCOM_A6 };
	int nargs = desc->arginfo & 0xf, retry = 0, i;
	struct arm_smccc_res smc_res;
	unsigned long a[8] = { 0 };

	if (nargs > QCOM_SCM_MAX_ARGS)
		return -EINVAL;

	a[0] = ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL, ARM_SMCCC_SMC_64,
				  desc->owner ?: ARM_SMCCC_OWNER_SIP,
				  QCOM_SCM_FNID(desc->svc, desc->cmd));
	a[1] = desc->arginfo;
	for (i = 0; i < SCM_SMC_N_REG_ARGS; i++)
		a[2 + i] = desc->args[i];

	if (nargs > SCM_SMC_N_REG_ARGS) {
		for (i = 0; i < SCM_SMC_N_EXT_ARGS; i++)
			ext_args[i] = cpu_to_le64(desc->args[SCM_SMC_FIRST_EXT_IDX + i]);
		flush_dcache_range((ulong)ext_args,
				   ALIGN((ulong)ext_args + sizeof(ext_args),
					 ARCH_DMA_MINALIGN));
		a[2 + SCM_SMC_FIRST_EXT_IDX] = (ulong)ext_args;
	}

	do {
		unsigned long a0 = a[0];

		quirk.state.a6 = 0;

		/*
		 * A call which got interrupted in the secure world is resumed
		 * by calling again with the interrupted status as function ID
		 * and the session ID which was handed back in a6.
		 */
		do {
			arm_smccc_smc_quirk(a0, a[1], a[2], a[3], a[4], a[5],
					    quirk.state.a6, 0, &smc_res, &quirk);
			if (smc_res.a0 == QCOM_SCM_INTERRUPTED)
				a0 = smc_res.a0;
		} while (smc_res.a0 == QCOM_SCM_INTERRUPTED);

		if ((long)smc_res.a0 != QCOM_SCM_V2_EBUSY)
			break;
		mdelay(30);
	} while (++retry < QCOM_SCM_EBUSY_MAX_RETRY);

	if (res) {
		res->result[0] = smc_res.a1;
		res->result[1] = smc_res.a2;
		res->result[2] = smc_res.a3;
	}

	if ((long)smc_res.a0 < 0) {
		log_debug("SCM call %#x/%#x failed: %ld\n", desc->svc, desc->cmd,
			  (long)smc_res.a0);
		return qcom_scm_remap_error(smc_res.a0);
	}

	return 0;
}

int qcom_scm_io_readl(phys_addr_t addr, u32 *val)
{
	struct qcom_scm_desc desc = {
		.svc = QCOM_SCM_SVC_IO,
		.cmd = QCOM_SCM_IO_READ,
		.arginfo = QCOM_SCM_ARGS(1),
		.args[0] = addr,
	};
	struct qcom_scm_res res;
	int ret;

	ret = qcom_scm_call(&desc, &res);
	if (!ret)
		*val = res.result[0];

	return ret;
}

int qcom_scm_io_writel(phys_addr_t addr, u32 val)
{
	struct qcom_scm_desc desc = {
		.svc = QCOM_SCM_SVC_IO,
		.cmd = QCOM_SCM_IO_WRITE,
		.arginfo = QCOM_SCM_ARGS(2),
		.args[0] = addr,
		.args[1] = val,
	};

	return qcom_scm_call(&desc, NULL);
}

int qcom_scm_smmuv3_all_s1_bypass(phys_addr_t smmu_base)
{
	struct qcom_scm_desc desc = {
		.svc = QCOM_SCM_SVC_SMMU_PROGRAM,
		.cmd = QCOM_SCM_SMMU_SMMUV3_PARAVIRT,
		/* op, sid/base, asid, va, ste, ste size, cd, cd size, buf, size */
		.arginfo = QCOM_SCM_ARGS(10, QCOM_SCM_VAL, QCOM_SCM_VAL,
					 QCOM_SCM_VAL, QCOM_SCM_VAL,
					 QCOM_SCM_RW, QCOM_SCM_VAL,
					 QCOM_SCM_RW, QCOM_SCM_VAL,
					 QCOM_SCM_RW, QCOM_SCM_VAL),
		.args[0] = QCOM_SCM_SMMUV3_PV_ALL_S1_BYPASS,
		.args[1] = smmu_base,
	};

	return qcom_scm_call(&desc, NULL);
}
