/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef APP_MCP_H_
#define APP_MCP_H_

/* MCP サーバを起動する。PPP がつながる前に呼んでよい (待ち受けは全アドレス) */
int app_mcp_start(void);

#endif /* APP_MCP_H_ */
