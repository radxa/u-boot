// SPDX-License-Identifier: GPL-2.0+
/*
 * UEFI variable services backed by the Qualcomm "uefisecapp" trusted
 * application
 *
 * The application implements the variable services of the vendor firmware,
 * including authentication and non-volatile storage. Using it means U-Boot,
 * the vendor firmware and operating systems with a client for it (Linux has
 * one) all see the same variables.
 */

#define LOG_CATEGORY LOGC_EFI

#include <efi.h>
#include <efi_api.h>
#include <efi_loader.h>
#include <efi_variable.h>
#include <log.h>
#include <malloc.h>
#include <soc/qcom/uefisecapp.h>

efi_status_t efi_get_variable_int(const u16 *variable_name,
				  const efi_guid_t *vendor,
				  u32 *attributes, efi_uintn_t *data_size,
				  void *data, u64 *timep)
{
	if (!variable_name || !vendor || !data_size)
		return EFI_INVALID_PARAMETER;

	/* The application doesn't hand out time stamps */
	if (timep)
		*timep = 0;

	return qcuefi_get_variable(variable_name, vendor, attributes,
				   data_size, data);
}

efi_status_t efi_get_next_variable_name_int(efi_uintn_t *variable_name_size,
					    u16 *variable_name,
					    efi_guid_t *vendor)
{
	if (!variable_name_size || !variable_name || !vendor)
		return EFI_INVALID_PARAMETER;

	return qcuefi_get_next_variable(variable_name_size, variable_name,
					vendor);
}

efi_status_t efi_set_variable_int(const u16 *variable_name,
				  const efi_guid_t *vendor,
				  u32 attributes, efi_uintn_t data_size,
				  const void *data, bool ro_check)
{
	efi_status_t ret;

	if (!variable_name || !vendor)
		return EFI_INVALID_PARAMETER;

	/*
	 * U-Boot marks its own read-only variables with a private attribute.
	 * The application has its own idea of what is writable and wouldn't
	 * know what to do with that bit.
	 */
	attributes &= EFI_VARIABLE_MASK;

	ret = qcuefi_set_variable(variable_name, vendor, attributes, data_size,
				  data);
	if (ret != EFI_SUCCESS)
		return ret;

	/*
	 * The application only changes its in-memory tables. Write them out
	 * right away when a non-volatile variable may have been touched
	 * (deletions come without attributes): nothing guarantees that we get
	 * another chance before the power goes away.
	 */
	if ((attributes & EFI_VARIABLE_NON_VOLATILE) || !data_size) {
		ret = qcuefi_sync();
		if (ret != EFI_SUCCESS)
			log_err("Failed to store UEFI variables: %lu\n",
				ret & ~EFI_ERROR_MASK);
	}

	return ret;
}

efi_status_t efi_query_variable_info_int(u32 attributes,
					 u64 *maximum_variable_storage_size,
					 u64 *remaining_variable_storage_size,
					 u64 *maximum_variable_size)
{
	return qcuefi_query_variable_info(attributes,
					  maximum_variable_storage_size,
					  remaining_variable_storage_size,
					  maximum_variable_size);
}

/*
 * After ExitBootServices() the operating system has to talk to the
 * application itself. Reads of runtime variables are still served, from a
 * copy taken at that point.
 */
efi_status_t EFIAPI __efi_runtime
efi_query_variable_info_runtime(u32 attributes, u64 *max_variable_storage_size,
				u64 *remain_variable_storage_size,
				u64 *max_variable_size)
{
	return EFI_UNSUPPORTED;
}

static efi_status_t __efi_runtime EFIAPI
efi_set_variable_runtime(u16 *variable_name, const efi_guid_t *guid,
			 u32 attributes, efi_uintn_t data_size,
			 const void *data)
{
	return EFI_UNSUPPORTED;
}

void efi_variables_boot_exit_notify(void)
{
	struct efi_var_file *var_buf;
	efi_status_t ret;
	loff_t len;

	ret = efi_var_collect(&var_buf, &len, EFI_VARIABLE_RUNTIME_ACCESS);
	if (ret != EFI_SUCCESS)
		log_err("Can't populate EFI variables. No runtime variables will be available\n");
	else
		efi_var_buf_update(var_buf);
	free(var_buf);

	qcuefi_sync();
	ret = qcuefi_exit_boot_services();
	if (ret != EFI_SUCCESS)
		log_err("Unable to notify uefisecapp of ExitBootServices\n");

	/* Update runtime service table */
	efi_runtime_services.query_variable_info =
			efi_query_variable_info_runtime;
	efi_runtime_services.get_variable = efi_get_variable_runtime;
	efi_runtime_services.get_next_variable_name =
			efi_get_next_variable_name_runtime;
	efi_runtime_services.set_variable = efi_set_variable_runtime;
	efi_update_table_header_crc32(&efi_runtime_services.hdr);
}

efi_status_t efi_init_variables(void)
{
	efi_status_t ret;

	/* Copy of the runtime variables, filled in on ExitBootServices() */
	ret = efi_var_mem_init();
	if (ret != EFI_SUCCESS)
		return ret;

	if (qcuefi_init())
		return EFI_DEVICE_ERROR;

	/*
	 * No efi_init_secure_state(): SecureBoot, SetupMode and friends are
	 * maintained by the application, which doesn't let anybody else
	 * write them.
	 */
	return EFI_SUCCESS;
}
