/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm Secure Channel Manager (SCM) calls
 *
 * Minimal implementation of the ARMv8 SMC calling convention used to talk to
 * Qualcomm TrustZone and the hypervisor.
 */

#ifndef __SOC_QCOM_SCM_H__
#define __SOC_QCOM_SCM_H__

#include <linux/types.h>

#define QCOM_SCM_MAX_ARGS	10
#define QCOM_SCM_MAX_RESULTS	3

/* Argument types, two bits per argument in the argument descriptor */
#define QCOM_SCM_VAL	0x0
#define QCOM_SCM_RO	0x1
#define QCOM_SCM_RW	0x2

#define QCOM_SCM_ARGS_IMPL(num, a, b, c, d, e, f, g, h, i, j, ...) (\
			   (((a) & 0x3) << 4) | \
			   (((b) & 0x3) << 6) | \
			   (((c) & 0x3) << 8) | \
			   (((d) & 0x3) << 10) | \
			   (((e) & 0x3) << 12) | \
			   (((f) & 0x3) << 14) | \
			   (((g) & 0x3) << 16) | \
			   (((h) & 0x3) << 18) | \
			   (((i) & 0x3) << 20) | \
			   (((j) & 0x3) << 22) | \
			   ((num) & 0xf))

#define QCOM_SCM_ARGS(...) QCOM_SCM_ARGS_IMPL(__VA_ARGS__, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)

/* Service IDs */
#define QCOM_SCM_SVC_BOOT		0x01
#define QCOM_SCM_SVC_PIL			0x02
#define QCOM_SCM_SVC_IO			0x05
#define QCOM_SCM_SVC_INFO		0x06
#define QCOM_SCM_SVC_SMMU_PROGRAM	0x15

#define QCOM_SCM_PIL_PAS_INIT_IMAGE	0x01
#define QCOM_SCM_PIL_PAS_MEM_SETUP	0x02
#define QCOM_SCM_PIL_PAS_AUTH_AND_RESET	0x05
#define QCOM_SCM_PIL_PAS_UNLOCK_XPU	0x06

/* Peripheral authentication service IDs */
#define QCOM_PAS_ID_QUPV3FW		19

#define QCOM_SCM_IO_READ		0x01
#define QCOM_SCM_IO_WRITE		0x02

#define QCOM_SCM_SMMU_PT_FORMAT			0x01
#define QCOM_SCM_SMMU_SMMUV3_PARAVIRT		0x06

/* Operations of QCOM_SCM_SMMU_SMMUV3_PARAVIRT */
#define QCOM_SCM_SMMUV3_PV_ATTACH		0
#define QCOM_SCM_SMMUV3_PV_DETACH		1
#define QCOM_SCM_SMMUV3_PV_INVAL_ASID		2
#define QCOM_SCM_SMMUV3_PV_INVAL_VA		3
#define QCOM_SCM_SMMUV3_PV_ALL_S1_BYPASS	4

/**
 * struct qcom_scm_desc - description of a secure monitor call
 * @owner: owning entity, zero for the usual silicon provider (SIP) calls
 * @svc: service ID
 * @cmd: command (function) ID within the service
 * @arginfo: argument descriptor built with QCOM_SCM_ARGS()
 * @args: argument values
 */
struct qcom_scm_desc {
	u32 owner;
	u32 svc;
	u32 cmd;
	u32 arginfo;
	u64 args[QCOM_SCM_MAX_ARGS];
};

struct qcom_scm_res {
	u64 result[QCOM_SCM_MAX_RESULTS];
};

/**
 * qcom_scm_call() - make a SIP call into TrustZone / the hypervisor
 * @desc: call description
 * @res: results, may be NULL
 *
 * Return: 0 on success, negative errno otherwise
 */
int qcom_scm_call(const struct qcom_scm_desc *desc, struct qcom_scm_res *res);

/**
 * qcom_scm_io_readl() / qcom_scm_io_writel() - access a register which only
 * the secure world may touch
 */
int qcom_scm_io_readl(phys_addr_t addr, u32 *val);
int qcom_scm_io_writel(phys_addr_t addr, u32 val);

/**
 * qcom_scm_smmuv3_all_s1_bypass() - put all streams of a hypervisor owned
 * (paravirtualised) SMMUv3 into stage 1 bypass
 * @smmu_base: physical base address of the SMMUv3
 */
int qcom_scm_smmuv3_all_s1_bypass(phys_addr_t smmu_base);

/* Owning entities other than ARM_SMCCC_OWNER_SIP */
#define QCOM_SCM_OWNER_TZ_APPS		48
#define QCOM_SCM_OWNER_QSEE_OS		50

/* Results of calls into the secure OS (QSEE) and its applications */
#define QCOM_QSEECOM_RESULT_SUCCESS		0
#define QCOM_QSEECOM_RESULT_INCOMPLETE		1
#define QCOM_QSEECOM_RESULT_BLOCKED_ON_LISTENER	2
#define QCOM_QSEECOM_RESULT_FAILURE		0xffffffff

/**
 * qcom_qseecom_app_get_id() - look up a running trusted application
 * @name: application name, e.g. "qcom.tz.uefisecapp"
 * @app_id: returns the ID to use with qcom_qseecom_app_send()
 *
 * Return: 0 on success, -ENOENT if the application isn't loaded
 */
int qcom_qseecom_app_get_id(const char *name, u32 *app_id);

/**
 * qcom_qseecom_app_load() - start a trusted application from an image
 * @image: signed application image (a complete, non split ELF)
 * @size: size of @image
 * @app_id: returns the ID of the started application
 */
int qcom_qseecom_app_load(const void *image, size_t size, u32 *app_id);

/**
 * qcom_qseecom_app_region_notify() - tell the secure OS which memory it may
 * load applications into. Has to happen once before the first application is
 * started.
 */
int qcom_qseecom_app_region_notify(phys_addr_t base, size_t size);

/**
 * qcom_qseecom_app_send() - exchange a request and response with an application
 * @app_id: application ID
 * @req: request, in memory obtained from qcom_qseecom_alloc()
 * @req_size: size of the request
 * @rsp: response buffer, in memory obtained from qcom_qseecom_alloc()
 * @rsp_size: size of the response buffer
 */
int qcom_qseecom_app_send(u32 app_id, void *req, size_t req_size,
			  void *rsp, size_t rsp_size);

/**
 * qcom_qseecom_alloc() - allocate memory which can be shared with the secure
 * world: page aligned and below 4GiB
 */
void *qcom_qseecom_alloc(size_t size);

/**
 * qcom_pas_load() - load a signed firmware ELF through the peripheral
 * authentication service
 * @pas_id: peripheral ID of the image
 * @elf: the complete (non split) ELF image
 * @size: size of @elf
 * @unlock: release the access protection of the peripheral afterwards
 *
 * The secure world authenticates the image and brings the peripheral up. For
 * images like the QUP firmware there is no processor to start: TrustZone
 * consumes the contents itself.
 *
 * Return: 0 on success, negative errno otherwise
 */
int qcom_pas_load(u32 pas_id, const void *elf, size_t size, bool unlock);

#endif
