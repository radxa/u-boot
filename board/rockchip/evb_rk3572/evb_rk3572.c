// SPDX-License-Identifier: GPL-2.0+
/*
 * (C) Copyright 2026 Rockchip Electronics Co., Ltd
 */

 #include <common.h>
 #include <dwc3-uboot.h>
 #include <usb.h>
 #include <linux/delay.h>
 #include <linux/usb/phy.h>
 #include <linux/usb/phy-rockchip-naneng-combphy.h>
 #include <asm/io.h>
 #include <rockusb.h>
 #include <adc.h>
 #include <env.h>
 #include <init.h>
 #include <linux/kernel.h>

DECLARE_GLOBAL_DATA_PTR;

#ifdef CONFIG_USB_DWC3
#define CRU_BASE		0x26090000
#define CRU_SOFTRST_CON34	0x0a88
#define U3PHY_BASE		0x2c410000

static struct dwc3_device dwc3_device_data = {
	.maximum_speed = USB_SPEED_SUPER,
	.base = 0x24000000,
	.dr_mode = USB_DR_MODE_PERIPHERAL,
	.hsphy_mode = USBPHY_INTERFACE_MODE_UTMIW,
	.index = 0,
	.dis_u2_susphy_quirk = 1,
	.dis_u1u2_quirk = 1,
};

int rkusb_dev_bind_to_udc_data(struct udevice *dev)
{
	if (IS_ERR_OR_NULL(dev))
		return -EINVAL;

	dwc3_device_data.dev = dev;

	return 0;
}

bool rkusb_usb3_capable(void)
{
	return true;
}

static void usb_reset_otg_controller(void)
{
	writel(0x80008000, CRU_BASE + CRU_SOFTRST_CON34);
	mdelay(1);
	writel(0x80000000, CRU_BASE + CRU_SOFTRST_CON34);
	mdelay(1);
}

int board_usb_init(int index, enum usb_init_type init)
{
	u32 ret = 0;

	usb_reset_otg_controller();

#if defined(CONFIG_SUPPORT_USBPLUG)
	dwc3_device_data.maximum_speed = USB_SPEED_HIGH;

	if (rkusb_switch_usb3_enabled()) {
		dwc3_device_data.maximum_speed = USB_SPEED_SUPER;
		ret = rockchip_combphy_usb3_uboot_init(U3PHY_BASE);
		if (ret) {
			rkusb_force_to_usb2(true);
			dwc3_device_data.maximum_speed = USB_SPEED_HIGH;
		} else {
			/* Reset usb controller after usb3 phy init */
			usb_reset_otg_controller();
		}
	}
#else
	ret = rockchip_combphy_usb3_uboot_init(U3PHY_BASE);
	if (ret) {
		rkusb_force_to_usb2(true);
		dwc3_device_data.maximum_speed = USB_SPEED_HIGH;
	}
#endif

	return dwc3_uboot_init(&dwc3_device_data);
}

int board_usb_cleanup(int index, enum usb_init_type init)
{
	dwc3_uboot_exit(index);
	return 0;
}
#endif

#define SARADC_ADDR	"adc@2c1e0000"
#define HW_ID_CHANNEL	2

static const struct {
	unsigned int low;
	unsigned int high;
	const char *fdtfile;
} variants[] = {
	/* SARADC_IN2: NC/10k on ZERO 4W, 10k/1.13k on ZERO 4Y. */
	{ 0, 40, "rockchip/rk3572-radxa-zero-4w.dtb" },
	{ 380, 460, "rockchip/rk3572-radxa-zero-4y.dtb" },
};

/* Use the same post-environment board identification hook as RK3576. */
int mac_read_from_eeprom(void)
{
	unsigned int hw_id, i;
	int ret;

	if (!CONFIG_IS_ENABLED(ADC))
		return 0;

	ret = adc_channel_single_shot(SARADC_ADDR, HW_ID_CHANNEL, &hw_id);
	if (ret) {
		printf("HW_ID read failed (%d), keeping fdtfile\n", ret);
		return 0;
	}

	for (i = 0; i < ARRAY_SIZE(variants); i++) {
		if (hw_id < variants[i].low || hw_id > variants[i].high)
			continue;

		if (env_set("fdtfile", variants[i].fdtfile))
			printf("HW_ID=%u: failed to set fdtfile\n", hw_id);
		else
			printf("HW_ID=%u: fdtfile=%s\n", hw_id, variants[i].fdtfile);
		return 0;
	}

	printf("Unknown HW_ID=%u, keeping fdtfile\n", hw_id);
	return 0;
}
