/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * 温湿度センサ (devicetree の hygro0)。センサの種類は snippet の overlay で選ぶ。
 * DHT11 は 1 秒より短い間隔で読むと失敗するので、CONFIG_APP_HYGRO_INTERVAL_MS ごとに読む。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/sys/clock.h>

#include "../sensing.h"

static const struct device *const hygro_dev = DEVICE_DT_GET(DT_ALIAS(hygro0));

SENSING_RECORD_DEFINE(temperature_rec, "temperature", "°C");
SENSING_RECORD_DEFINE(humidity_rec, "humidity", "%RH");

static int hygro_init(void)
{
	return device_is_ready(hygro_dev) ? 0 : -ENODEV;
}

static void hygro_poll(void)
{
	static k_timepoint_t next;
	struct sensor_value temp;
	struct sensor_value humidity;
	int ret;

	if (!sys_timepoint_expired(next)) {
		return;
	}
	next = sys_timepoint_calc(K_MSEC(CONFIG_APP_HYGRO_INTERVAL_MS));

	ret = sensor_sample_fetch(hygro_dev);
	if (ret == 0) {
		ret = sensor_channel_get(hygro_dev, SENSOR_CHAN_AMBIENT_TEMP, &temp);
	}
	if (ret == 0) {
		ret = sensor_channel_get(hygro_dev, SENSOR_CHAN_HUMIDITY, &humidity);
	}

	if (ret < 0) {
		sensing_record_error(&temperature_rec, ret);
		sensing_record_error(&humidity_rec, ret);
		return;
	}

	sensing_record_set(&temperature_rec, sensor_value_to_double(&temp));
	sensing_record_set(&humidity_rec, sensor_value_to_double(&humidity));
}

SENSING_SOURCE_DEFINE(hygro_source, "hygrometer", hygro_init, hygro_poll);
