/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * Wio BG770A を MCP サーバにするアプリ。
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(bg770a_mcp, LOG_LEVEL_INF);

int main(void)
{
	LOG_INF("Wio BG770A MCP server (%s)", CONFIG_BOARD_TARGET);

	return 0;
}
