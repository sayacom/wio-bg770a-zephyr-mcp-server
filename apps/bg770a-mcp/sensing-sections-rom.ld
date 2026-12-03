/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(sensing_source, Z_LINK_ITERABLE_SUBALIGN)
ITERABLE_SECTION_ROM(sensing_output, Z_LINK_ITERABLE_SUBALIGN)
