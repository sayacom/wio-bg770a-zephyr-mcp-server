/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * 3 軸加速度 (devicetree の accel0)。センサの種類は snippet の overlay で選ぶ。
 * 自由落下では 3 軸とも 0 になりうるので、値が 0 でも有効として扱う。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/pm/device_runtime.h>

#include "../sensing.h"

static const struct device *const accel_dev = DEVICE_DT_GET(DT_ALIAS(accel0));

SENSING_RECORD_DEFINE(accel_x_rec, "accel_x", "m/s²");
SENSING_RECORD_DEFINE(accel_y_rec, "accel_y", "m/s²");
SENSING_RECORD_DEFINE(accel_z_rec, "accel_z", "m/s²");

static struct sensing_record *const recs[] = {&accel_x_rec, &accel_y_rec, &accel_z_rec};

static int accel_init(void)
{
	if (!device_is_ready(accel_dev)) {
		return -ENODEV;
	}

	/*
	 * PM 対応のドライバ (ADXL345 など) は suspended で始まり、測定モードに入っていない。
	 * ADXL345 はそのまま fetch するとデータ準備完了を待ち続けて戻らない
	 */
	return pm_device_runtime_get(accel_dev);
}

static void accel_poll(void)
{
	struct sensor_value val[3];
	int ret;

	ret = sensor_sample_fetch(accel_dev);
	if (ret == 0) {
		ret = sensor_channel_get(accel_dev, SENSOR_CHAN_ACCEL_XYZ, val);
	}

	for (int i = 0; i < ARRAY_SIZE(recs); i++) {
		if (ret < 0) {
			sensing_record_error(recs[i], ret);
		} else {
			sensing_record_set(recs[i], sensor_value_to_double(&val[i]));
		}
	}
}

SENSING_SOURCE_DEFINE(accel_source, "accel", accel_init, accel_poll);
