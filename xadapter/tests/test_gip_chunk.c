
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core/gip.h"

int xa_debug = 2;
void xa_log(const char *fmt, ...) { (void)fmt; }
u64 xa_now_ms(void) { static u64 t = 1000; return t += 100; }
void xa_sleep_ms(unsigned int ms) { (void)ms; }
int xa_random(void *buf, int len) { memset(buf, 0x11, len); return 0; }
int xa_dongle_send(struct xa_client *c, const u8 *d, int l, enum xa_dongle_queue q) {
    (void)c; (void)d; (void)l; (void)q; return 0;
}
int xa_dongle_set_key(struct xa_client *c, const u8 *k, int l) { (void)c; (void)k; (void)l; return 0; }

int main(void) {
    struct xa_client xc = { .wcid = 1, .encryption_enabled = true };
    struct gip_client *gc = gip_client_new(&xc, NULL, NULL);
    assert(gc);

    /* Multi-chunk IDENTIFY on cid=0 */
    u8 payload[80];
    memset(payload, 0, sizeof(payload));
    /* classes offset at +26 -> off = 24 relative to +16 */
    payload[26] = 24; payload[27] = 0;
    payload[16 + 24] = 1; payload[16 + 25] = 26; payload[16 + 26] = 0;
    memcpy(payload + 16 + 27, "Windows.Xbox.Input.Gamepad", 26);

    /* Chunk 1: start (opt=0x20|0x10|0x40|0x80 = 0xf0), len=58, off=80 */
    u8 c1[5 + 58] = { 0x04, 0xf0, 0x01, 58, 80 };
    memcpy(c1 + 5, payload, 58);
    gip_rx(gc, c1, sizeof(c1));
    assert(gc->in.data != NULL && !gc->identified);

    /* Chunk 2: cont (opt=0xa0|0x10 = 0xb0), len=22, off=58 */
    u8 c2[5 + 22] = { 0x04, 0xb0, 0x01, 22, 58 };
    memcpy(c2 + 5, payload + 58, 22);
    gip_rx(gc, c2, sizeof(c2));

    /* Chunk 3: end (opt=0xa0), len=0, off=80 */
    u8 c3[5] = { 0x04, 0xa0, 0x01, 0, 80 };
    gip_rx(gc, c3, sizeof(c3));
    assert(gc->identified && gc->gamepad);

    /* Simulate multi-chunk outbound AUTH2 from client 0 + simultaneous cid=1 IDENTIFY chunk */
    const u8 headset_connected[] = { 0x03, 0x21, 0x01, 4, 0x80, 0, 0, 0 };
    gip_rx(gc, headset_connected, sizeof(headset_connected));
    u8 big_hs[120];
    memset(big_hs, 0, sizeof(big_hs));
    big_hs[26] = 24;
    big_hs[16 + 24] = 1; big_hs[16 + 25] = 26;
    memcpy(big_hs + 16 + 27, "Windows.Xbox.Input.Headset", 26);
    big_hs[20] = 16;
    big_hs[16 + 16] = 1; big_hs[16 + 17] = 0x09; big_hs[16 + 18] = 0x10;

    u8 h1[5 + 58] = { 0x04, 0xf1, 0x01, 58, 120 };
    memcpy(h1 + 5, big_hs, 58);
    gip_rx(gc, h1, sizeof(h1));
    u8 h2[5 + 58] = { 0x04, 0xa1, 0x01, 58, 58 };
    memcpy(h2 + 5, big_hs + 58, 58);
    gip_rx(gc, h2, sizeof(h2));
    u8 h3[5 + 4] = { 0x04, 0xb1, 0x01, 4, 116 };
    memcpy(h3 + 5, big_hs + 116, 4);
    gip_rx(gc, h3, sizeof(h3));
    u8 h4[5] = { 0x04, 0xa1, 0x01, 0, 120 };
    gip_rx(gc, h4, sizeof(h4));
    assert(gc->hs.identified && gc->hs.is_headset && gc->hs.fmt_out == 0x10);

    gip_client_free(gc);
    printf("CHUNKED_ASAN_OK\n");
    return 0;
}
