// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm PM8350C LPG, direct PWM mode.
 * Based on Linux drivers/leds/rgb/leds-qcom-lpg.c.
 */

#include <div64.h>
#include <dm.h>
#include <pwm.h>
#include <power/pmic.h>

#define LPG_BASE(ch)			(0xe800 + 0x100 * (ch))
#define LPG_CHANNELS			4
#define LPG_SUBTYPE			0x05
#define LPG_SUBTYPE_FULL		0x02
#define LPG_SUBTYPE_PWM			0x0b
#define LPG_SUBTYPE_HI_RES		0x0c
#define LPG_SUBTYPE_LITE		0x11
#define LPG_SIZE_CLK			0x41
#define LPG_PREDIV_CLK			0x42
#define LPG_PWM_VALUE_LSB		0x44
#define LPG_PWM_VALUE_MSB		0x45
#define LPG_ENABLE_CONTROL		0x46
#define LPG_OUTPUT_ENABLE		BIT(7)
#define LPG_BUFFER_TRISTATE		BIT(5)
#define LPG_SOURCE_PWM			BIT(2)
#define LPG_SYNC			0x47
#define LPG_CLK_19P2MHZ			3
#define LPG_CLK_76P8MHZ			4

struct lpg_config {
	u8 size_clk;
	u8 prediv;
	u16 value;
};

/* Prefer the longest representable period no greater than the request. */
static int lpg_choose_period(int subtype, uint period, uint duty, struct lpg_config *cfg)
{
	static const u8 divisors[] = { 1, 3, 5, 6 };
	bool hi_res = subtype == LPG_SUBTYPE_HI_RES;
	u32 rate = hi_res ? 76800000 : 19200000;
	u32 best = 0;
	int min_bits = hi_res ? 8 : 9;
	int max_bits = hi_res ? 15 : 9;
	int div, exp, size;

	for (size = max_bits; size >= min_bits; size--) {
		u32 max_value = BIT(size) - 1;

		for (div = 0; div < ARRAY_SIZE(divisors); div++) {
			for (exp = 0; exp <= 7; exp++) {
				u64 scale = 1000000000ULL * (divisors[div] << exp);
				u64 ns = DIV_ROUND_UP_ULL(scale * max_value, rate);

				if (ns > period)
					break;
				if (ns <= best)
					continue;
				best = ns;
				cfg->prediv = div << 5 | exp;
				cfg->value = DIV_ROUND_CLOSEST_ULL((u64)duty * max_value, period);
				if (hi_res)
					cfg->size_clk = (size - 8) << 4 | LPG_CLK_76P8MHZ;
				else if (subtype == LPG_SUBTYPE_FULL)
					cfg->size_clk = GENMASK(5, 4) | LPG_CLK_19P2MHZ;
				else
					cfg->size_clk = LPG_CLK_19P2MHZ |
						(subtype == LPG_SUBTYPE_PWM ? BIT(2) : BIT(4));
			}
		}
	}

	return best ? 0 : -ERANGE;
}

static int lpg_write_value(struct udevice *pmic, uint base, u16 value)
{
	int ret;

	ret = pmic_reg_write(pmic, base + LPG_PWM_VALUE_LSB, value & 0xff);
	if (ret)
		return ret;
	ret = pmic_reg_write(pmic, base + LPG_PWM_VALUE_MSB, value >> 8);
	if (ret)
		return ret;

	return pmic_reg_write(pmic, base + LPG_SYNC, BIT(0));
}

static int lpg_set_config(struct udevice *dev, uint channel, uint period_ns, uint duty_ns)
{
	struct udevice *pmic = dev_get_parent(dev);
	struct lpg_config *cfg = dev_get_priv(dev);
	uint base = LPG_BASE(channel);
	int subtype, ret;

	if (channel >= LPG_CHANNELS || !period_ns || duty_ns > period_ns)
		return -EINVAL;

	subtype = pmic_reg_read(pmic, base + LPG_SUBTYPE);
	if (subtype < 0)
		return subtype;
	if (subtype != LPG_SUBTYPE_PWM && subtype != LPG_SUBTYPE_HI_RES &&
	    subtype != LPG_SUBTYPE_LITE && subtype != LPG_SUBTYPE_FULL)
		return -EOPNOTSUPP;

	cfg += channel;
	ret = lpg_choose_period(subtype, period_ns, duty_ns, cfg);
	if (ret)
		return ret;
	ret = pmic_reg_write(pmic, base + LPG_SIZE_CLK, cfg->size_clk);
	if (ret)
		return ret;
	ret = pmic_reg_write(pmic, base + LPG_PREDIV_CLK, cfg->prediv);
	if (ret)
		return ret;

	return lpg_write_value(pmic, base, cfg->value);
}

static int lpg_set_enable(struct udevice *dev, uint channel, bool enable)
{
	struct udevice *pmic = dev_get_parent(dev);
	struct lpg_config *cfg = dev_get_priv(dev);
	uint base = LPG_BASE(channel);
	u8 ctrl = LPG_BUFFER_TRISTATE | LPG_SOURCE_PWM;
	int ret;

	if (channel >= LPG_CHANNELS || (enable && !cfg[channel].size_clk))
		return -EINVAL;
	if (enable)
		ctrl |= LPG_OUTPUT_ENABLE;

	ret = pmic_reg_write(pmic, base + LPG_ENABLE_CONTROL, ctrl);
	if (ret || !enable)
		return ret;

	/* The PWM latch must be written again after enabling the output. */
	return lpg_write_value(pmic, base, cfg[channel].value);
}

static const struct pwm_ops lpg_ops = {
	.set_config = lpg_set_config,
	.set_enable = lpg_set_enable,
};

static const struct udevice_id lpg_ids[] = {
	{ .compatible = "qcom,pm8350c-pwm" },
	{ }
};

U_BOOT_DRIVER(qcom_lpg) = {
	.name = "qcom_lpg",
	.id = UCLASS_PWM,
	.of_match = lpg_ids,
	.ops = &lpg_ops,
	.priv_auto = LPG_CHANNELS * sizeof(struct lpg_config),
};
