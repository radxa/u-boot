// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm DPU video-mode scanout.
 * Register layout and stream setup based on Linux drivers/gpu/drm/msm/disp/dpu1.
 */

#include <fdtdec.h>
#include <log.h>
#include <asm/io.h>
#include <linux/bitfield.h>
#include <linux/iopoll.h>

#include "dpu.h"

#define MDP_INTR_STATUS			0x014
#define MDP_INTR_CLEAR			0x018

#define VBIF_OUT_AXI_AMEMTYPE_CONF0	0x160
#define VBIF_XINL_QOS_RP_REMAP(n)	(0x550 + 8 * (n))
#define VBIF_XINL_QOS_LVL_REMAP(n)	(0x590 + 8 * (n))
#define VBIF_XIN1			GENMASK(6, 4)

#define SSPP_SRC_SIZE			0x000
#define SSPP_SRC_XY			0x008
#define SSPP_OUT_SIZE			0x00c
#define SSPP_OUT_XY			0x010
#define SSPP_SRC0_ADDR			0x014
#define SSPP_SRC_YSTRIDE0		0x024
#define SSPP_SRC_FORMAT			0x030
#define SSPP_FORMAT_UNPACK_TIGHT	BIT(17)
#define SSPP_FORMAT_UNPACK_COUNT	GENMASK(13, 12)
#define SSPP_FORMAT_BPP			GENMASK(10, 9)
#define SSPP_FORMAT_8BPC		0xff
#define SSPP_SRC_UNPACK_PATTERN		0x034
#define SSPP_UNPACK_XRGB8888		0x03020001
#define SSPP_SRC_OP_MODE		0x038
#define SSPP_PIXEL_EXT_OVERRIDE		BIT(31)
#define SSPP_DANGER_LUT			0x060
#define SSPP_SAFE_LUT			0x064
#define SSPP_QOS_CTRL			0x06c
#define SSPP_DANGER_SAFE_EN		BIT(0)
#define SSPP_CREQ_LUT_0			0x074
#define SSPP_CREQ_LUT_1			0x078
#define SSPP_PIXEL_EXT_C0_REQ		0x108
#define SSPP_PIXEL_EXT_C1C2_REQ		0x118
#define SSPP_PIXEL_EXT_C3_REQ		0x128
#define SSPP_CDP_CTRL			0x134
#define SSPP_CDP_ENABLE			BIT(0)
#define SSPP_CDP_PRELOAD_64		BIT(3)
#define SSPP_MULTIRECT_OPMODE		0x170

#define LM_OP_MODE			0x000
#define LM_BLEND0_ALPHA_OUT		BIT(1)
#define LM_OUT_SIZE			0x004
#define LM_BLEND0_OP			0x020
#define LM_BG_ALPHA_BG_CONST		BIT(8)
#define LM_BLEND0_CONST_ALPHA		0x024
#define LM_FG_CONST_ALPHA		GENMASK(23, 16)

#define CTL_LAYER0			0x000
#define CTL_LAYER_BORDER_OUT		BIT(24)
#define CTL_LAYER_DMA0			GENMASK(20, 18)
#define CTL_STAGE_BLEND0		2
#define CTL_TOP				0x014
#define CTL_GROUP_DISABLED		GENMASK(31, 28)
#define CTL_FLUSH			0x018
#define CTL_FLUSH_LM0			BIT(6)
#define CTL_FLUSH_DMA0			BIT(11)
#define CTL_FLUSH_CTL			BIT(17)
#define CTL_FLUSH_INTF			BIT(31)
#define CTL_INTF_ACTIVE			0x0f4
#define CTL_FETCH_PIPE_ACTIVE		0x0fc
#define CTL_FETCH_DMA0			BIT(0)
#define CTL_INTF_FLUSH			0x110
#define CTL_FLUSH_MASK			(CTL_FLUSH_CTL | CTL_FLUSH_DMA0 | \
					 CTL_FLUSH_LM0 | CTL_FLUSH_INTF)

#define INTF_TIMING_ENGINE_EN		0x000
#define INTF_CONFIG			0x004
#define INTF_ACTIVE_H_EN		BIT(29)
#define INTF_ACTIVE_V_EN		BIT(30)
#define INTF_HSYNC_CTL			0x008
#define INTF_VSYNC_PERIOD_F0		0x00c
#define INTF_VSYNC_PULSE_WIDTH_F0	0x014
#define INTF_DISPLAY_V_START_F0		0x01c
#define INTF_DISPLAY_V_END_F0		0x024
#define INTF_ACTIVE_V_START_F0		0x02c
#define INTF_ACTIVE_V_END_F0		0x034
#define INTF_DISPLAY_HCTL		0x03c
#define INTF_ACTIVE_HCTL		0x040
#define INTF_POLARITY_CTL		0x050
#define INTF_CONFIG2			0x060
#define INTF_DATABUS_WIDEN		BIT(0)
#define INTF_DATA_HCTL_EN		BIT(4)
#define INTF_DISPLAY_DATA_HCTL		0x064
#define INTF_ACTIVE_DATA_HCTL		0x068
#define INTF_PANEL_FORMAT		0x090
#define INTF_PANEL_RGB888		0x213f
#define INTF_FRAME_LINE_COUNT_EN	0x0a8
#define INTF_FRAME_COUNT		0x0ac
#define INTF_INTR_STATUS		0x1c4
#define INTF_INTR_DONE			BIT(11)
#define INTF_INTR_CLEAR			0x1c8
#define INTF_MUX			0x25c
#define INTF_MUX_SEL			GENMASK(3, 0)
#define INTF_MUX_PP0			0
#define INTF_MUX_NONE			0xf
#define INTF_STATUS			0x26c
#define INTF_TIMING_ACTIVE		BIT(0)

#define DPU_FRAME_TIMEOUT_US		50000

static void dpu_setup_vbif(void __iomem *vbif)
{
	static const u8 rt_prio[] = { 3, 3, 4, 4, 5, 5, 6, 6 };
	unsigned int i;
	u32 prio;

	/* DMA0 is client XIN1. Leave the other clients' mappings intact. */
	clrsetbits_le32(vbif + VBIF_OUT_AXI_AMEMTYPE_CONF0, VBIF_XIN1,
			FIELD_PREP(VBIF_XIN1, 3));
	for (i = 0; i < ARRAY_SIZE(rt_prio); i++) {
		prio = FIELD_PREP(VBIF_XIN1, rt_prio[i]);
		clrsetbits_le32(vbif + VBIF_XINL_QOS_RP_REMAP(i), VBIF_XIN1, prio);
		clrsetbits_le32(vbif + VBIF_XINL_QOS_LVL_REMAP(i), VBIF_XIN1, prio);
	}
}

static void dpu_setup_dma(void __iomem *pipe, const struct dpu_cfg *cfg,
			  u32 fb, u32 width, u32 height)
{
	u32 size = height << 16 | width;

	writel(0, pipe + SSPP_MULTIRECT_OPMODE);
	writel(size, pipe + SSPP_SRC_SIZE);
	writel(0, pipe + SSPP_SRC_XY);
	writel(size, pipe + SSPP_OUT_SIZE);
	writel(0, pipe + SSPP_OUT_XY);
	writel(fb, pipe + SSPP_SRC0_ADDR);
	writel(width * 4, pipe + SSPP_SRC_YSTRIDE0);

	/* Linear XRGB8888, four bytes per pixel, alpha channel disabled. */
	writel(SSPP_FORMAT_UNPACK_TIGHT | FIELD_PREP(SSPP_FORMAT_UNPACK_COUNT, 3) |
	       FIELD_PREP(SSPP_FORMAT_BPP, 3) | SSPP_FORMAT_8BPC, pipe + SSPP_SRC_FORMAT);
	writel(SSPP_UNPACK_XRGB8888, pipe + SSPP_SRC_UNPACK_PATTERN);
	writel(size, pipe + SSPP_PIXEL_EXT_C0_REQ);
	writel(size, pipe + SSPP_PIXEL_EXT_C1C2_REQ);
	writel(size, pipe + SSPP_PIXEL_EXT_C3_REQ);
	writel(SSPP_PIXEL_EXT_OVERRIDE, pipe + SSPP_SRC_OP_MODE);

	writel(cfg->danger_lut, pipe + SSPP_DANGER_LUT);
	writel(cfg->safe_lut, pipe + SSPP_SAFE_LUT);
	writel(lower_32_bits(cfg->creq_lut), pipe + SSPP_CREQ_LUT_0);
	writel(upper_32_bits(cfg->creq_lut), pipe + SSPP_CREQ_LUT_1);
	writel(SSPP_DANGER_SAFE_EN, pipe + SSPP_QOS_CTRL);
	writel(SSPP_CDP_ENABLE | SSPP_CDP_PRELOAD_64, pipe + SSPP_CDP_CTRL);
}

static void dpu_setup_lm(void __iomem *lm, u32 width, u32 height)
{
	/* One opaque foreground layer over the border color. */
	writel(height << 16 | width, lm + LM_OUT_SIZE);
	writel(FIELD_PREP(LM_FG_CONST_ALPHA, 0xff), lm + LM_BLEND0_CONST_ALPHA);
	writel(LM_BG_ALPHA_BG_CONST, lm + LM_BLEND0_OP);
	writel(LM_BLEND0_ALPHA_OUT, lm + LM_OP_MODE);
}

static void dpu_setup_intf(void __iomem *intf, const struct dpu_timing *t)
{
	u32 active = INTF_ACTIVE_H_EN | INTF_ACTIVE_V_EN;
	u32 config = INTF_DATA_HCTL_EN;

	writel(t->hsync_ctl, intf + INTF_HSYNC_CTL);
	writel(t->vsync_period, intf + INTF_VSYNC_PERIOD_F0);
	writel(t->vsync_pulse, intf + INTF_VSYNC_PULSE_WIDTH_F0);
	writel(t->hctl, intf + INTF_DISPLAY_HCTL);
	writel(t->vstart, intf + INTF_DISPLAY_V_START_F0);
	writel(t->vend, intf + INTF_DISPLAY_V_END_F0);
	if (t->wide) {
		writel(t->hctl, intf + INTF_ACTIVE_HCTL);
		writel(t->vstart, intf + INTF_ACTIVE_V_START_F0);
		writel(t->active_vend, intf + INTF_ACTIVE_V_END_F0);
		config |= INTF_DATABUS_WIDEN;
	}

	writel(t->polarity, intf + INTF_POLARITY_CTL);
	clrsetbits_le32(intf + INTF_CONFIG, active, t->wide ? active : 0);
	writel(config, intf + INTF_CONFIG2);
	writel(t->hctl, intf + INTF_DISPLAY_DATA_HCTL);
	writel(0, intf + INTF_ACTIVE_DATA_HCTL);
	writel(INTF_PANEL_RGB888, intf + INTF_PANEL_FORMAT);
	writel(3, intf + INTF_FRAME_LINE_COUNT_EN);
	clrsetbits_le32(intf + INTF_MUX, INTF_MUX_SEL, INTF_MUX_PP0);
}

static void dpu_flush(void __iomem *ctl, unsigned int intf)
{
	writel(CTL_GROUP_DISABLED, ctl + CTL_TOP);
	writel(CTL_LAYER_BORDER_OUT | FIELD_PREP(CTL_LAYER_DMA0, CTL_STAGE_BLEND0),
	       ctl + CTL_LAYER0);
	writel(CTL_FETCH_DMA0, ctl + CTL_FETCH_PIPE_ACTIVE);
	writel(BIT(intf), ctl + CTL_INTF_ACTIVE);
	writel(BIT(intf), ctl + CTL_INTF_FLUSH);
	writel(CTL_FLUSH_MASK, ctl + CTL_FLUSH);
}

static int dpu_wait_scanout(const struct qcom_dpu *dpu)
{
	const struct dpu_cfg *cfg = dpu->cfg;
	void __iomem *mdp = dpu->mdp;
	void __iomem *intf = mdp + dpu->intf->base;
	u32 done = cfg->pp_done_irq | dpu->intf->vsync_irq;
	u32 frame = readl(intf + INTF_FRAME_COUNT);
	u32 val;
	int ret;

	/* The first VSYNC latches the flush. */
	ret = readl_poll_sleep_timeout(intf + INTF_FRAME_COUNT, val, val != frame,
				       100, DPU_FRAME_TIMEOUT_US);
	if (ret)
		return ret;

	/* The timing engine can keep counting while the pixel path is stalled. */
	writel(done | dpu->intf->underrun_irq, mdp + MDP_INTR_CLEAR);
	ret = readl_poll_sleep_timeout(mdp + MDP_INTR_STATUS, val,
				       (val & done) == done || (val & dpu->intf->underrun_irq),
				       100, DPU_FRAME_TIMEOUT_US);
	if (ret)
		return ret;
	if ((val & dpu->intf->underrun_irq) ||
	    (readl(mdp + cfg->ctl0 + CTL_FLUSH) & CTL_FLUSH_MASK))
		return -EIO;

	return 0;
}

int qcom_dpu_disable(struct qcom_dpu *dpu)
{
	const struct dpu_cfg *cfg = dpu->cfg;
	void __iomem *mdp = dpu->mdp;
	void __iomem *intf = mdp + dpu->intf->base;
	void __iomem *ctl = mdp + cfg->ctl0;
	bool active;
	u32 val;
	int ret;

	/* Leave the link clocked until the timing engine drains the last frame. */
	active = readl(intf + INTF_STATUS) & INTF_TIMING_ACTIVE;
	writel(INTF_INTR_DONE, intf + INTF_INTR_CLEAR);
	writel(0, intf + INTF_TIMING_ENGINE_EN);
	ret = readl_poll_sleep_timeout(intf + INTF_STATUS, val,
				       !(val & INTF_TIMING_ACTIVE) &&
				       (!active ||
					(readl(intf + INTF_INTR_STATUS) & INTF_INTR_DONE)),
				       100, DPU_FRAME_TIMEOUT_US);
	if (ret)
		return ret;

	writel(INTF_INTR_DONE, intf + INTF_INTR_CLEAR);
	clrsetbits_le32(intf + INTF_MUX, INTF_MUX_SEL, INTF_MUX_NONE);
	writel(0, ctl + CTL_INTF_ACTIVE);
	writel(0, ctl + CTL_FETCH_PIPE_ACTIVE);
	writel(0, ctl + CTL_LAYER0);
	writel(cfg->pp_done_irq | dpu->intf->vsync_irq | dpu->intf->underrun_irq,
	       mdp + MDP_INTR_CLEAR);

	return 0;
}

int qcom_dpu_enable(struct qcom_dpu *dpu, phys_addr_t fb,
		    const struct display_timing *timing, const struct dpu_timing *regs)
{
	const struct dpu_cfg *cfg = dpu->cfg;
	void __iomem *mdp = dpu->mdp;
	void __iomem *intf = mdp + dpu->intf->base;
	u32 width = timing->hactive.typ, height = timing->vactive.typ;
	int ret;

	/* The last byte read by the source pipe must fit in 32 bits. */
	if (!IS_ALIGNED(fb, 4) || fb > U32_MAX - (width * height * 4 - 1))
		return -ERANGE;

	dpu_setup_vbif(dpu->vbif);
	dpu_setup_dma(mdp + cfg->dma0, cfg, fb, width, height);
	dpu_setup_lm(mdp + cfg->lm0, width, height);
	dpu_setup_intf(intf, regs);
	dpu_flush(mdp + cfg->ctl0, dpu->intf->id);
	writel(1, intf + INTF_TIMING_ENGINE_EN);

	ret = dpu_wait_scanout(dpu);
	if (ret)
		log_debug("INTF%u: frame %u, intr %#x, flush %#x\n", dpu->intf->id,
			  readl(intf + INTF_FRAME_COUNT), readl(mdp + MDP_INTR_STATUS),
			  readl(mdp + cfg->ctl0 + CTL_FLUSH));

	return ret;
}
