# Copyright (c) 2026 Hisaya OKADA
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.28.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(bg770a_mcp)

target_sources(app PRIVATE
	src/main.c
	src/clock_sync.c
	src/bootloader.c
)
