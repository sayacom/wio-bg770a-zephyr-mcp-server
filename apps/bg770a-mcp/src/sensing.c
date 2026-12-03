/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * センシングタスク本体と、シェルの app start / stop / status。
 *
 * 動作中は一定間隔で全ソースを poll し、合間に sensing_submit() の依頼を処理する。
 * 止めている間 (app stop) はどちらもしないので、シェルからデバイスを自由に触れる。
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/clock.h>

#include "sensing.h"

LOG_MODULE_REGISTER(sensing, LOG_LEVEL_INF);

/* これより前の時刻は SNTP で合わせる前とみなす (2024-01-01) */
#define VALID_TIME_S 1704067200

struct sensing_req {
	/* NULL ならスレッドを起こすだけ */
	sensing_fn_t fn;
	void *arg;
	/* wait = true の依頼だけ。呼び出し元のスタックにある */
	struct k_sem *done;
	int *result;
};

K_MSGQ_DEFINE(sensing_msgq, sizeof(struct sensing_req), CONFIG_APP_SENSING_QUEUE_SIZE, 4);
static K_MUTEX_DEFINE(records_lock);
static atomic_t running = ATOMIC_INIT(IS_ENABLED(CONFIG_APP_SENSING_AUTOSTART));
/* init が成功したソース (セクション内の順番のビット) */
static uint32_t ready_sources;

static void record_update(struct sensing_record *rec, enum sensing_status status, double value,
			  int err)
{
	struct timespec ts;
	int64_t time_ms = 0;

	if ((sys_clock_gettime(SYS_CLOCK_REALTIME, &ts) == 0) && (ts.tv_sec >= VALID_TIME_S)) {
		time_ms = (int64_t)ts.tv_sec * MSEC_PER_SEC + ts.tv_nsec / NSEC_PER_MSEC;
	}

	k_mutex_lock(&records_lock, K_FOREVER);
	rec->status = status;
	rec->value = value;
	rec->err = err;
	rec->time_ms = time_ms;
	rec->uptime_ms = k_uptime_get();
	k_mutex_unlock(&records_lock);
}

void sensing_record_set(struct sensing_record *rec, double value)
{
	record_update(rec, SENSING_OK, value, 0);
}

void sensing_record_error(struct sensing_record *rec, int err)
{
	record_update(rec, SENSING_ERROR, 0.0, err);
}

int sensing_record_get(const char *name, struct sensing_record *out)
{
	STRUCT_SECTION_FOREACH(sensing_record, rec) {
		if (strcmp(rec->name, name) == 0) {
			k_mutex_lock(&records_lock, K_FOREVER);
			*out = *rec;
			k_mutex_unlock(&records_lock);
			return 0;
		}
	}

	return -ENOENT;
}

bool sensing_is_running(void)
{
	return atomic_get(&running) != 0;
}

int sensing_submit(sensing_fn_t fn, void *arg, bool wait)
{
	struct k_sem done;
	int result;
	struct sensing_req req = {
		.fn = fn,
		.arg = arg,
	};

	if (!wait) {
		return k_msgq_put(&sensing_msgq, &req, K_NO_WAIT);
	}

	k_sem_init(&done, 0, 1);
	req.done = &done;
	req.result = &result;
	k_msgq_put(&sensing_msgq, &req, K_FOREVER);
	k_sem_take(&done, K_FOREVER);

	return result;
}

static void wake(void)
{
	struct sensing_req req = {0};

	/* 一杯なら、すでに起きる理由があるので捨ててよい */
	(void)k_msgq_put(&sensing_msgq, &req, K_NO_WAIT);
}

static void handle_req(const struct sensing_req *req)
{
	int result = -EBUSY;

	if (req->fn == NULL) {
		return;
	}

	if (sensing_is_running()) {
		result = req->fn(req->arg);
	}

	if (req->done != NULL) {
		*req->result = result;
		k_sem_give(req->done);
	}
}

static void init_sources(void)
{
	int i = 0;

	STRUCT_SECTION_FOREACH(sensing_source, src) {
		__ASSERT(i < 32, "too many sensing sources");
		if ((src->init == NULL) || (src->init() == 0)) {
			ready_sources |= BIT(i);
		} else {
			LOG_WRN("%s: init failed", src->name);
		}
		i++;
	}
}

static void poll_sources(void)
{
	int i = 0;

	STRUCT_SECTION_FOREACH(sensing_source, src) {
		if ((ready_sources & BIT(i)) && (src->poll != NULL)) {
			src->poll();
		}
		i++;
	}
}

static void sensing_thread(void *p1, void *p2, void *p3)
{
	k_timepoint_t next_poll = sys_timepoint_calc(K_NO_WAIT);
	bool was_running = false;
	struct sensing_req req;

	init_sources();

	while (true) {
		bool is_running = sensing_is_running();
		k_timeout_t timeout = is_running ? sys_timepoint_timeout(next_poll) : K_FOREVER;

		if (is_running && !was_running) {
			LOG_INF("started");
		} else if (!is_running && was_running) {
			LOG_INF("stopped");
		}
		was_running = is_running;

		if (k_msgq_get(&sensing_msgq, &req, timeout) == 0) {
			handle_req(&req);
			continue;
		}

		poll_sources();
		next_poll = sys_timepoint_calc(K_MSEC(CONFIG_APP_SENSING_INTERVAL_MS));
	}
}

K_THREAD_DEFINE(sensing_tid, CONFIG_APP_SENSING_STACK_SIZE, sensing_thread, NULL, NULL, NULL,
		CONFIG_APP_SENSING_THREAD_PRIORITY, 0, 0);

static const char *status_str(enum sensing_status status)
{
	switch (status) {
	case SENSING_OK:
		return "ok";
	case SENSING_ERROR:
		return "error";
	default:
		return "no_data";
	}
}

static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
	atomic_set(&running, 1);
	wake();

	return 0;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	atomic_set(&running, 0);
	wake();

	return 0;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	int64_t now = k_uptime_get();

	shell_print(sh, "sensing: %s", sensing_is_running() ? "running" : "stopped");
	shell_print(sh, "%-20s %-8s %14s %-6s %8s  %s", "name", "status", "value", "unit", "age[s]",
		    "time");

	STRUCT_SECTION_FOREACH(sensing_record, rec) {
		struct sensing_record r;
		char value[16] = "-";
		char age[12] = "-";
		char time[32] = "-";

		sensing_record_get(rec->name, &r);

		if (r.status == SENSING_OK) {
			snprintf(value, sizeof(value), "%.3f", r.value);
		} else if (r.status == SENSING_ERROR) {
			snprintf(value, sizeof(value), "err %d", r.err);
		}

		if (r.status != SENSING_NO_DATA) {
			snprintf(age, sizeof(age), "%.1f", (double)MAX(now - r.uptime_ms, 0) / MSEC_PER_SEC);
		}

		if (r.time_ms != 0) {
			time_t t = r.time_ms / MSEC_PER_SEC;
			struct tm tm;

			gmtime_r(&t, &tm);
			strftime(time, sizeof(time), "%Y-%m-%dT%H:%M:%SZ", &tm);
		}

		shell_print(sh, "%-20s %-8s %14s %-6s %8s  %s", r.name, status_str(r.status), value,
			    r.unit, age, time);
	}

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_app,
	SHELL_CMD(start, NULL, "Start the sensing task", cmd_start),
	SHELL_CMD(stop, NULL, "Stop the sensing task (devices are free to use from the shell)",
		  cmd_stop),
	SHELL_CMD(status, NULL, "Show the sensing task state and records", cmd_status),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(app, &sub_app, "Application commands", NULL);
