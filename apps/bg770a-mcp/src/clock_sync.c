/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * PPP がつながったら SNTP で SYS_CLOCK_REALTIME を合わせる。
 * PPP では DNS サーバの登録が IPv4 アドレスより先に通知されるので、合図には
 * L4 接続 (アドレスが付いた後) を使う。
 * 失敗したら間隔を置いて再試行し、成功後も定期的に合わせ直す。
 *
 * 問い合わせ (DNS 解決を含む) はブロックするので専用のワークキューで行う。
 * システムワークキューで行うと、そこで動く USB CDC ACM (コンソール) が止まり、
 * DNS のタイムアウト処理も動けずに戻ってこなくなる。
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/net_event.h>
#include <zephyr/net/sntp.h>
#include <zephyr/sys/clock.h>

LOG_MODULE_REGISTER(clock_sync, LOG_LEVEL_INF);

static void clock_sync_handler(struct k_work *work);

static K_THREAD_STACK_DEFINE(clock_sync_stack, CONFIG_APP_SNTP_STACK_SIZE);
static struct k_work_q clock_sync_work_q;
static K_WORK_DELAYABLE_DEFINE(clock_sync_work, clock_sync_handler);

static int query(const char *server)
{
	struct sntp_time ts;
	struct timespec tspec;
	int ret;

	ret = sntp_simple(server, CONFIG_APP_SNTP_TIMEOUT_MS, &ts);
	if (ret < 0) {
		LOG_WRN("SNTP query to %s failed: %d", server, ret);
		return ret;
	}

	tspec.tv_sec = ts.seconds;
	tspec.tv_nsec = ((uint64_t)ts.fraction * NSEC_PER_SEC) >> 32;
	ret = sys_clock_settime(SYS_CLOCK_REALTIME, &tspec);
	if (ret < 0) {
		LOG_ERR("Setting realtime clock failed: %d", ret);
		return ret;
	}

	LOG_INF("Time synced with %s", server);

	return 0;
}

static void clock_sync_handler(struct k_work *work)
{
	int ret;

	ret = query(CONFIG_APP_SNTP_SERVER);
	if ((ret < 0) && (sizeof(CONFIG_APP_SNTP_FALLBACK_SERVER) > 1)) {
		ret = query(CONFIG_APP_SNTP_FALLBACK_SERVER);
	}

	k_work_reschedule_for_queue(&clock_sync_work_q, k_work_delayable_from_work(work),
			  K_SECONDS(ret < 0 ? CONFIG_APP_SNTP_RETRY_INTERVAL_S
					    : CONFIG_APP_SNTP_RESYNC_INTERVAL_S));
}

static void net_event_handler(uint64_t event, struct net_if *iface, void *info,
			     size_t info_length, void *user_data)
{
	switch (event) {
	case NET_EVENT_L4_CONNECTED:
		k_work_reschedule_for_queue(&clock_sync_work_q, &clock_sync_work, K_NO_WAIT);
		break;
	case NET_EVENT_L4_DISCONNECTED:
		k_work_cancel_delayable(&clock_sync_work);
		break;
	default:
		break;
	}
}

NET_MGMT_REGISTER_EVENT_HANDLER(clock_sync_net_handler,
				NET_EVENT_L4_CONNECTED | NET_EVENT_L4_DISCONNECTED,
				net_event_handler, NULL);

static int clock_sync_init(void)
{
	k_work_queue_start(&clock_sync_work_q, clock_sync_stack,
			   K_THREAD_STACK_SIZEOF(clock_sync_stack),
			   K_LOWEST_APPLICATION_THREAD_PRIO, NULL);
	k_thread_name_set(k_work_queue_thread_get(&clock_sync_work_q), "clock_sync");

	return 0;
}

SYS_INIT(clock_sync_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
