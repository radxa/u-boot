// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm Peripheral Authentication Service (PAS) image loader
 *
 * Loads a signed ELF image the way remoteproc does it in Linux (mdt_loader),
 * limited to what a boot loader needs: single-file ELF32 images which are
 * relocated into a buffer of our choice.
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

/* Qualcomm specific segment flags */
#define QCOM_MDT_TYPE_MASK	(7 << 24)
#define QCOM_MDT_TYPE_HASH	(2 << 24)
#define QCOM_MDT_RELOCATABLE	BIT(27)

static int qcom_pas_call(u32 cmd, u32 arginfo, u64 a0, u64 a1, u64 a2)
{
	struct qcom_scm_desc desc = {
		.svc = QCOM_SCM_SVC_PIL,
		.cmd = cmd,
		.arginfo = arginfo,
		.args = { a0, a1, a2 },
	};
	struct qcom_scm_res res;
	int ret;

	ret = qcom_scm_call(&desc, &res);
	if (ret)
		return ret;

	return res.result[0] ? -EACCES : 0;
}

static bool qcom_pas_loadable(const Elf32_Phdr *phdr)
{
	return phdr->p_type == PT_LOAD && phdr->p_memsz &&
	       (phdr->p_flags & QCOM_MDT_TYPE_MASK) != QCOM_MDT_TYPE_HASH;
}

int qcom_pas_load(u32 pas_id, const void *elf, size_t size, bool unlock)
{
	const Elf32_Ehdr *ehdr = elf;
	const Elf32_Phdr *phdrs, *phdr, *hash = NULL;
	phys_addr_t min_addr = ~0, max_addr = 0, shared;
	size_t hdr_size, mdt_size, region_size, total;
	void *mdt, *region;
	bool reloc = false;
	int i, ret;

	if (size < sizeof(*ehdr) || !IS_ELF(*ehdr) ||
	    ehdr->e_ident[EI_CLASS] != ELFCLASS32 ||
	    ehdr->e_ident[EI_DATA] != ELFDATA2LSB ||
	    ehdr->e_ident[EI_VERSION] != EV_CURRENT ||
	    ehdr->e_ehsize != sizeof(*ehdr) ||
	    ehdr->e_phentsize != sizeof(*phdr) ||
	    ehdr->e_phoff < sizeof(*ehdr) ||
	    !IS_ALIGNED(ehdr->e_phoff, sizeof(u32)))
		return -EINVAL;

	hdr_size = sizeof(*ehdr) + ehdr->e_phnum * sizeof(*phdr);
	if (ehdr->e_phoff + ehdr->e_phnum * sizeof(*phdr) > size)
		return -EINVAL;

	phdrs = elf + ehdr->e_phoff;
	for (i = 0; i < ehdr->e_phnum; i++) {
		phdr = &phdrs[i];

		if (phdr->p_offset > size || phdr->p_filesz > size - phdr->p_offset)
			return -EINVAL;

		if ((phdr->p_flags & QCOM_MDT_TYPE_MASK) == QCOM_MDT_TYPE_HASH) {
			if (hash || !phdr->p_filesz)
				return -EINVAL;

			hash = phdr;
			continue;
		}

		if (!qcom_pas_loadable(phdr))
			continue;

		if (phdr->p_filesz > phdr->p_memsz)
			return -EINVAL;

		if (phdr->p_flags & QCOM_MDT_RELOCATABLE)
			reloc = true;

		min_addr = min_t(phys_addr_t, min_addr, phdr->p_paddr);
		max_addr = max(max_addr, (phys_addr_t)phdr->p_paddr + phdr->p_memsz);
	}

	/* We only know how to place an image if it lets us choose where */
	if (!hash || !reloc || min_addr >= max_addr)
		return -EINVAL;

	min_addr = ALIGN_DOWN(min_addr, SZ_4K);
	region_size = ALIGN(max_addr, SZ_4K) - min_addr;
	mdt_size = ALIGN(hdr_size + hash->p_filesz, SZ_4K);
	total = mdt_size + region_size;
	if (total > SZ_4G)
		return -E2BIG;

	/*
	 * The secure world reads the metadata and the image through an
	 * uncached mapping and may be limited to 32-bit addresses.
	 */
	shared = SZ_4G;
	ret = lmb_alloc_mem(LMB_MEM_ALLOC_MAX, SZ_4K, &shared, total, LMB_NONE);
	if (ret)
		return ret;

	mdt = (void *)shared;
	region = mdt + mdt_size;

	/* Metadata: ELF header, program headers and the hash segment */
	memset(mdt, 0, total);
	memcpy(mdt, ehdr, sizeof(*ehdr));
	((Elf32_Ehdr *)mdt)->e_phoff = sizeof(*ehdr);
	memcpy(mdt + sizeof(*ehdr), phdrs, ehdr->e_phnum * sizeof(*phdr));
	memcpy(mdt + hdr_size, elf + hash->p_offset, hash->p_filesz);
	flush_dcache_range((ulong)mdt, (ulong)mdt + total);

	ret = qcom_pas_call(QCOM_SCM_PIL_PAS_INIT_IMAGE,
			    QCOM_SCM_ARGS(2, QCOM_SCM_VAL, QCOM_SCM_RW),
			    pas_id, (ulong)mdt, 0);
	if (ret) {
		log_debug("PAS %u: init image failed: %d\n", pas_id, ret);
		goto out;
	}

	ret = qcom_pas_call(QCOM_SCM_PIL_PAS_MEM_SETUP, QCOM_SCM_ARGS(3),
			    pas_id, (ulong)region, region_size);
	if (ret) {
		log_debug("PAS %u: memory setup failed: %d\n", pas_id, ret);
		goto out;
	}

	for (i = 0; i < ehdr->e_phnum; i++) {
		phdr = &phdrs[i];

		if (!qcom_pas_loadable(phdr) || !phdr->p_filesz)
			continue;

		memcpy(region + (phdr->p_paddr - min_addr),
		       elf + phdr->p_offset, phdr->p_filesz);
	}
	flush_dcache_range((ulong)region, (ulong)region + region_size);

	ret = qcom_pas_call(QCOM_SCM_PIL_PAS_AUTH_AND_RESET, QCOM_SCM_ARGS(1),
			    pas_id, 0, 0);
	if (ret) {
		log_debug("PAS %u: authentication failed: %d\n", pas_id, ret);
		goto out;
	}

	if (unlock) {
		ret = qcom_pas_call(QCOM_SCM_PIL_PAS_UNLOCK_XPU,
				    QCOM_SCM_ARGS(1), pas_id, 0, 0);
		if (ret)
			log_debug("PAS %u: unlock failed: %d\n", pas_id, ret);
	}

out:
	/*
	 * Images without a processor of their own are consumed during
	 * authentication, there is no reason to keep the memory around.
	 */
	lmb_free(shared, total, LMB_NONE);

	return ret;
}
