/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * 基板のユーザーボタン (sw0)。押下状態 (1 = 押されている) と押された回数。
 * gpio-keys の input イベントを受けて、センシングタスクで更新する。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/input/input.h>
#include <zephyr/pm/device_runtime.h>

#include "../sensing.h"

#define BUTTON_NODE DT_ALIAS(sw0)

static const struct device *const keys_dev = DEVICE_DT_GET(DT_PARENT(BUTTON_NODE));
static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(BUTTON_NODE, gpios);
static uint32_t presses;

SENSING_RECORD_DEFINE(button_rec, "button", "");
SENSING_RECORD_DEFINE(button_presses_rec, "button_presses", "");

static int button_init(void)
{
	int ret;

	if (!device_is_ready(keys_dev) || !gpio_is_ready_dt(&button)) {
		return -ENODEV;
	}

	/*
	 * モデムのために PM_DEVICE_RUNTIME を有効にしているので、gpio-keys も
	 * suspended (ピンは切り離され割り込みも来ない) で始まる。使う間は resume しておく
	 */
	ret = pm_device_runtime_get(keys_dev);
	if (ret < 0) {
		return ret;
	}

	/* 起動時の状態。以降はイベントで更新する */
	ret = gpio_pin_get_dt(&button);
	if (ret < 0) {
		sensing_record_error(&button_rec, ret);
		return ret;
	}

	sensing_record_set(&button_rec, ret);
	sensing_record_set(&button_presses_rec, presses);

	return 0;
}

static int button_update(void *arg)
{
	int pressed = (int)(intptr_t)arg;

	if (pressed) {
		presses++;
		sensing_record_set(&button_presses_rec, presses);
	}
	sensing_record_set(&button_rec, pressed);

	return 0;
}

static void button_input_cb(struct input_event *evt, void *user_data)
{
	if ((evt->type != INPUT_EV_KEY) || (evt->code != DT_PROP(BUTTON_NODE, zephyr_code))) {
		return;
	}

	/* input のスレッドで呼ばれるので、更新はセンシングタスクに任せる */
	(void)sensing_submit(button_update, (void *)(intptr_t)evt->value, false);
}

INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(DT_PARENT(BUTTON_NODE)), button_input_cb, NULL);

SENSING_SOURCE_DEFINE(button_source, "button", button_init, NULL);
