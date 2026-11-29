/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "audio_mix.h"
#include "audio_kemar.h"

#define UNITY_GAIN 32768u
#define FULL_BLEND 256u
#define SURROUND_HOLD_PACKETS 30u

static const char *const mode_name[] = { "auto", "stereo", "binaural" };

const char *xa_audio_mode_name(enum xa_audio_mode mode)
{
	return (unsigned)mode < XA_AUDIO_MODE_COUNT ? mode_name[mode] : "unknown";
}

enum xa_audio_mode xa_audio_parse_mode(const u8 *data, u32 length)
{
	while (length && (data[length - 1] == '\r' || data[length - 1] == '\n' || data[length - 1] == ' '))
		length--;
	for (unsigned i = 0; i < XA_AUDIO_MODE_COUNT; i++) {
		if (length == strlen(mode_name[i]) && !memcmp(data, mode_name[i], length))
			return (enum xa_audio_mode)i;
	}
	return XA_AUDIO_MODE_COUNT;
}

void xa_audio_mix_reset(struct xa_audio_mix *mix)
{
	memset(mix, 0, sizeof(*mix));
	mix->stereo_gain = mix->binaural_gain = UNITY_GAIN;
}

static u32 magnitude(s32 sample)
{
	return (u32)(sample < 0 ? -sample : sample);
}

static bool has_surround(struct xa_audio_mix *mix, const struct xa_pcm_frame *frames)
{
	u32 active = 0;

	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++) {
		const s32 *in = frames[i].channel;
		if (magnitude(in[XA_PCM_C]) > 96u || magnitude(in[XA_PCM_LS]) > 96u || magnitude(in[XA_PCM_RS]) > 96u)
			active++;
	}
	if (active >= 16)
		mix->surround_hold = SURROUND_HOLD_PACKETS;
	else if (mix->surround_hold)
		mix->surround_hold--;
	return mix->surround_hold != 0;
}

static void spatial_sample(const struct xa_pcm_frame *history, s32 bass, s32 *out)
{
	int64_t left = 0, right = 0;

	for (unsigned tap = 0; tap < XA_HRTF_TAPS; tap++) {
		const s32 *in = (history - tap)->channel;
		int64_t center = (int64_t)in[XA_PCM_C] * k_center[tap];

		left += center + (int64_t)in[XA_PCM_L] * k_front_near[tap] + (int64_t)in[XA_PCM_R] * k_front_far[tap]
			       + (int64_t)in[XA_PCM_LS] * k_surround_near[tap] + (int64_t)in[XA_PCM_RS] * k_surround_far[tap];
		right += center + (int64_t)in[XA_PCM_R] * k_front_near[tap] + (int64_t)in[XA_PCM_L] * k_front_far[tap]
				+ (int64_t)in[XA_PCM_RS] * k_surround_near[tap] + (int64_t)in[XA_PCM_LS] * k_surround_far[tap];
	}
	out[0] = (s32)(left >> 14) + bass;
	out[1] = (s32)(right >> 14) + bass;
}

/* A common gain preserves the stereo image. Only overload reduces gain and it recovers
 * gradually after the peak. Quiet and already-in-range samples keep their original gain. */
static void pack_packet(u8 *dst, const s32 pcm[][2], u32 *previous_gain)
{
	u32 peak = 0;

	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++) {
		for (unsigned ear = 0; ear < 2; ear++) {
			s32 sample = pcm[i][ear];
			u32 level = (u32)(sample < 0 ? -(sample + 1) : sample);
			if (level > peak)
				peak = level;
		}
	}
	u32 limit = peak > 32767u ? (32767u * UNITY_GAIN) / peak : UNITY_GAIN;
	u32 start = MIN(limit, *previous_gain);
	u32 release = limit - start;
	u32 end = start + (release + 23u) / 24u;

	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++) {
		u32 gain = start + (end - start) * (i + 1u) / XA_AUDIO_PKT_FRAMES;
		s32 left = (s32)(((int64_t)pcm[i][0] * gain) >> 15);
		s32 right = (s32)(((int64_t)pcm[i][1] * gain) >> 15);

		put_le16(dst + i * 4u, (u16)(s16)left);
		put_le16(dst + i * 4u + 2, (u16)(s16)right);
	}
	*previous_gain = end;
}

bool xa_audio_mix_packet(struct xa_audio_mix *mix, const struct xa_pcm_frame *frames,
			 u8 *stereo, u8 *binaural, enum xa_audio_mode mode)
{
	bool surround = has_surround(mix, frames);
	bool wanted = binaural && (mode == XA_AUDIO_BINAURAL || (mode == XA_AUDIO_AUTO && surround));
	bool render = binaural && (wanted || mix->blend);

	if (!binaural)
		mix->blend = 0;
	for (unsigned i = 0; i < XA_AUDIO_PKT_FRAMES; i++) {
		const s32 *in = frames[i].channel;
		s32 bass = in[XA_PCM_LFE] / 4;
		u32 cursor = mix->cursor;
		struct xa_pcm_frame *history = &mix->history[cursor + XA_HRTF_TAPS];
		s32 virtual[2] = { 0, 0 };

		mix->stereo[i][0] = in[XA_PCM_L] + ((in[XA_PCM_C] + in[XA_PCM_LS]) * 181 >> 8) + bass;
		mix->stereo[i][1] = in[XA_PCM_R] + ((in[XA_PCM_C] + in[XA_PCM_RS]) * 181 >> 8) + bass;
		mix->history[cursor] = *history = frames[i];
		mix->cursor = (cursor + 1u) % XA_HRTF_TAPS;
		if (!render)
			continue;
		if (wanted && mix->blend < FULL_BLEND)
			mix->blend++;
		else if (!wanted && mix->blend)
			mix->blend--;
		if (mix->blend)
			spatial_sample(history, bass, virtual);
		for (unsigned ear = 0; ear < 2; ear++)
			mix->binaural[i][ear] = (s32)(((int64_t)virtual[ear] * mix->blend +
						      (int64_t)mix->stereo[i][ear] * (FULL_BLEND - mix->blend)) >> 8);
	}
	pack_packet(stereo, mix->stereo, &mix->stereo_gain);
	if (render)
		pack_packet(binaural, mix->binaural, &mix->binaural_gain);
	else
		mix->binaural_gain = mix->stereo_gain;
	return render;
}
