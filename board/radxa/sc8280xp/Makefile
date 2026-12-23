# SPDX-License-Identifier: GPL-2.0+

obj-y += sc8280xp.o
obj-y += os-dtbs.o
obj-$(CONFIG_OF_BOARD_SETUP) += fdt.o
obj-$(CONFIG_GENERATE_SMBIOS_TABLE) += sysinfo.o
obj-$(CONFIG_CMD_RADXACFG) += radxacfg.o

ifneq ($(OS_DTB_FIT),)
AFLAGS_os-dtbs.o += -DOS_DTB_FIT='"$(abspath $(OS_DTB_FIT))"'
$(obj)/os-dtbs.o: $(OS_DTB_FIT)
endif
