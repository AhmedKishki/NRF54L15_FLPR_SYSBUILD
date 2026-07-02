/* flpr/src/main.c  -- WS2812 bit-bang on the FLPR for the 4065 remote */
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/random/random.h>   /* sys_rand32_get */
#include <hal/nrf_gpio.h>
#include "comm.h"
#include "ipc.h"          /* ipc_init */

#define RGB_PIN        1
#define RGB_LED_COUNT  5

#define DIN_HIGH() nrf_gpio_port_out_set(NRF_P0, (1UL << RGB_PIN))
#define DIN_LOW()  nrf_gpio_port_out_clear(NRF_P0, (1UL << RGB_PIN))

#define LOOPS_LONG   40u
#define LOOPS_SHORT  12u
#define RESET_US     280u

#define RGB_STACK    1024
#define RGB_PRIO     6

#define STARTUP_MS     5000u
#define STARTUP_FRAME  30u          /* ms between frames */

static const struct device *gpio0 = DEVICE_DT_GET(DT_NODELABEL(gpio0));

static K_THREAD_STACK_DEFINE(rgb_stack, RGB_STACK);
static struct k_thread rgb_tcb;

/* Per-LED state, three bytes each in R, G, B order. */
static uint8_t s_state[RGB_LED_COUNT][3];

static inline void delay_loops(uint32_t n)
{
	__asm__ volatile ("1:\n addi %0,%0,-1\n bnez %0,1b\n" : "+r"(n) : :);
}

static inline void clock_byte(uint8_t v)
{
	for (int bit = 7; bit >= 0; bit--) {
		if ((v >> bit) & 1u) {
			DIN_HIGH(); delay_loops(LOOPS_LONG);
			DIN_LOW();  delay_loops(LOOPS_SHORT);
		} else {
			DIN_HIGH(); delay_loops(LOOPS_SHORT);
			DIN_LOW();  delay_loops(LOOPS_LONG);
		}
	}
}

void rgb_set_led(int led, uint8_t r, uint8_t g, uint8_t b)
{
	s_state[led][0] = r;
	s_state[led][1] = g;
	s_state[led][2] = b;
}

void rgb_reset_led(void)
{
	rgb_set_led(0, 0xff, 0xff, 0xff);
	rgb_set_led(1, 0xff, 0xff, 0xff);
	rgb_set_led(2, 0xff, 0xff, 0xff);
	rgb_set_led(3, 0xff, 0xff, 0xff);
	rgb_set_led(4, 0xff, 0xff, 0xff);
}

void rgb_load(const uint8_t rgb[RGB_LED_COUNT * 3])
{
	for (int i = 0; i < RGB_LED_COUNT * 3; i++) {
		s_state[i / 3][i % 3] = rgb[i];
	}
}

void rgb_reset(void)
{
	DIN_LOW();
	k_busy_wait(RESET_US);
}

void rgb_update(void)
{
	rgb_reset();
	unsigned int key = irq_lock();
	for (int led = 0; led < RGB_LED_COUNT; led++) {
		clock_byte(s_state[led][0]);
		clock_byte(s_state[led][1]);
		clock_byte(s_state[led][2]);
	}
	DIN_LOW();
	irq_unlock(key);
}

void rgb_blink_left(int on)
{
	if (on) {
		rgb_set_led(3, 0xff, 0xff, 0xff);
		rgb_set_led(4, 0x00, 0xff, 0x00);
	} else {
		rgb_set_led(3, 0xff, 0xff, 0xff);
		rgb_set_led(4, 0xff, 0xff, 0xff);
	}
}

void rgb_blink_right(int on)
{
	if (on) {
		rgb_set_led(3, 0x00, 0xff, 0x00);
		rgb_set_led(4, 0xff, 0xff, 0xff);
	} else {
		rgb_set_led(3, 0xff, 0xff, 0xff);
		rgb_set_led(4, 0xff, 0xff, 0xff);
	}
}

void rgb_blink_both(int on)
{
	if (on) {
		rgb_set_led(3, 0x00, 0xff, 0x00);
		rgb_set_led(4, 0x00, 0xff, 0x00);
	} else {
		rgb_set_led(3, 0xff, 0xff, 0xff);
		rgb_set_led(4, 0xff, 0xff, 0xff);
	}
}

void rgb_high_beam(int on)
{
	if (on) {
		rgb_set_led(1, 0x00, 0x00, 0xff);
	} else {
		rgb_set_led(1, 0xff, 0xff, 0xff);
	}
}

void rgb_horn(int on)
{
	rgb_set_led(0, on ? 0xff : 0xff, on ? 0xff : 0xff, on ? 0x00 : 0xff);
}

void rgb_init(void)
{
	gpio_pin_configure(gpio0, RGB_PIN, GPIO_OUTPUT_INACTIVE);
	DIN_LOW();
	rgb_reset_led();
	rgb_update();
}

/* Hue 0..255 around the wheel at full saturation and value. Cheap integer HSV. */
static void hue_to_rgb(uint8_t hue, uint8_t *r, uint8_t *g, uint8_t *b)
{
	uint8_t region = hue / 43;
	uint8_t rem = (hue - region * 43) * 6;
	switch (region) {
	case 0:  *r = 255;     *g = rem;     *b = 0;       break;
	case 1:  *r = 255-rem; *g = 255;     *b = 0;       break;
	case 2:  *r = 0;       *g = 255;     *b = rem;     break;
	case 3:  *r = 0;       *g = 255-rem; *b = 255;     break;
	case 4:  *r = rem;     *g = 0;       *b = 255;     break;
	default: *r = 255;     *g = 0;       *b = 255-rem; break;
	}
}

/* 5 second colour drift. Each LED walks one hue step per frame toward a random
 * target and picks a fresh target on arrival. */
void rgb_startup(void)
{
	uint8_t hue[RGB_LED_COUNT];
	uint8_t target[RGB_LED_COUNT];

	for (int i = 0; i < RGB_LED_COUNT; i++) {
		hue[i]    = sys_rand32_get() & 0xff;
		target[i] = sys_rand32_get() & 0xff;
	}

	int64_t end = k_uptime_get() + STARTUP_MS;
	while (k_uptime_get() < end) {
		for (int led = 0; led < RGB_LED_COUNT; led++) {
			/* signed wrap gives the shorter way round the 256 wheel */
			int8_t d = (int8_t)(target[led] - hue[led]);
			if (d == 0) {
				target[led] = sys_rand32_get() & 0xff;
			} else {
				hue[led] += (d > 0) ? 1 : -1;
			}

			uint8_t r, g, b;
			hue_to_rgb(hue[led], &r, &g, &b);
			rgb_set_led(led, r, g, b);
		}
		rgb_update();
		k_msleep(STARTUP_FRAME);
	}
	rgb_reset_led();
	rgb_update();
}

/* drain q_rgb, apply each frame to s_state, clock it out once */
static void rgb_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);
	msg_t m;

	rgb_startup();     /* 5 s colour show before we serve IPC frames */

	for (;;) {
		queue_get(&q_rgb, &m, K_FOREVER);
		
		switch (m.header[2]) {
			case 0xf0:
				if (m.data[0] == 0xb0 || m.data[0] == 0xb1) {
					rgb_high_beam(1);
				} else {
					rgb_high_beam(0);
				}
				break;

			case 0xbb:
				switch (m.data[1]) {
					case 0x0b:
						if (s_state[3][0] == 0xff) {
							rgb_blink_right(1);
						} else {
							rgb_blink_right(0);
						}
						break;
					
					case 0xb0:
						if (s_state[4][0] == 0xff) {
							rgb_blink_left(1);
						} else {
							rgb_blink_left(0);
						}
						break;

					case 0xbb:
						if (s_state[3][0] == 0xff) {
							rgb_blink_both(1);
						} else {
							rgb_blink_both(0);
						} 
						break;
					
					default:
						continue;
				}
				break;

			default:
				continue;
		}
		rgb_update();
	}
}

int main(void)
{
	if (!device_is_ready(gpio0)) {
		return -ENODEV;
	}

	rgb_init();
	ipc_init();          /* registers the FLPR endpoint so the link bonds */

	k_thread_create(&rgb_tcb, rgb_stack, RGB_STACK, rgb_thread,
			NULL, NULL, NULL, RGB_PRIO, 0, K_NO_WAIT);

	return 0;            /* rgb_thread and the ipc threads run on */
}