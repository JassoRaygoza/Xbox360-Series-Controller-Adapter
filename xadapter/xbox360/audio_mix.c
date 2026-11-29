/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "audio_mix.h"

struct xa_hrtf_tap {
	s16 center, front_mid, front_side, surround_mid, surround_side;
};

#include "audio_kemar.h"

#define UNITY_GAIN 32768u
#define FULL_BLEND 256u
#define SURROUND_HOLD_PACKETS 30u
#define SPATIAL_CHECK_FRAMES 8u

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
	int64_t mid = 0, side = 0;

	/* Sum and difference filters share the work between ears. The generator
	 * checks the accumulator bound for each short block of taps. */
	for (unsigned block = 0; block < XA_HRTF_TAPS; block += XA_HRTF_BLOCK) {
		s32 block_mid = 0, block_side = 0;
		for (unsigned i = block; i < block + XA_HRTF_BLOCK; i++) {
			const s32 *in = (history - i)->channel;
			const struct xa_hrtf_tap *tap = &k_hrtf[i];

			block_mid += in[XA_PCM_C] * tap->center
				   + (in[XA_PCM_L] + in[XA_PCM_R]) * tap->front_mid
				   + (in[XA_PCM_LS] + in[XA_PCM_RS]) * tap->surround_mid;
			block_side += (in[XA_PCM_L] - in[XA_PCM_R]) * tap->front_side
				    + (in[XA_PCM_LS] - in[XA_PCM_RS]) * tap->surround_side;
		}
		mid += block_mid;
		side += block_side;
	}
	/* Half-scale history offsets the factor of two in the sum/difference. */
	out[0] = (s32)((mid + side) >> XA_HRTF_SHIFT) + bass;
	out[1] = (s32)((mid - side) >> XA_HRTF_SHIFT) + bass;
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
			 u8 *stereo, u8 *binaural, enum xa_audio_mode mode,
			 const struct xa_spatial_budget *budget)
{
	bool surround = has_surround(mix, frames);
	bool wanted = binaural && !mix->spatial_limited &&
		      (mode == XA_AUDIO_BINAURAL || (mode == XA_AUDIO_AUTO && surround));
	bool render = binaural && (wanted || mix->blend);
	u32 fallback_at = XA_AUDIO_PKT_FRAMES, fallback_frames = 0;
	s32 fallback_from[2] = { 0, 0 };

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
		for (unsigned channel = 0; channel < XA_PCM_CHANNELS; channel++)
			history->channel[channel] = in[channel] / 2;
		mix->history[cursor] = *history;
		mix->cursor = (cursor + 1u) % XA_HRTF_TAPS;
		if (!render)
			continue;
		if (budget && (wanted || mix->blend) && fallback_at == XA_AUDIO_PKT_FRAMES &&
		    i % SPATIAL_CHECK_FRAMES == 0 && budget->expired(budget->context)) {
			unsigned prior = (i + XA_AUDIO_PKT_FRAMES - 1u) % XA_AUDIO_PKT_FRAMES;
			const s32 *last = mix->blend ? mix->binaural[prior] : mix->stereo[prior];

			fallback_from[0] = last[0];
			fallback_from[1] = last[1];
			fallback_at = i;
			fallback_frames = MIN(XA_AUDIO_SPLICE_FRAMES, XA_AUDIO_PKT_FRAMES - i);
			mix->spatial_limited = true;
			mix->blend = 0;
		}
		if (i >= fallback_at) {
			u32 old = fallback_frames - MIN(i + 1u - fallback_at, fallback_frames);
			for (unsigned ear = 0; ear < 2; ear++)
				mix->binaural[i][ear] = mix->stereo[i][ear] +
					(fallback_from[ear] - mix->stereo[i][ear]) * (s32)old / (s32)fallback_frames;
			continue;
		}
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
