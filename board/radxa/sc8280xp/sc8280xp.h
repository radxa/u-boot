/* SPDX-License-Identifier: GPL-2.0+ */

#ifndef __RADXA_SC8280XP_H
#define __RADXA_SC8280XP_H

/* The two symbols coincide in builds without an OS DTB bundle. */
extern const u8 os_dtbs[], os_dtbs_end[];

bool radxa_eud_enabled(void);
void qcom_late_init(void);

#endif
