/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * System-wide Xbox 360 game audio capture (xboxkrnl MEC ordinals 800/801/802)
 * with integer-only conversion for DPC safety. Mixing runs on the driver thread.
 */
#pragma once

#include "../core/compat.h"

#define XA_AUDIO_RATE 48000u
#define XA_AUDIO_PKT_FRAMES 384u /* 8 ms @ 48 kHz = 1536 bytes S16_LE stereo */
#define XA_AUDIO_RESERVE_FRAMES (2u * XA_AUDIO_PKT_FRAMES) /* 16 ms */
#define XA_AUDIO_READY_FRAMES (XA_AUDIO_RESERVE_FRAMES + XA_AUDIO_PKT_FRAMES)
#define XA_AUDIO_HIGH_WATER_FRAMES (8u * XA_AUDIO_PKT_FRAMES) /* 64 ms */
#define XA_AUDIO_TRIM_TARGET_FRAMES (5u * XA_AUDIO_PKT_FRAMES) /* 40 ms */

enum xa_audio_mode {
	XA_AUDIO_AUTO, XA_AUDIO_STEREO, XA_AUDIO_BINAURAL, XA_AUDIO_MODE_COUNT,
};

enum xa_audio_mode xa_audio_parse_mode(const u8 *data, u32 length);
const char *xa_audio_mode_name(enum xa_audio_mode mode);

/* Keep normal capture bursts intact. After a longer stall discard whole packets. */
static inline u32 xa_audio_skip_frames(u32 pending)
{
	if (pending <= XA_AUDIO_HIGH_WATER_FRAMES)
		return 0;
	return (pending - XA_AUDIO_TRIM_TARGET_FRAMES) / XA_AUDIO_PKT_FRAMES * XA_AUDIO_PKT_FRAMES;
}

/* Keep render capture registered only while a negotiated headset needs it. */
bool xa_audio_update(bool wanted);

/* Unregister render capture before module unload/release. Returns 0 or -err. */
int xa_audio_shutdown(void);

/* Read one 8 ms packet while keeping a reserve for uneven capture callbacks. */
bool xa_audio_next_packet(u8 *stereo, u8 *binaural, enum xa_audio_mode mode, bool *spatial);

/* Allow binaural rendering again after an explicit profile selection. */
void xa_audio_retry_spatial(void);

/* Wait until a packet can be read while keeping the reserve, or timeout_ms elapses. */
void xa_audio_wait(u32 timeout_ms);

/* Snapshot diagnostics: cb_calls, registered (0/1), dropped frames. */
void xa_audio_stats(volatile u32 *cb_calls, volatile u32 *registered, volatile u32 *dropped);
void xa_audio_buffer_stats(u32 *pending, u32 *trimmed, u32 *overrun);

/* Snapshot capture diagnostics: peak Q15 [0..32767], non-zero callbacks, non-zero capture returns. */
void xa_audio_diag(volatile u32 *peak_q15, volatile u32 *nonzero_cbs, volatile u32 *cap_other_ret);

/* Trigger a soft 500 Hz stereo test tone for `ms` milliseconds (0 disables; integer LUT, no FPU). */
void xa_audio_trigger_test(u32 ms);
