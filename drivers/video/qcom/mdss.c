// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm Mobile Display Subsystem */

#include <clk.h>
#include <cpu_func.h>
#include <display.h>
#include <dm.h>
#include <interconnect.h>
#include <lmb.h>
#include <power-domain.h>
#include <reset.h>
#include <video.h>
#include <asm/cache.h>
#include <dm/device-internal.h>
#include <dm/device_compat.h>
#include <dm/ofnode_graph.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/sizes.h>
#include "dpu.h"

struct qcom_mdss {
	struct power_domain gdsc;
	struct clk_bulk clocks;
};

struct qcom_video {
	struct clk_bulk clocks;
	struct udevice *output;
	struct icc_path *mem[2];
};

static int mdss_enable_clocks(struct udevice *dev, struct clk_bulk *clocks)
{
	int i, ret;

	ret = clk_get_bulk(dev, clocks);
	if (ret)
		return ret;

	for (i = 0; i < clocks->count; i++) {
		ret = clk_enable(&clocks->clks[i]);
		if (ret) {
			clk_release_all(clocks->clks, i);
			return ret;
		}
	}

	return 0;
}

static int mdss_reset(struct udevice *dev)
{
	struct reset_ctl reset;
	int ret;

	/* Hold MDSS in reset for at least one frame, as in msm_mdss. */
	ret = reset_get_by_index(dev, 0, &reset);
	if (ret)
		return ret;
	ret = reset_assert(&reset);
	if (!ret) {
		mdelay(20);
		ret = reset_deassert(&reset);
	}
	reset_free(&reset);

	return ret;
}

static int mdss_probe(struct udevice *dev)
{
	struct qcom_mdss *mdss = dev_get_priv(dev);
	int ret;

	ret = power_domain_get(dev, &mdss->gdsc);
	if (ret)
		return ret;
	ret = power_domain_on(&mdss->gdsc);
	if (ret)
		goto free_pd;

	ret = mdss_reset(dev);
	if (!ret)
		ret = mdss_enable_clocks(dev, &mdss->clocks);
	if (!ret)
		return 0;

	power_domain_off(&mdss->gdsc);
free_pd:
	power_domain_free(&mdss->gdsc);

	return ret;
}

static int mdss_remove(struct udevice *dev)
{
	struct qcom_mdss *mdss = dev_get_priv(dev);

	clk_release_bulk(&mdss->clocks);
	power_domain_off(&mdss->gdsc);

	return power_domain_free(&mdss->gdsc);
}

static const struct udevice_id mdss_ids[] = {
	{ .compatible = "qcom,sc8280xp-mdss" },
	{ }
};

U_BOOT_DRIVER(qcom_mdss) = {
	.name = "qcom_mdss",
	.id = UCLASS_SIMPLE_BUS,
	.of_match = mdss_ids,
	.probe = mdss_probe,
	.remove = mdss_remove,
	.priv_auto = sizeof(struct qcom_mdss),
	.flags = DM_FLAG_OS_PREPARE | DM_FLAG_DEFAULT_PD_CTRL_OFF,
};

static void qcom_video_release_bw(struct qcom_video *priv)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(priv->mem); i++)
		icc_put(priv->mem[i]);
}

static int qcom_video_request_bw(struct udevice *dev, u32 pixel_rate)
{
	static const char * const paths[] = { "mdp0-mem", "mdp1-mem" };
	struct qcom_video *priv = dev_get_priv(dev);
	u32 bw = Bps_to_icc(pixel_rate * 4);
	int i, ret;

	/* Keep both memory ports clocked, including during vertical blanking. */
	for (i = 0; i < ARRAY_SIZE(paths); i++) {
		priv->mem[i] = of_icc_get(dev->parent, paths[i]);
		if (IS_ERR_OR_NULL(priv->mem[i]))
			return priv->mem[i] ? PTR_ERR(priv->mem[i]) : -ENOENT;

		ret = icc_set_bw(priv->mem[i], bw / 2, max(bw, MBps_to_icc(400U)));
		if (ret)
			return ret;
	}

	return 0;
}

static int qcom_video_stop(struct udevice *dev)
{
	/* Never release a buffer that may still be the target of DMA reads. */
	if (!qcom_dpu_disable(dev))
		return 0;

	dev_warn(dev, "scanout did not stop, resetting MDSS\n");
	return mdss_reset(dev->parent);
}

static int qcom_video_probe(struct udevice *dev)
{
	const struct qcom_dpu_cfg *cfg = (const void *)dev_get_driver_data(dev);
	struct video_uc_plat *plat = dev_get_uclass_plat(dev);
	struct video_priv *video = dev_get_uclass_priv(dev);
	struct qcom_video *priv = dev_get_priv(dev);
	struct display_timing timing;
	phys_addr_t base = SZ_4G;
	ofnode node;
	int ret;

	node = ofnode_graph_get_remote_node(dev_ofnode(dev), cfg->intf, -1);
	if (!ofnode_valid(node))
		return -ENODEV;

	ret = uclass_get_device_by_ofnode(UCLASS_DISPLAY, node, &priv->output);
	if (ret)
		return ret;

	ret = display_read_timing(priv->output, &timing);
	if (ret)
		goto remove_output;

	ret = qcom_video_request_bw(dev, timing.pixelclock.typ);
	if (ret)
		goto release_bw;

	ret = mdss_enable_clocks(dev, &priv->clocks);
	if (ret)
		goto release_bw;

	/* The source pipe takes a 32-bit address. U-Boot can be above 4 GiB. */
	plat->size = ALIGN(timing.hactive.typ * timing.vactive.typ * 4, SZ_4K);
	ret = lmb_alloc_mem(LMB_MEM_ALLOC_MAX, SZ_4K, &base, plat->size, LMB_NOOVERWRITE);
	if (ret)
		goto release_clocks;

	plat->base = base;
	memset((void *)base, 0, plat->size);
	flush_dcache_range(base, base + plat->size);

	ret = display_enable(priv->output, 24, &timing);
	if (ret)
		goto free_fb;

	ret = qcom_dpu_enable(dev, base, &timing);
	if (ret) {
		if (qcom_video_stop(dev))
			goto release_clocks;
		goto free_fb;
	}

	video->xsize = timing.hactive.typ;
	video->ysize = timing.vactive.typ;
	video->bpix = VIDEO_BPP32;
	video->format = VIDEO_X8R8G8B8;
	video_set_flush_dcache(dev, true);

	return 0;

free_fb:
	lmb_free(base, plat->size, LMB_NOOVERWRITE);
release_clocks:
	plat->base = 0;
	plat->size = 0;
	clk_release_bulk(&priv->clocks);
release_bw:
	qcom_video_release_bw(priv);
remove_output:
	device_remove(priv->output, DM_REMOVE_NORMAL);

	return ret;
}

static int qcom_video_remove(struct udevice *dev)
{
	struct qcom_video *priv = dev_get_priv(dev);
	int ret;

	/* Stop all framebuffer reads before the OS takes over the SMMU. */
	ret = qcom_video_stop(dev);
	if (ret)
		return ret;

	device_remove(priv->output, DM_REMOVE_NORMAL);
	clk_release_bulk(&priv->clocks);
	qcom_video_release_bw(priv);

	return 0;
}

static const struct udevice_id dpu_ids[] = {
	{ .compatible = "qcom,sc8280xp-dpu", .data = (ulong)&sc8280xp_dpu },
	{ }
};

U_BOOT_DRIVER(qcom_dpu) = {
	.name = "qcom_dpu",
	.id = UCLASS_VIDEO,
	.of_match = dpu_ids,
	.probe = qcom_video_probe,
	.remove = qcom_video_remove,
	.priv_auto = sizeof(struct qcom_video),
	.flags = DM_FLAG_ACTIVE_DMA | DM_FLAG_DEFAULT_PD_CTRL_OFF,
};
