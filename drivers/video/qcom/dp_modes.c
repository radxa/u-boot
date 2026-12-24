// SPDX-License-Identifier: GPL-2.0-only
/* Select a boot mode supported by the sink and the uncompressed RGB path. */

#include <edid.h>

#include "dp.h"

enum dp_mode {
	DP_480P,
	DP_720P,
	DP_1080P,
};

/* CTA-861 timings at 60 Hz in order of increasing preference. */
static const struct display_timing dp_modes[] = {
	[DP_480P] = {
		.pixelclock.typ = 25200000,
		.hactive.typ = 640,
		.hfront_porch.typ = 16,
		.hsync_len.typ = 96,
		.hback_porch.typ = 48,
		.vactive.typ = 480,
		.vfront_porch.typ = 10,
		.vsync_len.typ = 2,
		.vback_porch.typ = 33,
		.flags = DISPLAY_FLAGS_HSYNC_LOW | DISPLAY_FLAGS_VSYNC_LOW,
	},
	[DP_720P] = {
		.pixelclock.typ = 74250000,
		.hactive.typ = 1280,
		.hfront_porch.typ = 110,
		.hsync_len.typ = 40,
		.hback_porch.typ = 220,
		.vactive.typ = 720,
		.vfront_porch.typ = 5,
		.vsync_len.typ = 5,
		.vback_porch.typ = 20,
		.flags = DISPLAY_FLAGS_HSYNC_HIGH | DISPLAY_FLAGS_VSYNC_HIGH,
	},
	[DP_1080P] = {
		.pixelclock.typ = 148500000,
		.hactive.typ = 1920,
		.hfront_porch.typ = 88,
		.hsync_len.typ = 44,
		.hback_porch.typ = 148,
		.vactive.typ = 1080,
		.vfront_porch.typ = 4,
		.vsync_len.typ = 5,
		.vback_porch.typ = 36,
		.flags = DISPLAY_FLAGS_HSYNC_HIGH | DISPLAY_FLAGS_VSYNC_HIGH,
	},
};

static u32 dp_frame_pixels(const struct display_timing *t)
{
	u32 htotal = t->hactive.typ + t->hfront_porch.typ + t->hsync_len.typ + t->hback_porch.typ;
	u32 vtotal = t->vactive.typ + t->vfront_porch.typ + t->vsync_len.typ + t->vback_porch.typ;

	return htotal * vtotal;
}

/* Prefer the largest area, then the highest refresh up to 60 Hz. */
static void dp_consider_mode(struct display_timing *best, const struct display_timing *t,
			     const struct qcom_video_limits *limits)
{
	u32 width = t->hactive.typ, height = t->vactive.typ;
	u32 pixel = t->pixelclock.typ;
	u32 htotal, area, best_area;

	if (!width || !height || width > limits->max_width || pixel >= limits->max_pixel_hz ||
	    (t->flags & DISPLAY_FLAGS_INTERLACED))
		return;

	/* Reject invalid blanking and timings that cannot use two pixels per clock. */
	if (!t->hsync_len.typ || !t->vsync_len.typ ||
	    !t->hback_porch.typ || t->hback_porch.typ > 4095 ||
	    !t->vback_porch.typ || t->vback_porch.typ > 4095 ||
	    ((width | t->hsync_len.typ | (t->hfront_porch.typ + t->hback_porch.typ)) & 1))
		return;

	htotal = width + t->hfront_porch.typ + t->hsync_len.typ + t->hback_porch.typ;

	/* Limit refresh to 60 Hz and keep active scanout within the MDP clock. */
	if (pixel > 60ULL * dp_frame_pixels(t) ||
	    (u64)pixel * width > (u64)limits->max_active_rate * htotal)
		return;

	area = width * height;
	best_area = best->hactive.typ * best->vactive.typ;
	if (limits->max_pixels && area > limits->max_pixels)
		return;

	if (area > best_area ||
	    (area == best_area && (u64)pixel * dp_frame_pixels(best) >
	     (u64)best->pixelclock.typ * dp_frame_pixels(t)))
		*best = *t;
}

static void dp_dtd_modes(const u8 *data, size_t size, const struct qcom_video_limits *limits,
			 struct display_timing *best)
{
	const struct edid_detailed_timing *dtd = (const void *)data;

	while (size >= sizeof(*dtd)) {
		struct display_timing t = {};

		if (EDID_DETAILED_TIMING_PIXEL_CLOCK(*dtd) &&
		    !EDID_DETAILED_TIMING_FLAG_STEREO(*dtd) &&
		    EDID_DETAILED_TIMING_FLAG_DIGITAL_COMPOSITE(*dtd) == 3 &&
		    !dtd->hborder && !dtd->vborder) {
			edid_decode_timing(dtd, &t);
			dp_consider_mode(best, &t, limits);
		}
		dtd++;
		size -= sizeof(*dtd);
	}
}

/* CTA-861 UHD modes share vertical timing and sync widths. */
static void dp_uhd_mode(u8 vic, const struct qcom_video_limits *limits,
			struct display_timing *best)
{
	static const u16 totals[] = { 5500, 5280, 4400, 5280, 4400 };
	struct display_timing t = {
		.hsync_len.typ = 88,
		.vactive.typ = 2160,
		.vfront_porch.typ = 8,
		.vsync_len.typ = 10,
		.vback_porch.typ = 72,
		.flags = DISPLAY_FLAGS_HSYNC_HIGH | DISPLAY_FLAGS_VSYNC_HIGH,
	};
	unsigned int index = (vic - 93) % ARRAY_SIZE(totals);
	bool cinema = vic >= 98 && vic <= 102;

	/* VICs 103-107 differ from 93-97 only in picture aspect ratio. */
	t.hactive.typ = cinema ? 4096 : 3840;
	t.hback_porch.typ = cinema && index ? 128 : 296;
	t.hfront_porch.typ = totals[index] - t.hactive.typ - t.hsync_len.typ - t.hback_porch.typ;
	t.pixelclock.typ = index < 3 ? 297000000 : 594000000;
	dp_consider_mode(best, &t, limits);
}

static void dp_cta_modes(u8 *block, const struct qcom_video_limits *limits,
			 struct display_timing *timing)
{
	const struct edid_cea861_info *cta = (const void *)block;
	struct display_timing best = *timing;
	int end = cta->dtd_offset;
	int data_len = end - 4;
	int pos, len, i;

	if (cta->extension_tag != EDID_CEA861_EXTENSION_TAG ||
	    end < 4 || end >= EDID_SIZE || edid_check_checksum(block))
		return;

	/* Byte 127 is the checksum and cannot be part of a descriptor. */
	dp_dtd_modes(block + end, EDID_SIZE - 1 - end, limits, &best);
	if (cta->revision < 3)
		data_len = 0;

	/* Only a Video Data Block advertises RGB-capable short descriptors. */
	for (pos = 0; pos < data_len; pos += len + 1) {
		len = EDID_CEA861_DB_LEN(*cta, pos);
		if (pos + 1 + len > data_len)
			return;
		if (EDID_CEA861_DB_TYPE(*cta, pos) != EDID_CEA861_DB_VIDEO)
			continue;

		for (i = 1; i <= len; i++) {
			u8 vic = cta->data[pos + i];

			/* Bit 7 is the native flag only for VICs 1 to 64. */
			if (vic >= 129 && vic <= 192)
				vic &= 0x7f;

			switch (vic) {
			case 93 ... 107:
				dp_uhd_mode(vic, limits, &best);
				break;
			case 16:
				dp_consider_mode(&best, &dp_modes[DP_1080P], limits);
				break;
			case 4:
				dp_consider_mode(&best, &dp_modes[DP_720P], limits);
				break;
			}
		}
	}

	*timing = best;
}

void qcom_dp_choose_mode(u8 *edid, int size, const struct qcom_video_limits *limits,
			 struct display_timing *timing)
{
	struct edid1_info *base = (void *)edid;

	*timing = (struct display_timing){};
	if (size < EDID_SIZE || edid_check_info(base) || base->version != 1 ||
	    edid_check_checksum(edid)) {
		*timing = dp_modes[DP_480P];
		return;
	}

	dp_dtd_modes(base->monitor_details.timing, sizeof(base->monitor_details.timing),
		     limits, timing);
	if (size >= EDID_EXT_SIZE && base->extension_flag)
		dp_cta_modes(edid + EDID_SIZE, limits, timing);
	if (!timing->pixelclock.typ)
		*timing = dp_modes[DP_480P];
}

/*
 * Alternate adjacent valid boundaries to carry RGB888. Prefer the shortest
 * exact cycle. For arbitrary EDID clocks, minimize excess capacity per
 * symbol without ever rounding down the required payload.
 */
int qcom_dp_calc_tu(u32 pixel_hz, u8 lanes, u8 bw, struct qcom_dp_tu *tu)
{
	u32 pixel = pixel_hz / 1000;
	u32 link = bw * (DP_BW_UNIT_HZ / 1000);
	u32 capacity = lanes * link;
	u32 count, size, best_error = 1, best_period = 0;

	if (!pixel || pixel * 3 >= capacity)
		return -EINVAL;

	for (count = 1; count <= 30; count++) {
		for (size = 32; size <= 64; size++) {
			u32 symbols = size * pixel * 3;
			u32 rem = (symbols % capacity) * count;
			u32 upper = DIV_ROUND_UP(rem, capacity);
			u32 lower = count - upper;
			u32 error = upper * capacity - rem;
			u32 period = size * count;

			if (upper > 15 || lower > 15 ||
			    (u64)error * best_period >= (u64)best_error * period)
				continue;

			best_error = error;
			best_period = period;
			tu->size = size;
			tu->valid = DIV_ROUND_UP(symbols, capacity);
			tu->upper_count = lower ? upper : 0;
			tu->lower_count = upper ? lower : 0;
			/* Cover stuffing and four pixels of FIFO headroom. */
			tu->delay = size - symbols / capacity + DIV_ROUND_UP(4 * link, pixel);
			if (!error)
				return 0;
		}
	}

	return best_period ? 0 : -ERANGE;
}
