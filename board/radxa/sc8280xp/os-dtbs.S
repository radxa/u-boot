/* SPDX-License-Identifier: GPL-2.0+ */

	.section .rodata.os_dtbs, "a"
	.balign 8
	.global os_dtbs
os_dtbs:
#ifdef OS_DTB_FIT
	.incbin OS_DTB_FIT
#endif
	.global os_dtbs_end
os_dtbs_end:
