/*
 * ipc.h -- cpuapp <-> flpr transport for msg_t frames.
 * Producers put to q_ipc_tx, the tx thread feeds the link. The link
 * callback fills q_ipc_rx, the rx thread drains it to your decode hook.
 */
#pragma once
#include "comm.h"

extern queue_t q_ipc_tx;   /* outbox: producers fill, tx thread drains */
extern queue_t q_ipc_rx;   /* inbox:  callback fills, rx thread drains */

int ipc_init(void);              /* bring up the endpoint, wait for bind */
bool ipc_send(const msg_t *m);   /* queue a frame, oldest dropped if full */