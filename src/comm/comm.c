/*
 * comm.c
 *
 * The inter task queues in one place. Each definition names its writer and its
 * reader.
 */

#include "comm.h"

/* btn_task writes, lin_tx reads */
QUEUE_DEFINE(q_btn, 4);
