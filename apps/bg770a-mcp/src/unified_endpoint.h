/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef APP_UNIFIED_ENDPOINT_H_
#define APP_UNIFIED_ENDPOINT_H_

#include <stddef.h>

/*
 * 状態が ok のレコードを Unified Endpoint に送る (ブロックする)。
 * 結果や断った理由を result に書く。間隔が短すぎるときは -EAGAIN
 */
int app_ue_send(char *result, size_t len);

#endif /* APP_UNIFIED_ENDPOINT_H_ */
