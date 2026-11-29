/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "audio_360.h"

#define XA_HRTF_TAPS 80u

enum xa_pcm_channel { XA_PCM_L, XA_PCM_R, XA_PCM_C, XA_PCM_LFE, XA_PCM_LS, XA_PCM_RS, XA_PCM_CHANNELS };

struct xa_pcm_frame {
	s32 channel[XA_PCM_CHANNELS];
};

struct xa_audio_mix {
	struct xa_pcm_frame history[2 * XA_HRTF_TAPS];
	u32 cursor, blend, surround_hold;
	u32 stereo_gain, binaural_gain;
	s32 stereo[XA_AUDIO_PKT_FRAMES][2];
	s32 binaural[XA_AUDIO_PKT_FRAMES][2];
};

void xa_audio_mix_reset(struct xa_audio_mix *mix);
bool xa_audio_mix_packet(struct xa_audio_mix *mix, const struct xa_pcm_frame *frames,
			 u8 *stereo, u8 *binaural, enum xa_audio_mode mode);
