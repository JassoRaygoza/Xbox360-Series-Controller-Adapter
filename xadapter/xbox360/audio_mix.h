/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "audio_360.h"

#define XA_HRTF_TAPS 80u
#define XA_AUDIO_SPLICE_FRAMES 96u /* 2 ms at 48 kHz */

enum xa_pcm_channel { XA_PCM_L, XA_PCM_R, XA_PCM_C, XA_PCM_LFE, XA_PCM_LS, XA_PCM_RS, XA_PCM_CHANNELS };

struct xa_pcm_frame {
	s32 channel[XA_PCM_CHANNELS];
};

/* Crossfade to a newer frame while dropping stale capture after a stall. */
static inline void xa_audio_splice_frame(struct xa_pcm_frame *next, const struct xa_pcm_frame *previous, u32 index)
{
	for (unsigned channel = 0; channel < XA_PCM_CHANNELS; channel++) {
		s32 old = previous->channel[channel];
		s32 delta = next->channel[channel] - old;

		next->channel[channel] = old + delta * (s32)index / (s32)XA_AUDIO_SPLICE_FRAMES;
	}
}

struct xa_audio_mix {
	struct xa_pcm_frame history[2 * XA_HRTF_TAPS];
	u32 cursor, blend, surround_hold;
	u32 stereo_gain, binaural_gain;
	bool spatial_limited;
	s32 stereo[XA_AUDIO_PKT_FRAMES][2];
	s32 binaural[XA_AUDIO_PKT_FRAMES][2];
};

struct xa_spatial_budget {
	bool (*expired)(void *context);
	void *context;
};

void xa_audio_mix_reset(struct xa_audio_mix *mix);
bool xa_audio_mix_packet(struct xa_audio_mix *mix, const struct xa_pcm_frame *frames,
			 u8 *stereo, u8 *binaural, enum xa_audio_mode mode,
			 const struct xa_spatial_budget *budget);
