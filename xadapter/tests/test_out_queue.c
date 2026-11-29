/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>

#include "xbox360/out_queue.h"

int main(void)
{
	struct xa_out_packet control_packets[2], audio_packets[2];
	struct xa_out_queue control = { control_packets, 2, 0, 0 };
	struct xa_out_queue audio = { audio_packets, 2, 0, 0 };
	u8 data = 42;
	u32 expired = 0;

	assert(!xa_out_enqueue(&audio, &data, 1, 100));
	assert(!xa_out_enqueue(&audio, &data, 1, 110));
	assert(xa_out_enqueue(&audio, &data, 1, 111) == -XA_ENOSPC);
	assert(!xa_out_enqueue(&control, &data, 1, 112));
	data = 43;
	assert(!xa_out_enqueue(&control, &data, 1, 113));
	assert(xa_out_enqueue(&control, &data, 1, 114) == -XA_ENOSPC);
	assert(xa_out_next(&control, &audio, 131, &expired) == &control);
	assert(control.packets[control.tail % 2].data[0] == 42);
	xa_out_pop(&control);
	assert(xa_out_next(&control, &audio, 132, &expired) == &control);
	assert(control.packets[control.tail % 2].data[0] == 43);
	xa_out_pop(&control);
	assert(xa_out_next(&control, &audio, 132, &expired) == &audio && expired == 1);
	assert(xa_out_pending(&audio) == 1);
	assert(!xa_out_next(&control, &audio, 142, &expired) && expired == 2);
	assert(!xa_out_enqueue(&audio, &data, 1, UINT32_MAX - 3));
	assert(xa_out_next(&control, &audio, 5, &expired) == &audio);
	assert(!xa_out_next(&control, &audio, 29, &expired) && expired == 3);
	puts("USB output priority, saturation and audio expiry tests passed");
	return 0;
}
