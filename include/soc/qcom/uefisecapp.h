/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Client for the Qualcomm "uefisecapp" trusted application, which provides
 * the UEFI variable store on platforms running Qualcomm's secure OS (QSEE).
 */

#ifndef __SOC_QCOM_UEFISECAPP_H__
#define __SOC_QCOM_UEFISECAPP_H__

#include <efi.h>

/**
 * qcuefi_init() - make sure uefisecapp is running and has its tables set up
 *
 * Starts the application from storage if no earlier boot stage did, and
 * tells it where the variable tables are kept. Called implicitly by the
 * accessors below.
 *
 * Return: 0 on success, negative errno otherwise
 */
int qcuefi_init(void);

efi_status_t qcuefi_get_variable(const u16 *name, const efi_guid_t *guid,
				 u32 *attributes, efi_uintn_t *data_size,
				 void *data);
efi_status_t qcuefi_set_variable(const u16 *name, const efi_guid_t *guid,
				 u32 attributes, efi_uintn_t data_size,
				 const void *data);
efi_status_t qcuefi_get_next_variable(efi_uintn_t *name_size, u16 *name,
				      efi_guid_t *guid);
efi_status_t qcuefi_query_variable_info(u32 attributes, u64 *storage_space,
					u64 *remaining_space,
					u64 *max_variable_size);

/**
 * qcuefi_sync() - write all modified variable tables to non-volatile storage
 */
efi_status_t qcuefi_sync(void);

/**
 * qcuefi_exit_boot_services() - tell uefisecapp that boot services are over
 *
 * Boot-service-only variables become inaccessible afterwards.
 */
efi_status_t qcuefi_exit_boot_services(void);

#endif
