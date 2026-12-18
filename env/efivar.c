// SPDX-License-Identifier: GPL-2.0+
/*
 * Environment stored in a UEFI variable
 *
 * For platforms whose UEFI variable store is provided by firmware (a trusted
 * application) and is up before U-Boot's own UEFI implementation, so that
 * no storage of our own has to be set aside for the environment. The
 * variable holds the exported environment, "name=value" strings separated
 * by NUL characters. It is a boot service variable: the operating system
 * doesn't get to see it.
 */

#include <efi.h>
#include <efi_api.h>
#include <efi_loader.h>
#include <efi_variable.h>
#include <env.h>
#include <env_internal.h>
#include <errno.h>
#include <malloc.h>
#include <search.h>
#include <asm/global_data.h>

DECLARE_GLOBAL_DATA_PTR;

#define ENV_EFIVAR_NAME		u"UBootEnv"
#define ENV_EFIVAR_ATTR		(EFI_VARIABLE_NON_VOLATILE | \
				 EFI_VARIABLE_BOOTSERVICE_ACCESS)

static const efi_guid_t env_efivar_guid = U_BOOT_GUID;

static int env_efivar_save(void)
{
	efi_status_t ret;
	char *buf = NULL;
	ssize_t len;

	len = hexport_r(&env_htab, '\0', 0, &buf, 0, 0, NULL);
	if (len < 0)
		return -ENOMEM;

	ret = efi_set_variable_int(ENV_EFIVAR_NAME, &env_efivar_guid,
				   ENV_EFIVAR_ATTR, len, buf, false);
	free(buf);
	if (ret != EFI_SUCCESS) {
		printf("UEFI variable store rejected %zd bytes (%lu)... ", len,
		       ret & ~EFI_ERROR_MASK);
		return ret == EFI_OUT_OF_RESOURCES ? -ENOSPC : -EIO;
	}

	return 0;
}

static int env_efivar_load(void)
{
	efi_uintn_t size = 0;
	efi_status_t ret;
	char *buf;

	ret = efi_get_variable_int(ENV_EFIVAR_NAME, &env_efivar_guid, NULL,
				   &size, NULL, NULL);
	if (ret != EFI_BUFFER_TOO_SMALL || !size) {
		env_set_default(ret == EFI_NOT_FOUND ? NULL : "no UEFI variable store", 0);
		return ret == EFI_NOT_FOUND ? -ENOENT : -EIO;
	}

	buf = malloc(size);
	if (!buf)
		return -ENOMEM;

	ret = efi_get_variable_int(ENV_EFIVAR_NAME, &env_efivar_guid, NULL,
				   &size, buf, NULL);
	if (ret != EFI_SUCCESS ||
	    !himport_r(&env_htab, buf, size, '\0', 0, 0, 0, NULL)) {
		free(buf);
		env_set_default("import failed", 0);
		return -EIO;
	}
	free(buf);

	gd->flags |= GD_FLG_ENV_READY;
	gd->env_valid = ENV_VALID;

	return 0;
}

static int env_efivar_erase(void)
{
	efi_status_t ret;

	ret = efi_set_variable_int(ENV_EFIVAR_NAME, &env_efivar_guid, 0, 0,
				   NULL, false);

	return ret == EFI_SUCCESS || ret == EFI_NOT_FOUND ? 0 : -EIO;
}

U_BOOT_ENV_LOCATION(efivar) = {
	.location	= ENVL_EFIVAR,
	ENV_NAME("EFIVAR")
	.load		= env_efivar_load,
	.save		= env_save_ptr(env_efivar_save),
	.erase		= ENV_ERASE_PTR(env_efivar_erase),
};
