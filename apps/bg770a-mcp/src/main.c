/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * Wio BG770A を MCP サーバにするアプリ。
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/ppp.h>

#include "mcp.h"

LOG_MODULE_REGISTER(bg770a_mcp, LOG_LEVEL_INF);

int main(void)
{
	LOG_INF("Wio BG770A MCP server (%s)", CONFIG_BOARD_TARGET);

	if (IS_ENABLED(CONFIG_APP_NET_AUTOSTART)) {
		struct net_if *iface = net_if_get_first_by_type(&NET_L2_GET_NAME(PPP));
		int ret;

		/*
		 * net_if_up → runtime PM でモデムの電源投入・登録・発信まで進む。
		 * 失敗や切断からの再接続はドライバが行う
		 */
		ret = net_if_up(iface);
		if (ret < 0) {
			LOG_ERR("net_if_up failed: %d", ret);
		}
	}

	if (IS_ENABLED(CONFIG_MCP_SERVER)) {
		int ret = app_mcp_start();

		if (ret < 0) {
			LOG_ERR("MCP server start failed: %d", ret);
		}
	}

	return 0;
}
