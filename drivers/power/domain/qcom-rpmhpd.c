// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2018, The Linux Foundation. All rights reserved.
// Copyright (c) 2025 Qualcomm Innovation Center, Inc. All rights reserved.

#include <dm.h>
#include <dm/lists.h>
#include <power-domain.h>
#include <asm/io.h>
#include <linux/errno.h>

#include <power-domain-uclass.h>
#include <soc/qcom/cmd-db.h>
#include <soc/qcom/rpmh.h>
#include <soc/qcom/rpmhpd.h>
#include <dt-bindings/power/qcom-rpmpd.h>
#include <dm/device_compat.h>

#define RPMH_ARC_MAX_LEVELS	16

/**
 * struct rpmhpd - top level RPMh power domain resource data structure
 * @dev:                rpmh power domain controller device
 * @pd:                 generic_pm_domain corresponding to the power domain
 * @parent:             generic_pm_domain corresponding to the parent's power domain
 * @min_level:          minimum voltage level needed by boot-time consumers
 * @enable_corner:      lowest non-zero corner satisfying min_level
 * @level:              An array of level (vlvl) to corner (hlvl) mappings
 *                      derived from cmd-db
 * @level_count:        Number of levels supported by the power domain. max
 *                      being 16 (0 - 15)
 * @votes:              explicit OPP requests per corner
 * @keep_boot:          preserve the inherited vote on a shared rail
 * @boot_valid:         boot corner has been sampled
 * @boot_corner:        inherited request before the first OPP vote
 * @users:              number of consumers holding this domain on
 * @res_name:           Resource name used for cmd-db lookup
 * @addr:               Resource address as looped up using resource name from
 * @skip_retention_level: Indicate that retention level should not be used for the power domain
 */
struct rpmhpd {
	struct udevice	*dev;
	struct power_domain pd;
	struct power_domain *parent;
	unsigned int	min_level;
	unsigned int	enable_corner;
	u32		level[RPMH_ARC_MAX_LEVELS];
	size_t		level_count;
	unsigned int	votes[RPMH_ARC_MAX_LEVELS];
	bool		keep_boot;
	bool		boot_valid;
	unsigned int	boot_corner;
	unsigned int	users;
	const char	*res_name;
	u32		addr;
	bool		skip_retention_level;
};

struct rpmhpd_desc {
	struct rpmhpd **rpmhpds;
	size_t num_pds;
};

/* RPMH powerdomains */
static struct rpmhpd mmcx_ao;
static struct rpmhpd mmcx = {
	.res_name = "mmcx.lvl",
};

static struct rpmhpd mmcx_ao = {
	.res_name = "mmcx.lvl",
};

/* SA8775P RPMH power domains */
static struct rpmhpd *sa8775p_rpmhpds[] = {
	[SA8775P_MMCX] = &mmcx,
	[SA8775P_MMCX_AO] = &mmcx_ao,
};

static const struct rpmhpd_desc sa8775p_desc = {
	.rpmhpds = sa8775p_rpmhpds,
	.num_pds = ARRAY_SIZE(sa8775p_rpmhpds),
};

/* CX already powers other boot devices. Only explicit OPP votes may raise it. */
static struct rpmhpd sc7280_cx = {
	.res_name = "cx.lvl",
	.keep_boot = true,
};

static struct rpmhpd *sc7280_rpmhpds[] = {
	[SC7280_CX] = &sc7280_cx,
};

static const struct rpmhpd_desc sc7280_desc = {
	.rpmhpds = sc7280_rpmhpds,
	.num_pds = ARRAY_SIZE(sc7280_rpmhpds),
};

/* Baseline for DISPCC before the DP and MDP consumers request their OPPs. */
static struct rpmhpd sc8280xp_mmcx = {
	.res_name = "mmcx.lvl",
	.min_level = RPMH_REGULATOR_LEVEL_SVS,
};

static struct rpmhpd *sc8280xp_rpmhpds[] = {
	[SC8280XP_MMCX] = &sc8280xp_mmcx,
};

static const struct rpmhpd_desc sc8280xp_desc = {
	.rpmhpds = sc8280xp_rpmhpds,
	.num_pds = ARRAY_SIZE(sc8280xp_rpmhpds),
};

/* stub RPMH power domains mapped for unsupported platforms */
static struct rpmhpd *stub_rpmhpds[] = {};

static const struct rpmhpd_desc stub_desc = {
	.rpmhpds = stub_rpmhpds,
	.num_pds = ARRAY_SIZE(stub_rpmhpds),
};

static const struct udevice_id rpmhpd_match_table[] = {
	{ .compatible = "qcom,sa8775p-rpmhpd", .data = (ulong)&sa8775p_desc },
	{ .compatible = "qcom,qcs615-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,qcs8300-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,qdu1000-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sa8155p-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sa8540p-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sar2130p-rpmhpd", .data = (ulong)&stub_desc},
	{ .compatible = "qcom,sc7180-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sc7280-rpmhpd", .data = (ulong)&sc7280_desc },
	{ .compatible = "qcom,sc8180x-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sc8280xp-rpmhpd", .data = (ulong)&sc8280xp_desc },
	{ .compatible = "qcom,sdm670-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sdm845-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sdx55-rpmhpd", .data = (ulong)&stub_desc},
	{ .compatible = "qcom,sdx65-rpmhpd", .data = (ulong)&stub_desc},
	{ .compatible = "qcom,sdx75-rpmhpd", .data = (ulong)&stub_desc},
	{ .compatible = "qcom,sm4450-rpmhpd", .data = (ulong)&stub_desc},
	{ .compatible = "qcom,sm6350-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sm7150-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sm8150-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sm8250-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sm8350-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sm8450-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sm8550-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sm8650-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,sm8750-rpmhpd", .data = (ulong)&stub_desc },
	{ .compatible = "qcom,x1e80100-rpmhpd", .data = (ulong)&stub_desc },
	{ }
};

static int rpmhpd_send_corner(struct rpmhpd *pd, unsigned int corner)
{
	struct tcs_cmd cmd = {
		.addr = pd->addr,
		.data = corner,
	};

	return rpmh_write(pd->dev, RPMH_ACTIVE_ONLY_STATE, &cmd, 1);
}

static struct rpmhpd *rpmhpd_lookup(struct power_domain *pd)
{
	const struct rpmhpd_desc *desc = (const void *)dev_get_driver_data(pd->dev);

	if (!desc || pd->id >= desc->num_pds)
		return NULL;

	return desc->rpmhpds[pd->id];
}

static unsigned int rpmhpd_corner(struct rpmhpd *pd)
{
	unsigned int floor = pd->users ? pd->enable_corner : pd->boot_corner;
	unsigned int i;

	for (i = pd->level_count; i > floor + 1; i--)
		if (pd->votes[i - 1])
			return i - 1;

	return floor;
}

static int rpmhpd_update(struct rpmhpd *pd, unsigned int old)
{
	unsigned int corner = rpmhpd_corner(pd);

	if (corner == old)
		return 0;

	return rpmhpd_send_corner(pd, corner);
}

static int rpmhpd_power_on(struct power_domain *domain)
{
	struct rpmhpd *pd = rpmhpd_lookup(domain);
	unsigned int old;
	int ret;

	/* Leave unimplemented and boot-owned domains alone. */
	if (!pd || pd->keep_boot)
		return 0;

	old = rpmhpd_corner(pd);
	pd->users++;
	ret = rpmhpd_update(pd, old);
	if (ret)
		pd->users--;

	return ret;
}

static int rpmhpd_power_off(struct power_domain *domain)
{
	struct rpmhpd *pd = rpmhpd_lookup(domain);
	unsigned int old;
	int ret;

	if (!pd || !pd->users)
		return 0;

	old = rpmhpd_corner(pd);
	pd->users--;
	ret = rpmhpd_update(pd, old);
	if (ret)
		pd->users++;

	return ret;
}

static int rpmhpd_find_opp(struct udevice *dev, u32 min_hz, u32 *hz, u32 *level)
{
	ofnode table, opp, required = ofnode_null();
	u64 rate, best = U64_MAX;

	table = ofnode_parse_phandle(dev_ofnode(dev), "operating-points-v2", 0);
	if (!ofnode_valid(table))
		return -ENOENT;

	ofnode_for_each_subnode(opp, table) {
		if (!ofnode_is_enabled(opp) || ofnode_read_u64(opp, "opp-hz", &rate) ||
		    rate < min_hz || rate >= best)
			continue;
		best = rate;
		required = ofnode_parse_phandle(opp, "required-opps", 0);
	}

	if (!ofnode_valid(required) || best > U32_MAX)
		return -ERANGE;

	if (hz)
		*hz = best;
	return ofnode_read_u32(required, "opp-level", level);
}

int rpmhpd_get_opp(struct udevice *dev, struct rpmhpd_vote *vote, u32 min_hz, u32 *hz)
{
	struct power_domain domain;
	struct rpmhpd *pd;
	unsigned int old, i;
	u32 level;
	int ret;

	if (vote->domain)
		return -EBUSY;

	ret = rpmhpd_find_opp(dev, min_hz, hz, &level);
	if (ret)
		return ret;

	ret = power_domain_get(dev, &domain);
	if (ret)
		return ret;
	if (domain.dev->driver != DM_DRIVER_GET(qcom_rpmhpd_drv)) {
		power_domain_free(&domain);
		return -ENODEV;
	}
	pd = rpmhpd_lookup(&domain);
	power_domain_free(&domain);
	if (!pd)
		return -ENODEV;

	for (i = 0; i < pd->level_count; i++)
		if (pd->level[i] >= level)
			break;
	if (i == pd->level_count)
		return -ERANGE;

	/* Sample the inherited ARC vote before touching a shared rail. */
	if (pd->keep_boot && !pd->boot_valid) {
		struct tcs_cmd cmd = { .addr = pd->addr };

		ret = rpmh_read(pd->dev, RPMH_ACTIVE_ONLY_STATE, &cmd);
		if (ret)
			return ret;
		if (cmd.data >= pd->level_count)
			return -ERANGE;
		pd->boot_corner = cmd.data;
		pd->boot_valid = true;
	}

	old = rpmhpd_corner(pd);
	pd->votes[i]++;
	ret = rpmhpd_update(pd, old);
	if (ret) {
		pd->votes[i]--;
		return ret;
	}

	vote->corner = i;
	vote->domain = pd;
	return 0;
}

int rpmhpd_put_opp(struct rpmhpd_vote *vote)
{
	struct rpmhpd *pd = vote->domain;
	unsigned int old;

	if (!pd)
		return 0;

	old = rpmhpd_corner(pd);
	pd->votes[vote->corner]--;
	vote->domain = NULL;

	return rpmhpd_update(pd, old);
}

static int rpmhpd_update_level_mapping(struct rpmhpd *rpmhpd)
{
	int i;
	const u16 *buf;

	buf = cmd_db_read_aux_data(rpmhpd->res_name, &rpmhpd->level_count);
	if (IS_ERR(buf))
		return PTR_ERR(buf);

	/* 2 bytes used for each command DB aux data entry */
	rpmhpd->level_count >>= 1;

	if (rpmhpd->level_count > RPMH_ARC_MAX_LEVELS)
		return -EINVAL;

	for (i = 0; i < rpmhpd->level_count; i++) {
		if (rpmhpd->skip_retention_level && buf[i] == RPMH_REGULATOR_LEVEL_RETENTION)
			continue;

		rpmhpd->level[i] = buf[i];

		/*
		 * The AUX data may be zero padded. These 0 valued entries at
		 * the end of the map must be ignored.
		 */
		if (i > 0 && rpmhpd->level[i] == 0) {
			rpmhpd->level_count = i;
			break;
		}
		debug("%s: ARC hlvl=%2d --> vlvl=%4u\n", rpmhpd->res_name, i,
		      rpmhpd->level[i]);
	}

	for (i = 0; i < rpmhpd->level_count; i++) {
		if (rpmhpd->level[i] && rpmhpd->level[i] >= rpmhpd->min_level) {
			rpmhpd->enable_corner = i;
			return 0;
		}
	}

	return -ERANGE;
}

static int rpmhpd_probe(struct udevice *dev)
{
	int i, ret = 0;
	struct rpmhpd **rpmhpds;
	struct rpmhpd *priv;
	const struct rpmhpd_desc *desc;

	desc = (const struct rpmhpd_desc *)dev_get_driver_data(dev);
	if (!desc)
		return -EINVAL;

	rpmhpds = desc->rpmhpds;

	for (i = 0; i < desc->num_pds; i++) {
		if (!rpmhpds[i])
			continue;

		priv = rpmhpds[i];
		priv->dev = dev;
		priv->addr = cmd_db_read_addr(priv->res_name);
		if (!priv->addr) {
			dev_err(dev, "Could not find RPMh address for resource %s\n",
				priv->res_name);
			return -ENODEV;
		}

		ret = cmd_db_read_slave_id(priv->res_name);
		if (ret != CMD_DB_HW_ARC) {
			dev_err(dev, "RPMh slave ID mismatch\n");
			return -EINVAL;
		}

		ret = rpmhpd_update_level_mapping(priv);
		if (ret)
			return ret;
	}

	return ret;
}

static const struct power_domain_ops qcom_rpmhpd_power_ops = {
	.on = rpmhpd_power_on,
	.off = rpmhpd_power_off,
};

U_BOOT_DRIVER(qcom_rpmhpd_drv) = {
	.name = "qcom_rpmhpd_drv",
	.id = UCLASS_POWER_DOMAIN,
	.of_match = rpmhpd_match_table,
	.probe = rpmhpd_probe,
	.ops = &qcom_rpmhpd_power_ops,
};
