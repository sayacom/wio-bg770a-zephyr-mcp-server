/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * センシングタスク: アプリの IO を 1 本のスレッドに集める。
 *
 * - 値は「レコード」(名前・値・単位・いつ取ったか・状態) として持つ。
 *   SENSING_RECORD_DEFINE で定義し、ソースが sensing_record_set() 等で更新する。
 * - デバイスを読む処理は「ソース」として SENSING_SOURCE_DEFINE で登録する。
 *   init / poll はセンシングタスクのスレッドで呼ばれる。
 * - 他のスレッド (input のコールバック、MCP のワーカー等) からは
 *   sensing_submit() でセンシングタスクに処理を依頼する。
 */

#ifndef APP_SENSING_H_
#define APP_SENSING_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/iterable_sections.h>

enum sensing_status {
	/* まだ一度も取れていない */
	SENSING_NO_DATA,
	SENSING_OK,
	/* 直近の読み取りが失敗した (値は持たない) */
	SENSING_ERROR,
};

struct sensing_record {
	const char *name;
	const char *unit;
	enum sensing_status status;
	double value;
	/* 取得時刻 (Unix 時刻 ms)。時刻が合う前に取った値は 0 */
	int64_t time_ms;
	/* 取得時の起動からの経過 ms */
	int64_t uptime_ms;
	/* ドライバ等のエラーコード (status が SENSING_ERROR のとき) */
	int err;
};

#define SENSING_RECORD_DEFINE(_var, _name, _unit)                                                  \
	STRUCT_SECTION_ITERABLE(sensing_record, _var) = {                                          \
		.name = _name,                                                                     \
		.unit = _unit,                                                                     \
		.status = SENSING_NO_DATA,                                                         \
	}

struct sensing_source {
	const char *name;
	/* 起動時に 1 回。負の値を返したソースは poll されない */
	int (*init)(void);
	/* 動作中、CONFIG_APP_SENSING_INTERVAL_MS ごと。NULL なら呼ばない */
	void (*poll)(void);
};

#define SENSING_SOURCE_DEFINE(_var, _name, _init, _poll)                                           \
	static const STRUCT_SECTION_ITERABLE(sensing_source, _var) = {                             \
		.name = _name,                                                                     \
		.init = _init,                                                                     \
		.poll = _poll,                                                                     \
	}

/* 以下のレコード更新はセンシングタスクのスレッドから呼ぶ */
void sensing_record_set(struct sensing_record *rec, double value);
void sensing_record_error(struct sensing_record *rec, int err);

/* 名前でレコードを探してコピーする。見つからなければ -ENOENT */
int sensing_record_get(const char *name, struct sensing_record *out);

typedef int (*sensing_fn_t)(void *arg);

/*
 * センシングタスクのスレッドで fn(arg) を実行する。
 * wait が false なら投げるだけで、戻り値は投入の成否 (キューが一杯なら -ENOMSG)。
 * true なら実行を待って fn の戻り値を返す。タスクが止まっている間は実行せず -EBUSY。
 * センシングタスク自身から wait = true で呼んではいけない。
 */
int sensing_submit(sensing_fn_t fn, void *arg, bool wait);

bool sensing_is_running(void);

#endif /* APP_SENSING_H_ */
