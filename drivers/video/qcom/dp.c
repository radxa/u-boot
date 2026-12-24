// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm DisplayPort transmitter */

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
	u8 power, lanes;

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

	/* DP 1.3+ receivers may advertise updated capabilities at 0x2200. */
	if (dp->caps[DPCD_TRAIN_AUX_RD_INTERVAL] & BIT(7)) {
		u8 ext[sizeof(dp->caps)];

		ret = qcom_dp_read(dp, 0x2200, ext, sizeof(ext));
		if (ret)
			return ret;
		if (ext[DPCD_REV] >= dp->caps[DPCD_REV])
			memcpy(dp->caps, ext, sizeof(ext));
	}

	lanes = dp->caps[DPCD_MAX_LANE_COUNT] & DPCD_MAX_LANE_COUNT_MASK;
	if (dp->caps[DPCD_REV] < 0x10 ||
	    dp->caps[DPCD_MAX_LINK_RATE] < DPCD_LINK_BW_SET_162GBPS ||
	    (lanes != 1 && lanes != 2 && lanes != 4))
		return -EOPNOTSUPP;

	dp->lanes = min(dp->lanes, lanes);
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
	int ret;

	/* stdout and stderr can probe the same disconnected port in succession. */
	if (plat->hpd_timeout && get_timer(plat->hpd_timeout) < 1000)
		return -ENOTCONN;

	ret = dp_get_resources(dev);
	if (ret)
		return ret;

	dp->lanes = dev_get_driver_data(dev);
	ret = qcom_mdss_get_sink(dev, UCLASS_VIDEO_BRIDGE, dp->lanes, &bridge);
	if (ret)
		return ret;

	ret = video_bridge_attach(bridge);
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
	if (ret != -ENOTCONN)
		dev_err(dev, "DP receiver detection failed: %d\n", ret);

	qcom_dp_aux_exit(dp);
	generic_phy_exit(&dp->phy);
disable_aux:
	clk_disable(&dp->aux_clk);
disable_iface:
	clk_disable(&dp->iface);

	return ret;
}

static int dp_try_link(struct qcom_dp *dp, u8 bw)
{
	u32 link_hz = bw * DP_BW_UNIT_HZ;
	struct phy_configure_opts_dp opts = {
		.link_rate = link_hz / 100000,
		.lanes = dp->lanes,
		.set_rate = true,
		.set_lanes = true,
	};
	ulong rate;
	int ret;

	dp->bandwidth = bw;
	ret = generic_phy_configure(&dp->phy, &opts);
	if (ret)
		return ret;
	ret = generic_phy_power_on(&dp->phy);
	if (ret)
		return ret;

	rate = clk_set_rate(&dp->link_clk, link_hz);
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

	ret = qcom_dp_train(dp);
	if (!ret) {
		dp->trained = true;
		return 0;
	}

	qcom_dp_stop(dp);
	clk_disable(&dp->link_iface);
disable_link:
	clk_disable(&dp->link_clk);
power_off:
	generic_phy_power_off(&dp->phy);

	return ret;
}

static bool dp_rate_allowed(ofnode ep, u8 bw)
{
	u64 freq;
	int i;

	if (!ofnode_read_bool(ep, "link-frequencies"))
		return true;

	for (i = 0; !ofnode_read_u64_index(ep, "link-frequencies", i, &freq); i++)
		if (freq == (u64)bw * DP_BW_UNIT_HZ * 10)
			return true;

	return false;
}

static int dp_train_link(struct udevice *dev)
{
	static const u8 rates[] = {
		DPCD_LINK_BW_SET_810GBPS, DPCD_LINK_BW_SET_540GBPS,
		DPCD_LINK_BW_SET_270GBPS, DPCD_LINK_BW_SET_162GBPS,
	};
	struct qcom_dp *dp = dev_get_priv(dev);
	ofnode ep = ofnode_graph_get_endpoint_by_regs(dev_ofnode(dev), 1, -1);
	int i, ret = -EOPNOTSUPP;

	for (i = 0; i < ARRAY_SIZE(rates); i++) {
		if (rates[i] > dp->caps[DPCD_MAX_LINK_RATE] || !dp_rate_allowed(ep, rates[i]))
			continue;

		ret = rpmhpd_get_opp(dev, &dp->vote, rates[i] * DP_BW_UNIT_HZ, NULL);
		if (ret) {
			dev_dbg(dev, "No OPP for %u Mbps: %d\n", rates[i] * 270, ret);
			continue;
		}

		ret = dp_try_link(dp, rates[i]);
		if (!ret) {
			dev_info(dev, "DP %u Mbps x %u (sink max %u Mbps)\n",
				 rates[i] * 270, dp->lanes, dp->caps[DPCD_MAX_LINK_RATE] * 270);
			return 0;
		}
		rpmhpd_put_opp(&dp->vote);
		if (ret == -ENOTCONN)
			break;
		dev_dbg(dev, "%u Mbps x %u failed: %d\n", rates[i] * 270, dp->lanes, ret);
	}

	return ret;
}

static int dp_read_timing(struct udevice *dev, struct display_timing *timing)
{
	struct qcom_dp *dp = dev_get_priv(dev);
	struct display_plat *display = dev_get_uclass_plat(dev);
	struct qcom_video_limits limits;
	u8 edid[EDID_EXT_SIZE];
	int size, ret;

	if (!display->src_dev)
		return -ENODEV;

	size = display_read_edid(dev, edid, sizeof(edid));
	if (size == -ENOTCONN)
		return size;

	/* Train before sizing the framebuffer. A fallback may change the mode. */
	if (!dp->trained) {
		ret = dp_train_link(dev);
		if (ret) {
			dev_err(dev, "DP link training failed: %d\n", ret);
			return ret;
		}
	}

	qcom_mdss_get_limits(display->src_dev, &limits);
	limits.max_pixel_hz = dp->bandwidth * DP_BW_UNIT_HZ * dp->lanes / 3;
	qcom_dp_choose_mode(edid, size, &limits, timing);

	return 0;
}

static int dp_enable(struct udevice *dev, int bpp, const struct display_timing *timing)
{
	struct qcom_dp *dp = dev_get_priv(dev);
	ulong rate;
	int ret;

	if (bpp != 24 || !timing->pixelclock.typ || !dp->trained)
		return -EINVAL;

	rate = clk_set_rate(&dp->pixel, timing->pixelclock.typ / 2);
	if (IS_ERR_VALUE(rate))
		return rate;
	ret = clk_enable(&dp->pixel);
	if (ret)
		return ret;

	ret = qcom_dp_start(dp, timing);
	if (ret) {
		clk_disable(&dp->pixel);
		return ret;
	}
	dp->streaming = true;

	return 0;
}

static int dp_remove(struct udevice *dev)
{
	struct qcom_dp *dp = dev_get_priv(dev);

	if (dp->trained) {
		qcom_dp_stop(dp);
		if (dp->streaming)
			clk_disable(&dp->pixel);
		clk_disable(&dp->link_iface);
		clk_disable(&dp->link_clk);
		generic_phy_power_off(&dp->phy);
		rpmhpd_put_opp(&dp->vote);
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
	{ .compatible = "qcom,sc7280-dp", .data = 2 },
	{ .compatible = "qcom,sc8280xp-dp", .data = 4 },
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
