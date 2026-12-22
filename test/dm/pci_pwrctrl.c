// SPDX-License-Identifier: GPL-2.0+
/*
 * Test PCIe device power sequencing before enumeration.
 */

#include <dm.h>
#include <i2c.h>
#include <pci_pwrctrl.h>
#include <asm/gpio.h>
#include <asm/unaligned.h>
#include <dm/device-internal.h>
#include <dm/lists.h>
#include <dm/root.h>
#include <dm/test.h>
#include <test/test.h>
#include <test/ut.h>

struct tc9563_test_priv {
	int failures;
	int count;
	struct {
		u32 reg;
		u32 val;
	} writes[64];
};

static int tc9563_test_xfer(struct udevice *bus, struct i2c_msg *msg, int nmsgs)
{
	struct tc9563_test_priv *priv = dev_get_priv(bus);
	const u8 *buf = msg->buf;

	if (msg->addr != 0x77 || msg->flags)
		return -EINVAL;

	if (nmsgs == 2) {
		if (msg->len != 3 || buf[0] != 0x82 || buf[1] || buf[2] != 0xd8 ||
		    msg[1].addr != 0x77 || msg[1].flags != I2C_M_RD || msg[1].len != 4)
			return -EINVAL;

		put_unaligned_le32(0xaf005abc, msg[1].buf);
		return 0;
	}

	if (nmsgs != 1 || msg->len != 7)
		return -EINVAL;

	if (priv->failures) {
		priv->failures--;
		return -ETIMEDOUT;
	}

	if (priv->count >= ARRAY_SIZE(priv->writes))
		return -ENOSPC;

	priv->writes[priv->count].reg = buf[0] << 16 | buf[1] << 8 | buf[2];
	priv->writes[priv->count].val = get_unaligned_le32(buf + 3);
	priv->count++;

	return 0;
}

static const struct dm_i2c_ops tc9563_test_ops = {
	.xfer = tc9563_test_xfer,
};

U_BOOT_DRIVER(tc9563_test_i2c) = {
	.name		= "tc9563_test_i2c",
	.id		= UCLASS_I2C,
	.ops		= &tc9563_test_ops,
	.priv_auto	= sizeof(struct tc9563_test_priv),
};

static int dm_test_pci_pwrctrl(struct unit_test_state *uts)
{
	struct udevice *bus, *chip, *gpio, *seq, *again;
	struct tc9563_test_priv *priv;
	ofnode port, node;
	ulong start;

	node = ofnode_path("/tc9563-test/i2c");
	ut_assertok(device_bind_driver_to_node(dm_root(), "tc9563_test_i2c",
					       "tc9563-test", node, &bus));
	ut_assertok(device_probe(bus));
	priv = dev_get_priv(bus);
	ut_assertok(uclass_get_device_by_name(UCLASS_GPIO, "pinmux-gpios", &gpio));

	/* An earlier I2C command may have left a one-byte offset. */
	ut_assertok(i2c_get_chip(bus, 0x77, 1, &chip));

	/* A port without a power sequencer must be left alone. */
	ut_assertok(pci_pwrctrl_power_on(bus, node, &seq));
	ut_assertnull(seq);

	/* A permanent I2C failure must leave RESX# asserted and supplies off. */
	port = ofnode_path("/tc9563-test/pcie");
	priv->failures = 2;
	ut_asserteq(-ETIMEDOUT, pci_pwrctrl_power_on(bus, port, &seq));
	ut_assertnull(seq);
	ut_asserteq(0, priv->failures);
	ut_asserteq(0, priv->count);
	ut_asserteq(0, sandbox_gpio_get_value(gpio, 7));
	ut_asserteq(0, sandbox_gpio_get_value(gpio, 8));

	/* One failed transfer after reset is recoverable. */
	priv->failures = 1;
	start = timer_get_us();
	ut_assertok(pci_pwrctrl_power_on(bus, port, &seq));
	ut_assertnonnull(seq);
	ut_assert(timer_get_us() - start >= PCIE_T_PVPERL_US);
	ut_asserteq(1, sandbox_gpio_get_value(gpio, 7));
	ut_asserteq(1, sandbox_gpio_get_value(gpio, 8));

	/* The second port is disabled and precedes the first one in the tree. */
	ut_asserteq(52, priv->count);
	ut_asserteq(0x801208, priv->writes[0].reg);
	ut_asserteq(0xfffffff3, priv->writes[0].val);
	ut_asserteq(0x801210, priv->writes[1].reg);
	ut_asserteq(0, priv->writes[1].val);
	ut_asserteq(0x82c030, priv->writes[2].reg);
	ut_asserteq(8, priv->writes[2].val);
	ut_asserteq(0x829114, priv->writes[26].reg);

	/* Check the delay units, TX margin, N_FTS values and DFE override. */
	ut_asserteq(0x82c02c, priv->writes[27].reg);
	ut_asserteq(2, priv->writes[27].val);
	ut_asserteq(2, priv->writes[28].val);
	ut_asserteq(3, priv->writes[29].val);
	ut_asserteq(0x828234, priv->writes[32].reg);
	ut_asserteq(16, priv->writes[32].val);
	ut_asserteq(42, priv->writes[34].val);
	ut_asserteq(84, priv->writes[35].val);
	ut_asserteq(0x828050, priv->writes[44].reg);
	ut_asserteq(0x21, priv->writes[44].val);
	ut_asserteq(0x828040, priv->writes[46].reg);
	ut_asserteq(0, priv->writes[46].val);

	/* Update just the L1 delay of the integrated Ethernet device. */
	ut_asserteq(8, priv->writes[47].val);
	ut_asserteq(4, priv->writes[48].val);
	ut_asserteq(0x8200d8, priv->writes[49].reg);
	ut_asserteq(0xa0145abc, priv->writes[49].val);
	ut_asserteq(0x801210, priv->writes[51].reg);
	ut_asserteq(0xc, priv->writes[51].val);

	/* Repeated requests must not reset a live link or leak enable counts. */
	ut_assertok(pci_pwrctrl_power_on(bus, port, &again));
	ut_asserteq_ptr(seq, again);
	ut_asserteq(52, priv->count);
	ut_assertok(pci_pwrctrl_power_off(seq));
	ut_asserteq(0, sandbox_gpio_get_value(gpio, 7));
	ut_asserteq(0, sandbox_gpio_get_value(gpio, 8));

	/* Remove the consumer while the GPIO and regulator are still live. */
	priv->count = 0;
	ut_assertok(pci_pwrctrl_power_on(bus, port, &seq));
	ut_assertok(device_remove(seq, DM_REMOVE_NORMAL));
	ut_asserteq(0, sandbox_gpio_get_value(gpio, 7));
	ut_asserteq(0, sandbox_gpio_get_value(gpio, 8));

	return 0;
}

DM_TEST(dm_test_pci_pwrctrl, UTF_SCAN_PDATA | UTF_SCAN_FDT);
