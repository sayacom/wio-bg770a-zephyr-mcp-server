/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * MCP サーバ (Streamable HTTP, CONFIG_MCP_HTTP_PORT)。センシングタスクのレコードを
 * ツールで返す。ツールは MCP のワーカースレッドで動くので、レコードはコピーして読む。
 *
 * - list_sensors: 全レコードを 1 行ずつ (名前: 値 単位)
 * - get_sensor:   名前を指定して 1 件を JSON で (経過時間と取得時刻つき)
 * - control:      出力 (LED、ブザー等) を on / off する。duration_ms で自動的に off
 * - send_to_unified_endpoint: 今の値を SORACOM Unified Endpoint に送る (60 秒に 1 回まで)
 *
 * v4.5 の MCP ライブラリはツールの結果を 255 バイトで切る (mcp_json.h の
 * MCP_MAX_TEXT_LEN) ので、list_sensors は収まらない分を offset で続きから返す。
 * ツールの description はエスケープされずに JSON に入るので " を書かない。
 * ツールの説明の合計にも上限がある (下の list_sensors_tool の前のコメント)。
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/data/json.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/mcp/mcp_server.h>
#include <zephyr/net/mcp/mcp_server_http.h>

#include "sensing.h"
#include "unified_endpoint.h"

LOG_MODULE_REGISTER(app_mcp, LOG_LEVEL_INF);

#define ARGS_MAX_LEN 128
/* ライブラリの MCP_MAX_TEXT_LEN (256) に終端の分を残す */
#define RESULT_MAX_LEN 255

static mcp_server_ctx_t server;

struct out_buf {
	char *buf;
	size_t len;
	size_t pos;
};

static void out_append(struct out_buf *out, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (out->pos >= out->len) {
		return;
	}

	va_start(ap, fmt);
	n = vsnprintf(out->buf + out->pos, out->len - out->pos, fmt, ap);
	va_end(ap);

	out->pos = MIN(out->pos + MAX(n, 0), out->len);
}

static void record_to_json(struct out_buf *out, const struct sensing_record *rec)
{
	struct sensing_record r;

	sensing_record_copy(rec, &r);

	out_append(out, "{\"name\":\"%s\",\"status\":\"%s\"", r.name,
		   sensing_status_str(r.status));

	if (r.status == SENSING_OK) {
		out_append(out, ",\"value\":%.9g", r.value);
	} else if (r.status == SENSING_ERROR) {
		out_append(out, ",\"error\":%d", r.err);
	}

	if (r.unit[0] != '\0') {
		out_append(out, ",\"unit\":\"%s\"", r.unit);
	}

	if (r.status != SENSING_NO_DATA) {
		out_append(out, ",\"age_s\":%.1f",
			   (double)MAX(k_uptime_get() - r.uptime_ms, 0) / MSEC_PER_SEC);
	}

	if (r.time_ms != 0) {
		char time[32];

		sensing_format_time(r.time_ms, time, sizeof(time));
		out_append(out, ",\"time\":\"%s\"", time);
	}

	out_append(out, "}");
}

static int respond(const char *execution_token, const char *text, bool is_error)
{
	struct mcp_tool_message msg = {
		.type = MCP_USR_TOOL_RESPONSE,
		.data = (void *)text,
		.length = strlen(text),
		.is_error = is_error,
	};

	return mcp_server_submit_tool_message(server, &msg, execution_token);
}

static int cancel_ack(const char *execution_token)
{
	struct mcp_tool_message msg = {
		.type = MCP_USR_TOOL_CANCEL_ACK,
	};

	return mcp_server_submit_tool_message(server, &msg, execution_token);
}

static void record_to_line(struct out_buf *out, const struct sensing_record *rec)
{
	struct sensing_record r;

	sensing_record_copy(rec, &r);

	if (r.status == SENSING_OK) {
		out_append(out, "%s: %.9g%s%s\n", r.name, r.value, (r.unit[0] != '\0') ? " " : "",
			   r.unit);
	} else if (r.status == SENSING_ERROR) {
		out_append(out, "%s: error %d\n", r.name, r.err);
	} else {
		out_append(out, "%s: no_data\n", r.name);
	}
}

struct list_sensors_args {
	int32_t offset;
};

static const struct json_obj_descr list_sensors_args_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct list_sensors_args, offset, JSON_TOK_NUMBER),
};

static int list_sensors_cb(enum mcp_tool_event_type event, const char *arguments,
			   const char *execution_token)
{
	char args_buf[ARGS_MAX_LEN];
	char buf[RESULT_MAX_LEN + 1];
	struct out_buf out = {.buf = buf, .len = sizeof(buf)};
	struct list_sensors_args args = {0};
	/* 「続きあり」の行の分を空けておく */
	const size_t reserve = 32;
	int count;
	int i = 0;

	if (event == MCP_TOOL_CANCEL_REQUEST) {
		return cancel_ack(execution_token);
	}

	if ((arguments != NULL) && (strlen(arguments) < sizeof(args_buf))) {
		strcpy(args_buf, arguments);
		(void)json_obj_parse(args_buf, strlen(args_buf), list_sensors_args_descr,
				     ARRAY_SIZE(list_sensors_args_descr), &args);
	}

	STRUCT_SECTION_COUNT(sensing_record, &count);

	if (args.offset == 0) {
		out_append(&out, "sensing %s\n", sensing_is_running() ? "running" : "stopped");
	}

	STRUCT_SECTION_FOREACH(sensing_record, rec) {
		size_t pos = out.pos;

		if (i++ < args.offset) {
			continue;
		}

		record_to_line(&out, rec);
		if (out.pos + reserve <= out.len) {
			continue;
		}
		/* 最後の行がそのまま収まったならそれでよい */
		if ((i == count) && (out.pos < out.len - 1)) {
			break;
		}

		/* 収まらなかった行は消して、続きの位置を知らせる */
		out.pos = pos;
		out.buf[pos] = '\0';
		out_append(&out, "more: call with offset %d\n", i - 1);
		break;
	}

	return respond(execution_token, buf, false);
}

struct get_sensor_args {
	const char *name;
};

static const struct json_obj_descr get_sensor_args_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct get_sensor_args, name, JSON_TOK_STRING),
};

static int get_sensor_cb(enum mcp_tool_event_type event, const char *arguments,
			 const char *execution_token)
{
	char args_buf[ARGS_MAX_LEN];
	char buf[RESULT_MAX_LEN + 1];
	struct out_buf out = {.buf = buf, .len = sizeof(buf)};
	struct get_sensor_args args = {0};
	int ret;

	if (event == MCP_TOOL_CANCEL_REQUEST) {
		return cancel_ack(execution_token);
	}

	if ((arguments == NULL) || (strlen(arguments) >= sizeof(args_buf))) {
		return respond(execution_token, "Missing or too long arguments", true);
	}

	/* json_obj_parse は入力を書き換えるのでコピーしてから */
	strcpy(args_buf, arguments);
	ret = json_obj_parse(args_buf, strlen(args_buf), get_sensor_args_descr,
			     ARRAY_SIZE(get_sensor_args_descr), &args);
	if ((ret < 0) || !(ret & BIT(0)) || (args.name == NULL)) {
		return respond(execution_token, "Argument \"name\" is required", true);
	}

	STRUCT_SECTION_FOREACH(sensing_record, rec) {
		if (strcmp(rec->name, args.name) == 0) {
			record_to_json(&out, rec);
			return respond(execution_token, buf, false);
		}
	}

	snprintf(buf, sizeof(buf), "No such sensor: %s (see list_sensors)", args.name);

	return respond(execution_token, buf, true);
}

struct control_args {
	const char *device;
	const char *action;
	int32_t duration_ms;
};

static const struct json_obj_descr control_args_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct control_args, device, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct control_args, action, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct control_args, duration_ms, JSON_TOK_NUMBER),
};

static int control_cb(enum mcp_tool_event_type event, const char *arguments,
		      const char *execution_token)
{
	char args_buf[ARGS_MAX_LEN];
	char buf[RESULT_MAX_LEN + 1];
	struct control_args args = {0};
	bool on;
	int ret;

	if (event == MCP_TOOL_CANCEL_REQUEST) {
		return cancel_ack(execution_token);
	}

	if ((arguments == NULL) || (strlen(arguments) >= sizeof(args_buf))) {
		return respond(execution_token, "Missing or too long arguments", true);
	}

	strcpy(args_buf, arguments);
	ret = json_obj_parse(args_buf, strlen(args_buf), control_args_descr,
			     ARRAY_SIZE(control_args_descr), &args);
	if ((ret < 0) || (args.device == NULL) || (args.action == NULL)) {
		return respond(execution_token, "Arguments device and action are required", true);
	}

	if (strcmp(args.action, "on") == 0) {
		on = true;
	} else if (strcmp(args.action, "off") == 0) {
		on = false;
	} else {
		return respond(execution_token, "action must be on or off", true);
	}

	if (args.duration_ms < 0) {
		return respond(execution_token, "duration_ms must not be negative", true);
	}

	ret = sensing_output_set(args.device, on, args.duration_ms);
	if (ret == -ENOENT) {
		snprintf(buf, sizeof(buf), "No such device: %s", args.device);
		return respond(execution_token, buf, true);
	} else if (ret == -EBUSY) {
		return respond(execution_token, "Sensing is stopped on the device", true);
	} else if (ret < 0) {
		snprintf(buf, sizeof(buf), "Failed to switch %s: %d", args.device, ret);
		return respond(execution_token, buf, true);
	}

	if (on && (args.duration_ms > 0)) {
		snprintf(buf, sizeof(buf), "%s on for %d ms", args.device, args.duration_ms);
	} else {
		snprintf(buf, sizeof(buf), "%s %s", args.device, args.action);
	}

	return respond(execution_token, buf, false);
}

static int send_to_ue_cb(enum mcp_tool_event_type event, const char *arguments,
			 const char *execution_token)
{
	char buf[RESULT_MAX_LEN + 1];
	int ret;

	if (event == MCP_TOOL_CANCEL_REQUEST) {
		return cancel_ack(execution_token);
	}

	ret = app_ue_send(buf, sizeof(buf));

	return respond(execution_token, buf, ret < 0);
}

/*
 * tools/list は全ツールの name / description / inputSchema を 1024 バイト
 * (mcp_json.h の MCP_MAX_JSON_CHUNK_LEN) に詰める。超えると応答が返らないので短く書く
 */
static struct mcp_tool_record list_sensors_tool = {
	.metadata = {
		.name = "list_sensors",
		.input_schema = "{\"type\":\"object\",\"properties\":{\"offset\":{\"type\":"
				"\"integer\"}}}",
		.description = "Every sensor and output, one per line as name: value unit "
			       "(or no_data / error code). If the last line is more, call again "
			       "with that offset.",
	},
	.callback = list_sensors_cb,
};

static struct mcp_tool_record get_sensor_tool = {
	.metadata = {
		.name = "get_sensor",
		.input_schema = "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":"
				"\"string\"}},\"required\":[\"name\"]}",
		.description = "One sensor or output by name as JSON with status, value, unit, "
			       "age_s and time (UTC).",
	},
	.callback = get_sensor_cb,
};

/* 出力の名前は snippet で変わるので、description と inputSchema は起動時に作る */
static struct mcp_tool_record control_tool = {
	.metadata = {
		.name = "control",
	},
	.callback = control_cb,
};

static int control_tool_build(void)
{
	struct mcp_tool_metadata *md = &control_tool.metadata;
	struct out_buf desc = {.buf = md->description, .len = sizeof(md->description)};
	struct out_buf schema = {.buf = md->input_schema, .len = sizeof(md->input_schema)};
	bool first = true;

	out_append(&desc, "Switch an output (");
	out_append(&schema, "{\"type\":\"object\",\"properties\":{\"device\":{\"enum\":[");

	STRUCT_SECTION_FOREACH(sensing_output, out) {
		out_append(&desc, "%s%s", first ? "" : ", ", out->name);
		out_append(&schema, "%s\"%s\"", first ? "" : ",", out->name);
		first = false;
	}

	out_append(&desc, ") on or off. duration_ms turns it off after that time; Grove "
			  "outputs stop after %d ms anyway.",
		   CONFIG_APP_GROVE_OUTPUT_MAX_ON_MS);
	out_append(&schema, "]},\"action\":{\"enum\":[\"on\",\"off\"]},\"duration_ms\":"
			    "{\"type\":\"integer\"}},\"required\":[\"device\",\"action\"]}");

	return ((desc.pos < desc.len) && (schema.pos < schema.len)) ? 0 : -ENOSPC;
}

static struct mcp_tool_record send_to_ue_tool = {
	.metadata = {
		.name = "send_to_unified_endpoint",
		.input_schema = "{\"type\":\"object\",\"properties\":{}}",
		.description = "Send the ok values to SORACOM (e.g. Harvest Data). Once per "
			       STRINGIFY(CONFIG_APP_UE_MIN_INTERVAL_S) " s at most.",
	},
	.callback = send_to_ue_cb,
};

int app_mcp_start(void)
{
	int outputs;
	int ret;

	server = mcp_server_init();
	if (server == NULL) {
		return -ENOMEM;
	}

	ret = mcp_server_http_init(server);
	if (ret < 0) {
		return ret;
	}

	ret = mcp_server_add_tool(server, &list_sensors_tool);
	if (ret == 0) {
		ret = mcp_server_add_tool(server, &get_sensor_tool);
	}
	STRUCT_SECTION_COUNT(sensing_output, &outputs);
	if ((ret == 0) && (outputs > 0)) {
		ret = control_tool_build();
		if (ret == 0) {
			ret = mcp_server_add_tool(server, &control_tool);
		}
	}
	if ((ret == 0) && IS_ENABLED(CONFIG_APP_UNIFIED_ENDPOINT)) {
		ret = mcp_server_add_tool(server, &send_to_ue_tool);
	}
	if (ret < 0) {
		return ret;
	}

	ret = mcp_server_start(server);
	if (ret < 0) {
		return ret;
	}

	return mcp_server_http_start(server);
}
