// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm Secure Execution Environment (QSEE) application interface
 *
 * Just enough of QSEECOM to start a trusted application and talk to it.
 * Applications which call back into the normal world (listeners) are not
 * supported.
 */

#define LOG_CATEGORY LOGC_BOARD

#include <cpu_func.h>
#include <elf.h>
#include <lmb.h>
#include <log.h>
#include <asm/cache.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <soc/qcom/scm.h>

#define QSEECOM_SVC_APP_MGR		1
#define QSEECOM_CMD_APP_START		0x01
#define QSEECOM_CMD_APP_LOOKUP		0x03
#define QSEECOM_CMD_APP_REGION_NOTIFY	0x05
#define QSEECOM_CMD_QUERY_EMBEDDED_IMAGES	0x0a
#define QSEECOM_CMD_APP_SEND		0x01

/* Response types */
#define QSEECOM_RES_APP_ID		0xee01

#define QSEECOM_MAX_APP_NAME_SIZE	64

void *qcom_qseecom_alloc(size_t size)
{
	phys_addr_t addr = SZ_4G;

	size = ALIGN(size, SZ_4K);
	if (lmb_alloc_mem(LMB_MEM_ALLOC_MAX, SZ_4K, &addr, size, LMB_NONE))
		return NULL;

	memset((void *)addr, 0, size);

	return (void *)addr;
}

static int qcom_qseecom_call(struct qcom_scm_desc *desc, struct qcom_scm_res *res)
{
	int ret;

	ret = qcom_scm_call(desc, res);
	log_debug("qseecom %u/%u/%#x: %d result %llx type %llx data %llx\n",
		  desc->owner, desc->svc, desc->cmd, ret, res->result[0],
		  res->result[1], res->result[2]);
	if (ret)
		return ret;

	/* The application wants a service from us which we don't offer */
	if (res->result[0] == QCOM_QSEECOM_RESULT_INCOMPLETE ||
	    res->result[0] == QCOM_QSEECOM_RESULT_BLOCKED_ON_LISTENER)
		return -EOPNOTSUPP;

	return 0;
}

int qcom_qseecom_app_get_id(const char *name, u32 *app_id)
{
	static char *name_buf;
	struct qcom_scm_desc desc = {
		.owner = QCOM_SCM_OWNER_QSEE_OS,
		.svc = QSEECOM_SVC_APP_MGR,
		.cmd = QSEECOM_CMD_APP_LOOKUP,
		.arginfo = QCOM_SCM_ARGS(2, QCOM_SCM_RW, QCOM_SCM_VAL),
	};
	struct qcom_scm_res res;
	size_t len = strlen(name);
	int ret;

	if (len >= QSEECOM_MAX_APP_NAME_SIZE)
		return -EINVAL;

	if (!name_buf)
		name_buf = qcom_qseecom_alloc(QSEECOM_MAX_APP_NAME_SIZE);
	if (!name_buf)
		return -ENOMEM;

	memset(name_buf, 0, QSEECOM_MAX_APP_NAME_SIZE);
	memcpy(name_buf, name, len);
	flush_dcache_range((ulong)name_buf, (ulong)name_buf + SZ_4K);

	desc.args[0] = (ulong)name_buf;
	desc.args[1] = len;

	ret = qcom_qseecom_call(&desc, &res);
	if (ret)
		return ret;

	if (res.result[0] == QCOM_QSEECOM_RESULT_FAILURE)
		return -ENOENT;
	if (res.result[0] != QCOM_QSEECOM_RESULT_SUCCESS ||
	    res.result[1] != QSEECOM_RES_APP_ID)
		return -EINVAL;

	*app_id = res.result[2];

	return 0;
}

int qcom_qseecom_app_send(u32 app_id, void *req, size_t req_size,
			  void *rsp, size_t rsp_size)
{
	struct qcom_scm_desc desc = {
		.owner = QCOM_SCM_OWNER_TZ_APPS,
		.svc = 0,
		.cmd = QSEECOM_CMD_APP_SEND,
		.arginfo = QCOM_SCM_ARGS(5, QCOM_SCM_VAL, QCOM_SCM_RW, QCOM_SCM_VAL,
					 QCOM_SCM_RW, QCOM_SCM_VAL),
		.args = { app_id, (ulong)req, req_size, (ulong)rsp, rsp_size },
	};
	struct qcom_scm_res res;
	int ret;

	/* The secure world doesn't share our view of the data cache */
	flush_dcache_range((ulong)req, ALIGN((ulong)req + req_size, ARCH_DMA_MINALIGN));
	flush_dcache_range((ulong)rsp, ALIGN((ulong)rsp + rsp_size, ARCH_DMA_MINALIGN));

	ret = qcom_qseecom_call(&desc, &res);

	invalidate_dcache_range((ulong)rsp, ALIGN((ulong)rsp + rsp_size, ARCH_DMA_MINALIGN));

	if (ret)
		return ret;

	return res.result[0] == QCOM_QSEECOM_RESULT_SUCCESS ? 0 : -EIO;
}

int qcom_qseecom_app_region_notify(phys_addr_t base, size_t size)
{
	struct qcom_scm_desc desc = {
		.owner = QCOM_SCM_OWNER_QSEE_OS,
		.svc = QSEECOM_SVC_APP_MGR,
		.cmd = QSEECOM_CMD_APP_REGION_NOTIFY,
		.arginfo = QCOM_SCM_ARGS(2, QCOM_SCM_RW, QCOM_SCM_VAL),
		.args = { base, size },
	};
	struct qcom_scm_res res;
	int ret;

	ret = qcom_qseecom_call(&desc, &res);
	if (ret)
		return ret;
	if (res.result[0] != QCOM_QSEECOM_RESULT_SUCCESS)
		return -EIO;

	/*
	 * Applications link against common libraries which are part of the
	 * TrustZone image on current firmware. Asking whether embedded images
	 * are supported is what makes the secure OS load them.
	 */
	desc.cmd = QSEECOM_CMD_QUERY_EMBEDDED_IMAGES;
	desc.arginfo = QCOM_SCM_ARGS(0);
	memset(desc.args, 0, sizeof(desc.args));
	ret = qcom_qseecom_call(&desc, &res);
	if (ret)
		log_debug("no embedded common libraries: %d\n", ret);

	return 0;
}

/*
 * The image is handed over as the complete ELF file. A metadata length of
 * zero tells the secure OS to find the headers and the hash segment in there
 * itself, which is what the vendor firmware does as well.
 */
int qcom_qseecom_app_load(const void *image, size_t size, u32 *app_id)
{
	struct qcom_scm_desc desc = {
		.owner = QCOM_SCM_OWNER_QSEE_OS,
		.svc = QSEECOM_SVC_APP_MGR,
		.cmd = QSEECOM_CMD_APP_START,
		.arginfo = QCOM_SCM_ARGS(3),
	};
	struct qcom_scm_res res;
	void *buf;
	int ret;

	if (size < SELFMAG || memcmp(image, ELFMAG, SELFMAG))
		return -EINVAL;

	buf = qcom_qseecom_alloc(size);
	if (!buf)
		return -ENOMEM;

	memcpy(buf, image, size);
	flush_dcache_range((ulong)buf, ALIGN((ulong)buf + size, SZ_4K));

	desc.args[0] = 0;
	desc.args[1] = size;
	desc.args[2] = (ulong)buf;

	ret = qcom_qseecom_call(&desc, &res);

	lmb_free((ulong)buf, ALIGN(size, SZ_4K), LMB_NONE);

	if (ret)
		return ret;
	if (res.result[0] != QCOM_QSEECOM_RESULT_SUCCESS ||
	    res.result[1] != QSEECOM_RES_APP_ID)
		return -EIO;

	*app_id = res.result[2];

	return 0;
}
