/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * gpio-keys のキー。状態 (1 = 押されている / 磁石が近い) と、押された回数。
 *
 * - 基板のユーザーボタン (sw0) は "button"
 * - Grove の機器 (snippet が作る grove_keys の子) は、その label を名前にする
 *
 * input のイベントを受けて、センシングタスクで更新する。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/input/input.h>
#include <zephyr/pm/device_runtime.h>

#include "../sensing.h"

struct key {
	const struct device *keys_dev;
	struct gpio_dt_spec gpio;
	uint16_t code;
	uint32_t count;
	struct sensing_record *state_rec;
	struct sensing_record *count_rec;
};

static int key_init(struct key *key)
{
	int ret;

	if (!device_is_ready(key->keys_dev) || !gpio_is_ready_dt(&key->gpio)) {
		return -ENODEV;
	}

	/*
	 * モデムのために PM_DEVICE_RUNTIME を有効にしているので、gpio-keys も
	 * suspended (ピンは切り離され割り込みも来ない) で始まる。使う間は resume しておく
	 */
	ret = pm_device_runtime_get(key->keys_dev);
	if (ret < 0) {
		return ret;
	}

	/* 起動時の状態。以降はイベントで更新する */
	ret = gpio_pin_get_dt(&key->gpio);
	if (ret < 0) {
		sensing_record_error(key->state_rec, ret);
		return ret;
	}

	sensing_record_set(key->state_rec, ret);
	sensing_record_set(key->count_rec, key->count);

	return 0;
}

static int key_pressed(void *arg)
{
	struct key *key = arg;

	key->count++;
	sensing_record_set(key->count_rec, key->count);
	sensing_record_set(key->state_rec, 1);

	return 0;
}

static int key_released(void *arg)
{
	struct key *key = arg;

	sensing_record_set(key->state_rec, 0);

	return 0;
}

static void key_input_cb(struct input_event *evt, void *user_data)
{
	struct key *key = user_data;

	if ((evt->type != INPUT_EV_KEY) || (evt->code != key->code)) {
		return;
	}

	/* input のスレッドで呼ばれるので、更新はセンシングタスクに任せる */
	(void)sensing_submit(evt->value ? key_pressed : key_released, key, false);
}

/* node は DT_N_S_... まで展開した識別子で渡す (コールバックの名前に使う) */
#define KEY_DEFINE_(node, _name)                                                                   \
	SENSING_RECORD_DEFINE(_CONCAT(node, _state_rec), _name, "");                               \
	SENSING_RECORD_DEFINE(_CONCAT(node, _count_rec), _name "_count", "");                      \
	static struct key _CONCAT(node, _key) = {                                                  \
		.keys_dev = DEVICE_DT_GET(DT_PARENT(node)),                                        \
		.gpio = GPIO_DT_SPEC_GET(node, gpios),                                             \
		.code = DT_PROP(node, zephyr_code),                                                \
		.state_rec = &_CONCAT(node, _state_rec),                                           \
		.count_rec = &_CONCAT(node, _count_rec),                                           \
	};                                                                                         \
	static int _CONCAT(node, _init)(void)                                                      \
	{                                                                                          \
		return key_init(&_CONCAT(node, _key));                                             \
	}                                                                                          \
	INPUT_CALLBACK_DEFINE_NAMED(DEVICE_DT_GET(DT_PARENT(node)), key_input_cb,                  \
				    &_CONCAT(node, _key), node);                                   \
	SENSING_SOURCE_DEFINE(_CONCAT(node, _source), _name, _CONCAT(node, _init), NULL)

#define KEY_DEFINE(node, _name) KEY_DEFINE_(node, _name)

#define GROVE_KEY_DEFINE(node) KEY_DEFINE(node, DT_PROP(node, label));

#ifdef CONFIG_APP_SOURCE_BUTTON
KEY_DEFINE(DT_ALIAS(sw0), "button");
#endif

#ifdef CONFIG_APP_SOURCE_GROVE_KEYS
DT_FOREACH_CHILD(DT_NODELABEL(grove_keys), GROVE_KEY_DEFINE)
#endif
