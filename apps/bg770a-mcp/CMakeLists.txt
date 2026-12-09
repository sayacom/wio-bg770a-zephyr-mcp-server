# Copyright (c) 2026 Hisaya OKADA
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.28.0)

# Grove センサ等の snippet (snippets/<name>/)。west build -S <name> で選ぶ
list(APPEND SNIPPET_ROOT ${CMAKE_CURRENT_LIST_DIR})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(bg770a_mcp)

target_sources(app PRIVATE
	src/main.c
	src/clock_sync.c
	src/bootloader.c
	src/sensing.c
)
target_sources_ifdef(CONFIG_MCP_SERVER app PRIVATE src/mcp.c)
target_sources_ifdef(CONFIG_APP_UNIFIED_ENDPOINT app PRIVATE src/unified_endpoint.c)

# センサ等のソース (Kconfig で選ぶ)
target_sources_ifdef(CONFIG_APP_SOURCE_DIE_TEMP app PRIVATE src/sources/die_temp.c)
target_sources_ifdef(CONFIG_APP_SOURCE_ACCEL app PRIVATE src/sources/accel.c)
target_sources_ifdef(CONFIG_APP_SOURCE_HYGROMETER app PRIVATE src/sources/hygrometer.c)
target_sources_ifdef(CONFIG_APP_SOURCE_BAROMETER app PRIVATE src/sources/barometer.c)
target_sources_ifdef(CONFIG_APP_SOURCE_GNSS app PRIVATE src/sources/gnss.c)
target_sources_ifdef(CONFIG_APP_SOURCE_DISTANCE app PRIVATE src/sources/distance.c)
if(CONFIG_APP_SOURCE_BUTTON OR CONFIG_APP_SOURCE_GROVE_KEYS)
  target_sources(app PRIVATE src/sources/keys.c)
endif()
if(CONFIG_APP_OUTPUT_LED OR CONFIG_APP_OUTPUT_GROVE)
  target_sources(app PRIVATE src/sources/gpio_outputs.c)
endif()
target_sources_ifdef(CONFIG_APP_OUTPUT_GROVE_PWM app PRIVATE src/sources/pwm_outputs.c)

# SENSING_SOURCE_DEFINE / SENSING_OUTPUT_DEFINE / SENSING_RECORD_DEFINE の置き場所
zephyr_linker_sources(SECTIONS sensing-sections-rom.ld)
zephyr_linker_sources(DATA_SECTIONS sensing-sections-ram.ld)
