/*
 * Copyright (c) 2026 Hisaya OKADA
 * SPDX-License-Identifier: Apache-2.0
 *
 * シェルの bootloader コマンド: Adafruit nRF52 Bootloader の UF2 モード
 * (BOOT ドライブ) で再起動する。RESET の 2 回押しの代わりに使う。
 */

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>

/* GPREGRET にこの値を入れてリセットするとブートローダが UF2 モードで起動する */
#define DFU_MAGIC_UF2_RESET 0x57

static int cmd_bootloader(const struct shell *sh, size_t argc, char **argv)
{
	shell_print(sh, "Rebooting into UF2 bootloader");
	/* 上のメッセージを USB に出し切るまで待つ */
	k_sleep(K_MSEC(100));

	nrf_power_gpregret_set(NRF_POWER, 0, DFU_MAGIC_UF2_RESET);
	sys_reboot(SYS_REBOOT_COLD);

	return 0;
}

SHELL_CMD_REGISTER(bootloader, NULL, "Reboot into the UF2 bootloader", cmd_bootloader);
