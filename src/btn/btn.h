#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <zephyr/drivers/gpio.h>

/* ---- button codes ------------------------------------------------------- */
#define BTN_BLINKER_LEFT    0u
#define BTN_BLINKER_RIGHT   1u
#define BTN_CENTER          2u
#define BTN_HIGH_BEAM       3u
#define BTN_UPPER_RIGHT     4u

/* ---- LIN frame ---------------------------------------------------------- */
#define BTN_LIN_ID          0x01
#define LONG_TIME_UNIT_MS   100       /* long-press time byte step, 0x01 == 100 ms held */

/* ---- timing ------------------------------------------------------------- */
#define POLL_INTERVAL_MS       10        /* GPIO poll period                            */
#define DEBOUNCE_COUNT         2         /* polls of disagreement to flip the state     */
#define LONG_PRESS_MIN_MS      500       /* hold time at which a press counts as long    */
#define LONG_PRESS_MIN_COUNT   (LONG_PRESS_MIN_MS / POLL_INTERVAL_MS)
#define HOLD_TICK_MS           100       /* period between long-press updates while held  */
#define HOLD_TICK_COUNT        (HOLD_TICK_MS / POLL_INTERVAL_MS)
#define DOUBLE_GAP_MS          0       /* second press within this is a double, 0 off  */
#define DOUBLE_GAP_COUNT       (DOUBLE_GAP_MS / POLL_INTERVAL_MS)
/* held duration in ms = held_live * POLL_INTERVAL_MS                                     */

/* ---- poll thread -------------------------------------------------------- */
#define BTN_STACK_SIZE       1024
#define BTN_THREAD_PRIO      2

/* ---- DT nodes ----------------------------------------------------------- */
#define NODE_BLINKER_LEFT   DT_NODELABEL(blinker_left)
#define NODE_BLINKER_RIGHT  DT_NODELABEL(blinker_right)
#define NODE_CENTER         DT_NODELABEL(btn_center)
#define NODE_HIGH_BEAM      DT_NODELABEL(btn_high_beam)
#define NODE_UPPER_RIGHT    DT_NODELABEL(btn_upper_right)

/* ---- per-button state --------------------------------------------------- */
struct btn_desc {
    struct gpio_dt_spec gpio;
    uint8_t  code;             /* application-facing identifier               */
    uint8_t  debounce_cnt;     /* polls raw has disagreed with the state      */
    bool     cur;              /* debounced pressed level                     */
    bool     is_long;          /* long press mode armed this hold             */
    uint8_t  press_type;       /* event: 0 none, 1 single, 2 double, 0x5F long */
    uint32_t press_tick;       /* poll count at the press edge                */
    uint32_t held_live;        /* polls held, refreshed while down            */
    uint32_t last_short_tick;  /* poll count of the last short press release  */
    bool     dbl_waiting;      /* a short press is waiting out the window      */
};

/* Configure GPIOs and start the poll thread.       */
/* Returns 0 on success, negative errno on failure. */
int btn_init(void);
