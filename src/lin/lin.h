/*
 * LIN commander transport for the AN54LV-P15 (nRF54L15).
 *
 * This node runs the bus. It is the only node that starts a frame. It settles
 * after power up, sweeps every id once to learn which nodes answer, then polls
 * the answering ids forever. Each frame it drives a break, then sends a 4 byte
 * header, then either sends the data for that id or takes in the response.
 *
 * The nRF54L15 UARTE has no send-break primitive, so the break is a GPIO low on
 * the transceiver's TXD net, driven for 680us and timed by a one-shot timer. The
 * break takes the wire from the UART first, since a break must overwrite any
 * traffic, and the UART is suspended, not merely paused, so it genuinely lets go
 * of the pin rather than idling on it. The pin sits high-Z the rest of the time
 * so the UART owns the wire.
 *
 * Half duplex means every byte this node sends echoes back into its own RX, so a
 * header this node's poll thread sends arrives on RX exactly like an outside
 * header would. That is how this node discovers and polls its own button id
 * 0x01, through its own echo, with no id added to the schedule by hand.
 *
 * The message is comm.h's msg_t, a header word then a data word, eight bytes on
 * the wire:
 *
 *   [BREAK] [0x55] [cmd] [id] [reserved] [d0] [d1] [d2] [checksum]
 *           \--------- header ---------/ \------- payload -------/
 *
 * Each 4 byte word carries a carry-folding checksum in its last byte over the
 * first three. Discovery ignores the checksum, presence alone is the signal.
 * Polling checks it.
 *
 * The frame's phase, break, header, or data, lives in one field, set by
 * whichever side knows it first. The master sets break and header itself,
 * since it drives both. The header-to-data move is set inside the UART
 * callback, at the one point only the driver can know: the moment the header
 * actually finishes. Which buffer a release belongs to is read from the
 * event's own pointer, not inferred by counting.
 */

#pragma once
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include "comm.h"
#include <stdbool.h>
#include <stdint.h>

/* ---- bindings ---- */
#define LIN_NODE        DT_NODELABEL(uart00)   /* UART the transceiver sits on   */
#define LIN_BREAK_PORT  DT_NODELABEL(gpio0)    /* port the break pin sits on     */
#define LIN_BREAK_PIN   4                      /* break drive, low is dominant   */

/* ---- tunables ---- */
#define LIN_BAUDRATE            19200   /* nominal bus speed, also set in the DTS      */
#define LIN_BREAK_US            680     /* commander break low, ~13 bit times at 19200 */

#define LIN_SYNC_BYTE           0x55
#define LIN_CMD_DISCOVER        0x03    /* header asking whoever owns this id to answer */
#define LIN_CMD_POLL            0x80    /* header driving a normal frame                */

#define LIN_AVAILABLE_MS        5000    /* bus counts as live within this window        */

#define LIN_DISCOVER_SETTLE_MS  200     /* wait after power up before the sweep         */
#define LIN_DISCOVER_SLOT_MS    20       /* window per id during the sweep               */
#define LIN_POLL_WINDOW_MS      100     /* one full pass over the schedule              */
#define LIN_MAX_ID_COUNT        16      /* schedule table depth                         */

#define LIN_STACK_SIZE          1024
#define LIN_POLL_THREAD_PRIO    1       /* above tx so the break timing is not delayed  */
#define LIN_TX_THREAD_PRIO      2
#define LIN_RX_THREAD_PRIO      2

/* ---- ids ---- */
#define LIN_ID_BTN 0x01

/* ---- schedule, filled by discovery, read by polling ---- */
typedef struct {
    uint8_t table[LIN_MAX_ID_COUNT];   /* ids that answered discovery         */
    int     length;                    /* how many are in the table           */
    int     wait_ms;                   /* gap between polls, window / length   */
} lin_schedule_t;

/* ---- backend state ---- */
typedef struct {
    struct {
        msg_t rx;          /* received header at bytes[0..3], data at bytes[4..7] */
        msg_t tx;          /* staged outgoing frame, the data word is sent        */
    } buffer;
    lin_schedule_t schedule;
    int state;        /* phase of the current frame, set by the master's own
                        * code, not inferred by the callback: 0 break in
                        * progress, 1 header armed and expected, 2 data armed
                        * and expected. */
    int last_ms;      /* uptime (ms) of the last break driven on the bus      */
} lin_t;

/* ---- public API ---- */
int  lin_init(void);         /* bind the UART, install the callback, set up the break */
bool lin_available(void);    /* true if a break went on the bus in the last window    */
void lin_send_break(void);   /* drive one 680us break, taking the wire from the UART  */