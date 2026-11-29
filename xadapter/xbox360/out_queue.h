/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "../core/compat.h"

#define XA_OUT_PACKET_SIZE 2048
#define XA_OUT_AUDIO_MAX_AGE_MS 32u

/* One driver-thread producer and one Usbd-DPC consumer. The tail also owns the DMA
 * buffer until the transfer completes. Each packet occupies separate cache lines. */
struct xa_out_packet {
	u8 data[XA_OUT_PACKET_SIZE];
	u32 queued_ms;
	u16 length;
} __attribute__((aligned(128)));

struct xa_out_queue {
	struct xa_out_packet *packets;
	u32 capacity;
	u32 head, tail;
};

static inline u32 xa_out_pending(const struct xa_out_queue *queue)
{
	u32 tail = __atomic_load_n(&queue->tail, __ATOMIC_ACQUIRE);
	return __atomic_load_n(&queue->head, __ATOMIC_ACQUIRE) - tail;
}

static inline int xa_out_enqueue(struct xa_out_queue *queue, const void *data, int len, u32 now)
{
	u32 head = queue->head;
	struct xa_out_packet *packet;

	if (len <= 0 || len > XA_OUT_PACKET_SIZE)
		return -XA_EINVAL;
	if (head - __atomic_load_n(&queue->tail, __ATOMIC_ACQUIRE) >= queue->capacity)
		return -XA_ENOSPC;
	packet = &queue->packets[head % queue->capacity];
	memcpy(packet->data, data, len);
	packet->length = (u16)len;
	packet->queued_ms = now;
	__atomic_store_n(&queue->head, head + 1, __ATOMIC_RELEASE);
	return 0;
}

static inline void xa_out_pop(struct xa_out_queue *queue)
{
	__atomic_store_n(&queue->tail, queue->tail + 1, __ATOMIC_RELEASE);
}

static inline struct xa_out_queue *xa_out_next(struct xa_out_queue *control,
					       struct xa_out_queue *audio, u32 now, u32 *expired)
{
	if (xa_out_pending(control))
		return control;
	while (xa_out_pending(audio)) {
		if (now - audio->packets[audio->tail % audio->capacity].queued_ms < XA_OUT_AUDIO_MAX_AGE_MS)
			return audio;
		xa_out_pop(audio);
		(*expired)++;
	}
	return NULL;
}
