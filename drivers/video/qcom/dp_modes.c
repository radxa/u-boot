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

static bool dp_dtd_matches(const struct edid_detailed_timing *dtd,
			   const struct display_timing *t)
{
	u32 clock = EDID_DETAILED_TIMING_PIXEL_CLOCK(*dtd);
	u32 nominal = t->pixelclock.typ;
	u32 hblank = t->hfront_porch.typ + t->hsync_len.typ + t->hback_porch.typ;
	u32 vblank = t->vfront_porch.typ + t->vsync_len.typ + t->vback_porch.typ;

	/* Also accept 59.94 Hz, allowing for the 10 kHz granularity of DTDs. */
	if (clock > nominal || clock < nominal - nominal / 1000 - 10000)
		return false;

	return !EDID_DETAILED_TIMING_FLAG_INTERLACED(*dtd) &&
	       !EDID_DETAILED_TIMING_FLAG_STEREO(*dtd) &&
	       EDID_DETAILED_TIMING_HORIZONTAL_ACTIVE(*dtd) == t->hactive.typ &&
	       EDID_DETAILED_TIMING_VERTICAL_ACTIVE(*dtd) == t->vactive.typ &&
	       EDID_DETAILED_TIMING_HORIZONTAL_BLANKING(*dtd) == hblank &&
	       EDID_DETAILED_TIMING_VERTICAL_BLANKING(*dtd) == vblank &&
	       EDID_DETAILED_TIMING_HSYNC_OFFSET(*dtd) == t->hfront_porch.typ &&
	       EDID_DETAILED_TIMING_VSYNC_OFFSET(*dtd) == t->vfront_porch.typ &&
	       EDID_DETAILED_TIMING_HSYNC_PULSE_WIDTH(*dtd) == t->hsync_len.typ &&
	       EDID_DETAILED_TIMING_VSYNC_PULSE_WIDTH(*dtd) == t->vsync_len.typ;
}

static enum dp_mode dp_dtd_mode(const u8 *data, size_t size)
{
	const struct edid_detailed_timing *dtd = (const void *)data;
	enum dp_mode best = DP_480P;

	while (size >= sizeof(*dtd)) {
		if (dp_dtd_matches(dtd, &dp_modes[DP_1080P]))
			return DP_1080P;
		if (dp_dtd_matches(dtd, &dp_modes[DP_720P]))
			best = DP_720P;
		dtd++;
		size -= sizeof(*dtd);
	}

	return best;
}

static enum dp_mode dp_cta_mode(u8 *block)
{
	const struct edid_cea861_info *cta = (const void *)block;
	enum dp_mode best;
	int end = cta->dtd_offset;
	int data_len = end - 4;
	int pos, len, i;

	if (cta->extension_tag != EDID_CEA861_EXTENSION_TAG ||
	    end < 4 || end >= EDID_SIZE || edid_check_checksum(block))
		return DP_480P;

	/* Byte 127 is the checksum and cannot be part of a descriptor. */
	best = dp_dtd_mode(block + end, EDID_SIZE - 1 - end);
	if (cta->revision < 3)
		return best;

	/* Only a Video Data Block advertises RGB-capable short descriptors. */
	for (pos = 0; pos < data_len; pos += len + 1) {
		len = EDID_CEA861_DB_LEN(*cta, pos);
		if (pos + 1 + len > data_len)
			return DP_480P;
		if (EDID_CEA861_DB_TYPE(*cta, pos) != EDID_CEA861_DB_VIDEO)
			continue;

		for (i = 1; i <= len; i++) {
			/* Bit 7 is the native flag for VICs 1 to 64. */
			switch (cta->data[pos + i] & 0x7f) {
			case 16:
				best = DP_1080P;
				break;
			case 4:
				if (best < DP_720P)
					best = DP_720P;
				break;
			}
		}
	}

	return best;
}

void qcom_dp_choose_mode(u8 *edid, int size, struct display_timing *timing)
{
	struct edid1_info *base = (void *)edid;
	enum dp_mode best = DP_480P;

	/* Keep the VGA fallback even when the sink does not return EDID. */
	if (size >= EDID_SIZE && !edid_check_info(base) && base->version == 1 &&
	    !edid_check_checksum(edid)) {
		best = dp_dtd_mode(base->monitor_details.timing,
				   sizeof(base->monitor_details.timing));
		if (size >= EDID_EXT_SIZE && base->extension_flag)
			best = max(best, dp_cta_mode(edid + EDID_SIZE));
	}

	*timing = dp_modes[best];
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
