/*
 * comm.h
 *
 * A fixed size message queue over a ring buffer. It holds eight byte messages
 * in arrival order, up to a depth set when the queue is defined, so an inbox
 * and an outbox can each take the depth they need. A put adds one to the back,
 * a get takes one from the front, and a peek reads the front without taking it.
 * The put and get wait up to a given timeout, so a caller blocks, waits a
 * bounded time, or returns at once.
 */

#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <zephyr/kernel.h>

/* The eight byte message the queue carries. */
typedef union {
    uint8_t byte[8];        /* byte by byte view */
	struct {
		uint8_t header[4];  /* same four bytes as word[0] */
		uint8_t data[4];    /* same four bytes as word[1] */
	};
	uint32_t half[2];       /* word[0] header, word[1] data */
	uint64_t full;          /* whole message in one copy */
} msg_t;

/* A fixed size message queue. */
typedef struct k_msgq queue_t;

/* Define and allocate a queue of the given depth at file scope. */
#define QUEUE_DEFINE(name, depth) \
	K_MSGQ_DEFINE(name, sizeof(msg_t), depth, sizeof(uint64_t))

/*
 * Adds a message to the back of the queue, waiting up to timeout for room.
 * Reports true once the message is queued.
 */
static inline bool queue_put(queue_t *queue, const msg_t *msg, k_timeout_t timeout)
{
	return k_msgq_put(queue, msg, timeout) == 0;
}

/*
 * Takes the message at the front of the queue, waiting up to timeout for one.
 * Reports true once a message is taken.
 */
static inline bool queue_get(queue_t *queue, msg_t *out, k_timeout_t timeout)
{
	return k_msgq_get(queue, out, timeout) == 0;
}

/*
 * Reads the message at the front of the queue without taking it. Reports true
 * when a message is there.
 */
static inline bool queue_peek(queue_t *queue, msg_t *out)
{
	return k_msgq_peek(queue, out) == 0;
}

/*
 * Adds a message to the back of the queue, dropping the oldest first if the
 * queue is full so the put always succeeds. Reports true once queued.
 */
static inline bool queue_force_put(queue_t *queue, const msg_t *msg, k_timeout_t timeout)
{
	if (k_msgq_put(queue, msg, timeout) == 0) {
		return true;
	}

	/* full, drop the oldest and retry. The discarded message is the front. */
	msg_t drop;
	k_msgq_get(queue, &drop, K_NO_WAIT);
	return k_msgq_put(queue, msg, K_NO_WAIT) == 0;
}

/* Shared queues, defined in comm.c. */
extern queue_t q_rgb;   /* btn_task writes, lin_tx reads */
