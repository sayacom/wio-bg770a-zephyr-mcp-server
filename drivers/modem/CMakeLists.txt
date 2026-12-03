# Copyright (c) 2026 Hisaya OKADA
# SPDX-License-Identifier: Apache-2.0

if(CONFIG_MODEM_QUECTEL_BG770_PPP)
  zephyr_library()
  zephyr_library_sources(quectel_bg770_ppp.c)
endif()
