/*
 * LIN commander transport for the nRF54L15.
 *
 * The poll thread runs the bus: settle, sweep for nodes, then poll them. Each
 * frame it drives a break then a header. The tx and rx threads are the slave
 * side, the responder unchanged apart from two points the commander forces:
 * the rx thread reads discovery or poll off the echoed header's command byte,
 * and the tx thread answers a discovery header so this node is found through
 * its own half-duplex echo.
 *
 * The break has no UARTE primitive, so it is a GPIO low on the TXD net. That
 * net is shared with the UARTE's own TX pin, so a plain GPIO write cannot win
 * against an enabled peripheral driving the same wire. To send a frame the poll
 * thread takes the async driver off the wire first, then suspends the UARTE
 * device itself, which applies the devicetree "sleep" pinctrl state and turns
 * P2.08 into a floating input, leaving the break pin as the only driver. It
 * then drives the pin low, arms a 680us one-shot timer, and blocks. The expiry
 * raises the pin recessive and wakes the thread, which resumes the UARTE,
 * reconnecting P2.08 as an output, and sends the header with a minimal gap.
 *
 * The frame's phase lives in one field, s_lin.state, set by whichever side
 * knows it first. Break and header are set by the master's own code, since it
 * drives both. The header-to-data move is set inside the UART callback, at the
 * one point only the driver can know, the moment the header actually finishes.
 * A released buffer is identified by its address, taken straight from the
 * event, not by counting releases, since the request for the next buffer can
 * arrive before the release of the current one.
 */

#include "lin.h"
#include "comm.h"
#include "ipc.h"

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/pm/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>
#include <string.h>

LOG_MODULE_REGISTER(lin, LOG_LEVEL_INF);

static const struct device *const lin = DEVICE_DT_GET(LIN_NODE);
static lin_t s_lin;
static uint8_t s_hdr[4];   /* the header the poll thread sends, kept in RAM for DMA */

/* GPIO_ACTIVE_LOW makes logical 1 the low on the bus. As an output, logical 1
 * drives the break, logical 0 sits recessive. */
static const struct gpio_dt_spec s_break_pin = {
    .port = DEVICE_DT_GET(LIN_BREAK_PORT),
    .pin = LIN_BREAK_PIN,
    .dt_flags = GPIO_ACTIVE_LOW,
};
static struct k_timer s_break_timer;

/* ---- signals ---- */
static K_SEM_DEFINE(lin_hdr_sem, 0, 1);    /* header word is in   -> tx            */
static K_SEM_DEFINE(lin_frm_sem, 0, 1);    /* full frame is in    -> rx            */
static K_SEM_DEFINE(lin_break_sem, 0, 1);  /* break is over       -> sender resumes */
static K_SEM_DEFINE(lin_rx_off_sem, 0, 1); /* rx teardown is done -> break resumes */
static K_SEM_DEFINE(lin_ready_sem, 0, 1);  /* lin_init is done    -> poll may run  */

/* LIN enhanced checksum over three bytes, the value for the fourth */
static uint8_t lin_checksum(const uint8_t *w) {
    uint16_t sum = 0;

    for (int i = 0; i < 3; i++) {
        sum += w[i];
        if (sum >= 256) {
            sum -= 255;
        }
    }

    return (uint8_t)(~sum);
}

/* true when the word's fourth byte matches its checksum */
static bool lin_verify_checksum(const uint8_t *w) {
    return lin_checksum(w) == w[3];
}

/* stamp the checksum into the word's fourth byte */
static void lin_calc_checksum(uint8_t *w) {
    w[3] = lin_checksum(w);
}

/* arm one reception, the header buffer carries the start of the frame */
static void lin_rx_arm(void) {
    int err = uart_rx_enable(lin, s_lin.buffer.rx.header, sizeof(s_lin.buffer.rx.header), 100);
    if (err) {
        LOG_ERR("rx enable failed (%d)", err);
    }
}

/* break over. Raise the pin recessive for a sharp edge and wake the sender.
 * ISR context, so it touches only the pin and the semaphore. */
static void lin_break_expiry(struct k_timer *timer) {
    ARG_UNUSED(timer);
    gpio_pin_set_dt(&s_break_pin, 0);   /* logical 0 -> physical high, recessive */
    k_sem_give(&lin_break_sem);
}

/* drive a 680us break, then leave the wire recessive for the UART to reclaim.
 * The break must overwrite traffic, so the UART comes off the wire first, and
 * it is suspended, not just paused, so it truly lets go of P2.08 rather than
 * merely idling on it. */
void lin_send_break(void) {
    /* break in progress. any rx event from here until the header is armed
     * again is teardown fallout, not a real arrival, and gets dropped on
     * sight by the callback. */
    s_lin.state = 0;

    /* take rx down. It is async, so wait for the done signal before anything
     * re-arms. */
    k_sem_reset(&lin_rx_off_sem);
    if (uart_rx_disable(lin) == 0) {
        k_sem_take(&lin_rx_off_sem, K_FOREVER);
    }
    uart_tx_abort(lin);

    /* let the UARTE go. This applies the devicetree "sleep" pinctrl state,
     * which floats P2.08, so the break pin alone is left on the wire. */
    int rc = pm_device_action_run(lin, PM_DEVICE_ACTION_SUSPEND);
    if (rc) {
        LOG_ERR("uart suspend failed (%d)", rc);
    }

    /* drive the dominant low, time it, come back recessive */
    s_lin.last_ms = (int)k_uptime_get();
    gpio_pin_configure_dt(&s_break_pin, GPIO_OUTPUT_ACTIVE);   /* drives low at once */
    k_timer_start(&s_break_timer, K_USEC(LIN_BREAK_US), K_NO_WAIT);
    k_sem_take(&lin_break_sem, K_FOREVER);                     /* expiry raised it   */
    gpio_pin_configure_dt(&s_break_pin, GPIO_INPUT);           /* let go of the wire */

    /* hand the wire back. Default pinctrl reconnects P2.08 to the UARTE before
     * the header goes out. */
    rc = pm_device_action_run(lin, PM_DEVICE_ACTION_RESUME);
    if (rc) {
        LOG_ERR("uart resume failed (%d)", rc);
    }
}

/* break then header. The header echoes back and drives the rest of the frame. */
static void lin_send_header(uint8_t cmd, uint8_t id) {
    lin_send_break();

    s_lin.state = 1;   /* header armed, expecting the echo */
    lin_rx_arm();

    s_hdr[0] = LIN_SYNC_BYTE;
    s_hdr[1] = cmd;
    s_hdr[2] = id;
    s_hdr[3] = 0x00;           /* reserved, no header checksum by design     */
    int rc = uart_tx(lin, s_hdr, sizeof(s_hdr), SYS_FOREVER_US);
    if (rc) {
        LOG_WRN("header tx busy %d", rc);
    }
}

/* configure the break pin high-Z, init the timer. The pin only drives during
 * a break, so it starts as an input and the UART owns the wire. */
static int lin_break_setup(void) {
    /* start stale so the bus reads not live until the first break */
    s_lin.last_ms = (int)k_uptime_get() - (LIN_AVAILABLE_MS + 1);

    k_timer_init(&s_break_timer, lin_break_expiry, NULL);

    if (!gpio_is_ready_dt(&s_break_pin)) {
        LOG_ERR("break pin not ready");
        return -ENODEV;
    }

    int rc = gpio_pin_configure_dt(&s_break_pin, GPIO_INPUT);
    if (rc) {
        LOG_ERR("break pin configure %d", rc);
    }
    return rc;
}

/* true when a break landed within the live window */
bool lin_available(void) {
    return (int)k_uptime_get() - s_lin.last_ms <= LIN_AVAILABLE_MS;
}

/* ---- schedule, ported from the GD32 commander ---- */

/* split the poll window across the discovered ids, at least a tick each */
static void lin_update_wait_ms(void) {
    if (s_lin.schedule.length == 0) {
        return;
    }
    int per = LIN_POLL_WINDOW_MS / s_lin.schedule.length;
    if (per < 1) {
        per = 1;
    }
    s_lin.schedule.wait_ms = per;
}

/* add an id once, skip duplicates and overflow */
static void lin_add_id(uint8_t id) {
    if (s_lin.schedule.length >= LIN_MAX_ID_COUNT) {
        return;
    }
    for (int i = 0; i < s_lin.schedule.length; i++) {
        if (s_lin.schedule.table[i] == id) {
            return;   /* already known */
        }
    }
    s_lin.schedule.table[s_lin.schedule.length++] = id;
    lin_update_wait_ms();
    LOG_INF("id 0x%02x found (%d total)", id, s_lin.schedule.length);
}

/* ---- slave side response senders ---- */

/* stage the frame, stamp the checksum, send the data word */
static void lin_tx_data(const msg_t *m) {
    s_lin.buffer.tx = *m;
    lin_calc_checksum(s_lin.buffer.tx.data);
    int rc = uart_tx(lin, s_lin.buffer.tx.data, sizeof(s_lin.buffer.tx.data), SYS_FOREVER_US);
    if (rc) {
        LOG_WRN("tx busy, frame dropped %d", rc);
    }
}

/* answer a discovery header. Four bytes so the commander's data buffer fills
 * and it counts us present. The content is ignored, the checksum is courtesy. */
static void lin_tx_presence(void) {
    s_lin.buffer.tx.data[0] = 0x01;
    s_lin.buffer.tx.data[1] = 0;
    s_lin.buffer.tx.data[2] = 0;
    lin_calc_checksum(s_lin.buffer.tx.data);   /* fills data[3] */
    int rc = uart_tx(lin, s_lin.buffer.tx.data, sizeof(s_lin.buffer.tx.data), SYS_FOREVER_US);
    if (rc) {
        LOG_WRN("presence tx busy %d", rc);
    }
}

/* uart events. The callback only ever arms the next buffer and notifies once
 * one is filled, it never decides what phase the frame is in, that comes from
 * the master's own state. */
static void lin_uart_cb(const struct device *dev, struct uart_event *evt, void *user_data) {
    ARG_UNUSED(dev);
    ARG_UNUSED(user_data);

    switch (evt->type) {
        case UART_TX_DONE:
            break;

        case UART_TX_ABORTED:
            break;

        case UART_RX_RDY:
            break;

        case UART_RX_BUF_REQUEST:
            /* fires right as the header buffer starts, not once it is full.
             * state==1 means a header is on the way, and the data buffer is
             * what always comes next, that is fixed by the protocol, not
             * inferred. Any other state, do nothing, which is what ends
             * reception after the data buffer. */
            if (s_lin.state == 1) {
                uart_rx_buf_rsp(lin, s_lin.buffer.rx.data, sizeof(s_lin.buffer.rx.data));
                s_lin.state = 2;
            }
            break;

        case UART_RX_BUF_RELEASED:
            /* state==0 means a break is in progress, this release is
             * teardown fallout from an id nobody answered, not a real
             * arrival. Drop it before looking at anything else. */
            if (s_lin.state == 0) {
                break;
            }
            /* identify the buffer by its address, since the request for the
             * next buffer can arrive before the release of the current one,
             * counting releases cannot be trusted for order. */
            if (evt->data.rx_buf.buf == s_lin.buffer.rx.header) {
                k_sem_give(&lin_hdr_sem);
            } else if (evt->data.rx_buf.buf == s_lin.buffer.rx.data) {
                k_sem_give(&lin_frm_sem);
            }
            break;

        case UART_RX_STOPPED:
            s_lin.state = 0;    /* frame is dead, everything after this is teardown */
            uart_rx_disable(lin);
            uart_tx_abort(lin);
            break;

        case UART_RX_DISABLED:
            k_sem_give(&lin_rx_off_sem);   /* teardown done, the break may resume */
            break;

        default:
            break;
    }
}

/* master: settle, sweep for nodes, then poll them forever */
static void lin_poll_thread(void *a, void *b, void *c) {
    ARG_UNUSED(a);
    ARG_UNUSED(b);
    ARG_UNUSED(c);

    k_sem_take(&lin_ready_sem, K_FOREVER);   /* hold until lin_init is done */
    k_msleep(LIN_DISCOVER_SETTLE_MS);        /* let the bus come up         */

    LOG_INF("discovery starting");
    lin_add_id(LIN_ID_BTN);   /* the commander is always present */
    for (int id = 0x01; id < 0xFF; id++) {
        lin_send_header(LIN_CMD_DISCOVER, (uint8_t)id);
        k_msleep(LIN_DISCOVER_SLOT_MS);      /* room for header and response */
    }
    LOG_INF("discovery done, %d ids", s_lin.schedule.length);

    for (;;) {
        if (s_lin.schedule.length == 0) {
            k_msleep(LIN_POLL_WINDOW_MS);    /* nobody to poll, idle */
            continue;
        }
        for (int i = 0; i < s_lin.schedule.length; i++) {
            lin_send_header(LIN_CMD_POLL, s_lin.schedule.table[i]);
            k_msleep(s_lin.schedule.wait_ms);
        }
    }
}

/* slave: wake on a header, answer discovery, or answer a poll with queued data */
static void lin_tx_thread(void *a, void *b, void *c) {
    ARG_UNUSED(a);
    ARG_UNUSED(b);
    ARG_UNUSED(c);

    msg_t m;
    for (;;) {
        k_sem_take(&lin_hdr_sem, K_FOREVER);
        m.half[0] = s_lin.buffer.rx.half[0];   /* the echoed header word */

        if (m.header[0] != LIN_SYNC_BYTE) {
            continue;
        }
        if (m.header[2] != LIN_ID_BTN) {
            continue;                          /* not our id */
        }

        if (m.header[1] == LIN_CMD_DISCOVER) {
            // lin_tx_presence();                 /* always answer, this makes us found */
        } else if (m.header[1] == LIN_CMD_POLL) {
            if (queue_get(&q_btn, &m, K_NO_WAIT)) {
                lin_tx_data(&m);               /* answer only if data is waiting */
            }
        }
    }
}

/* slave and master both: wake on a full frame, read its mode off the header */
static void lin_rx_thread(void *a, void *b, void *c) {
    ARG_UNUSED(a);
    ARG_UNUSED(b);
    ARG_UNUSED(c);

    msg_t m;
    for (;;) {
        k_sem_take(&lin_frm_sem, K_FOREVER);

        m = s_lin.buffer.rx;

        if (m.header[0] != LIN_SYNC_BYTE) {
            continue;
        }

        if (m.header[1] == LIN_CMD_DISCOVER) {
            /* the frame arriving at all is the presence signal, no checksum */
            lin_add_id(m.data[0]);
        } else if (m.header[1] == LIN_CMD_POLL) {
            if (!lin_verify_checksum(m.data)) {
                continue;
            }
            /* route the frame by id here once in-queues exist. our own id
             * echoes back on the half-duplex bus and ends here. */
            ipc_send(&m);
        }
    }
}

K_THREAD_DEFINE(lin_poll_tid, LIN_STACK_SIZE, lin_poll_thread, NULL, NULL, NULL, LIN_POLL_THREAD_PRIO, 0, 0);
K_THREAD_DEFINE(lin_tx_tid, LIN_STACK_SIZE, lin_tx_thread, NULL, NULL, NULL, LIN_TX_THREAD_PRIO, 0, 0);
K_THREAD_DEFINE(lin_rx_tid, LIN_STACK_SIZE, lin_rx_thread, NULL, NULL, NULL, LIN_RX_THREAD_PRIO, 0, 0);

/* bind the UART, install the callback, set up the break, release the poll thread */
int lin_init(void) {
    int err;
    if (!device_is_ready(lin)) {
        LOG_ERR("LIN UART not ready");
        return -ENODEV;
    }

    err = uart_callback_set(lin, lin_uart_cb, NULL);
    if (err) {
        LOG_ERR("uart_callback_set failed (%d)", err);
        return err;
    }

    err = lin_break_setup();
    if (err) {
        return err;
    }

    LOG_INF("LIN commander ready on %s", lin->name);
    k_sem_give(&lin_ready_sem);   /* let the poll thread start driving */
    return 0;
}