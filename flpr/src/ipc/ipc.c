/* ipc.c -- cpuapp <-> flpr transport, tx thread out, rx thread in */
#include "ipc.h"
#include "comm.h"
#include <zephyr/device.h>
#include <zephyr/ipc/ipc_service.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ipc, LOG_LEVEL_INF);

#define IPC_EPT_NAME    "an54"     /* local label only, not on the wire here */
#define IPC_TX_STACK    1024
#define IPC_RX_STACK    1024
#define IPC_TX_PRIO     7
#define IPC_RX_PRIO     7

QUEUE_DEFINE(q_ipc_tx, 8);   /* producers fill, tx thread drains */
QUEUE_DEFINE(q_ipc_rx, 8);   /* callback fills, rx thread drains */

static const struct device *const s_ipc = DEVICE_DT_GET(DT_NODELABEL(ipc0));
static struct ipc_ept s_ep;
static K_SEM_DEFINE(s_bound, 0, 1);

/* your decode lands here, make it extern if it lives in another file */
static void handle_frame(const msg_t *m)
{
	ARG_UNUSED(m);
	if (m->header[2] == 0x01) {
        queue_force_put(&q_rgb, m, K_NO_WAIT);
    }
}

/* the only code in IPC context: one frame copy, hand to the inbox, return */
static void on_recv(const void *data, size_t len, void *priv)
{
	ARG_UNUSED(priv);
	if (len < sizeof(msg_t)) {
		return;
	}
	msg_t m;
	m.full = ((const msg_t *)data)->full;        /* copy out before the ptr dies */
	queue_force_put(&q_ipc_rx, &m, K_NO_WAIT);   /* newest wins, never blocks */
}

static void on_bound(void *priv)
{
	ARG_UNUSED(priv);
	k_sem_give(&s_bound);
}

static void on_error(const char *msg, void *priv)
{
	ARG_UNUSED(priv);
	LOG_ERR("ipc: %s", msg);
}

static const struct ipc_ept_cfg s_cfg = {
	.name = IPC_EPT_NAME,
	.cb = {
		.bound = on_bound,
		.received = on_recv,
		.error = on_error,
	},
};

/* tx: block on the outbox, push to the link at the link's pace */
static void ipc_tx_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);
	msg_t m;

	for (;;) {
		queue_get(&q_ipc_tx, &m, K_FOREVER);

		/* tx ring full means the peer is behind, retry until it takes */
		while (ipc_service_send(&s_ep, &m, sizeof m) == -ENOMEM) {
			k_msleep(1);
		}
	}
}

/* rx: block on the inbox, hand each frame to the decode hook */
static void ipc_rx_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);
	msg_t m;

	for (;;) {
		queue_get(&q_ipc_rx, &m, K_FOREVER);
		handle_frame(&m);
	}
}

K_THREAD_DEFINE(ipc_tx_tid, IPC_TX_STACK, ipc_tx_thread,
		NULL, NULL, NULL, IPC_TX_PRIO, 0, 0);
K_THREAD_DEFINE(ipc_rx_tid, IPC_RX_STACK, ipc_rx_thread,
		NULL, NULL, NULL, IPC_RX_PRIO, 0, 0);

int ipc_init(void)
{
	int err;

	if (!device_is_ready(s_ipc)) {
		LOG_ERR("ipc not ready");
		return -ENODEV;
	}

	err = ipc_service_open_instance(s_ipc);
	if (err < 0 && err != -EALREADY) {
		return err;
	}

	err = ipc_service_register_endpoint(s_ipc, &s_ep, &s_cfg);
	if (err < 0) {
		return err;
	}

	if (k_sem_take(&s_bound, K_MSEC(500)) != 0) {
		LOG_WRN("ipc not bound yet, sends start once the peer is up");
	}
	return 0;
}

/* producers never touch the link, they only queue */
bool ipc_send(const msg_t *m)
{
	return queue_force_put(&q_ipc_tx, m, K_NO_WAIT);
}