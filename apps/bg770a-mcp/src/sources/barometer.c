/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * 気圧センサ (devicetree の baro0)。気圧と、センサ内蔵の温度計の値。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>

#include "../sensing.h"

static const struct device *const baro_dev = DEVICE_DT_GET(DT_ALIAS(baro0));

SENSING_RECORD_DEFINE(pressure_rec, "pressure", "hPa");
SENSING_RECORD_DEFINE(baro_temp_rec, "baro_temp", "°C");

static int baro_init(void)
{
	return device_is_ready(baro_dev) ? 0 : -ENODEV;
}

static void baro_poll(void)
{
	struct sensor_value press;
	struct sensor_value temp;
	int ret;

	ret = sensor_sample_fetch(baro_dev);
	if (ret == 0) {
		ret = sensor_channel_get(baro_dev, SENSOR_CHAN_PRESS, &press);
	}
	if (ret == 0) {
		ret = sensor_channel_get(baro_dev, SENSOR_CHAN_AMBIENT_TEMP, &temp);
	}

	if (ret < 0) {
		sensing_record_error(&pressure_rec, ret);
		sensing_record_error(&baro_temp_rec, ret);
		return;
	}

	/* センサ API の気圧は kPa */
	sensing_record_set(&pressure_rec, sensor_value_to_double(&press) * 10.0);
	sensing_record_set(&baro_temp_rec, sensor_value_to_double(&temp));
}

SENSING_SOURCE_DEFINE(baro_source, "barometer", baro_init, baro_poll);
