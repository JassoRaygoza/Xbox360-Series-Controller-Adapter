
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/gip.h"

int xa_debug = 2;
void xa_log(const char *fmt, ...) { (void)fmt; }
static u64 clock_ms = 1000;
u64 xa_now_ms(void) { return clock_ms; }
void xa_sleep_ms(unsigned int ms) { (void)ms; }
int xa_random(void *buf, int len) { memset(buf, 0x42, len); return 0; }

static int sent_cnt = 0;
static u8 last_q = 99;
static int last_len = 0;
static u8 last_buf[2048];
int xa_dongle_send(struct xa_client *client, const u8 *data, int len, enum xa_dongle_queue q) {
    (void)client;
    sent_cnt++;
    last_q = q;
    last_len = len;
    assert(len > 0 && len <= (int)sizeof(last_buf));
    memcpy(last_buf, data, len);
    return 0;
}
int xa_dongle_set_key(struct xa_client *c, const u8 *k, int l) { (void)c; (void)k; (void)l; return 0; }

/* Copy of audio_360.c f32_to_q15 + downmix + pack to test on host */
static inline s32 f32_to_q15(u32 u) {
    u32 exp = (u >> 23) & 0xffu;
    u32 mant = u & 0x7fffffu;
    s32 mag;
    if (exp <= 111u || exp == 255u) return 0;
    if (exp > 130u) mag = 131071;
    else {
        u32 sig = 0x800000u | mant;
        u32 shift = 135u - exp;
        mag = (s32)(sig >> shift);
    }
    return (u >> 31) ? -mag : mag;
}

static inline s32 clamp_s16(s32 v) {
    if (v > 32767) return 32767;
    if (v < -32767) return -32767;
    return v;
}

int main(void) {
    /* 1. Verify f32_to_q15 accuracy across values */
    float vals[] = { 0.0f, 0.5f, -0.5f, 0.25f, 0.9999f, -1.0f, 1.5f, -1e-7f };
    for (int i = 0; i < 8; i++) {
        u32 bits;
        memcpy(&bits, &vals[i], 4);
        s32 q = f32_to_q15(bits);
        s32 expected = clamp_s16((s32)(vals[i] * 32768.0f));
        if (fabsf(vals[i]) <= 1.0f)
            assert(abs(q - expected) <= 2);
    }

    /* 2. Test GIP cid=1 headset handshake & streaming */
    struct xa_client xc = { .wcid = 1, .encryption_enabled = true };
    struct gip_client *gc = gip_client_new(&xc, NULL, NULL);
    assert(gc);
    gc->identified = true;
    gc->gamepad = true;
    gc->auth.done = true;
    gip_poll(gc);
    assert(sent_cnt == 0 && !gip_headset_streaming(gc));

    /* cid=1 ANNOUNCE (cmd=02, opt=0x21 (INTERNAL|1), seq=1, len=28) */
    u8 ann[4 + 28] = { 0x02, 0x21, 0x01, 28 };
    ann[4 + 8] = 0x5e; ann[4 + 9] = 0x04; /* Microsoft 045e */
    ann[4 + 10] = 0x12; ann[4 + 11] = 0x0b;
    gip_rx(gc, ann, sizeof(ann));
    assert(gc->hs.present && !gc->hs.identified);

    /* cid=1 IDENTIFY response with audio_formats + Windows.Xbox.Input.Headset */
    u8 id[4 + 80];
    memset(id, 0, sizeof(id));
    id[0] = 0x04; id[1] = 0x21; id[2] = 0x02; id[3] = 80;
    u8 *d = id + 4;
    /* base = d + 16; audio_formats_offset at d+20 = 16; classes_offset at d+26 = 24 */
    d[20] = 16; d[21] = 0;
    d[26] = 24; d[27] = 0;
    /* audio_formats at base+16: count=1, in=0x09 (24kHz mono), out=0x10 (48kHz stereo) */
    d[16 + 16] = 1; d[16 + 17] = 0x09; d[16 + 18] = 0x10;
    /* classes at base+24: count=1, len=26, "Windows.Xbox.Input.Headset" */
    d[16 + 24] = 1; d[16 + 25] = 26; d[16 + 26] = 0;
    memcpy(d + 16 + 27, "Windows.Xbox.Input.Headset", 26);
    gip_rx(gc, id, sizeof(id));
    assert(gc->hs.identified && gc->hs.is_headset && gc->hs.fmt_in == 0x09 && gc->hs.fmt_out == 0x10);

    /* cid=1 AUDIO_CONTROL format ack: cmd=0x08, opt=0x21, seq=3, len=3, data={0x02, 0x09, 0x10} */
    u8 fmt_ack[7] = { 0x08, 0x21, 0x03, 3, 0x02, 0x09, 0x10 };
    gip_rx(gc, fmt_ack, sizeof(fmt_ack));
    assert(gc->hs.audio_ready && gc->hs.sample_rate == 48000 && gc->hs.channels == 2 && gc->hs.fragment_size == 1536);

    /* cid=1 AUDIO_CONTROL volume ack -> active! */
    u8 vol_ack[12] = { 0x08, 0x21, 0x04, 8, 0x03, 0x04, 100, 50, 100, 0, 0, 0 };
    gip_rx(gc, vol_ack, sizeof(vol_ack));
    gip_poll(gc);
    assert(gip_headset_streaming(gc));

    /* Send 8ms stereo PCM frame */
    u8 pcm[384 * 4];
    memset(pcm, 0x55, sizeof(pcm));
    assert(gip_headset_send_audio(gc, pcm, 384) == 0);
    assert(last_q == XA_DONGLE_QUEUE_AUDIO);
    assert(last_len == 6 + 1536); /* 6-byte GIP header + 1536-byte PCM */
    assert(last_buf[0] == 0x60 && last_buf[1] == 0x21);

    /* Unplug headset status on cid=1 */
    u8 unplug[8] = { 0x03, 0x21, 0x05, 4, 0x00, 0, 0, 0 };
    gip_rx(gc, unplug, sizeof(unplug));
    assert(!gip_headset_streaming(gc) && !gc->hs.present);

    /* Old packets from the detached headset must not re-open the audio path. */
    gip_rx(gc, id, sizeof(id));
    gip_rx(gc, fmt_ack, sizeof(fmt_ack));
    gip_rx(gc, vol_ack, sizeof(vol_ack));
    assert(!gc->hs.identified && !gip_headset_streaming(gc));

    /* A late plug-in can start with STATUS and no ANNOUNCE. Retry a lost IDENTIFY. */
    u8 connected[] = { 0x03, 0x21, 0x06, 4, 0x80, 0, 0, 0 };
    int sent_before = sent_cnt;
    gip_rx(gc, connected, sizeof(connected));
    assert(gc->hs.present && sent_cnt == sent_before + 1 && last_buf[0] == 0x04);
    gip_poll(gc);
    assert(sent_cnt == sent_before + 1);
    clock_ms += 1000;
    gip_poll(gc);
    assert(sent_cnt == sent_before + 2 && last_buf[0] == 0x04);
    gip_rx(gc, id, sizeof(id));
    assert(!gip_headset_streaming(gc) && last_buf[0] == 0x08);
    sent_before = sent_cnt;
    clock_ms += 1000;
    gip_poll(gc);
    assert(sent_cnt == sent_before + 1 && last_buf[0] == 0x08);
    gip_rx(gc, fmt_ack, sizeof(fmt_ack));
    gip_rx(gc, vol_ack, sizeof(vol_ack));
    gip_poll(gc);
    assert(gip_headset_streaming(gc));

    /* Controller power-off drops the headset and schedules transport teardown. */
    u8 power_off[] = { 0x03, 0x20, 0x07, 4, 0x00, 0, 0, 0 };
    gip_rx(gc, power_off, sizeof(power_off));
    assert(xc.disconnected && !gip_headset_streaming(gc));
    gip_rx(gc, connected, sizeof(connected));
    assert(!gc->hs.present);

    gip_client_free(gc);
    printf("HOST_ASAN_TEST_OK\n");
    return 0;
}
