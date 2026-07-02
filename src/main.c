/*
 * Copyright (c) 2026 mycompany
 * SPDX-License-Identifier: Apache-2.0
 *
 * main.c — top-level init for the AN54LV-P15 controller.
 *
 * Starts the FLPR coprocessor, brings up IPC, the LIN UART, buttons and the
 * BLE/NUS stack with Just Works security, starts advertising, then idles. No
 * dk_buttons_and_leds: this runs on the custom board, not a DK. Logging goes
 * over RTT.
 */

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <bluetooth/services/nus.h>
#include <zephyr/settings/settings.h>

#include <zephyr/logging/log.h>

#define LOG_MODULE_NAME main
LOG_MODULE_REGISTER(LOG_MODULE_NAME, LOG_LEVEL_INF);

#include "flpr.h"
#include "lin.h"
#include "ble.h"
#include "btn.h"
#include "ipc.h"

int main(void) {
	int err;

	LOG_INF("AN54LV-P15 controller starting");

	/* ----- FLPR coprocessor -------------------------------------------- */
	/*
	 * Start the RISC-V coprocessor first, so its IPC endpoint is up to bond
	 * with ours. This replaces the automatic VPR launcher.
	 */
	flpr_start();

	/* ----- IPC --------------------------------------------------------- */
	err = ipc_init();
	if (err) {
		LOG_ERR("IPC init failed (err %d)", err);
		/* Not fatal for BLE bring-up; continue. */
	}

	/* ----- LIN --------------------------------------------------------- */
	err = lin_init();
	if (err) {
		LOG_ERR("LIN init failed (err %d)", err);
		/* Not fatal for BLE bring-up; continue. */
	}

	/* ----- Buttons ----------------------------------------------------- */
	err = btn_init();
	if (err) {
		LOG_ERR("btn init failed (err %d)", err);
	}

	/* ----- BLE / NUS --------------------------------------------------- */
	/*
	 * Register auth callbacks before bt_enable(). With Just Works the
	 * conn_auth_callbacks struct is empty (no display/confirm), which
	 * is exactly what selects Just Works pairing.
	 */
	if (IS_ENABLED(CONFIG_BT_NUS_SECURITY_ENABLED)) {
		err = bt_conn_auth_cb_register(&conn_auth_callbacks);
		if (err) {
			LOG_ERR("auth cb register failed (err %d)", err);
			return 0;
		}
		err = bt_conn_auth_info_cb_register(&conn_auth_info_callbacks);
		if (err) {
			LOG_ERR("auth info cb register failed (err %d)", err);
			return 0;
		}
	}

	err = bt_enable(NULL);
	if (err) {
		LOG_ERR("bt_enable failed (err %d)", err);
		return 0;
	}
	LOG_INF("Bluetooth initialized");

	/* Load bonding keys from flash so bonding persists across reboots */
	if (IS_ENABLED(CONFIG_SETTINGS)) {
		settings_load();
	}

	err = bt_nus_init(&nus_cb);
	if (err) {
		LOG_ERR("NUS init failed (err %d)", err);
		return 0;
	}

	k_work_init(&adv_work, adv_work_handler);
	advertising_start();

	/* ----- Idle -------------------------------------------------------- */
	/*
	 * No status LED in the pin map, so nothing to blink. Application work
	 * is driven by callbacks and, later, your own threads for buttons /
	 * CAN / ADC. Idle here.
	 */
	for (;;) {
		k_sleep(K_FOREVER);
	}
}
