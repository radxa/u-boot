// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm standalone DisplayPort transmitter */

#include <display.h>
#include <dm.h>
#include <edid.h>
#include <time.h>
#include <video_bridge.h>
#include <dm/device_compat.h>
#include <dm/ofnode_graph.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/io.h>
#include "../logicore_dp_dpcd.h"
#include "dp.h"

#define DP_SW_RESET		0x010
#define DP_PHY_CTRL		0x014
#define DP_PHY_RESET		(BIT(2) | BIT(0))

struct qcom_dp_plat {
	ulong hpd_timeout;
};

static int dp_get_resources(struct udevice *dev)
{
	struct qcom_dp *dp = dev_get_priv(dev);
	int ret;

	dp->ahb = dev_remap_addr_index(dev, 0);
	dp->aux = dev_remap_addr_index(dev, 1);
	dp->link = dev_remap_addr_index(dev, 2);
	dp->p0 = dev_remap_addr_index(dev, 3);
	if (!dp->ahb || !dp->aux || !dp->link || !dp->p0)
		return -EINVAL;

	ret = clk_get_by_name(dev, "core_iface", &dp->iface);
	if (ret)
		return ret;
	ret = clk_get_by_name(dev, "core_aux", &dp->aux_clk);
	if (ret)
		return ret;
	ret = clk_get_by_name(dev, "ctrl_link", &dp->link_clk);
	if (ret)
		return ret;
	ret = clk_get_by_name(dev, "ctrl_link_iface", &dp->link_iface);
	if (ret)
		return ret;
	ret = clk_get_by_name(dev, "stream_pixel", &dp->pixel);
	if (ret)
		return ret;

	return generic_phy_get_by_name(dev, "dp", &dp->phy);
}

static int dp_sink_init(struct qcom_dp *dp)
{
	int i, ret;
	u8 power;

	/* The receiver may still be waking up when it first asserts HPD. */
	for (i = 0; i < 5; i++) {
		ret = qcom_dp_read(dp, DPCD_REV, dp->caps, sizeof(dp->caps));
		if (ret == -ENOTCONN)
			return ret;
		if (!ret && dp->caps[DPCD_REV])
			break;
		mdelay(10);
	}
	if (ret)
		return ret;
	if (dp->caps[DPCD_REV] < 0x10 ||
	    dp->caps[DPCD_MAX_LINK_RATE] < DPCD_LINK_BW_SET_162GBPS ||
	    (dp->caps[DPCD_MAX_LANE_COUNT] & DPCD_MAX_LANE_COUNT_MASK) != DP_LANES)
		return -EOPNOTSUPP;

	if (dp->caps[DPCD_REV] < 0x11)
		return 0;

	ret = qcom_dp_read(dp, DPCD_SET_POWER_DP_PWR_VOLTAGE, &power, 1);
	if (ret)
		return ret;

	power = (power & ~GENMASK(2, 0)) | 1; /* D0 */
	ret = qcom_dp_write(dp, DPCD_SET_POWER_DP_PWR_VOLTAGE, &power, 1);
	udelay(1000);

	return ret;
}

static int dp_probe(struct udevice *dev)
{
	struct qcom_dp_plat *plat = dev_get_plat(dev);
	struct qcom_dp *dp = dev_get_priv(dev);
	struct udevice *bridge;
	u32 lanes[DP_LANES];
	ofnode node;
	int i, ret;

	/* stdout and stderr can probe the same disconnected port in succession. */
	if (plat->hpd_timeout && get_timer(plat->hpd_timeout) < 1000)
		return -ENOTCONN;

	node = ofnode_graph_get_endpoint_by_regs(dev_ofnode(dev), 1, -1);
	if (!ofnode_valid(node) ||
	    ofnode_read_size(node, "data-lanes") != sizeof(lanes) ||
	    ofnode_read_u32_array(node, "data-lanes", lanes, DP_LANES))
		return -EINVAL;
	for (i = 0; i < DP_LANES; i++)
		if (lanes[i] != i)
			return -EOPNOTSUPP;

	node = ofnode_graph_get_remote_node(dev_ofnode(dev), 1, -1);
	if (!ofnode_valid(node))
		return -ENODEV;

	ret = uclass_get_device_by_ofnode(UCLASS_VIDEO_BRIDGE, node, &bridge);
	if (ret)
		return ret;

	ret = video_bridge_attach(bridge);
	if (ret)
		return ret;

	ret = dp_get_resources(dev);
	if (ret)
		return ret;

	ret = clk_enable(&dp->iface);
	if (ret)
		return ret;
	ret = clk_enable(&dp->aux_clk);
	if (ret)
		goto disable_iface;

	writel(1, dp->ahb + DP_SW_RESET);
	udelay(1000);
	writel(0, dp->ahb + DP_SW_RESET);
	writel(DP_PHY_RESET, dp->ahb + DP_PHY_CTRL);
	udelay(1000);
	writel(0, dp->ahb + DP_PHY_CTRL);

	ret = generic_phy_init(&dp->phy);
	if (ret)
		goto disable_aux;

	ret = qcom_dp_aux_init(dp);
	if (ret == -ENOTCONN)
		plat->hpd_timeout = get_timer(0);
	if (!ret)
		ret = dp_sink_init(dp);
	if (!ret)
		return 0;

	qcom_dp_aux_exit(dp);
	generic_phy_exit(&dp->phy);
disable_aux:
	clk_disable(&dp->aux_clk);
disable_iface:
	clk_disable(&dp->iface);

	return ret;
}

static int dp_read_timing(struct udevice *dev, struct display_timing *timing)
{
	u8 edid[EDID_EXT_SIZE];
	int size;

	size = display_read_edid(dev, edid, sizeof(edid));
	if (size == -ENOTCONN)
		return size;
	qcom_dp_choose_mode(edid, size, timing);

	return 0;
}

static int dp_enable(struct udevice *dev, int bpp, const struct display_timing *timing)
{
	struct qcom_dp *dp = dev_get_priv(dev);
	struct phy_configure_opts_dp opts = {
		.link_rate = DP_LINK_HZ / 100000,
		.lanes = DP_LANES,
		.set_rate = true,
		.set_lanes = true,
	};
	ulong rate;
	int ret;

	if (bpp != 24 || !timing->pixelclock.typ)
		return -EINVAL;

	ret = generic_phy_configure(&dp->phy, &opts);
	if (ret)
		return ret;
	ret = generic_phy_power_on(&dp->phy);
	if (ret)
		return ret;

	rate = clk_set_rate(&dp->link_clk, DP_LINK_HZ);
	if (IS_ERR_VALUE(rate)) {
		ret = rate;
		goto power_off;
	}
	ret = clk_enable(&dp->link_clk);
	if (ret)
		goto power_off;
	ret = clk_enable(&dp->link_iface);
	if (ret)
		goto disable_link;

	rate = clk_set_rate(&dp->pixel, timing->pixelclock.typ / 2);
	if (IS_ERR_VALUE(rate)) {
		ret = rate;
		goto disable_link_iface;
	}
	ret = clk_enable(&dp->pixel);
	if (ret)
		goto disable_link_iface;

	ret = qcom_dp_start(dp, timing);
	if (!ret) {
		dp->streaming = true;
		return 0;
	}

	qcom_dp_stop(dp);
	clk_disable(&dp->pixel);
disable_link_iface:
	clk_disable(&dp->link_iface);
disable_link:
	clk_disable(&dp->link_clk);
power_off:
	generic_phy_power_off(&dp->phy);

	return ret;
}

static int dp_remove(struct udevice *dev)
{
	struct qcom_dp *dp = dev_get_priv(dev);

	if (dp->streaming) {
		qcom_dp_stop(dp);
		clk_disable(&dp->pixel);
		clk_disable(&dp->link_iface);
		clk_disable(&dp->link_clk);
		generic_phy_power_off(&dp->phy);
	}

	qcom_dp_aux_exit(dp);
	generic_phy_exit(&dp->phy);
	clk_disable(&dp->aux_clk);
	clk_disable(&dp->iface);

	return 0;
}

static const struct dm_display_ops dp_ops = {
	.read_edid = qcom_dp_read_edid,
	.read_timing = dp_read_timing,
	.enable = dp_enable,
};

static const struct udevice_id dp_ids[] = {
	{ .compatible = "qcom,sc8280xp-dp" },
	{ }
};

U_BOOT_DRIVER(qcom_dp) = {
	.name = "qcom_dp",
	.id = UCLASS_DISPLAY,
	.of_match = dp_ids,
	.probe = dp_probe,
	.remove = dp_remove,
	.plat_auto = sizeof(struct qcom_dp_plat),
	.priv_auto = sizeof(struct qcom_dp),
	.ops = &dp_ops,
	.flags = DM_FLAG_DEFAULT_PD_CTRL_OFF,
};
