# BLE with NCS and Zephyr — A Practical Guide

This guide covers everything you need to set up Bluetooth Low Energy in an NCS
application using the Zephyr BLE stack. It tracks what belongs in `prj.conf`,
what belongs in your C code, and why each piece is there.

---

## 1. How the Stack Is Organised

The Zephyr BLE stack sits between your application and the radio hardware. Your
app talks to it through the Zephyr BLE API (`zephyr/bluetooth/`). The stack
handles the radio, timing, and protocol details. You only deal with the parts
that matter to your application: advertising, connections, and data.

```
Your Application
      |
Zephyr BLE API  (bt_enable, bt_le_adv_start, bt_gatt_notify, ...)
      |
Zephyr BLE Stack  (handles GAP, GATT, L2CAP, HCI internally)
      |
Radio Hardware
```

There are two vocabulary layers worth keeping straight from the start:

- **GAP** (Generic Access Profile) governs advertising and connecting. This is
  how devices find each other and establish a link.
- **GATT** (Generic Attribute Profile) governs data exchange over an established
  connection. This is how services and characteristics work.

---

## 2. `prj.conf` — Enabling BLE

Before writing any C code, BLE has to be switched on via Kconfig.

```kconfig
# prj.conf

# Enable the Bluetooth subsystem
CONFIG_BT=y

# Enable the peripheral role (advertising, accepting connections)
CONFIG_BT_PERIPHERAL=y

# Device name advertised over BLE
CONFIG_BT_DEVICE_NAME="MyDevice"

# Maximum number of simultaneous connections
CONFIG_BT_MAX_CONN=1

# Maximum TX power (dBm). Check your chip's datasheet for the valid range.
CONFIG_BT_CTLR_TX_PWR_PLUS_8=y

# Enable settings storage (needed to persist bonds/pairings across resets)
CONFIG_SETTINGS=y
CONFIG_BT_SETTINGS=y
CONFIG_FLASH=y
CONFIG_FLASH_PAGE_LAYOUT=y
CONFIG_FLASH_MAP=y
CONFIG_NVS=y
```

If you are using the Nordic UART Service (NUS) specifically, add:

```kconfig
# NUS service from the NCS library
CONFIG_BT_NUS=y

# Stack size for the thread that reads UART and sends over BLE
CONFIG_BT_NUS_THREAD_STACK_SIZE=1024

# Logging
CONFIG_LOG=y
CONFIG_BT_NUS_LOG_LEVEL_DBG=y
```

**Rule of thumb:** `prj.conf` enables features and sets constants. The C code
then uses those features. If something compiles but a `bt_*` function is
missing, you almost certainly need a `CONFIG_BT_*=y` line.

---

## 3. Initialisation — `bt_enable()`

The first thing your `main()` must do is start the BLE stack. Everything else
depends on this.

```c
#include <zephyr/bluetooth/bluetooth.h>

static void bt_ready(int err)
{
    if (err) {
        printk("BLE init failed, err %d\n", err);
        return;
    }

    printk("BLE stack ready\n");

    /* Start advertising here, or from main() after bt_enable returns. */
    advertising_start();
}

int main(void)
{
    int err = bt_enable(bt_ready);
    if (err) {
        printk("bt_enable failed, err %d\n", err);
        return 0;
    }

    /* If you use settings (bonds, pairings), load them now. */
    settings_load();

    /* ... rest of your application ... */
}
```

`bt_enable()` takes a callback. The callback fires when the stack is ready.
You can pass `NULL` and check `bt_enable()`'s return value if you prefer
synchronous-style code, but the callback pattern is more common in NCS samples.

---

## 4. Advertising

Advertising is how a peripheral announces itself so a central can find and
connect to it. You build two data structures — the advertising data (AD) and
the scan response data (SD) — then start advertising.

### 4.1 What goes in AD vs SD

| Structure | Purpose | Size limit |
|-----------|---------|------------|
| AD (advertising data) | Always sent in every advertising packet. Put flags and your service UUID here. | 31 bytes |
| SD (scan response data) | Sent only when a central explicitly scans. Put the device name here. | 31 bytes |

Splitting them this way lets you fit more in each packet.

### 4.2 Defining the data

```c
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/uuid.h>
#include <bluetooth/services/nus.h>   /* For BT_UUID_NUS_SERVICE */

/* Advertising data: flags + NUS service UUID */
static const struct bt_data ad[] = {
    BT_DATA_BYTES(BT_DATA_FLAGS,
                  (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
    BT_DATA_BYTES(BT_DATA_UUID128_ALL, BT_UUID_NUS_VAL),
};

/* Scan response data: full device name */
static const struct bt_data sd[] = {
    BT_DATA(BT_DATA_NAME_COMPLETE,
            CONFIG_BT_DEVICE_NAME,
            sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};
```

`BT_DATA_FLAGS` tells centrals this device is discoverable and BLE-only.
`BT_DATA_UUID128_ALL` lists the 128-bit service UUID so the central knows what
services this peripheral offers before even connecting.

### 4.3 Starting advertising

```c
static void advertising_start(void)
{
    int err = bt_le_adv_start(
        BT_LE_ADV_CONN,          /* connectable, undirected advertising */
        ad, ARRAY_SIZE(ad),      /* advertising data */
        sd, ARRAY_SIZE(sd)       /* scan response data */
    );

    if (err) {
        printk("Advertising failed to start, err %d\n", err);
        return;
    }

    printk("Advertising as \"%s\"\n", CONFIG_BT_DEVICE_NAME);
}
```

`BT_LE_ADV_CONN` is a macro that sets up standard connectable advertising
parameters (100 ms interval, no whitelist). You can pass a custom
`struct bt_le_adv_param` instead if you need different intervals or directed
advertising.

---

## 5. Connection Management

When a central connects, Zephyr fires a callback. You register this callback
through a connection callback struct. This is how you track the active
connection and react to disconnect events.

### 5.1 Registering connection callbacks

```c
#include <zephyr/bluetooth/conn.h>

/* Keep a reference to the current connection. */
static struct bt_conn *current_conn;

static void connected(struct bt_conn *conn, uint8_t err)
{
    if (err) {
        printk("Connection failed, err %u\n", err);
        return;
    }

    printk("Connected\n");
    current_conn = bt_conn_ref(conn); /* increment ref count so the pointer stays valid */
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
    printk("Disconnected, reason %u\n", reason);

    if (current_conn) {
        bt_conn_unref(current_conn); /* decrement ref count */
        current_conn = NULL;
    }
}

/* Bundle the callbacks into a struct and register it. */
BT_CONN_CB_DEFINE(conn_callbacks) = {
    .connected    = connected,
    .disconnected = disconnected,
};
```

`bt_conn_ref()` and `bt_conn_unref()` manage the connection object's lifetime.
Always call `bt_conn_ref()` when you store the pointer and `bt_conn_unref()`
when you are done with it. Missing the unref leaks memory.

### 5.2 Restarting advertising after disconnect

A peripheral stops advertising once a central connects. You almost always want
to restart it after a disconnect so the device becomes discoverable again.

```c
static void disconnected(struct bt_conn *conn, uint8_t reason)
{
    printk("Disconnected, reason %u\n", reason);

    if (current_conn) {
        bt_conn_unref(current_conn);
        current_conn = NULL;
    }

    advertising_start(); /* make the device visible again */
}
```

---

## 6. GATT — Services and Characteristics

GATT is the data layer. Once a connection exists, all data exchange goes through
GATT. The model is simple: a peripheral hosts **services**, each service
contains **characteristics**, and each characteristic holds a value.

```
Service  (e.g. Nordic UART Service)
  ├── Characteristic: TX  (peripheral → central, via notifications)
  └── Characteristic: RX  (central → peripheral, via writes)
```

A **notification** is the peripheral pushing data to the central without being
asked. A **write** is the central sending data to the peripheral. These are the
two main data paths.

### 6.1 Defining a custom service in C

Zephyr provides macros to declare services and characteristics statically. This
is the most common pattern in NCS samples.

```c
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

/* Define your service and characteristic UUIDs.
 * Use any 128-bit UUID generator (e.g. https://www.uuidgenerator.net/).
 */
#define MY_SERVICE_UUID \
    BT_UUID_128_ENCODE(0x12345678, 0x1234, 0x5678, 0x1234, 0x56789abcdef0)

#define MY_CHAR_UUID \
    BT_UUID_128_ENCODE(0x12345678, 0x1234, 0x5678, 0x1234, 0x56789abcdef1)

static struct bt_uuid_128 my_service_uuid = BT_UUID_INIT_128(MY_SERVICE_UUID);
static struct bt_uuid_128 my_char_uuid    = BT_UUID_INIT_128(MY_CHAR_UUID);

/* Buffer that holds the characteristic value. */
static uint8_t char_value[20];

/* Read callback: called when the central reads the characteristic. */
static ssize_t read_char(struct bt_conn *conn,
                         const struct bt_gatt_attr *attr,
                         void *buf, uint16_t len, uint16_t offset)
{
    return bt_gatt_attr_read(conn, attr, buf, len, offset,
                             char_value, sizeof(char_value));
}

/* Write callback: called when the central writes to the characteristic. */
static ssize_t write_char(struct bt_conn *conn,
                          const struct bt_gatt_attr *attr,
                          const void *buf, uint16_t len,
                          uint16_t offset, uint8_t flags)
{
    if (len > sizeof(char_value)) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
    }

    memcpy(char_value, buf, len);
    printk("Received %d bytes from central\n", len);

    return len;
}

/* Declare the service and its characteristics. */
BT_GATT_SERVICE_DEFINE(my_service,
    BT_GATT_PRIMARY_SERVICE(&my_service_uuid),
    BT_GATT_CHARACTERISTIC(&my_char_uuid.uuid,
                           BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE |
                           BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ | BT_GATT_PERM_WRITE,
                           read_char, write_char, char_value),
    BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);
```

`BT_GATT_CCC` is the Client Characteristic Configuration descriptor. A central
must write to it to enable notifications. Without this descriptor in the
service definition, notifications never reach the central.

---

## 7. Using the Nordic UART Service (NUS)

Rather than defining your own service, you can use the NUS library that comes
with NCS. NUS gives you two characteristics — TX (peripheral to central via
notifications) and RX (central to peripheral via writes) — and handles the GATT
plumbing for you.

### 7.1 Initialising NUS

```c
#include <bluetooth/services/nus.h>

/* Called when data arrives from the central (written to the RX characteristic). */
static void nus_received(struct bt_conn *conn,
                         const uint8_t *const data, uint16_t len)
{
    printk("Received %d bytes: %.*s\n", len, len, data);

    /* Do something with the data — forward to UART, process a command, etc. */
}

static struct bt_nus_cb nus_cb = {
    .received = nus_received,
};

int main(void)
{
    int err = bt_enable(NULL);
    if (err) {
        return 0;
    }

    err = bt_nus_init(&nus_cb);
    if (err) {
        printk("Failed to init NUS, err %d\n", err);
        return 0;
    }

    advertising_start();
    /* ... */
}
```

`bt_nus_init()` registers the NUS GATT service and wires up your callback.
The callback fires every time the connected central writes data to the RX
characteristic.

---

## 8. Sending Data — Peripheral to Central

To send data from the peripheral to the central, you use GATT notifications.
The central must have subscribed to notifications by writing to the CCC
descriptor first, but NUS handles that for you automatically.

### 8.1 Sending with NUS

```c
void send_data_over_ble(const uint8_t *data, uint16_t len)
{
    if (!current_conn) {
        printk("No connection, cannot send\n");
        return;
    }

    int err = bt_nus_send(current_conn, data, len);
    if (err) {
        printk("bt_nus_send failed, err %d\n", err);
    }
}
```

`bt_nus_send()` sends the data as a notification on the TX characteristic.
The maximum payload per call is limited by the ATT MTU, which defaults to 20
bytes but can be negotiated up to 244 bytes with MTU exchange. The NUS sample
tracks this limit and fragments data accordingly.

### 8.2 Sending with raw GATT (without NUS)

If you defined your own service, use `bt_gatt_notify()` directly:

```c
/* `my_notify_attr` is a pointer to the characteristic's GATT attribute.
 * You get this by calling bt_gatt_find_by_uuid() or by storing the attr
 * pointer during service registration.
 */
void send_raw_notification(struct bt_conn *conn,
                           const struct bt_gatt_attr *attr,
                           const uint8_t *data, uint16_t len)
{
    int err = bt_gatt_notify(conn, attr, data, len);
    if (err) {
        printk("bt_gatt_notify failed, err %d\n", err);
    }
}
```

---

## 9. Receiving Data — Central to Peripheral

Data from the central arrives via the GATT write callback you registered on
the characteristic. With NUS, this is the `received` callback in
`struct bt_nus_cb`. With a custom service, it is the `write_char` function
passed to `BT_GATT_CHARACTERISTIC`.

The write callback runs in the BLE stack's thread context, so keep it short.
If you need to do heavy processing, copy the data into a queue and handle it
in your own thread.

```c
/* Example: copy incoming data into a Zephyr message queue for another thread. */

K_MSGQ_DEFINE(ble_rx_queue, sizeof(uint8_t) * 64, 10, 4);

static void nus_received(struct bt_conn *conn,
                         const uint8_t *const data, uint16_t len)
{
    /* Copy data to the queue. The processing thread reads from here. */
    if (k_msgq_put(&ble_rx_queue, data, K_NO_WAIT) != 0) {
        printk("BLE RX queue full, dropping data\n");
    }
}
```

---

## 10. Security and Pairing

For many applications you will not need pairing. If you do, add these to
`prj.conf`:

```kconfig
CONFIG_BT_SMP=y        # Enable Security Manager Protocol (pairing)
CONFIG_BT_BONDABLE=y   # Allow bonding (saving keys across resets)
```

And register a security callback:

```c
static void security_changed(struct bt_conn *conn,
                             bt_security_t level,
                             enum bt_security_err err)
{
    if (err) {
        printk("Security failed, level %d, err %d\n", level, err);
        return;
    }

    printk("Security changed to level %d\n", level);
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
    .connected        = connected,
    .disconnected     = disconnected,
    .security_changed = security_changed,
};
```

---

## 11. MTU Exchange (Getting More Than 20 Bytes Per Packet)

The default ATT MTU is 23 bytes, leaving 20 bytes of usable payload per
notification. Requesting a larger MTU lets you send up to 244 bytes at once,
which reduces overhead and improves throughput.

In `prj.conf`:

```kconfig
CONFIG_BT_GATT_CLIENT=y           # Needed for MTU exchange request
CONFIG_BT_L2CAP_TX_MTU=247
CONFIG_BT_BUF_ACL_TX_SIZE=251
CONFIG_BT_BUF_ACL_RX_SIZE=251
```

In your `connected` callback:

```c
static void connected(struct bt_conn *conn, uint8_t err)
{
    if (err) {
        return;
    }

    current_conn = bt_conn_ref(conn);

    /* Request a larger MTU from the central. */
    err = bt_gatt_exchange_mtu(conn, NULL);
    if (err) {
        printk("MTU exchange failed, err %d\n", err);
    }
}
```

The actual MTU is the smaller of what you request and what the central accepts.
Track the negotiated value in a callback if you need to fragment data precisely.

---

## 12. Full Skeleton — Putting It Together

This is a minimal but complete BLE peripheral application using NUS.

### `prj.conf`

```kconfig
CONFIG_BT=y
CONFIG_BT_PERIPHERAL=y
CONFIG_BT_DEVICE_NAME="MyUARTBridge"
CONFIG_BT_MAX_CONN=1

CONFIG_BT_NUS=y
CONFIG_BT_NUS_THREAD_STACK_SIZE=1024

CONFIG_SETTINGS=y
CONFIG_BT_SETTINGS=y
CONFIG_FLASH=y
CONFIG_FLASH_PAGE_LAYOUT=y
CONFIG_FLASH_MAP=y
CONFIG_NVS=y

CONFIG_LOG=y
```

### `src/main.c`

```c
#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <bluetooth/services/nus.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

LOG_MODULE_REGISTER(app, LOG_LEVEL_INF);

static struct bt_conn *current_conn;

/* ── Advertising data ──────────────────────────────────────────────────── */

static const struct bt_data ad[] = {
    BT_DATA_BYTES(BT_DATA_FLAGS,
                  (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
    BT_DATA_BYTES(BT_DATA_UUID128_ALL, BT_UUID_NUS_VAL),
};

static const struct bt_data sd[] = {
    BT_DATA(BT_DATA_NAME_COMPLETE,
            CONFIG_BT_DEVICE_NAME,
            sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

static void advertising_start(void)
{
    int err = bt_le_adv_start(BT_LE_ADV_CONN,
                              ad, ARRAY_SIZE(ad),
                              sd, ARRAY_SIZE(sd));
    if (err) {
        LOG_ERR("Advertising failed, err %d", err);
        return;
    }

    LOG_INF("Advertising as \"%s\"", CONFIG_BT_DEVICE_NAME);
}

/* ── Connection callbacks ──────────────────────────────────────────────── */

static void connected(struct bt_conn *conn, uint8_t err)
{
    if (err) {
        LOG_ERR("Connection failed, err %u", err);
        return;
    }

    LOG_INF("Connected");
    current_conn = bt_conn_ref(conn);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
    LOG_INF("Disconnected, reason %u", reason);

    if (current_conn) {
        bt_conn_unref(current_conn);
        current_conn = NULL;
    }

    advertising_start();
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
    .connected    = connected,
    .disconnected = disconnected,
};

/* ── NUS callbacks ─────────────────────────────────────────────────────── */

static void nus_received(struct bt_conn *conn,
                         const uint8_t *const data, uint16_t len)
{
    LOG_INF("Received %d bytes: %.*s", len, len, data);

    /* Echo back to the central. */
    bt_nus_send(conn, data, len);
}

static struct bt_nus_cb nus_cb = {
    .received = nus_received,
};

/* ── main ──────────────────────────────────────────────────────────────── */

int main(void)
{
    int err;

    err = bt_enable(NULL);
    if (err) {
        LOG_ERR("bt_enable failed, err %d", err);
        return 0;
    }

    settings_load();

    err = bt_nus_init(&nus_cb);
    if (err) {
        LOG_ERR("bt_nus_init failed, err %d", err);
        return 0;
    }

    advertising_start();

    /* Main loop: do application work here. */
    for (;;) {
        k_sleep(K_MSEC(1000));
    }

    return 0;
}
```

---

## 13. Quick Reference — What Goes Where

| Thing | Where it lives |
|-------|---------------|
| Enable BLE, BLE role, device name | `prj.conf` |
| Service libraries (NUS, HRS, etc.) | `prj.conf` |
| Bond/settings storage | `prj.conf` |
| Stack and buffer sizes | `prj.conf` |
| `bt_enable()` and stack init | `main.c` |
| Advertising data and start | `main.c` |
| Connection and disconnect callbacks | `main.c` |
| GATT service definition (if custom) | `main.c` or a separate `.c` file |
| NUS init and RX callback | `main.c` |
| Sending data (`bt_nus_send`) | Anywhere that has a `bt_conn *` |

---

## 14. Common Errors and What They Mean

| Error | Likely cause |
|-------|-------------|
| `bt_enable` returns `-EALREADY` | `bt_enable` was called twice |
| `bt_nus_send` returns `-ENOTCONN` | No active connection, or `current_conn` is NULL |
| `bt_nus_send` returns `-EINVAL` | Data length exceeds the current ATT MTU |
| Notification never arrives on central | CCC descriptor not written by central, or notifications not enabled on the characteristic |
| `bt_le_adv_start` fails after disconnect | Forgot to call `advertising_start()` again in the disconnected callback |
| Build error: `bt_nus.h` not found | `CONFIG_BT_NUS=y` missing from `prj.conf` |