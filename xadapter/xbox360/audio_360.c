// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Captures mixed 48 kHz 5.1 game/system audio via xboxkrnl MEC ordinals 800/801/802
 * and converts planar IEEE-754 big-endian floats to fixed-point PCM for the driver
 * thread without emitting any PowerPC FPU instructions in the capture callback.
 */
#include <string.h>

#include <xecore/xboxkrnl.h>

#include "../core/platform.h"
#include "audio_mix.h"

#define BARRIER() __asm__ __volatile__("lwsync" ::: "memory")

#define ORD_XAudioRegisterRenderDriverClient 800
#define ORD_XAudioUnregisterRenderDriverClient 801
#define ORD_XAudioCaptureRenderDriverFrame 802

#define RENDER_STRIDE 256u
#define AUDIO_RING_FRAMES 8192u /* power of two, with spare capacity during stalls */
#define AUDIO_ROUTE_RETRY_MS 1000u
#define SPATIAL_MAX_ADVANCE (2u * RENDER_STRIDE)
#define SPATIAL_MAX_ELAPSED_MS 20u

struct render_mec_client {
	u32 callback;
	u32 context;
};

struct kevent360 {
	u32 header;
	s32 signal_state;
	u32 wait_flink;
	u32 wait_blink;
};
_Static_assert(sizeof(struct kevent360) == 16, "Xbox 360 KEVENT must be 16 bytes");

/* NV64 thunk in thunks.s wrapping XaRenderCaptureC */
void XaRenderCapture(void *context);

static long (*pRegisterMec)(struct render_mec_client *client, void **out_handle);
static long (*pUnregisterMec)(void *handle);
static long (*pCaptureFrame)(void *handle, u32 *samples);

static struct render_mec_client g_mec_client;
static void *volatile g_mec_handle;
/* xecore's KEVENT is typedef void * (4 bytes); kernel dispatcher expects a 16-byte header. */
static struct kevent360 g_audio_event __attribute__((aligned(8)));
static volatile u32 g_streaming;
static volatile u32 g_cb_calls;
static volatile u32 g_overrun_frames; /* capture callback only */
static u32 g_trimmed_frames;           /* driver thread only */
static volatile u32 g_peak_q15;
static volatile u32 g_nonzero_cbs;
static volatile u32 g_cap_other_ret;
static volatile u32 g_test_frames;
static u32 g_test_phase;
static u64 g_next_route_retry_ms;

/* One full 500 Hz period at 48 kHz (amplitude ~4096 = -18 dBFS, no FPU needed). */
static const s16 k_sine_96[96] = {
	    0,   268,   535,   799,  1060,  1317,  1567,  1811,
	 2048,  2276,  2493,  2701,  2896,  3079,  3250,  3406,
	 3547,  3674,  3784,  3879,  3957,  4017,  4061,  4087,
	 4096,  4087,  4061,  4017,  3957,  3879,  3784,  3674,
	 3547,  3406,  3250,  3079,  2896,  2701,  2493,  2276,
	 2048,  1811,  1567,  1317,  1060,   799,   535,   268,
	    0,  -268,  -535,  -799, -1060, -1317, -1567, -1811,
	-2048, -2276, -2493, -2701, -2896, -3079, -3250, -3406,
	-3547, -3674, -3784, -3879, -3957, -4017, -4061, -4087,
	-4096, -4087, -4061, -4017, -3957, -3879, -3784, -3674,
	-3547, -3406, -3250, -3079, -2896, -2701, -2493, -2276,
	-2048, -1811, -1567, -1317, -1060,  -799,  -535,  -268,
};

/* 128-byte aligned DMA/MEC capture buffer in .data */
static u32 g_render_buf[XA_PCM_CHANNELS * RENDER_STRIDE] __attribute__((aligned(128))) = { 0 };

static struct xa_pcm_frame g_ring[AUDIO_RING_FRAMES] __attribute__((aligned(128))) = { 0 };
static volatile u32 g_write, g_read;
static struct xa_audio_mix g_mix;

/* Convert big-endian IEEE-754 binary32 bits to Q15 magnitude * sign with zero FPU ops. */
static inline s32 f32_to_q15(u32 u)
{
	u32 exp = (u >> 23) & 0xffu;
	u32 mant = u & 0x7fffffu;
	s32 mag;

	if (exp <= 111u || exp == 255u)
		return 0;
	if (exp > 130u) {
		mag = 131071;
	} else {
		u32 sig = 0x800000u | mant;
		u32 shift = 135u - exp; /* 5..23 */
		mag = (s32)(sig >> shift);
	}
	return (u >> 31) ? -mag : mag;
}

__attribute__((used, noinline)) void XaRenderCaptureC(void *context)
{
	void *handle = g_mec_handle;
	u32 w, r, idx, cb_peak = 0, orig_test, rem_test;
	long cap_ret;

	(void)context;
	if (!g_streaming || !handle)
		return;
	cap_ret = pCaptureFrame(handle, g_render_buf);
	if ((s32)cap_ret < 0) {
		g_cap_other_ret++;
		return;
	}
	if (cap_ret != 0)
		g_cap_other_ret++;

	g_cb_calls++;
	if (!g_streaming)
		return;

	w = g_write;
	r = g_read;
	if ((w - r) > AUDIO_RING_FRAMES - RENDER_STRIDE) {
		g_overrun_frames += RENDER_STRIDE;
		return;
	}

	orig_test = rem_test = g_test_frames;
	idx = w & (AUDIO_RING_FRAMES - 1u);
	for (u32 i = 0; i < RENDER_STRIDE; i++) {
		s32 *frame = g_ring[idx].channel;

		for (unsigned channel = 0; channel < XA_PCM_CHANNELS; channel++) {
			s32 sample = f32_to_q15(g_render_buf[channel * RENDER_STRIDE + i]);
			u32 level = (u32)(sample < 0 ? -sample : sample);

			frame[channel] = sample;
			if (level > cb_peak)
				cb_peak = level;
		}
		if (rem_test) {
			s32 tone = k_sine_96[g_test_phase++];
			if (g_test_phase >= 96u)
				g_test_phase = 0;
			frame[XA_PCM_L] += tone;
			frame[XA_PCM_R] += tone;
			rem_test--;
		}

		idx = (idx + 1u) & (AUDIO_RING_FRAMES - 1u);
	}
	if (orig_test)
		g_test_frames = rem_test;
	if (cb_peak) {
		g_nonzero_cbs++;
		if (cb_peak > g_peak_q15)
			g_peak_q15 = cb_peak > 32767u ? 32767u : cb_peak;
	}
	BARRIER();
	w += RENDER_STRIDE;
	g_write = w;

	if ((w - r) >= XA_AUDIO_READY_FRAMES)
		KeSetEvent((KEVENT *)&g_audio_event, 1, 0);
}

static int register_capture(void)
{
	HANDLE krnl = NULL;
	void *handle = NULL;
	long st;

	/* SynchronizationEvent (1): auto-resets atomically on KeWaitForSingleObject wakeup */
	memset(&g_audio_event, 0, sizeof(g_audio_event));
	KeInitializeEvent((KEVENT *)&g_audio_event, 1, 0);

	if (XexGetModuleHandle("xboxkrnl.exe", &krnl) < 0 || !krnl)
		return -XA_ENODEV;

	XexGetProcedureAddress(krnl, ORD_XAudioRegisterRenderDriverClient, (void **)&pRegisterMec);
	XexGetProcedureAddress(krnl, ORD_XAudioUnregisterRenderDriverClient, (void **)&pUnregisterMec);
	XexGetProcedureAddress(krnl, ORD_XAudioCaptureRenderDriverFrame, (void **)&pCaptureFrame);
	if (!pRegisterMec || !pUnregisterMec || !pCaptureFrame) {
		xa_log("audio: kernel render capture exports unavailable\n");
		return -XA_ENODEV;
	}

	g_mec_client.callback = (u32)XaRenderCapture;
	g_mec_client.context = 0;
	BARRIER();
	st = pRegisterMec(&g_mec_client, &handle);
	if (st < 0 || !handle) {
		xa_log("audio: XAudioRegisterRenderDriverClient failed: %08x\n", (u32)st);
		return -XA_EIO;
	}
	g_mec_handle = handle;
	BARRIER();
	xa_log("audio: render capture active (handle %08x)\n", (u32)handle);
	return 0;
}

int xa_audio_shutdown(void)
{
	void *handle = g_mec_handle;
	long status;

	g_streaming = 0;
	g_test_frames = 0;
	BARRIER();
	if (!handle)
		return 0;
	status = pUnregisterMec(handle);
	if (status < 0) {
		xa_log("audio: render capture unregister failed: %08x\n", (u32)status);
		return -XA_EIO;
	}
	g_mec_handle = NULL;
	BARRIER();
	return 0;
}

bool xa_audio_update(bool wanted)
{
	u64 now = xa_now_ms();

	if (!wanted) {
		if (!g_mec_handle) {
			g_next_route_retry_ms = 0;
		} else if (g_streaming || now >= g_next_route_retry_ms) {
			g_next_route_retry_ms = xa_audio_shutdown() ? now + AUDIO_ROUTE_RETRY_MS : 0;
		}
		return false;
	}
	if (g_streaming)
		return true;
	if (!g_mec_handle) {
		if (now < g_next_route_retry_ms)
			return false;
		if (register_capture()) {
			g_next_route_retry_ms = now + AUDIO_ROUTE_RETRY_MS;
			return false;
		}
	}
	/* Start from clean cursor so stale buffers never play on plug-in */
	g_next_route_retry_ms = 0;
	g_read = g_write;
	xa_audio_mix_reset(&g_mix);
	BARRIER();
	g_streaming = 1;
	return true;
}

struct spatial_window {
	u32 captured;
	u64 started_ms;
};

static bool spatial_budget_expired(void *context)
{
	const struct spatial_window *window = context;

	return (g_write - window->captured) >= SPATIAL_MAX_ADVANCE ||
	       xa_now_ms() - window->started_ms >= SPATIAL_MAX_ELAPSED_MS;
}

void xa_audio_retry_spatial(void)
{
	g_mix.spatial_limited = false;
}

bool xa_audio_next_packet(u8 *stereo, u8 *binaural, enum xa_audio_mode mode, bool *spatial)
{
	static struct xa_pcm_frame packet[XA_AUDIO_PKT_FRAMES];
	const u32 frames = XA_AUDIO_PKT_FRAMES;
	u32 r = g_read;
	u32 w = g_write;
	u32 pending = w - r;
	u32 at, first;
	u32 skip;

	if (pending < XA_AUDIO_READY_FRAMES)
		return false;
	skip = xa_audio_skip_frames(pending);
	g_trimmed_frames += skip;
	BARRIER();
	at = (r + skip) & (AUDIO_RING_FRAMES - 1u);
	first = MIN(frames, AUDIO_RING_FRAMES - at);
	memcpy(packet, &g_ring[at], first * sizeof(*packet));
	if (first < frames)
		memcpy(packet + first, &g_ring[0], (frames - first) * sizeof(*packet));
	if (skip) {
		for (u32 i = 0; i < XA_AUDIO_SPLICE_FRAMES; i++) {
			u32 before = (r + i) & (AUDIO_RING_FRAMES - 1u);

			xa_audio_splice_frame(&packet[i], &g_ring[before], i);
		}
	}
	BARRIER();
	g_read = r + skip + frames;
	struct spatial_window window = { g_write, xa_now_ms() };
	struct xa_spatial_budget budget = { spatial_budget_expired, &window };
	bool already_limited = g_mix.spatial_limited;

	*spatial = xa_audio_mix_packet(&g_mix, packet, stereo, binaural, mode, &budget);
	if (!already_limited && g_mix.spatial_limited)
		xa_log("audio: spatial rendering fell behind, using stereo\n");
	return true;
}

void xa_audio_wait(u32 timeout_ms)
{
	int64_t timeout = -(int64_t)timeout_ms * 10000;

	KeWaitForSingleObject(&g_audio_event, 0, 0, 0, &timeout);
}

void xa_audio_stats(volatile u32 *cb_calls, volatile u32 *registered, volatile u32 *dropped)
{
	if (cb_calls)
		*cb_calls = g_cb_calls;
	if (registered)
		*registered = g_mec_handle != NULL ? 1u : 0u;
	if (dropped)
		*dropped = g_overrun_frames + g_trimmed_frames;
}

void xa_audio_buffer_stats(u32 *pending, u32 *trimmed, u32 *overrun)
{
	*pending = g_streaming ? g_write - g_read : 0;
	*trimmed = g_trimmed_frames;
	*overrun = g_overrun_frames;
}

void xa_audio_diag(volatile u32 *peak_q15, volatile u32 *nonzero_cbs, volatile u32 *cap_other_ret)
{
	if (peak_q15)
		*peak_q15 = g_peak_q15;
	if (nonzero_cbs)
		*nonzero_cbs = g_nonzero_cbs;
	if (cap_other_ret)
		*cap_other_ret = g_cap_other_ret;
}

void xa_audio_trigger_test(u32 ms)
{
	u32 frames = ms * 48u;

	if (frames > XA_AUDIO_RATE * 10u)
		frames = XA_AUDIO_RATE * 10u;
	g_test_phase = 0;
	BARRIER();
	g_test_frames = frames;
}
