/*
 * LIN transport for the AN54LV-P15 (nRF54L15).
 *
 * This node does not run the bus. It never drives a break, never runs a poll
 * schedule, never sweeps for other nodes, and never builds a header. The
 * commander does all of that. What this node does is decide, frame by frame,
 * whether to send the data for a header it just received or to take in the frame
 * and read it. That decision follows a routing table keyed on the frame id, so a
 * node can send for one id and receive for another, and transmit and receive run
 * as two independent tasks.
 *
 * The message is comm.h's msg_t, a header word followed by a data word, eight
 * bytes that match the wire and stay compatible with the existing devices. The
 * commander sends a break, then the 4 byte header, then four data bytes that come
 * from whichever node owns the frame:
 *
 *   [BREAK] [0x55] [cmd] [id] [reserved] [d0] [d1] [d2] [checksum]
 *           \--------- header ---------/ \------- payload -------/
 *
 * Each 4 byte word carries its own carry-folding checksum in the last byte,
 * computed over the first three. The transmit side checks the header checksum
 * before it answers and stamps the same kind of checksum onto the data it sends.
 * The receive side checks both before it forwards a frame.
 *
 * The protocol layered on top gives a single sender per frame, so the two sides
 * never need to coordinate to avoid a clash on the line. The one rule the
 * transport keeps is that a break stops any send at once, so a slow send can
 * never run into the frame a newer break has started.
 */

#pragma once
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include "comm.h"
#include <stdbool.h>
#include <stdint.h>

/* ---- bindings ---- */
#define LIN_NODE        DT_NODELABEL(uart00)   /* UART the transceiver sits on */
#define LIN_BREAK_PORT  DT_NODELABEL(gpio0)    /* port the break tap sits on   */
#define LIN_BREAK_PIN   2                      /* P0.02, bus low reads logical 1 */

/* ---- tunables ---- */
#define LIN_BAUDRATE        19200       /* nominal bus speed, also set in the DTS      */
#define LIN_BREAK_HALT_US   500          /* low held this long halts rx and tx          */
#define LIN_BREAK_ERR_US    1000         /* low held past this is logged as error       */

#define LIN_SYNC_BYTE       0x55
#define LIN_CMD_DISCOVER    0x03        /* commander probing for nodes              */
#define LIN_CMD_POLL        0x80        /* commander driving a frame                */

#define LIN_AVAILABLE_MS    5000        /* bus counts as live within this window    */

#define LIN_STACK_SIZE      1024
#define LIN_TX_THREAD_PRIO  2
#define LIN_RX_THREAD_PRIO  4

/* ---- ids ---- */
#define LIN_ID_BTN 0x01

/* ---- backend state ---- */
typedef struct {
    struct {
        msg_t rx;          /* received header at bytes[0..3], data at bytes[4..7] */
        msg_t tx;          /* staged outgoing frame, the data word is sent        */
    } buffer;
    int state;        /* words released this break: 0 none, 1 header, 2 data */
    int last_ms;      /* uptime (ms) of the last break seen on the bus       */
    int break_detect; /* set at the 500 us halt, cleared when the frame re-arms */
} lin_t;

/* ---- public API ---- */
int  lin_init(void);             /* bind the UART, install the callback, arm RX    */
bool lin_available(void);        /* true if a break was seen in the last second    */