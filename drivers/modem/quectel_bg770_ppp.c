/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * Quectel BG770A を CMUX なしの PPP で使うドライバ。
 *
 * BG770A (FW BG770AGLAAR02A05_JP) は標準 AT+CMUX に対応せず独自の AT+EMUX しか
 * 持たないため modem_cellular が使えない。UART を AT で初期化したあと ATD で
 * データモードに入り、そのまま modem_ppp に渡す。接続中は AT は使えないので、
 * モデム情報と電波強度は接続前に取得した値を cellular API で返す。
 *
 * 接続の開始/停止は PPP の net_if (net_if_up/down) から device runtime PM 経由で
 * 行う。キャリア喪失 (NO CARRIER 等) を検知したらモジュールの電源を入れ直して
 * 再接続する。
 */

#define DT_DRV_COMPAT quectel_bg770

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/cellular.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/modem/backend/uart.h>
#include <zephyr/modem/chat.h>
#include <zephyr/modem/pipe.h>
#include <zephyr/modem/ppp.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/net_event.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <stdlib.h>
#include <string.h>

LOG_MODULE_REGISTER(quectel_bg770_ppp, CONFIG_MODEM_QUECTEL_BG770_PPP_LOG_LEVEL);

/* 電源制御のタイミングは Seeed WioCellular ライブラリ (Wio BG770A) に合わせる */
#define PWRKEY_ON_PULSE_MS	500
#define PWRKEY_OFF_PULSE_MS	700
#define APP_RDY_TIMEOUT		K_SECONDS(20)
#define AT_PROBE_COUNT		5
#define RESET_PULSE_MS		150
/* RESET_N 後に PWRKEY を受け付けるようになるまでの待ち (APP RDY まで約 10 s) */
#define RESET_BOOT_WAIT		K_SECONDS(15)
#define POWER_OFF_TIMEOUT_MS	10000
#define REG_POLL_INTERVAL	K_SECONDS(2)
#define RETRY_BASE_DELAY_S	10

/* AT+CSQ: rssi 0..31 -> -113..-51 dBm, 99 = unknown */
#define CSQ_RSSI_UNKNOWN	99
#define CSQ_RSSI_TO_DBM(v)	(-113 + (2 * (int16_t)(v)))

enum bg770_flag {
	BG770_FLAG_RESUMED,
	BG770_FLAG_CONNECTED,
	/* 次の接続の前に電源を入れ直す */
	BG770_FLAG_RECOVER,
};

struct bg770_config {
	const struct device *uart;
	struct gpio_dt_spec power_gpio;
	struct gpio_dt_spec reset_gpio;
	struct gpio_dt_spec status_gpio;
	struct modem_ppp *ppp;
};

struct bg770_data {
	const struct device *dev;
	atomic_t flags;

	struct modem_backend_uart uart_backend;
	uint8_t uart_rx_buf[512];
	uint8_t uart_tx_buf[512];
	struct modem_pipe *pipe;

	struct modem_chat chat;
	uint8_t chat_rx_buf[128];
	uint8_t *chat_argv[16];

	struct k_work_delayable connect_work;
	struct k_sem app_rdy_sem;
	struct net_mgmt_event_callback mgmt_cb;
	uint32_t retry_count;

	/* 接続前に AT で取得した情報 */
	char manufacturer[16];
	char model[16];
	char fw_version[32];
	char imei[16];
	char imsi[16];
	char iccid[24];
	uint8_t csq_rssi;
	int8_t cereg_stat;
};

K_KERNEL_STACK_DEFINE(bg770_workq_stack, CONFIG_MODEM_QUECTEL_BG770_PPP_WORKQ_STACK_SIZE);
static struct k_work_q bg770_workq;

/* --- chat callbacks ------------------------------------------------------- */

static void copy_arg(char *dst, size_t size, char **argv, uint16_t argc)
{
	if (argc != 2) {
		return;
	}

	strncpy(dst, argv[1], size - 1);
	dst[size - 1] = '\0';
}

static void on_app_rdy(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	k_sem_give(&data->app_rdy_sem);
}

static void on_cgmi(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	copy_arg(data->manufacturer, sizeof(data->manufacturer), argv, argc);
}

static void on_cgmm(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	copy_arg(data->model, sizeof(data->model), argv, argc);
}

static void on_cgmr(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	copy_arg(data->fw_version, sizeof(data->fw_version), argv, argc);
}

static void on_cgsn(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	copy_arg(data->imei, sizeof(data->imei), argv, argc);
}

static void on_cimi(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	copy_arg(data->imsi, sizeof(data->imsi), argv, argc);
}

static void on_qccid(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	copy_arg(data->iccid, sizeof(data->iccid), argv, argc);
}

/* +CSQ: <rssi>,<ber> */
static void on_csq(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	if (argc == 3) {
		data->csq_rssi = (uint8_t)atoi(argv[1]);
	}
}

/* +CEREG: <n>,<stat>[,...] */
static void on_cereg(struct modem_chat *chat, char **argv, uint16_t argc, void *user_data)
{
	struct bg770_data *data = user_data;

	if (argc >= 3) {
		data->cereg_stat = (int8_t)atoi(argv[2]);
	}
}

/* 情報行 (partial match) のあとに OK を待つ */
#define BG770_INFO_MATCH_DEFINE(_sym, _match, _sep, _cb)                                           \
	MODEM_CHAT_MATCHES_DEFINE(_sym,                                                            \
		MODEM_CHAT_MATCH_INITIALIZER(_match, _sep, _cb, false, true),                      \
		MODEM_CHAT_MATCH("OK", "", NULL))

MODEM_CHAT_MATCH_DEFINE(ok_match, "OK", "", NULL);
MODEM_CHAT_MATCH_DEFINE(connect_match, "CONNECT", "", NULL);
BG770_INFO_MATCH_DEFINE(cgmi_match, "", "", on_cgmi);
BG770_INFO_MATCH_DEFINE(cgmm_match, "", "", on_cgmm);
BG770_INFO_MATCH_DEFINE(cgmr_match, "", "", on_cgmr);
BG770_INFO_MATCH_DEFINE(cgsn_match, "", "", on_cgsn);
BG770_INFO_MATCH_DEFINE(cimi_match, "", "", on_cimi);
BG770_INFO_MATCH_DEFINE(qccid_match, "+QCCID: ", "", on_qccid);
BG770_INFO_MATCH_DEFINE(csq_match, "+CSQ: ", ",", on_csq);
BG770_INFO_MATCH_DEFINE(cereg_match, "+CEREG: ", ",", on_cereg);

MODEM_CHAT_MATCHES_DEFINE(abort_matches,
			  MODEM_CHAT_MATCH("ERROR", "", NULL),
			  MODEM_CHAT_MATCH("+CME ERROR", "", NULL));
MODEM_CHAT_MATCHES_DEFINE(dial_abort_matches,
			  MODEM_CHAT_MATCH("ERROR", "", NULL),
			  MODEM_CHAT_MATCH("+CME ERROR", "", NULL),
			  MODEM_CHAT_MATCH("BUSY", "", NULL),
			  MODEM_CHAT_MATCH("NO CARRIER", "", NULL));
MODEM_CHAT_MATCHES_DEFINE(unsol_matches,
			  MODEM_CHAT_MATCH("APP RDY", "", on_app_rdy));

MODEM_CHAT_SCRIPT_CMDS_DEFINE(init_cmds,
	MODEM_CHAT_SCRIPT_CMD_RESP("ATE0", ok_match),
	MODEM_CHAT_SCRIPT_CMD_RESP("AT+CMEE=1", ok_match),
	/* ボード DT は hw-flow-control。BG770A の既定は AT+IFC=0,0 なので揃える */
	MODEM_CHAT_SCRIPT_CMD_RESP("AT+IFC=2,2", ok_match),
	MODEM_CHAT_SCRIPT_CMD_RESP_MULT("AT+CGMI", cgmi_match),
	MODEM_CHAT_SCRIPT_CMD_RESP_MULT("AT+CGMM", cgmm_match),
	MODEM_CHAT_SCRIPT_CMD_RESP_MULT("AT+CGMR", cgmr_match),
	MODEM_CHAT_SCRIPT_CMD_RESP_MULT("AT+CGSN", cgsn_match),
	MODEM_CHAT_SCRIPT_CMD_RESP_MULT("AT+CIMI", cimi_match),
	MODEM_CHAT_SCRIPT_CMD_RESP_MULT("AT+QCCID", qccid_match),
	MODEM_CHAT_SCRIPT_CMD_RESP("AT+CGDCONT=1,\"IP\",\""
				   CONFIG_MODEM_QUECTEL_BG770_PPP_APN "\"", ok_match),
	MODEM_CHAT_SCRIPT_CMD_RESP("AT+CFUN=1", ok_match));
MODEM_CHAT_SCRIPT_DEFINE(init_script, init_cmds, abort_matches, NULL, 10);

MODEM_CHAT_SCRIPT_CMDS_DEFINE(probe_cmds,
	MODEM_CHAT_SCRIPT_CMD_RESP("AT", ok_match));
MODEM_CHAT_SCRIPT_DEFINE(probe_script, probe_cmds, abort_matches, NULL, 2);

MODEM_CHAT_SCRIPT_CMDS_DEFINE(status_cmds,
	MODEM_CHAT_SCRIPT_CMD_RESP_MULT("AT+CEREG?", cereg_match),
	MODEM_CHAT_SCRIPT_CMD_RESP_MULT("AT+CSQ", csq_match));
MODEM_CHAT_SCRIPT_DEFINE(status_script, status_cmds, abort_matches, NULL, 5);

MODEM_CHAT_SCRIPT_CMDS_DEFINE(dial_cmds,
	MODEM_CHAT_SCRIPT_CMD_RESP("ATD*99***1#", connect_match));
MODEM_CHAT_SCRIPT_DEFINE(dial_script, dial_cmds, dial_abort_matches, NULL, 30);

/* --- power control -------------------------------------------------------- */

static bool bg770_is_powered(const struct bg770_config *config)
{
	return gpio_pin_get_dt(&config->status_gpio) > 0;
}

static void bg770_pulse(const struct gpio_dt_spec *gpio, uint32_t ms)
{
	gpio_pin_set_dt(gpio, 1);
	k_msleep(ms);
	gpio_pin_set_dt(gpio, 0);
}

/* APP RDY を待ち、来なければ AT に応答するかで起動完了を判定する */
static int bg770_wait_ready(struct bg770_data *data)
{
	if (k_sem_take(&data->app_rdy_sem, APP_RDY_TIMEOUT) == 0) {
		return 0;
	}

	for (int i = 0; i < AT_PROBE_COUNT; i++) {
		if (modem_chat_run_script(&data->chat, &probe_script) == 0) {
			LOG_INF("APP RDY missed but modem responds to AT");
			return 0;
		}
	}

	return -ETIMEDOUT;
}

/*
 * 電源投入後に RDY のあと APP RDY が来ず、AT にも PWRKEY にも反応しないことがある。
 * この状態は RESET_N で抜けられるので、リセットしてもう一度起動完了を待つ。
 */
static int bg770_power_on(struct bg770_data *data)
{
	const struct bg770_config *config = data->dev->config;

	if (bg770_is_powered(config)) {
		LOG_DBG("already powered");
		return 0;
	}

	LOG_INF("power on");
	k_sem_reset(&data->app_rdy_sem);
	bg770_pulse(&config->power_gpio, PWRKEY_ON_PULSE_MS);

	if (bg770_wait_ready(data) == 0) {
		return 0;
	}

	LOG_WRN("modem stuck after power on (VDD_EXT %s), resetting",
		bg770_is_powered(config) ? "on" : "off");
	k_sem_reset(&data->app_rdy_sem);
	bg770_pulse(&config->reset_gpio, RESET_PULSE_MS);

	if (bg770_wait_ready(data) == 0) {
		return 0;
	}

	LOG_WRN("modem not ready after reset");
	return -ETIMEDOUT;
}

static bool bg770_wait_powered_off(const struct bg770_config *config)
{
	int64_t end = k_uptime_get() + POWER_OFF_TIMEOUT_MS;

	while (bg770_is_powered(config)) {
		if (k_uptime_get() > end) {
			return false;
		}
		k_msleep(100);
	}

	return true;
}

/*
 * データモード中は AT+QPOWD を送れないので PWRKEY で落とす。
 * 起動途中や固まった状態では PWRKEY が効かないので、RESET_N で起動し直させて
 * から PWRKEY をもう一度押す。
 */
static void bg770_power_off(struct bg770_data *data)
{
	const struct bg770_config *config = data->dev->config;

	if (!bg770_is_powered(config)) {
		return;
	}

	LOG_INF("power off");
	bg770_pulse(&config->power_gpio, PWRKEY_OFF_PULSE_MS);
	if (bg770_wait_powered_off(config)) {
		return;
	}

	LOG_WRN("power off timed out, resetting and retrying");
	bg770_pulse(&config->reset_gpio, RESET_PULSE_MS);
	k_sleep(RESET_BOOT_WAIT);
	bg770_pulse(&config->power_gpio, PWRKEY_OFF_PULSE_MS);
	if (!bg770_wait_powered_off(config)) {
		LOG_ERR("power off failed");
	}
}

/* --- connection ----------------------------------------------------------- */

static void bg770_release(struct bg770_data *data)
{
	const struct bg770_config *config = data->dev->config;

	atomic_clear_bit(&data->flags, BG770_FLAG_CONNECTED);
	modem_ppp_release(config->ppp);
	modem_chat_release(&data->chat);
	modem_pipe_close(data->pipe, K_SECONDS(10));
}

static int bg770_wait_registered(struct bg770_data *data)
{
	int64_t end = k_uptime_get() +
		      CONFIG_MODEM_QUECTEL_BG770_PPP_REGISTRATION_TIMEOUT_S * 1000LL;

	while (k_uptime_get() < end) {
		if (!atomic_test_bit(&data->flags, BG770_FLAG_RESUMED)) {
			return -ECANCELED;
		}

		data->cereg_stat = -1;
		if ((modem_chat_run_script(&data->chat, &status_script) == 0) &&
		    ((data->cereg_stat == 1) || (data->cereg_stat == 5))) {
			LOG_INF("registered (%s)", (data->cereg_stat == 1) ? "home" : "roaming");
			return 0;
		}

		k_sleep(REG_POLL_INTERVAL);
	}

	LOG_WRN("not registered (stat %d)", data->cereg_stat);
	return -ETIMEDOUT;
}

static int bg770_connect(struct bg770_data *data)
{
	const struct bg770_config *config = data->dev->config;
	struct net_if *iface = modem_ppp_get_iface(config->ppp);
	int ret;

	ret = modem_pipe_open(data->pipe, K_SECONDS(10));
	if (ret != 0) {
		return ret;
	}

	ret = modem_chat_attach(&data->chat, data->pipe);
	if (ret != 0) {
		return ret;
	}

	ret = bg770_power_on(data);
	if (ret != 0) {
		return ret;
	}

	ret = modem_chat_run_script(&data->chat, &init_script);
	if (ret != 0) {
		/* 呼び出し側で電源を入れ直してやり直す */
		LOG_WRN("init script failed: %d", ret);
		return ret;
	}

	LOG_INF("%s %s (%s)", data->manufacturer, data->model, data->fw_version);

	ret = bg770_wait_registered(data);
	if (ret != 0) {
		return ret;
	}

	ret = modem_chat_run_script(&data->chat, &dial_script);
	if (ret != 0) {
		LOG_WRN("dial failed: %d", ret);
		return ret;
	}

	/* ここから UART は PPP 専用 */
	modem_chat_release(&data->chat);
	net_if_carrier_on(iface);
	ret = modem_ppp_attach(config->ppp, data->pipe);
	if (ret != 0) {
		return ret;
	}
	net_if_dormant_off(iface);

	atomic_set_bit(&data->flags, BG770_FLAG_CONNECTED);
	LOG_INF("connected; PPP started");
	return 0;
}

static void bg770_connect_handler(struct k_work *item)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(item);
	struct bg770_data *data = CONTAINER_OF(dwork, struct bg770_data, connect_work);
	uint32_t delay_s;

	if (!atomic_test_bit(&data->flags, BG770_FLAG_RESUMED)) {
		return;
	}

	if (atomic_test_and_clear_bit(&data->flags, BG770_FLAG_RECOVER)) {
		bg770_release(data);
		bg770_power_off(data);
	}

	if (bg770_connect(data) == 0) {
		data->retry_count = 0;
		return;
	}

	/* 状態が分からないので電源を入れ直してからやり直す */
	bg770_release(data);
	bg770_power_off(data);

	if (!atomic_test_bit(&data->flags, BG770_FLAG_RESUMED)) {
		return;
	}

	data->retry_count++;
	delay_s = MIN(RETRY_BASE_DELAY_S * data->retry_count,
		      CONFIG_MODEM_QUECTEL_BG770_PPP_RETRY_MAX_DELAY_S);
	LOG_INF("retry %u in %u s", data->retry_count, delay_s);
	k_work_reschedule_for_queue(&bg770_workq, &data->connect_work, K_SECONDS(delay_s));
}

/*
 * キャリア喪失 (NO CARRIER 等) で iface が落ちたら電源を入れ直して再接続する。
 * net_if_down による停止は admin down なので対象外 (PM suspend 側で処理する)。
 */
static void bg770_iface_handler(struct net_mgmt_event_callback *cb, uint64_t event,
				struct net_if *iface)
{
	struct bg770_data *data = CONTAINER_OF(cb, struct bg770_data, mgmt_cb);
	const struct bg770_config *config = data->dev->config;

	if ((iface != modem_ppp_get_iface(config->ppp)) || !net_if_is_admin_up(iface) ||
	    !atomic_test_and_clear_bit(&data->flags, BG770_FLAG_CONNECTED)) {
		return;
	}

	LOG_WRN("link lost, reconnecting");
	atomic_set_bit(&data->flags, BG770_FLAG_RECOVER);
	k_work_reschedule_for_queue(&bg770_workq, &data->connect_work, K_NO_WAIT);
}

/* --- PM ------------------------------------------------------------------- */

static int bg770_pm_action(const struct device *dev, enum pm_device_action action)
{
	struct bg770_data *data = dev->data;
	struct k_work_sync sync;

	switch (action) {
	case PM_DEVICE_ACTION_RESUME:
		atomic_set_bit(&data->flags, BG770_FLAG_RESUMED);
		data->retry_count = 0;
		k_work_reschedule_for_queue(&bg770_workq, &data->connect_work, K_NO_WAIT);
		return 0;

	case PM_DEVICE_ACTION_SUSPEND:
		atomic_clear_bit(&data->flags, BG770_FLAG_RESUMED);
		modem_chat_script_abort(&data->chat);
		k_work_cancel_delayable_sync(&data->connect_work, &sync);
		bg770_release(data);
		bg770_power_off(data);
		return 0;

	default:
		return -ENOTSUP;
	}
}

/* --- cellular API --------------------------------------------------------- */

static int bg770_get_signal(const struct device *dev, const enum cellular_signal_type type,
			    int16_t *value)
{
	struct bg770_data *data = dev->data;

	if (type != CELLULAR_SIGNAL_RSSI) {
		return -ENOTSUP;
	}

	if (data->csq_rssi == CSQ_RSSI_UNKNOWN) {
		return -ENODATA;
	}

	/* 接続中は AT が使えないため、発信前に取得した値 */
	*value = CSQ_RSSI_TO_DBM(data->csq_rssi);
	return 0;
}

static int bg770_get_modem_info(const struct device *dev,
				const enum cellular_modem_info_type type, char *info, size_t size)
{
	struct bg770_data *data = dev->data;
	const char *src;

	switch (type) {
	case CELLULAR_MODEM_INFO_IMEI:
		src = data->imei;
		break;
	case CELLULAR_MODEM_INFO_MODEL_ID:
		src = data->model;
		break;
	case CELLULAR_MODEM_INFO_MANUFACTURER:
		src = data->manufacturer;
		break;
	case CELLULAR_MODEM_INFO_FW_VERSION:
		src = data->fw_version;
		break;
	case CELLULAR_MODEM_INFO_SIM_IMSI:
		src = data->imsi;
		break;
	case CELLULAR_MODEM_INFO_SIM_ICCID:
		src = data->iccid;
		break;
	default:
		return -ENOTSUP;
	}

	if (src[0] == '\0') {
		return -ENODATA;
	}

	strncpy(info, src, size - 1);
	info[size - 1] = '\0';
	return 0;
}

static int bg770_get_registration_status(const struct device *dev,
					 enum cellular_access_technology tech,
					 enum cellular_registration_status *status)
{
	struct bg770_data *data = dev->data;

	if (data->cereg_stat < 0) {
		return -ENODATA;
	}

	*status = (enum cellular_registration_status)data->cereg_stat;
	return 0;
}

static DEVICE_API(cellular, bg770_api) = {
	.get_signal = bg770_get_signal,
	.get_modem_info = bg770_get_modem_info,
	.get_registration_status = bg770_get_registration_status,
};

/* --- init ----------------------------------------------------------------- */

static int bg770_init(const struct device *dev)
{
	const struct bg770_config *config = dev->config;
	struct bg770_data *data = dev->data;
	static bool workq_started;
	int ret;

	data->dev = dev;
	data->csq_rssi = CSQ_RSSI_UNKNOWN;
	data->cereg_stat = -1;
	k_sem_init(&data->app_rdy_sem, 0, 1);
	k_work_init_delayable(&data->connect_work, bg770_connect_handler);

	if (!workq_started) {
		k_work_queue_start(&bg770_workq, bg770_workq_stack,
				   K_KERNEL_STACK_SIZEOF(bg770_workq_stack),
				   K_PRIO_PREEMPT(10), NULL);
		workq_started = true;
	}

	ret = gpio_pin_configure_dt(&config->power_gpio, GPIO_OUTPUT_INACTIVE);
	if (ret != 0) {
		return ret;
	}

	ret = gpio_pin_configure_dt(&config->reset_gpio, GPIO_OUTPUT_INACTIVE);
	if (ret != 0) {
		return ret;
	}

	ret = gpio_pin_configure_dt(&config->status_gpio, GPIO_INPUT);
	if (ret != 0) {
		return ret;
	}

	const struct modem_backend_uart_config uart_config = {
		.uart = config->uart,
		.receive_buf = data->uart_rx_buf,
		.receive_buf_size = sizeof(data->uart_rx_buf),
		.transmit_buf = data->uart_tx_buf,
		.transmit_buf_size = sizeof(data->uart_tx_buf),
	};

	data->pipe = modem_backend_uart_init(&data->uart_backend, &uart_config);

	const struct modem_chat_config chat_config = {
		.user_data = data,
		.receive_buf = data->chat_rx_buf,
		.receive_buf_size = sizeof(data->chat_rx_buf),
		.delimiter = "\r",
		.delimiter_size = 1,
		.filter = "\n",
		.filter_size = 1,
		.argv = data->chat_argv,
		.argv_size = ARRAY_SIZE(data->chat_argv),
		.unsol_matches = unsol_matches,
		.unsol_matches_size = ARRAY_SIZE(unsol_matches),
	};

	ret = modem_chat_init(&data->chat, &chat_config);
	if (ret != 0) {
		return ret;
	}

	net_mgmt_init_event_callback(&data->mgmt_cb, bg770_iface_handler, NET_EVENT_IF_DOWN);
	net_mgmt_add_event_callback(&data->mgmt_cb);

	pm_device_init_suspended(dev);
	return pm_device_runtime_enable(dev);
}

#define BG770_DEFINE(inst)                                                                         \
	MODEM_DT_INST_PPP_DEFINE(inst, bg770_ppp_##inst, NULL, 1500, 64);                          \
                                                                                                   \
	static const struct bg770_config bg770_config_##inst = {                                   \
		.uart = DEVICE_DT_GET(DT_INST_BUS(inst)),                                          \
		.power_gpio = GPIO_DT_SPEC_INST_GET(inst, mdm_power_gpios),                        \
		.reset_gpio = GPIO_DT_SPEC_INST_GET(inst, mdm_reset_gpios),                        \
		.status_gpio = GPIO_DT_SPEC_INST_GET(inst, mdm_status_gpios),                      \
		.ppp = &bg770_ppp_##inst,                                                          \
	};                                                                                         \
                                                                                                   \
	static struct bg770_data bg770_data_##inst;                                                \
                                                                                                   \
	PM_DEVICE_DT_INST_DEFINE(inst, bg770_pm_action);                                           \
                                                                                                   \
	DEVICE_DT_INST_DEFINE(inst, bg770_init, PM_DEVICE_DT_INST_GET(inst), &bg770_data_##inst,  \
			      &bg770_config_##inst, POST_KERNEL,                                   \
			      CONFIG_MODEM_QUECTEL_BG770_PPP_INIT_PRIORITY, &bg770_api);

DT_INST_FOREACH_STATUS_OKAY(BG770_DEFINE)
