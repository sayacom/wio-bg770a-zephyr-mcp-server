/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * GPIO で on/off する出力。
 *
 * - 基板の LED (led0) は "led"
 * - Grove の機器 (snippet が作る grove_outputs の子) は、その label を名前にする。
 *   ブザー等を鳴らしっぱなしにしないよう、CONFIG_APP_GROVE_OUTPUT_MAX_ON_MS で止める
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>

#include "../sensing.h"

static int gpio_output_init(const struct sensing_output *out)
{
	const struct gpio_dt_spec *gpio = out->config;

	if (!gpio_is_ready_dt(gpio)) {
		return -ENODEV;
	}

	return gpio_pin_configure_dt(gpio, GPIO_OUTPUT_INACTIVE);
}

static int gpio_output_set(const struct sensing_output *out, bool on)
{
	return gpio_pin_set_dt(out->config, on ? 1 : 0);
}

#define GPIO_OUTPUT_DEFINE(node, _name, _max_on_ms)                                                \
	SENSING_RECORD_DEFINE(_CONCAT(node, _rec), _name, "");                                     \
	static const struct gpio_dt_spec _CONCAT(node, _gpio) = GPIO_DT_SPEC_GET(node, gpios);     \
	SENSING_OUTPUT_DEFINE(_CONCAT(node, _output), _name, gpio_output_init, gpio_output_set,    \
			      &_CONCAT(node, _rec), _max_on_ms, &_CONCAT(node, _gpio))

#define GROVE_OUTPUT_DEFINE(node)                                                                  \
	GPIO_OUTPUT_DEFINE(node, DT_PROP(node, label), CONFIG_APP_GROVE_OUTPUT_MAX_ON_MS);

#ifdef CONFIG_APP_OUTPUT_LED
GPIO_OUTPUT_DEFINE(DT_ALIAS(led0), "led", 0);
#endif

#ifdef CONFIG_APP_OUTPUT_GROVE
DT_FOREACH_CHILD(DT_NODELABEL(grove_outputs), GROVE_OUTPUT_DEFINE)
#endif
