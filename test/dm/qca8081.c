// SPDX-License-Identifier: GPL-2.0+
/* QCA8081 auto-negotiation and copper to host interface selection */

#include <dm.h>
#include <malloc.h>
#include <phy.h>
#include <dm/test.h>
#include <test/ut.h>

#define QCA8081_ID		0x004dd101
#define QCA8081_STATUS		0x11
#define QCA8081_CHIP_TYPE	0x901d

struct qca8081_test {
	u16 regs[32];
	u16 mmd_reg;
	u16 an_ctrl;
	u16 chip_type;
	int error_reg;
};

/* Emulate the indirect Clause 22 access to the AN registers under test. */
static int qca8081_read(struct mii_dev *bus, int addr, int devad, int reg)
{
	struct qca8081_test *phy = bus->priv;

	if (reg == phy->error_reg)
		return -EIO;

	if (reg != MII_MMD_DATA)
		return phy->regs[reg];

	if (phy->regs[MII_MMD_CTRL] == (MDIO_MMD_AN | MII_MMD_CTRL_NOINCR)) {
		if (phy->mmd_reg == MDIO_AN_10GBT_CTRL)
			return phy->an_ctrl;
		if (phy->mmd_reg == QCA8081_CHIP_TYPE)
			return phy->chip_type;
	}

	return 0;
}

static int qca8081_write(struct mii_dev *bus, int addr, int devad, int reg,
			 u16 val)
{
	struct qca8081_test *phy = bus->priv;
	u16 ctrl = phy->regs[MII_MMD_CTRL];

	if (reg != MII_MMD_DATA)
		phy->regs[reg] = val;
	else if (!(ctrl & MII_MMD_CTRL_NOINCR))
		phy->mmd_reg = val;
	else if (ctrl == (MDIO_MMD_AN | MII_MMD_CTRL_NOINCR) &&
		 phy->mmd_reg == MDIO_AN_10GBT_CTRL)
		phy->an_ctrl = val;

	return 0;
}

static int dm_test_qca8081(struct unit_test_state *uts)
{
	static const struct {
		u16 status;
		int speed;
		phy_interface_t interface;
	} links[] = {
		{ 0x3e0c, SPEED_2500, PHY_INTERFACE_MODE_2500BASEX },
		{ 0xbd0c, SPEED_1000, PHY_INTERFACE_MODE_SGMII },
		{ 0x2c80, SPEED_100, PHY_INTERFACE_MODE_SGMII },
		{ 0x2c00, SPEED_10, PHY_INTERFACE_MODE_SGMII },
	};
	struct qca8081_test phy = { .error_reg = -1 };
	struct mii_dev bus = {
		.priv = &phy,
		.read = qca8081_read,
		.write = qca8081_write,
	};
	struct phy_device *dev;
	int i;

	dev = phy_device_create(&bus, 0x1c, QCA8081_ID, false);
	ut_assertnonnull(dev);
	ut_asserteq(QCA8081_ID, dev->drv->uid);

	phy.regs[MII_BMSR] = BMSR_ESTATEN | BMSR_ANEGCOMPLETE | BMSR_LSTATUS;
	phy.an_ctrl = BIT(0);
	ut_assertok(phy_config(dev));
	ut_asserteq(BIT(0) | MDIO_AN_10GBT_CTRL_ADV2_5G, phy.an_ctrl);
	ut_asserteq(ADVERTISE_1000FULL, phy.regs[MII_CTRL1000]);

	for (i = 0; i < ARRAY_SIZE(links); i++) {
		phy.regs[QCA8081_STATUS] = links[i].status;
		ut_assertok(phy_startup(dev));
		ut_assert(dev->link);
		ut_asserteq(DUPLEX_FULL, dev->duplex);
		ut_asserteq(links[i].speed, dev->speed);
		ut_asserteq(links[i].interface, dev->interface);
	}

	/* Link up but speed unresolved, then an invalid speed encoding. */
	phy.regs[QCA8081_STATUS] = 0x0400;
	ut_assertok(phy_startup(dev));
	ut_assert(!dev->link);
	phy.regs[QCA8081_STATUS] = 0x2d80;
	ut_asserteq(-EINVAL, phy_startup(dev));
	phy.error_reg = QCA8081_STATUS;
	ut_asserteq(-EIO, phy_startup(dev));

	/* With only the MMD advertisement changed, AN must still restart. */
	phy.error_reg = -1;
	phy.regs[MII_BMCR] = BMCR_ANENABLE;
	phy.chip_type = BIT(0);
	ut_assertok(phy_config(dev));
	ut_assert(!(dev->advertising & ADVERTISED_2500baseX_Full));
	ut_asserteq(BIT(0), phy.an_ctrl);
	ut_assert(phy.regs[MII_BMCR] & BMCR_ANRESTART);

	phy.error_reg = MII_MMD_DATA;
	ut_asserteq(-EIO, phy_config(dev));
	free(dev);

	return 0;
}

DM_TEST(dm_test_qca8081, UTF_SCAN_FDT);
