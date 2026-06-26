#ifndef BLE_H_
#define BLE_H_

/*
 * ble.h — BLE symbols that main() needs to drive initialisation.
 *
 * NUS is kept as the BLE byte pipe to/from the phone. There is no UART
 * bridge: NUS receive and send connect to application logic instead.
 */

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/conn.h>
#include <bluetooth/services/nus.h>

/*
 * Auth callback tables, registered by main() before bt_enable().
 * With CONFIG_BT_NUS_SECURITY_ENABLED and Just Works pairing they are
 * populated; otherwise they are empty no-op structs.
 */
extern struct bt_conn_auth_cb      conn_auth_callbacks;
extern struct bt_conn_auth_info_cb conn_auth_info_callbacks;

/* NUS receive-callback table, passed to bt_nus_init() by main(). */
extern struct bt_nus_cb nus_cb;

/* Advertising work item + handler, initialised and kicked off by main(). */
extern struct k_work adv_work;
void adv_work_handler(struct k_work *work);
void advertising_start(void);

/*
 * Send a buffer to the connected phone over NUS. Thin wrapper around
 * bt_nus_send so application code (buttons, CAN, ADC) has one call to
 * push data out without touching BLE internals. Returns -ENOTCONN when
 * no phone is connected.
 */
int ble_nus_send(const uint8_t *data, uint16_t len);

#endif /* BLE_H_ */