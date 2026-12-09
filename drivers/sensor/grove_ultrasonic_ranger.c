/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * Grove - Ultrasonic Distance Sensor. トリガとエコーが SIG 1 本なので、出力でパルスを
 * 出してから入力に切り替え、エコーが High の間の長さを両エッジの割り込みで測る。
 */

#define DT_DRV_COMPAT seeed_grove_ultrasonic_ranger

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(grove_ultrasonic_ranger, CONFIG_SENSOR_LOG_LEVEL);

/* 音速 343 m/s = 343 um/us。往復なので半分にする */
#define SOUND_UM_PER_US_X2 343

struct grove_ur_config {
	struct gpio_dt_spec sig;
	k_timeout_t echo_timeout;
};

struct grove_ur_data {
	const struct device *dev;
	struct gpio_callback cb;
	struct k_sem done;
	uint32_t rise_cycles;
	uint32_t echo_cycles;
	bool rising_seen;
};

static void grove_ur_edge(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	struct grove_ur_data *data = CONTAINER_OF(cb, struct grove_ur_data, cb);
	const struct grove_ur_config *cfg = data->dev->config;
	uint32_t now = k_cycle_get_32();

	if (gpio_pin_get_dt(&cfg->sig) == 1) {
		data->rise_cycles = now;
		data->rising_seen = true;
	} else if (data->rising_seen) {
		data->echo_cycles = now - data->rise_cycles;
		gpio_pin_interrupt_configure_dt(&cfg->sig, GPIO_INT_DISABLE);
		k_sem_give(&data->done);
	}
}

static int grove_ur_sample_fetch(const struct device *dev, enum sensor_channel chan)
{
	const struct grove_ur_config *cfg = dev->config;
	struct grove_ur_data *data = dev->data;
	int ret;

	if (chan != SENSOR_CHAN_ALL && chan != SENSOR_CHAN_DISTANCE) {
		return -ENOTSUP;
	}

	/* Seeed のライブラリと同じく Low 2 us → High 5 us → Low */
	ret = gpio_pin_configure_dt(&cfg->sig, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		return ret;
	}
	k_busy_wait(2);
	gpio_pin_set_dt(&cfg->sig, 1);
	k_busy_wait(5);
	gpio_pin_set_dt(&cfg->sig, 0);

	k_sem_reset(&data->done);
	data->rising_seen = false;

	ret = gpio_pin_configure_dt(&cfg->sig, GPIO_INPUT);
	if (ret == 0) {
		ret = gpio_pin_interrupt_configure_dt(&cfg->sig, GPIO_INT_EDGE_BOTH);
	}
	if (ret < 0) {
		return ret;
	}

	if (k_sem_take(&data->done, cfg->echo_timeout) != 0) {
		gpio_pin_interrupt_configure_dt(&cfg->sig, GPIO_INT_DISABLE);
		LOG_DBG("no echo");
		return -EIO;
	}

	return 0;
}

static int grove_ur_channel_get(const struct device *dev, enum sensor_channel chan,
				struct sensor_value *val)
{
	const struct grove_ur_data *data = dev->data;
	uint64_t us;

	if (chan != SENSOR_CHAN_DISTANCE) {
		return -ENOTSUP;
	}

	us = k_cyc_to_us_near64(data->echo_cycles);

	/* SENSOR_CHAN_DISTANCE はメートル */
	return sensor_value_from_micro(val, (int64_t)(us * SOUND_UM_PER_US_X2 / 2));
}

static DEVICE_API(sensor, grove_ur_api) = {
	.sample_fetch = grove_ur_sample_fetch,
	.channel_get = grove_ur_channel_get,
};

static int grove_ur_init(const struct device *dev)
{
	const struct grove_ur_config *cfg = dev->config;
	struct grove_ur_data *data = dev->data;
	int ret;

	if (!gpio_is_ready_dt(&cfg->sig)) {
		return -ENODEV;
	}

	k_sem_init(&data->done, 0, 1);

	ret = gpio_pin_configure_dt(&cfg->sig, GPIO_INPUT);
	if (ret < 0) {
		return ret;
	}

	gpio_init_callback(&data->cb, grove_ur_edge, BIT(cfg->sig.pin));

	return gpio_add_callback_dt(&cfg->sig, &data->cb);
}

#define GROVE_UR_DEFINE(inst)                                                                      \
	static struct grove_ur_data grove_ur_data_##inst = {                                       \
		.dev = DEVICE_DT_INST_GET(inst),                                                   \
	};                                                                                         \
	static const struct grove_ur_config grove_ur_config_##inst = {                             \
		.sig = GPIO_DT_SPEC_INST_GET(inst, sig_gpios),                                     \
		.echo_timeout = K_MSEC(DT_INST_PROP(inst, echo_timeout_ms)),                       \
	};                                                                                         \
	SENSOR_DEVICE_DT_INST_DEFINE(inst, grove_ur_init, NULL, &grove_ur_data_##inst,             \
				     &grove_ur_config_##inst, POST_KERNEL,                         \
				     CONFIG_SENSOR_INIT_PRIORITY, &grove_ur_api);

DT_INST_FOREACH_STATUS_OKAY(GROVE_UR_DEFINE)
