/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * nRF52840 のチップ温度 (TEMP ペリフェラル)。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>

#include "../sensing.h"

static const struct device *const temp_dev = DEVICE_DT_GET(DT_NODELABEL(temp));

SENSING_RECORD_DEFINE(die_temp_rec, "die_temp", "°C");

static int die_temp_init(void)
{
	return device_is_ready(temp_dev) ? 0 : -ENODEV;
}

static void die_temp_poll(void)
{
	struct sensor_value val;
	int ret;

	ret = sensor_sample_fetch(temp_dev);
	if (ret == 0) {
		ret = sensor_channel_get(temp_dev, SENSOR_CHAN_DIE_TEMP, &val);
	}

	if (ret < 0) {
		sensing_record_error(&die_temp_rec, ret);
		return;
	}

	sensing_record_set(&die_temp_rec, sensor_value_to_double(&val));
}

SENSING_SOURCE_DEFINE(die_temp_source, "die_temp", die_temp_init, die_temp_poll);
