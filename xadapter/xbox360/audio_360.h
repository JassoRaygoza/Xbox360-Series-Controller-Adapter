/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * System-wide Xbox 360 game audio capture (xboxkrnl MEC ordinals 800/801/802)
 * with integer-only IEEE-754 float -> S16_LE 5.1-to-stereo downmix for DPC safety.
 */
#pragma once

#include "../core/compat.h"

#define XA_AUDIO_RATE 48000u
#define XA_AUDIO_PKT_FRAMES 384u /* 8 ms @ 48 kHz = 1536 bytes S16_LE stereo */

/* Register XAudio render driver client and initialize wakeup event. Returns 0 or -err. */
int xa_audio_init(void);

/* Unregister render capture before module unload/release. */
void xa_audio_shutdown(void);

/* Enable/disable ring population and reset read cursor when starting. */
void xa_audio_set_streaming(bool active);

/* Number of 48 kHz stereo frames currently buffered for TX. */
u32 xa_audio_avail(void);

/* Discard oldest frames if latency exceeds max_keep_frames (keeps lag bounded). */
void xa_audio_trim(u32 max_keep_frames);

/* Pop `frames` 48 kHz S16_LE stereo frames into `dst` (4 * frames bytes). Returns 1 if popped, 0 if short. */
int xa_audio_pop_48k_stereo(u8 *dst, u32 frames);

/* Wait until at least 384 frames are available or timeout_ms elapses. */
void xa_audio_wait(u32 timeout_ms);

/* Snapshot diagnostics: cb_calls, registered (0/1), dropped frames. */
void xa_audio_stats(volatile u32 *cb_calls, volatile u32 *registered, volatile u32 *dropped);

/* Snapshot capture diagnostics: peak Q15 [0..32767], non-zero callbacks, non-zero capture returns. */
void xa_audio_diag(volatile u32 *peak_q15, volatile u32 *nonzero_cbs, volatile u32 *cap_other_ret);

/* Trigger a soft 500 Hz stereo test tone for `ms` milliseconds (0 disables; integer LUT, no FPU). */
void xa_audio_trigger_test(u32 ms);
