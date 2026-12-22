// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm DisplayPort boot mode selection */

#include <edid.h>
#include <tables_csum.h>
#include <dm/test.h>
#include <test/ut.h>

#include "../../drivers/video/qcom/dp.h"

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
	qcom_dp_choose_mode(edid, sizeof(edid), &t);
	ut_asserteq(1920, t.hactive.typ);
	ut_asserteq(1080, t.vactive.typ);
	ut_asserteq(148500000, t.pixelclock.typ);

	/* An incomplete or corrupt extension leaves the base DTD usable. */
	qcom_dp_choose_mode(edid, sizeof(edid) - 1, &t);
	ut_asserteq(1280, t.hactive.typ);
	ut_asserteq(720, t.vactive.typ);
	ut_asserteq(74250000, t.pixelclock.typ);
	cta[EDID_SIZE - 1]++;
	qcom_dp_choose_mode(edid, sizeof(edid), &t);
	ut_asserteq(720, t.vactive.typ);

	/* Never follow a video block that crosses the DTD offset. */
	cta[2] = 6;
	update_checksum(cta);
	qcom_dp_choose_mode(edid, sizeof(edid), &t);
	ut_asserteq(720, t.vactive.typ);

	/* Interlaced timings, invalid checksums and failed reads give VGA. */
	edid[54 + 17] |= BIT(7);
	update_checksum(edid);
	qcom_dp_choose_mode(edid, EDID_SIZE, &t);
	ut_asserteq(480, t.vactive.typ);
	edid[54 + 17] &= ~BIT(7);
	qcom_dp_choose_mode(edid, EDID_SIZE, &t);
	ut_asserteq(480, t.vactive.typ);
	qcom_dp_choose_mode(NULL, -EIO, &t);
	ut_asserteq(640, t.hactive.typ);
	ut_asserteq(480, t.vactive.typ);
	ut_asserteq(25200000, t.pixelclock.typ);

	return 0;
}

DM_TEST(dm_test_qcom_dp_modes, 0);
