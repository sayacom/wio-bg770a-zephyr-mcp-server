/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * SORACOM Unified Endpoint (http://uni.soracom.io/) に値を送る。
 * SIM で認証されるのでデバイスに認証情報は要らない。どこに届くか
 * (Harvest Data 等) は SIM グループの設定で決まる。
 *
 * 送るのは状態が ok のレコードだけで、{"名前": 値, ...} の JSON にする。
 * 送りすぎないよう、前回から CONFIG_APP_UE_MIN_INTERVAL_S 秒は送らない。
 * 呼び出し元 (MCP のワーカー) のスレッドでブロックして送る。
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/http/client.h>
#include <zephyr/net/socket.h>

#include "sensing.h"
#include "unified_endpoint.h"

LOG_MODULE_REGISTER(unified_endpoint, LOG_LEVEL_INF);

#define UE_HOST "uni.soracom.io"
#define UE_PORT "80"
#define UE_TIMEOUT_MS 10000

static K_MUTEX_DEFINE(ue_lock);
static int64_t last_sent_ms;
static bool sent_once;

static int build_body(char *buf, size_t len, int *count)
{
	size_t pos = 0;
	int n;

	*count = 0;
	n = snprintf(buf, len, "{");

	STRUCT_SECTION_FOREACH(sensing_record, rec) {
		struct sensing_record r;

		sensing_record_copy(rec, &r);
		if (r.status != SENSING_OK) {
			continue;
		}

		pos += n;
		if (pos >= len) {
			return -ENOSPC;
		}
		n = snprintf(buf + pos, len - pos, "%s\"%s\":%.9g", (*count > 0) ? "," : "",
			     r.name, r.value);
		(*count)++;
	}

	pos += n;
	if (pos >= len) {
		return -ENOSPC;
	}
	n = snprintf(buf + pos, len - pos, "}");
	if (pos + n >= len) {
		return -ENOSPC;
	}

	return pos + n;
}

static int response_cb(struct http_response *rsp, enum http_final_call final_data,
		       void *user_data)
{
	uint16_t *status = user_data;

	if (final_data == HTTP_DATA_FINAL) {
		*status = rsp->http_status_code;
	}

	return 0;
}

static int post(const char *body, size_t body_len, uint16_t *status)
{
	struct zsock_addrinfo hints = {
		.ai_family = NET_AF_INET,
		.ai_socktype = NET_SOCK_STREAM,
	};
	struct zsock_addrinfo *res;
	uint8_t recv_buf[256];
	struct http_request req = {
		.method = HTTP_POST,
		.url = "/",
		.host = UE_HOST,
		.protocol = "HTTP/1.1",
		.content_type_value = "application/json",
		.payload = body,
		.payload_len = body_len,
		.response = response_cb,
		.recv_buf = recv_buf,
		.recv_buf_len = sizeof(recv_buf),
	};
	int sock;
	int ret;

	ret = zsock_getaddrinfo(UE_HOST, UE_PORT, &hints, &res);
	if (ret != 0) {
		LOG_WRN("Resolving %s failed: %d", UE_HOST, ret);
		return -EHOSTUNREACH;
	}

	sock = zsock_socket(res->ai_family, res->ai_socktype, NET_IPPROTO_TCP);
	if (sock < 0) {
		zsock_freeaddrinfo(res);
		return -errno;
	}

	ret = zsock_connect(sock, res->ai_addr, res->ai_addrlen);
	zsock_freeaddrinfo(res);
	if (ret < 0) {
		ret = -errno;
		goto out;
	}

	*status = 0;
	ret = http_client_req(sock, &req, UE_TIMEOUT_MS, status);
	if ((ret >= 0) && (*status == 0)) {
		ret = -EIO;
	}

out:
	zsock_close(sock);

	return (ret < 0) ? ret : 0;
}

int app_ue_send(char *result, size_t len)
{
	char body[512];
	uint16_t status;
	int count;
	int ret;

	k_mutex_lock(&ue_lock, K_FOREVER);

	if (sent_once) {
		int64_t elapsed_ms = k_uptime_get() - last_sent_ms;

		if (elapsed_ms < CONFIG_APP_UE_MIN_INTERVAL_S * MSEC_PER_SEC) {
			snprintf(result, len, "Too soon: wait %lld s (at most once per %d s)",
				 (CONFIG_APP_UE_MIN_INTERVAL_S * MSEC_PER_SEC - elapsed_ms) /
						 MSEC_PER_SEC + 1,
				 CONFIG_APP_UE_MIN_INTERVAL_S);
			ret = -EAGAIN;
			goto out;
		}
	}

	ret = build_body(body, sizeof(body), &count);
	if (ret < 0) {
		snprintf(result, len, "Too many values to send");
		goto out;
	}
	if (count == 0) {
		snprintf(result, len, "No values to send");
		ret = -ENODATA;
		goto out;
	}

	ret = post(body, ret, &status);
	if (ret < 0) {
		snprintf(result, len, "Sending failed: %d", ret);
		goto out;
	}

	/* 届かなかった送信は間隔の計算に入れない */
	last_sent_ms = k_uptime_get();
	sent_once = true;

	if ((status < 200) || (status >= 300)) {
		snprintf(result, len, "Unified Endpoint returned HTTP %u", status);
		ret = -EIO;
		goto out;
	}

	LOG_INF("Sent %d values (HTTP %u)", count, status);
	snprintf(result, len, "Sent %d values (HTTP %u): %s", count, status, body);
	ret = 0;

out:
	k_mutex_unlock(&ue_lock);

	return ret;
}
