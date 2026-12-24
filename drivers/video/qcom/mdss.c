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
#include "mdss.h"

struct qcom_mdss {
	struct power_domain gdsc;
	struct icc_path *reg_bus;
	struct clk_bulk clocks;
};

static const char * const mem_paths[] = { "mdp0-mem", "mdp1-mem" };

struct qcom_video {
	struct qcom_dpu dpu;
	struct clk_bulk clocks;
	struct udevice *output;
	struct icc_path *mem[ARRAY_SIZE(mem_paths)];
};

/* Both hosts currently support only the native lane order. */
int qcom_mdss_get_sink(struct udevice *dev, enum uclass_id id, unsigned int lanes,
		       struct udevice **sink)
{
	ofnode ep, node;
	u32 map[4];
	unsigned int i;

	ep = ofnode_graph_get_endpoint_by_regs(dev_ofnode(dev), 1, -1);
	if (!ofnode_valid(ep) || !lanes || lanes > ARRAY_SIZE(map) ||
	    ofnode_read_size(ep, "data-lanes") != lanes * sizeof(*map) ||
	    ofnode_read_u32_array(ep, "data-lanes", map, lanes))
		return -EINVAL;
	for (i = 0; i < lanes; i++) {
		if (map[i] != i)
			return -EOPNOTSUPP;
	}

	node = ofnode_graph_get_remote_port_parent(ep);
	if (!ofnode_valid(node) || !ofnode_is_enabled(node))
		return -ENODEV;

	return uclass_get_device_by_ofnode(id, node, sink);
}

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

	/* Match data gives the register bus peak bandwidth in kB/s. */
	if (dev_get_driver_data(dev)) {
		mdss->reg_bus = of_icc_get(dev, "cpu-cfg");
		if (IS_ERR_OR_NULL(mdss->reg_bus)) {
			ret = mdss->reg_bus ? PTR_ERR(mdss->reg_bus) : -ENOENT;
			goto power_off;
		}
		ret = icc_set_bw(mdss->reg_bus, 0, dev_get_driver_data(dev));
		if (ret)
			goto put_bus;
	}

	ret = mdss_reset(dev);
	if (!ret)
		ret = mdss_enable_clocks(dev, &mdss->clocks);
	if (!ret)
		return 0;

put_bus:
	icc_put(mdss->reg_bus);
power_off:
	power_domain_off(&mdss->gdsc);
free_pd:
	power_domain_free(&mdss->gdsc);

	return ret;
}

static int mdss_remove(struct udevice *dev)
{
	struct qcom_mdss *mdss = dev_get_priv(dev);

	clk_release_bulk(&mdss->clocks);
	icc_put(mdss->reg_bus);
	power_domain_off(&mdss->gdsc);

	return power_domain_free(&mdss->gdsc);
}

U_BOOT_DRIVER(qcom_mdss) = {
	.name = "qcom_mdss",
	.id = UCLASS_SIMPLE_BUS,
	.of_match = qcom_mdss_ids,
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
	struct qcom_video *priv = dev_get_priv(dev);
	unsigned int num_mem = priv->dpu.cfg->num_mem;
	u32 bw = Bps_to_icc(pixel_rate * 4);
	int i, ret;

	if (!num_mem || num_mem > ARRAY_SIZE(mem_paths))
		return -EINVAL;

	/* Keep the memory ports clocked, including during vertical blanking. */
	for (i = 0; i < num_mem; i++) {
		priv->mem[i] = of_icc_get(dev->parent, mem_paths[i]);
		if (IS_ERR_OR_NULL(priv->mem[i]))
			return priv->mem[i] ? PTR_ERR(priv->mem[i]) : -ENOENT;

		ret = icc_set_bw(priv->mem[i], bw / num_mem, max(bw, MBps_to_icc(400U)));
		if (ret)
			return ret;
	}

	return 0;
}

static int qcom_video_stop(struct udevice *dev)
{
	struct qcom_video *priv = dev_get_priv(dev);

	/* Never release a buffer that may still be the target of DMA reads. */
	if (!qcom_dpu_disable(&priv->dpu))
		return 0;

	dev_warn(dev, "scanout did not stop, resetting MDSS\n");
	return mdss_reset(dev->parent);
}

static int qcom_video_find_output(struct udevice *dev)
{
	struct qcom_video *priv = dev_get_priv(dev);
	const struct dpu_cfg *cfg = priv->dpu.cfg;
	unsigned int i;

	/* Use the first wired, enabled output in platform preference order. */
	for (i = 0; i < cfg->num_intfs; i++) {
		const struct dpu_intf *intf = &cfg->intfs[i];
		ofnode node;

		node = ofnode_graph_get_remote_node(dev_ofnode(dev), intf->port, -1);
		if (!ofnode_valid(node) || !ofnode_is_enabled(node))
			continue;

		priv->dpu.intf = intf;
		return uclass_get_device_by_ofnode(UCLASS_DISPLAY, node, &priv->output);
	}

	return -ENODEV;
}

static int qcom_video_probe(struct udevice *dev)
{
	struct video_uc_plat *plat = dev_get_uclass_plat(dev);
	struct video_priv *video = dev_get_uclass_priv(dev);
	struct qcom_video *priv = dev_get_priv(dev);
	struct qcom_dpu *dpu = &priv->dpu;
	struct display_timing timing;
	struct dpu_timing regs;
	phys_addr_t base = SZ_4G;
	int ret;

	dpu->cfg = (const void *)dev_get_driver_data(dev);
	dpu->mdp = dev_read_addr_name_ptr(dev, "mdp");
	dpu->vbif = dev_read_addr_name_ptr(dev, "vbif");
	if (!dpu->mdp || !dpu->vbif)
		return -EINVAL;

	ret = qcom_video_find_output(dev);
	if (ret)
		return ret;

	ret = display_read_timing(priv->output, &timing);
	if (ret)
		goto remove_output;

	/* Validate before sizing the framebuffer or programming the link. */
	if (timing.hactive.typ > dpu->cfg->max_linewidth) {
		ret = -ERANGE;
		goto remove_output;
	}
	ret = dpu_calc_timing(dpu->intf->type, &timing, &regs);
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
	if (ret) {
		dev_err(dev, "Cannot enable %s: %d\n", priv->output->name, ret);
		goto free_fb;
	}

	ret = qcom_dpu_enable(dpu, base, &timing, &regs);
	if (ret) {
		dev_err(dev, "scanout failed on %s: %d\n", priv->output->name, ret);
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

U_BOOT_DRIVER(qcom_dpu) = {
	.name = "qcom_dpu",
	.id = UCLASS_VIDEO,
	.of_match = qcom_dpu_ids,
	.probe = qcom_video_probe,
	.remove = qcom_video_remove,
	.priv_auto = sizeof(struct qcom_video),
	.flags = DM_FLAG_ACTIVE_DMA | DM_FLAG_DEFAULT_PD_CTRL_OFF,
};
