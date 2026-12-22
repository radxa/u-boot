// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm QCA8081 Ethernet PHY
 *
 * Based on the Linux drivers/net/phy/qcom/qca808x.c driver.
 */

#include <phy.h>
#include <linux/bitfield.h>

#define QCA8081_PHY_ID				0x004dd101

#define QCA8081_STATUS				0x11
#define QCA8081_FULL_DUPLEX			BIT(13)
#define QCA8081_RESOLVED			BIT(11)
#define QCA8081_LINK				BIT(10)
#define QCA8081_SPEED				GENMASK(9, 7)
#define QCA8081_SPEED_10			0
#define QCA8081_SPEED_100			1
#define QCA8081_SPEED_1000			2
#define QCA8081_SPEED_2500			4

#define QCA8081_DEBUG_ADDR			0x1d
#define QCA8081_DEBUG_DATA			0x1e
#define QCA8081_ADC_THRESHOLD			0x2c80
#define QCA8081_ADC_MASK			GENMASK(7, 0)
#define QCA8081_ADC_100MV			0xf0

#define QCA8081_PCS_CLD_CTRL7			0x8007
#define QCA8081_AFE_CTRL			GENMASK(8, 4)
#define QCA8081_AFE_ENABLE			0x90
#define QCA8081_PCS_AZ_TRAINING			0x8008
#define QCA8081_AZ_TRAINING_VALUE		0x1c32
#define QCA8081_AN_LED_CTRL(n)			(0x8078 - (n) * 2)
#define QCA8081_AN_LED_POLARITY			0x901a
#define QCA8081_LED_ACTIVE_HIGH			BIT(6)
#define QCA8081_AN_CHIP_TYPE			0x901d
#define QCA8081_CHIP_1G				BIT(0)

static int qca8081_config_leds(struct phy_device *phydev)
{
	static const u16 modes[][3] = {
		{ 0x8000, 0x8670, 0x0040 },
		{ 0x8040, 0x8670, 0x0020 },
		{ 0x8670, 0x0000, 0x0000 },
	};
	ofnode node = phydev->node, leds, led;
	u16 polarity = QCA8081_LED_ACTIVE_HIGH;
	int i, ret;
	u32 mode;

	if (!ofnode_valid(node) || ofnode_read_u32(node, "qca,led-mode", &mode))
		return 0;
	if (!mode || mode > ARRAY_SIZE(modes))
		return 0;

	/* All three outputs share one polarity bit. */
	leds = ofnode_find_subnode(node, "leds");
	if (ofnode_valid(leds)) {
		ofnode_for_each_subnode(led, leds) {
			if (ofnode_is_enabled(led) && ofnode_read_bool(led, "active-low"))
				polarity = 0;
		}
	}

	ret = phy_modify_mmd(phydev, MDIO_MMD_AN, QCA8081_AN_LED_POLARITY,
			     QCA8081_LED_ACTIVE_HIGH, polarity);
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(modes[0]); i++) {
		ret = phy_write_mmd(phydev, MDIO_MMD_AN, QCA8081_AN_LED_CTRL(i),
				    modes[mode - 1][i]);
		if (ret)
			return ret;
	}

	return 0;
}

static int qca8081_config_afe(struct phy_device *phydev)
{
	int ret;

	/* Keep the ADC and VGA active during 100/1000BASE-T EEE training. */
	ret = phy_modify_mmd(phydev, MDIO_MMD_PCS, QCA8081_PCS_CLD_CTRL7,
			     QCA8081_AFE_CTRL, QCA8081_AFE_ENABLE);
	if (ret)
		return ret;

	ret = phy_write_mmd(phydev, MDIO_MMD_PCS, QCA8081_PCS_AZ_TRAINING,
			    QCA8081_AZ_TRAINING_VALUE);
	if (ret)
		return ret;

	/* Use the 100 mV ADC threshold for 10BASE-T. */
	ret = phy_write(phydev, MDIO_DEVAD_NONE, QCA8081_DEBUG_ADDR,
			QCA8081_ADC_THRESHOLD);
	if (ret)
		return ret;

	return phy_modify(phydev, MDIO_DEVAD_NONE, QCA8081_DEBUG_DATA,
			  QCA8081_ADC_MASK, QCA8081_ADC_100MV);
}

static int qca8081_config(struct phy_device *phydev)
{
	int ret, changed;
	u16 adv = 0;

	/* Both variants report 2.5G capability in the standard PMA register. */
	ret = phy_read_mmd(phydev, MDIO_MMD_AN, QCA8081_AN_CHIP_TYPE);
	if (ret < 0)
		return ret;
	if (ret & QCA8081_CHIP_1G)
		phydev->supported &= ~SUPPORTED_2500baseX_Full;

	ret = qca8081_config_leds(phydev);
	if (ret)
		return ret;

	ret = qca8081_config_afe(phydev);
	if (ret)
		return ret;

	phydev->advertising &= phydev->supported;
	if (phydev->advertising & ADVERTISED_2500baseX_Full)
		adv = MDIO_AN_10GBT_CTRL_ADV2_5G;

	changed = phy_modify_mmd_changed(phydev, MDIO_MMD_AN, MDIO_AN_10GBT_CTRL,
					 MDIO_AN_10GBT_CTRL_ADV2_5G, adv);
	if (changed < 0)
		return changed;

	ret = genphy_config_aneg(phydev);
	if (ret)
		return ret;

	/* genphy_config_aneg() only checks the Clause 22 advertisement. */
	if (changed && phydev->autoneg == AUTONEG_ENABLE)
		return genphy_restart_aneg(phydev);

	return 0;
}

static int qca8081_startup(struct phy_device *phydev)
{
	int ret, status;

	ret = genphy_update_link(phydev);
	if (ret || !phydev->link)
		return ret;

	status = phy_read(phydev, MDIO_DEVAD_NONE, QCA8081_STATUS);
	if (status < 0)
		return status;

	if (!(status & QCA8081_LINK) || !(status & QCA8081_RESOLVED)) {
		phydev->link = 0;
		return 0;
	}

	switch (FIELD_GET(QCA8081_SPEED, status)) {
	case QCA8081_SPEED_2500:
		phydev->speed = SPEED_2500;
		break;
	case QCA8081_SPEED_1000:
		phydev->speed = SPEED_1000;
		break;
	case QCA8081_SPEED_100:
		phydev->speed = SPEED_100;
		break;
	case QCA8081_SPEED_10:
		phydev->speed = SPEED_10;
		break;
	default:
		return -EINVAL;
	}

	phydev->duplex = status & QCA8081_FULL_DUPLEX ? DUPLEX_FULL : DUPLEX_HALF;
	phydev->interface = phydev->speed == SPEED_2500 ?
		PHY_INTERFACE_MODE_2500BASEX : PHY_INTERFACE_MODE_SGMII;

	return 0;
}

U_BOOT_PHY_DRIVER(qca8081) = {
	.name = "Qualcomm QCA8081",
	.uid = QCA8081_PHY_ID,
	.mask = 0xffffffff,
	.features = PHY_DEFAULT_FEATURES | SUPPORTED_10baseT_Full |
		    SUPPORTED_100baseT_Full | SUPPORTED_1000baseT_Full |
		    SUPPORTED_2500baseX_Full | SUPPORTED_Pause |
		    SUPPORTED_Asym_Pause,
	.config = qca8081_config,
	.startup = qca8081_startup,
	.shutdown = genphy_shutdown,
};
