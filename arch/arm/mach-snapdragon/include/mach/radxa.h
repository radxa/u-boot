/* SPDX-License-Identifier: GPL-2.0+ */

#ifndef __MACH_SNAPDRAGON_RADXA_H
#define __MACH_SNAPDRAGON_RADXA_H

#define RADXA_UFS_HOST_PATH	"/soc@0/ufshc@1d84000"

/* Return the sampled state for a matching OS tree, or -ENODEV. */
int radxa_ufs_present(const void *fdt);

#endif
