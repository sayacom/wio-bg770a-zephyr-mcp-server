/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * 距離センサ (devicetree の distance0)。センサの種類は snippet の overlay で選ぶ。
 * Grove の超音波センサは測れる範囲 (約 3.5 m) に物が無くても遅れたエコーを返すので、
 * それより遠い値は「何も無い」と読む。エコーが返らなければエラーになる。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>

#include "../sensing.h"

static const struct device *const distance_dev = DEVICE_DT_GET(DT_ALIAS(distance0));

SENSING_RECORD_DEFINE(distance_rec, "distance", "cm");

static int distance_init(void)
{
	return device_is_ready(distance_dev) ? 0 : -ENODEV;
}

static void distance_poll(void)
{
	struct sensor_value val;
	int ret;

	ret = sensor_sample_fetch(distance_dev);
	if (ret == 0) {
		ret = sensor_channel_get(distance_dev, SENSOR_CHAN_DISTANCE, &val);
	}

	if (ret < 0) {
		sensing_record_error(&distance_rec, ret);
		return;
	}

	sensing_record_set(&distance_rec, sensor_value_to_double(&val) * 100.0);
}

SENSING_SOURCE_DEFINE(distance_source, "distance", distance_init, distance_poll);
