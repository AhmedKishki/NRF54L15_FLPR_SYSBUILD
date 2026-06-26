#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include "btn.h"
#include "comm.h"
#include "ipc.h"

LOG_MODULE_REGISTER(btn, LOG_LEVEL_INF);

/* ---- per-button state --------------------------------------------------- */
static struct btn_desc s_btns[] = {
    { .gpio = GPIO_DT_SPEC_GET(NODE_BLINKER_LEFT,  gpios), .code = BTN_BLINKER_LEFT  },
    { .gpio = GPIO_DT_SPEC_GET(NODE_BLINKER_RIGHT, gpios), .code = BTN_BLINKER_RIGHT },
    { .gpio = GPIO_DT_SPEC_GET(NODE_CENTER,        gpios), .code = BTN_CENTER        },
    { .gpio = GPIO_DT_SPEC_GET(NODE_HIGH_BEAM,     gpios), .code = BTN_HIGH_BEAM     },
    { .gpio = GPIO_DT_SPEC_GET(NODE_UPPER_RIGHT,   gpios), .code = BTN_UPPER_RIGHT   },
};

static const char *const s_name[] = {
    [BTN_BLINKER_LEFT]  = "blinker left",
    [BTN_BLINKER_RIGHT] = "blinker right",
    [BTN_CENTER]        = "center",
    [BTN_HIGH_BEAM]     = "high beam",
    [BTN_UPPER_RIGHT]   = "upper right",
};

/* Outgoing frame. Bytes 0..3 carry the fixed header, bytes 4..7 the data    */
/* loaded per event in on_btn().                                             */
static msg_t s_btn_msg = {
    .header[0] = 0xFF, /* local */
    .header[1] = 0xFF, /* local */
    .header[2] = BTN_LIN_ID,
    .header[3] = 0x00, /* reserved */
};

/* reads press_type and held_live off the button and queues the matching frame */
static void on_btn(struct btn_desc *b)
{
    uint32_t held_ms = b->held_live * POLL_INTERVAL_MS;
    bool send = false;

    switch (b->code) {
        case BTN_HIGH_BEAM:
            if (b->press_type == 0x01) {
                s_btn_msg.data[0] = 0x01;
                s_btn_msg.data[1] = 0x01;
                s_btn_msg.data[2] = 0x00;
                send = true;
            } else if (b->press_type == 0x02) {
                s_btn_msg.data[0] = 0x01;
                s_btn_msg.data[1] = 0x02;
                s_btn_msg.data[2] = 0x00;
                send = true;
            } else if (b->press_type == 0x5F) {
                uint16_t t = (uint16_t)(held_ms / LONG_TIME_UNIT_MS);
                s_btn_msg.data[0] = 0x5F;
                s_btn_msg.data[1] = (uint8_t)(t & 0xFF);
                s_btn_msg.data[2] = (uint8_t)(t >> 8);
                send = true;
            }
            break;

        case BTN_BLINKER_LEFT:
            if (b->press_type == 0x01) {
                s_btn_msg.data[0] = 0xBB;
                s_btn_msg.data[1] = 0xB0;
                s_btn_msg.data[2] = 0x00;
                send = true;
            }
            break;

        case BTN_BLINKER_RIGHT:
            if (b->press_type == 0x01) {
                s_btn_msg.data[0] = 0xBB;
                s_btn_msg.data[1] = 0x0B;
                s_btn_msg.data[2] = 0x00;
                send = true;
            }
            break;

        case BTN_CENTER:
            if (b->press_type == 0x01) {
                s_btn_msg.data[0] = 0xBB;
                s_btn_msg.data[1] = 0xBB;
                s_btn_msg.data[2] = 0x00;
                send = true;
            }
            break;

        case BTN_UPPER_RIGHT:
        default:
            break;
    }

    LOG_INF("%s %02X %u ms", s_name[b->code], b->press_type, held_ms);

    if (send) {
        queue_force_put(&q_btn, &s_btn_msg, K_NO_WAIT);
        ipc_send(&s_btn_msg);
    }
}

/* one poll of one button: debounce, classify, set press_type, emit */
static void btn_update(struct btn_desc *b, uint32_t tick)
{
    int raw = gpio_pin_get_dt(&b->gpio);
    if (raw < 0) {
        return;                         /* read failed, skip this sample */
    }
    bool pressed = (raw > 0);

    /* debounce: settle while raw agrees, count up while it disagrees, flip past the threshold */
    if (pressed == b->cur) {
        b->debounce_cnt = 0;
    } else if (++b->debounce_cnt > DEBOUNCE_COUNT) {
        b->debounce_cnt = 0;
        b->cur          = pressed;

        if (b->cur) {
            /* press edge */
            b->press_tick = tick;
            b->is_long    = false;
            b->held_live  = 0;
        } else if (b->is_long) {
            /* release after a long press, streaming stops */
            b->is_long = false;
        } else {
            /* short release, single now if double is off, else weigh the window */
            b->held_live = tick - b->press_tick;
            if (DOUBLE_GAP_COUNT == 0) {
                b->press_type = 0x01;
            } else if (b->dbl_waiting && (tick - b->last_short_tick) <= DOUBLE_GAP_COUNT) {
                b->press_type  = 0x02;
                b->dbl_waiting = false;
            } else {
                b->dbl_waiting     = true;
                b->last_short_tick = tick;
            }
        }
    }

    /* idle with nothing in flight, the debounce sample was all that mattered */
    if (!b->cur && !b->dbl_waiting && !b->press_type) {
        return;
    }

    if (b->cur) {
        /* held: refresh duration, arm long press once past the threshold, then stream it */
        b->held_live = tick - b->press_tick;
        if (!b->is_long) {
            if (b->held_live > LONG_PRESS_MIN_COUNT) {
                b->is_long     = true;
                b->dbl_waiting = false;
                b->press_type  = 0x5F;
            }
        } else if (b->held_live % HOLD_TICK_COUNT == 0) {
            b->press_type = 0x5F;
        }
    } else if (b->dbl_waiting && (tick - b->last_short_tick) > DOUBLE_GAP_COUNT) {
        /* window closed with no second press, the pending short press is a single */
        b->press_type  = 0x01;
        b->dbl_waiting = false;
    }

    if (b->press_type) {
        on_btn(b);
        b->press_type = 0;
    }
}

/* ---- poll thread -------------------------------------------------------- */
static K_THREAD_STACK_DEFINE(s_stack, BTN_STACK_SIZE);
static struct k_thread s_thread;

/* poll loop: tick the counter, update each button */
static void poll_thread(void *p1, void *p2, void *p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    uint32_t tick = 0;

    while (1) {
        k_msleep(POLL_INTERVAL_MS);
        for (size_t i = 0; i < ARRAY_SIZE(s_btns); i++) {
            btn_update(&s_btns[i], tick);
        }
        tick++;
    }
}

/* configure the GPIOs and start the poll thread */
int btn_init(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(s_btns); i++) {
        struct btn_desc *b = &s_btns[i];

        if (!gpio_is_ready_dt(&b->gpio)) {
            LOG_ERR("GPIO for btn %u not ready", b->code);
            return -ENODEV;
        }

        int err = gpio_pin_configure_dt(&b->gpio, GPIO_INPUT);
        if (err < 0) {
            LOG_ERR("configure btn %u: %d", b->code, err);
            return err;
        }

        /* A button already held at boot starts pressed with long mode armed, so */
        /* no press edge fires on the first poll and the release is handled clean. */
        if (gpio_pin_get_dt(&b->gpio) > 0) {
            b->cur     = true;
            b->is_long = true;
        }
    }

    k_thread_create(&s_thread, s_stack, K_THREAD_STACK_SIZEOF(s_stack),
                    poll_thread, NULL, NULL, NULL,
                    BTN_THREAD_PRIO, 0, K_NO_WAIT);
    k_thread_name_set(&s_thread, "btn_poll");

    return 0;
}