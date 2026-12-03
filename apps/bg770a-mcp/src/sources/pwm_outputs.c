/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * PWM で on/off する出力 (snippet が作る grove_pwm_outputs の子)。
 * パッシブブザーは High にしても鳴らないので、on の間は devicetree の周期で
 * デューティ 50% の矩形波を出す。名前は label。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/pm/device_runtime.h>

#include "../sensing.h"

static int pwm_output_init(const struct sensing_output *out)
{
	const struct pwm_dt_spec *pwm = out->config;

	if (!pwm_is_ready_dt(pwm)) {
		return -ENODEV;
	}

	/* PM_DEVICE_RUNTIME だとピンが sleep 状態のまま始まるので resume しておく */
	return pm_device_runtime_get(pwm->dev);
}

static int pwm_output_set(const struct sensing_output *out, bool on)
{
	const struct pwm_dt_spec *pwm = out->config;

	return pwm_set_pulse_dt(pwm, on ? (pwm->period / 2) : 0);
}

#define PWM_OUTPUT_DEFINE(node)                                                                    \
	SENSING_RECORD_DEFINE(_CONCAT(node, _rec), DT_PROP(node, label), "");                      \
	static const struct pwm_dt_spec _CONCAT(node, _pwm) = PWM_DT_SPEC_GET(node);               \
	SENSING_OUTPUT_DEFINE(_CONCAT(node, _output), DT_PROP(node, label), pwm_output_init,       \
			      pwm_output_set, &_CONCAT(node, _rec),                                \
			      CONFIG_APP_GROVE_OUTPUT_MAX_ON_MS, &_CONCAT(node, _pwm));

DT_FOREACH_CHILD(DT_NODELABEL(grove_pwm_outputs), PWM_OUTPUT_DEFINE)
