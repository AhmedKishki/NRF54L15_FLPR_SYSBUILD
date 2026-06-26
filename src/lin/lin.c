/*
 * LIN responder transport for the nRF54L15.
 *
 * Flow, anchored on the break:
 *   break end   -> arm one reception, the header buffer is its first buffer
 *   header full -> driver asks for a buffer, the data buffer is given, no gap
 *   header done -> wake transmit
 *   data full   -> driver asks again, nothing is given, reception ends
 *   data done   -> wake receive
 *   next break  -> start over
 *
 * One reception carries the whole frame. The header buffer flows into the data
 * buffer through a single buffer request, so the eight bytes arrive back to back.
 * After the data buffer fills, the next request goes unanswered and reception
 * stops until the break arms it again. A frame may stop after the header with no
 * data and no send, and that is still a complete frame. Receive takes at most
 * eight bytes, transmit sends at most four.
 *
 * The break is a low on the bus longer than any byte can make, tapped onto P0.02
 * and timed in a GPIO edge handler since the UART flags breaks unevenly. With the
 * tap active-low, the low reads as logical 1. A low edge arms two timers. At
 * LIN_BREAK_HALT_US of unbroken low all receive and transmit halt and the bus
 * time is stamped for lin_available. At LIN_BREAK_ERR_US the low is too long and
 * is logged. The first high after the halt arms the frame.
 *
 * Transmit answers a poll. It reads the header, and for an id this node sends
 * with a message waiting, it puts the data word on the wire. Receive takes a full
 * frame and checks it. On the half-duplex bus this node's own send echoes back
 * into the data word here as well.
 */

#include "lin.h"
#include "comm.h"

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(lin, LOG_LEVEL_INF);

static const struct device *const lin = DEVICE_DT_GET(LIN_NODE);
static lin_t s_lin;

/* GPIO_ACTIVE_LOW makes logical 1 the low on the bus. */
static const struct gpio_dt_spec s_break_pin = {
    .port = DEVICE_DT_GET(LIN_BREAK_PORT),
    .pin = LIN_BREAK_PIN,
    .dt_flags = GPIO_ACTIVE_LOW,
};
static struct gpio_callback s_break_cb;
static struct k_timer s_halt_timer;
static struct k_timer s_err_timer;

/* ---- signals to the tasks ---- */
static K_SEM_DEFINE(lin_hdr_sem, 0, 1);  /* header word is in -> tx */
static K_SEM_DEFINE(lin_frm_sem, 0, 1);  /* full frame is in -> rx */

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

/* low held to the halt threshold, stop the frame in progress */
static void lin_break_halt(struct k_timer *timer)
{
    ARG_UNUSED(timer);
    s_lin.last_ms = (int)k_uptime_get();
    s_lin.break_detect = 1;
}

/* low held past the error threshold, logged for later */
static void lin_break_err(struct k_timer *timer)
{
    ARG_UNUSED(timer);
    LOG_ERR("break over %d us", LIN_BREAK_ERR_US);
}

/* tap edge, low times a break, the high after the halt re-arms the frame */
static void lin_break_cb(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
    ARG_UNUSED(port);
    ARG_UNUSED(cb);
    ARG_UNUSED(pins);

    if (gpio_pin_get_dt(&s_break_pin) == 1) {
        k_timer_start(&s_halt_timer, K_USEC(LIN_BREAK_HALT_US), K_NO_WAIT);
        k_timer_start(&s_err_timer, K_USEC(LIN_BREAK_ERR_US), K_NO_WAIT);
        return;
    }

    k_timer_stop(&s_halt_timer);
    k_timer_stop(&s_err_timer);

    if (s_lin.break_detect) {
        s_lin.break_detect = 0;
        s_lin.state = 0;
        lin_rx_arm();   /* break over, header buffer takes the bytes that follow */
    }
}

/* configure the tap pin, the timers, and the edge interrupt */
static int lin_break_init(void)
{
    int rc;

    /* Start stale so the bus reads not live until a real break lands. */
    s_lin.last_ms = (int)k_uptime_get() - (LIN_AVAILABLE_MS + 1);
    k_timer_init(&s_halt_timer, lin_break_halt, NULL);
    k_timer_init(&s_err_timer, lin_break_err, NULL);

    if (!gpio_is_ready_dt(&s_break_pin)) {
        LOG_ERR("break pin not ready");
        return -ENODEV;
    }

    rc = gpio_pin_configure_dt(&s_break_pin, GPIO_INPUT);
    if (rc) {
        LOG_ERR("break pin configure %d", rc);
        return rc;
    }

    gpio_init_callback(&s_break_cb, lin_break_cb, BIT(s_break_pin.pin));
    gpio_add_callback(s_break_pin.port, &s_break_cb);

    /* A zero result confirms P0.02 reaches a GPIOTE channel. */
    rc = gpio_pin_interrupt_configure_dt(&s_break_pin, GPIO_INT_EDGE_BOTH);
    if (rc) {
        LOG_ERR("break pin interrupt %d", rc);
    }
    return rc;
}

/* true when a break landed within the live window */
bool lin_available(void) {
    return (int)k_uptime_get() - s_lin.last_ms <= LIN_AVAILABLE_MS;
}

/* stage the frame, stamp the checksum, send the data word */
/* stage the frame, stamp the checksum, send the data word */
static void lin_tx_data(const msg_t *m) {
    s_lin.buffer.tx = *m;
    lin_calc_checksum(s_lin.buffer.tx.data);
    int rc = uart_tx(lin, s_lin.buffer.tx.data, sizeof(s_lin.buffer.tx.data), SYS_FOREVER_US);
    if (rc) {
        LOG_WRN("tx busy, frame dropped %d", rc);
    }
}

/* uart events, buffer handoff runs header into data then stops */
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
            /* give the data buffer once, after the header. The request that
             * follows the data goes unanswered so reception ends. */
            if (s_lin.state == 0) {
                uart_rx_buf_rsp(lin, s_lin.buffer.rx.data, sizeof(s_lin.buffer.rx.data));
            }
            break;

        case UART_RX_BUF_RELEASED:
            /* a word is done. Header released wakes tx, data released wakes rx. */
            if (s_lin.break_detect) {
                break;
            }
            if (s_lin.state == 0) {
                s_lin.state = 1;
                k_sem_give(&lin_hdr_sem);
            } else if (s_lin.state == 1) {
                s_lin.state = 2;
                k_sem_give(&lin_frm_sem);
            }
            break;

        case UART_RX_STOPPED:
            uart_rx_disable(lin);
            uart_tx_abort(lin);
            break;

        case UART_RX_DISABLED:
            break;

        default:
            break;
    }
}

/* wake on a header, answer a matching poll with a queued data word */
static void lin_tx_thread(void *a, void *b, void *c) {
    ARG_UNUSED(a);
    ARG_UNUSED(b);
    ARG_UNUSED(c);

    msg_t m;
    for (;;) {
        k_sem_take(&lin_hdr_sem, K_FOREVER);
        m.half[0] = s_lin.buffer.rx.half[0];

        if (m.header[0] != LIN_SYNC_BYTE) {
            continue;
        }
        if (m.header[1] != LIN_CMD_POLL) {
            continue;
        }
        if (m.header[2] == LIN_ID_BTN) {
            if (queue_get(&q_btn, &m, K_NO_WAIT)) {
                lin_tx_data(&m);
            }
        }
    }
}

/* wake on a full frame, check it, route it by id */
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
        if (!lin_verify_checksum(m.data)) {
            continue;
        }

        /* Hand a received frame to its queue by id here once an in queue exists.
         * The button id sends only, so its own echo on the half-duplex bus ends
         * here. */
    }
}

K_THREAD_DEFINE(lin_tx_tid, LIN_STACK_SIZE, lin_tx_thread, NULL, NULL, NULL, LIN_TX_THREAD_PRIO, 0, 0);
K_THREAD_DEFINE(lin_rx_tid, LIN_STACK_SIZE, lin_rx_thread, NULL, NULL, NULL, LIN_RX_THREAD_PRIO, 0, 0);

/* bind the UART, install the callback, set up the break tap, arm RX */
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

    err = lin_break_init();
    if (err) {
        return err;
    }

    /* Bootstrap arm. The first break drains this and re-arms the frame clean. */
    s_lin.state = 0;
    lin_rx_arm();
    LOG_INF("LIN ready on %s", lin->name);
    return 0;
}
