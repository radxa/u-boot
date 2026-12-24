// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm DisplayPort boot mode selection */

#include <edid.h>
#include <tables_csum.h>
#include <dm/test.h>
#include <test/ut.h>

#include "../../drivers/video/qcom/dp.h"

static void choose_mode(u8 *edid, int size, u32 limit, struct display_timing *t)
{
	const struct qcom_video_limits limits = { 2400, 190476100, limit };

	qcom_dp_choose_mode(edid, size, &limits, t);
}

static void update_checksum(u8 *block)
{
	block[EDID_SIZE - 1] = table_compute_checksum(block, EDID_SIZE - 1);
}

static int dm_test_qcom_dp_modes(struct unit_test_state *uts)
{
	u8 edid[EDID_EXT_SIZE] = {
		0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00,
		[18] = 1, 4, 0x80,
		/* 1280x720p at 59.94 Hz in the base block */
		[54] = 0xfa, 0x1c, 0x00, 0x72, 0x51, 0xd0, 0x1e, 0x20,
		0x6e, 0x28, 0x55, 0, 0, 0, 0, 0, 0, 0x1e,
		[126] = 1,
		/* CTA video block with native VIC 16 followed by VIC 4 */
		[EDID_SIZE] = EDID_CEA861_EXTENSION_TAG, 3, 7, 0,
		(EDID_CEA861_DB_VIDEO << 5) | 2, 0x80 | 16, 4,
	};
	u8 *cta = edid + EDID_SIZE;
	struct display_timing t;

	update_checksum(edid);
	update_checksum(cta);
	choose_mode(edid, sizeof(edid), 270000000, &t);
	ut_asserteq(1920, t.hactive.typ);
	ut_asserteq(1080, t.vactive.typ);
	ut_asserteq(148500000, t.pixelclock.typ);

	/* Two lanes at RBR cannot carry the preferred 1080p mode. */
	choose_mode(edid, sizeof(edid), 108000000, &t);
	ut_asserteq(720, t.vactive.typ);
	choose_mode(edid, sizeof(edid), 54000000, &t);
	ut_asserteq(480, t.vactive.typ);

	/* An incomplete or corrupt extension leaves the base DTD usable. */
	choose_mode(edid, sizeof(edid) - 1, 270000000, &t);
	ut_asserteq(1280, t.hactive.typ);
	ut_asserteq(720, t.vactive.typ);
	ut_asserteq(74180000, t.pixelclock.typ);
	cta[EDID_SIZE - 1]++;
	choose_mode(edid, sizeof(edid), 270000000, &t);
	ut_asserteq(720, t.vactive.typ);

	/* Never follow a video block that crosses the DTD offset. */
	cta[2] = 6;
	update_checksum(cta);
	choose_mode(edid, sizeof(edid), 270000000, &t);
	ut_asserteq(720, t.vactive.typ);

	/* Interlaced timings, invalid checksums and failed reads give VGA. */
	edid[54 + 17] |= BIT(7);
	update_checksum(edid);
	choose_mode(edid, EDID_SIZE, 270000000, &t);
	ut_asserteq(480, t.vactive.typ);
	edid[54 + 17] &= ~BIT(7);
	choose_mode(edid, EDID_SIZE, 270000000, &t);
	ut_asserteq(480, t.vactive.typ);
	choose_mode(NULL, -EIO, 270000000, &t);
	ut_asserteq(640, t.hactive.typ);
	ut_asserteq(480, t.vactive.typ);
	ut_asserteq(25200000, t.pixelclock.typ);

	return 0;
}

DM_TEST(dm_test_qcom_dp_modes, 0);

static int dm_test_qcom_dp_tu(struct unit_test_state *uts)
{
	static const u32 clocks[] = { 25200000, 74250000, 148500000 };
	static const u8 rates[] = { 6, 10, 20, 30 };
	struct qcom_dp_tu tu;
	int i, j, lanes;

	for (lanes = 1; lanes <= 4; lanes *= 2) {
		for (i = 0; i < ARRAY_SIZE(rates); i++) {
			u32 capacity = lanes * rates[i] * 27000;

			for (j = 0; j < ARRAY_SIZE(clocks); j++) {
				u32 pixel = clocks[j] / 1000;
				u32 count, symbols;
				int ret;

				ret = qcom_dp_calc_tu(clocks[j], lanes, rates[i], &tu);
				if (pixel * 3 >= capacity) {
					ut_asserteq(-EINVAL, ret);
					continue;
				}
				ut_assertok(ret);
				ut_assert(tu.size >= 32 && tu.size <= 64);
				ut_assert(tu.upper_count <= 15 && tu.lower_count <= 15);
				count = tu.upper_count + tu.lower_count;
				if (!count)
					count = 1;
				symbols = tu.valid * count - tu.lower_count;
				ut_asserteq(tu.size * pixel * 3 * count, symbols * capacity);
			}
		}
	}

	return 0;
}

DM_TEST(dm_test_qcom_dp_tu, 0);

static int dm_test_qcom_dp_reduced_blanking(struct unit_test_state *uts)
{
	u8 edid[EDID_SIZE] = {
		0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00,
		[18] = 1, 4, 0x80,
		/* 1920x1080, 2080x1111 total, +HSync -VSync */
		[54] = 0x28, 0x36, 0x80, 0xa0, 0x70, 0x38, 0x1f, 0x40,
		0x30, 0x20, 0x35, 0, 0, 0, 0, 0, 0, 0x1a,
	};
	struct display_timing t;
	struct qcom_dp_tu tu;
	u32 count, actual, target;

	update_checksum(edid);
	choose_mode(edid, sizeof(edid), 360000000, &t);
	ut_asserteq(1920, t.hactive.typ);
	ut_asserteq(1080, t.vactive.typ);
	ut_asserteq(138640000, t.pixelclock.typ);
	ut_asserteq(80, t.hback_porch.typ);
	ut_asserteq(23, t.vback_porch.typ);
	ut_asserteq(DISPLAY_FLAGS_HSYNC_HIGH | DISPLAY_FLAGS_VSYNC_LOW, t.flags);

	ut_assertok(qcom_dp_calc_tu(t.pixelclock.typ, 2, 20, &tu));
	count = tu.upper_count + tu.lower_count;
	ut_assert(count > 0);
	actual = (tu.valid * count - tu.lower_count) * 1080000;
	target = tu.size * count * 3 * 138640;
	ut_assert(actual >= target && actual - target < target / 10000);

	/* A sync pulse longer than blanking must not wrap the back porch. */
	edid[63] = 120;
	update_checksum(edid);
	choose_mode(edid, sizeof(edid), 360000000, &t);
	ut_asserteq(640, t.hactive.typ);

	return 0;
}

DM_TEST(dm_test_qcom_dp_reduced_blanking, 0);

static int dm_test_qcom_dp_limits(struct unit_test_state *uts)
{
	/* 1920x1200 reduced blanking, 2080 x 1235 total. */
	u8 edid[EDID_SIZE] = {
		0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00,
		[18] = 1, 4, 0x80,
		[54] = 0x28, 0x3c, 0x80, 0xa0, 0x70, 0xb0, 0x23, 0x40,
		0x30, 0x20, 0x36, 0, 0, 0, 0, 0, 0, 0x1a,
	};
	struct qcom_video_limits limits = { 2400, 190476100, 360000000 };
	struct display_timing t;

	update_checksum(edid);
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(1200, t.vactive.typ);
	limits.max_width = 1600;
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(480, t.vactive.typ);
	limits.max_width = 2400;
	limits.max_active_rate = 120000000;
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(480, t.vactive.typ);

	/* 160 MHz with the same totals exceeds 60 Hz. */
	edid[54] = 0x80;
	edid[55] = 0x3e;
	update_checksum(edid);
	choose_mode(edid, sizeof(edid), 360000000, &t);
	ut_asserteq(480, t.vactive.typ);

	return 0;
}

DM_TEST(dm_test_qcom_dp_limits, 0);

static int dm_test_qcom_dp_uhd(struct unit_test_state *uts)
{
	u8 edid[EDID_EXT_SIZE] = {
		0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00,
		[18] = 1, 4, 0x80, [126] = 1,
		[EDID_SIZE] = EDID_CEA861_EXTENSION_TAG, 3, 8, 0,
		(EDID_CEA861_DB_VIDEO << 5) | 3, 16, 95, 97,
	};
	struct qcom_video_limits limits = { 5120, 600000000, 1080000000 };
	struct display_timing t;

	update_checksum(edid);
	update_checksum(edid + EDID_SIZE);
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(3840, t.hactive.typ);
	ut_asserteq(2160, t.vactive.typ);
	ut_asserteq(594000000, t.pixelclock.typ);

	/* If the top MDP OPP fails, keep 2160p at a lower refresh. */
	limits.max_active_rate = 518400000 - 1;
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(3840, t.hactive.typ);
	ut_asserteq(297000000, t.pixelclock.typ);
	limits.max_active_rate = 600000000;

	/* Two lanes at HBR2 can still carry 2160p30. */
	limits.max_pixel_hz = 360000000;
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(297000000, t.pixelclock.typ);
	limits.max_pixels = 3840 * 2160 - 1;
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(1920, t.hactive.typ);
	limits.max_pixels = 0;
	limits.max_pixel_hz = 1080000000;
	edid[EDID_SIZE + 7] = 102;
	update_checksum(edid + EDID_SIZE);
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(4096, t.hactive.typ);
	ut_asserteq(2160, t.vactive.typ);
	ut_asserteq(594000000, t.pixelclock.typ);
	ut_asserteq(88, t.hfront_porch.typ);
	ut_asserteq(128, t.hback_porch.typ);

	limits.max_width = 2400;
	qcom_dp_choose_mode(edid, sizeof(edid), &limits, &t);
	ut_asserteq(1920, t.hactive.typ);

	return 0;
}

DM_TEST(dm_test_qcom_dp_uhd, 0);
