# Copyright (c) 2026 Hisaya OKADA
# SPDX-License-Identifier: Apache-2.0

if(CONFIG_GROVE_ULTRASONIC_RANGER)
  zephyr_library()
  zephyr_library_sources(grove_ultrasonic_ranger.c)
endif()
