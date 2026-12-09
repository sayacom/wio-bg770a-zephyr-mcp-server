/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * GNSS 受信機 (devicetree の gnss0)。ドライバが NMEA を受けるたびに呼ぶコールバックで
 * 最新の値を取っておき、ポーリングで記録に写す。測位できていない間は位置を更新しないので、
 * 古い位置かどうかは記録の age で分かる。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gnss.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/spinlock.h>

#include "../sensing.h"

static const struct device *const gnss_dev = DEVICE_DT_GET(DT_ALIAS(gnss0));

SENSING_RECORD_DEFINE(latitude_rec, "latitude", "°");
SENSING_RECORD_DEFINE(longitude_rec, "longitude", "°");
SENSING_RECORD_DEFINE(altitude_rec, "altitude", "m");
SENSING_RECORD_DEFINE(sats_rec, "gnss_sats", "");

static struct k_spinlock lock;
static struct gnss_data latest;
static bool updated;

static void gnss_data_cb(const struct device *dev, const struct gnss_data *data)
{
	K_SPINLOCK(&lock) {
		latest = *data;
		updated = true;
	}
}

GNSS_DATA_CALLBACK_DEFINE(gnss_dev, gnss_data_cb);

static int gnss_init(void)
{
	if (!device_is_ready(gnss_dev)) {
		return -ENODEV;
	}

	/* ドライバは suspended で始まり、resume するまで UART を受信しない */
	return pm_device_runtime_get(gnss_dev);
}

static void gnss_poll(void)
{
	struct gnss_data data;
	bool fresh;

	K_SPINLOCK(&lock) {
		data = latest;
		fresh = updated;
		updated = false;
	}

	if (!fresh) {
		return;
	}

	sensing_record_set(&sats_rec, data.info.satellites_cnt);

	if (data.info.fix_status == GNSS_FIX_STATUS_NO_FIX) {
		return;
	}

	sensing_record_set(&latitude_rec, (double)data.nav_data.latitude / 1e9);
	sensing_record_set(&longitude_rec, (double)data.nav_data.longitude / 1e9);
	sensing_record_set(&altitude_rec, (double)data.nav_data.altitude / 1e3);
}

SENSING_SOURCE_DEFINE(gnss_source, "gnss", gnss_init, gnss_poll);
