/*
 * Copyright (c) 2026 mycompany
 * SPDX-License-Identifier: Apache-2.0
 *
 * ble.c — BLE init, connection management, NUS, and Just Works pairing.
 *
 * Changes from the Nordic peripheral_uart sample:
 *  - No UART bridge. NUS is kept purely as a BLE byte pipe.
 *  - bt_receive_cb (phone -> board) is a STUB: it logs what arrived and
 *    is where you will dispatch commands to your own logic later.
 *  - The old ble_write_thread that drained a UART FIFO is GONE. Instead
 *    ble_nus_send() lets application code push bytes to the phone.
 *  - Security is enabled with Just Works pairing (bonding, encrypted),
 *    so there is no passkey display and no accept/reject buttons yet.
 *  - No dk_buttons_and_leds. LEDs/buttons come from devicetree elsewhere.
 */

#include <zephyr/types.h>
#include <zephyr/kernel.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>

#include <bluetooth/services/nus.h>

#include <zephyr/logging/log.h>
#define LOG_MODULE_NAME ble
LOG_MODULE_REGISTER(LOG_MODULE_NAME, LOG_LEVEL_INF);

#include "ble.h"

#define DEVICE_NAME     CONFIG_BT_DEVICE_NAME
#define DEVICE_NAME_LEN (sizeof(DEVICE_NAME) - 1)

/* Active connection, kept so send/disconnect can reach it. */
static struct bt_conn *current_conn;

/* Advertising work item (deferred so adv start runs off callback ctx). */
struct k_work adv_work;

/* --------------------------------------------------------------------------
 * Advertisement data
 * -------------------------------------------------------------------------- */
static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA(BT_DATA_NAME_COMPLETE, DEVICE_NAME, DEVICE_NAME_LEN),
};

static const struct bt_data sd[] = {
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, BT_UUID_NUS_VAL),
};

/* --------------------------------------------------------------------------
 * Advertising
 * -------------------------------------------------------------------------- */
void adv_work_handler(struct k_work *work)
{
	int err = bt_le_adv_start(BT_LE_ADV_CONN_FAST_2,
				  ad, ARRAY_SIZE(ad),
				  sd, ARRAY_SIZE(sd));

	if (err) {
		LOG_ERR("Advertising failed to start (err %d)", err);
		return;
	}
	LOG_INF("Advertising successfully started");
}

void advertising_start(void)
{
	k_work_submit(&adv_work);
}

/* --------------------------------------------------------------------------
 * Connection callbacks
 * -------------------------------------------------------------------------- */
static void connected(struct bt_conn *conn, uint8_t err)
{
	char addr[BT_ADDR_LE_STR_LEN];

	if (err) {
		LOG_ERR("Connection failed, err 0x%02x %s",
			err, bt_hci_err_to_str(err));
		return;
	}

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_INF("Connected %s", addr);

	current_conn = bt_conn_ref(conn);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_INF("Disconnected: %s, reason 0x%02x %s",
		addr, reason, bt_hci_err_to_str(reason));

	if (current_conn) {
		bt_conn_unref(current_conn);
		current_conn = NULL;
	}
}

static void recycled_cb(void)
{
	LOG_INF("Connection object available. Restarting advertising.");
	advertising_start();
}

#ifdef CONFIG_BT_NUS_SECURITY_ENABLED
static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

	if (!err) {
		LOG_INF("Security changed: %s level %u", addr, level);
	} else {
		LOG_WRN("Security failed: %s level %u err %d %s",
			addr, level, err, bt_security_err_to_str(err));
	}
}
#endif /* CONFIG_BT_NUS_SECURITY_ENABLED */

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected        = connected,
	.disconnected     = disconnected,
	.recycled         = recycled_cb,
#ifdef CONFIG_BT_NUS_SECURITY_ENABLED
	.security_changed = security_changed,
#endif
};

/* --------------------------------------------------------------------------
 * Pairing callbacks — Just Works
 * --------------------------------------------------------------------------
 * No passkey display, no accept/reject buttons. The connection still
 * bonds and encrypts; it just does not prompt for a 6-digit confirmation.
 * An empty conn_auth_callbacks (no display/confirm methods) is what
 * selects Just Works. The info callbacks just log the pairing outcome.
 */
#if defined(CONFIG_BT_NUS_SECURITY_ENABLED)

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_INF("Pairing completed: %s, bonded: %d", addr, bonded);
}

static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	LOG_INF("Pairing failed: %s, reason %d %s",
		addr, reason, bt_security_err_to_str(reason));
}

/* Empty method set -> Just Works. Add .passkey_confirm + buttons later
 * to upgrade to numeric-comparison pairing. */
struct bt_conn_auth_cb conn_auth_callbacks;

struct bt_conn_auth_info_cb conn_auth_info_callbacks = {
	.pairing_complete = pairing_complete,
	.pairing_failed   = pairing_failed,
};

#else /* security disabled: empty no-op structs */

struct bt_conn_auth_cb      conn_auth_callbacks;
struct bt_conn_auth_info_cb conn_auth_info_callbacks;

#endif /* CONFIG_BT_NUS_SECURITY_ENABLED */

/* --------------------------------------------------------------------------
 * NUS receive  (phone -> board)
 * --------------------------------------------------------------------------
 * Fires when the phone writes bytes to NUS.
 */
static void ble_nus_receive(struct bt_conn *conn, const uint8_t *const data,
			    uint16_t len)
{
	ARG_UNUSED(conn);

	LOG_INF("NUS RX %u bytes", len);
	LOG_HEXDUMP_DBG(data, len, "nus rx");

	/* TODO: dispatch commands to application logic. */
}

struct bt_nus_cb nus_cb = {
	.received = ble_nus_receive,
};

/* --------------------------------------------------------------------------
 * NUS send  (board -> phone)
 * --------------------------------------------------------------------------
 * One call for application code to push bytes to the phone.
 */
K_MUTEX_DEFINE(nus_send_lock);

int ble_nus_send(const uint8_t *data, uint16_t len)
{
	if (!current_conn) {
		return -ENOTCONN;
	}

	k_mutex_lock(&nus_send_lock, K_FOREVER);
	int err = bt_nus_send(current_conn, data, len);
	if (err) {
		LOG_WRN("NUS send failed (err %d, len %u)", err, len);
	}
	k_mutex_unlock(&nus_send_lock);
	return err;
}