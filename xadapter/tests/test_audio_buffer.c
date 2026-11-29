/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>

#include "xbox360/audio_360.h"

int main(void)
{
	u32 received = 0, pending = 0, sent = 0, dropped = 0;
	u32 old_pending = 0, old_dropped = 0;

	assert(!xa_audio_skip_frames(XA_AUDIO_HIGH_WATER_FRAMES));
	u32 skip = xa_audio_skip_frames(XA_AUDIO_HIGH_WATER_FRAMES + 256);
	assert(skip == 3u * XA_AUDIO_PKT_FRAMES);
	assert(XA_AUDIO_HIGH_WATER_FRAMES + 256 - skip == XA_AUDIO_TRIM_TARGET_FRAMES + 256);

	/* Replay 48 kHz capture in 256-frame callbacks. Poll at about 120 Hz, with
	 * occasional 33 ms gaps like those produced by a busy console. */
	for (u32 tick = 1; tick <= 2400; tick++) {
		u32 captured = (tick * 25u / 16u) * 256u;

		pending += captured - received;
		old_pending += captured - received;
		received = captured;
		if (tick % 64u >= 60u && tick % 64u <= 62u)
			continue;

		skip = xa_audio_skip_frames(pending);
		pending -= skip;
		dropped += skip;
		for (int n = 0; n < 3 && pending >= XA_AUDIO_READY_FRAMES; n++) {
			pending -= XA_AUDIO_PKT_FRAMES;
			sent += XA_AUDIO_PKT_FRAMES;
		}
		if (old_pending > 3u * XA_AUDIO_PKT_FRAMES) {
			old_dropped += old_pending - 2u * XA_AUDIO_PKT_FRAMES;
			old_pending = 2u * XA_AUDIO_PKT_FRAMES;
		}
		old_pending %= XA_AUDIO_PKT_FRAMES;
	}
	assert(old_dropped > 0 && dropped == 0);
	assert(received == sent + pending);
	assert(pending >= XA_AUDIO_RESERVE_FRAMES && pending < XA_AUDIO_READY_FRAMES);
	printf("Audio buffer replay: %u frames delivered, %u dropped (previous policy: %u dropped)\n",
	       sent, dropped, old_dropped);
	return 0;
}
