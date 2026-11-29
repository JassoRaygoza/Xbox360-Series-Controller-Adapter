/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>

#include "xbox360/audio_mix.h"

static struct xa_audio_mix state;
static struct xa_pcm_frame frames[XA_AUDIO_PKT_FRAMES];
static u8 stereo[XA_AUDIO_PKT_FRAMES * 4u], spatial[XA_AUDIO_PKT_FRAMES * 4u];

static s16 sample(const u8 *pcm, unsigned frame, unsigned ear)
{
	return (s16)get_le16(pcm + frame * 4u + ear * 2u);
}

static u32 energy(const u8 *pcm, unsigned ear)
{
	u32 sum = 0;
	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++) {
		s32 x = sample(pcm, i, ear);
		sum += (u32)((x * x) >> 10);
	}
	return sum;
}

int main(void)
{
	assert(xa_audio_parse_mode((const u8 *)"auto", 4) == XA_AUDIO_AUTO);
	assert(xa_audio_parse_mode((const u8 *)"stereo\r\n", 8) == XA_AUDIO_STEREO);
	assert(xa_audio_parse_mode((const u8 *)"binaural\n", 9) == XA_AUDIO_BINAURAL);
	assert(xa_audio_parse_mode((const u8 *)"unsupported", 11) == XA_AUDIO_MODE_COUNT);

	xa_audio_mix_reset(&state);
	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++) {
		frames[i].channel[XA_PCM_L] = 6000 + i;
		frames[i].channel[XA_PCM_R] = -4000;
	}
	assert(!xa_audio_mix_packet(&state, frames, stereo, spatial, XA_AUDIO_AUTO));
	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++) {
		assert(sample(stereo, i, 0) == 6000 + i);
		assert(sample(stereo, i, 1) == -4000);
	}
	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++) {
		frames[i].channel[XA_PCM_L] = 50000;
		frames[i].channel[XA_PCM_R] = -25000;
	}
	assert(!xa_audio_mix_packet(&state, frames, stereo, spatial, XA_AUDIO_STEREO));
	assert(sample(stereo, 42, 0) > 32000);
	assert(sample(stereo, 42, 0) + 2 * sample(stereo, 42, 1) >= -2);
	assert(sample(stereo, 42, 0) + 2 * sample(stereo, 42, 1) <= 0);

	xa_audio_mix_reset(&state);
	memset(frames, 0, sizeof(frames));
	assert(xa_audio_mix_packet(&state, frames, stereo, spatial, XA_AUDIO_BINAURAL));
	frames[0].channel[XA_PCM_RS] = 10000;
	assert(xa_audio_mix_packet(&state, frames, stereo, spatial, XA_AUDIO_BINAURAL));
	assert(energy(spatial, 1) > 9 * energy(spatial, 0));
	u32 right_near = energy(spatial, 1);
	frames[0].channel[XA_PCM_RS] = 0;
	frames[0].channel[XA_PCM_LS] = 10000;
	assert(xa_audio_mix_packet(&state, frames, stereo, spatial, XA_AUDIO_BINAURAL));
	assert(energy(spatial, 0) == right_near);

	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++)
		frames[i].channel[XA_PCM_LS] = 1000;
	assert(!xa_audio_mix_packet(&state, frames, stereo, NULL, XA_AUDIO_AUTO));
	assert(sample(stereo, 40, 0) > 700 && sample(stereo, 40, 1) == 0);
	assert(xa_audio_mix_packet(&state, frames, stereo, spatial, XA_AUDIO_AUTO));
	memset(frames, 0, sizeof(frames));
	for (unsigned i = 0; i < 40; i++)
		xa_audio_mix_packet(&state, frames, stereo, spatial, XA_AUDIO_AUTO);
	assert(!xa_audio_mix_packet(&state, frames, stereo, spatial, XA_AUDIO_AUTO));
	puts("Stereo fidelity, peak limiting, automatic selection and binaural direction passed");
	return 0;
}
