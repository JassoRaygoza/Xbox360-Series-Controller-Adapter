// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * GIP, the Xbox One / Series controller protocol: framing, chunking, the
 * announce/identify/power handshake, security handshake (v2, ECDH) and gamepad input.
 * Ported from xone (bus/protocol.c, auth/auth.c, auth/crypto.c, driver/gamepad.c),
 * Copyright (C) 2021-2023 Severin von Wnuck-Lipinski.
 *
 * xone runs the key exchange in work items after the received packet is hashed into
 * the transcript; here everything is synchronous, so received handshake data is hashed
 * before replying, except the client's Finished message, which is checked against the
 * transcript without itself.
 */
#include <stdlib.h>

#include "gip.h"
#include "../third_party/micro-ecc/uECC.h"

#define GIP_HDR_CLIENT_ID GENMASK(3, 0)
#define GIP_HDR_MIN_LENGTH 3

/* max length, even for wireless packets (except audio) */
#define GIP_PKT_MAX_LENGTH 58
/* reliable packet transmission coalesce count */
#define GIP_PKT_COALESCE_COUNT 5
#define GIP_CHUNK_BUF_MAX_LENGTH 0xffff

#define GIP_STATUS_CONNECTED BIT(7)
#define GIP_VKEY_LEFT_WIN 0x5b
#define GIP_LED_BRIGHTNESS_DEFAULT 20

enum gip_command {
	GIP_CMD_ACKNOWLEDGE = 0x01,
	GIP_CMD_ANNOUNCE = 0x02,
	GIP_CMD_STATUS = 0x03,
	GIP_CMD_IDENTIFY = 0x04,
	GIP_CMD_POWER = 0x05,
	GIP_CMD_AUTHENTICATE = 0x06,
	GIP_CMD_VIRTUAL_KEY = 0x07,
	GIP_CMD_AUDIO_CONTROL = 0x08,
	GIP_CMD_RUMBLE = 0x09,
	GIP_CMD_LED = 0x0a,
	GIP_CMD_INPUT = 0x20,
	GIP_CMD_AUDIO_SAMPLES = 0x60,
};

enum gip_power_mode {
	GIP_PWR_ON = 0x00,
	GIP_PWR_SLEEP = 0x01,
};

enum gip_audio_control {
	GIP_AUD_CTRL_VOLUME_CHAT = 0x00,
	GIP_AUD_CTRL_FORMAT_CHAT = 0x01,
	GIP_AUD_CTRL_FORMAT = 0x02,
	GIP_AUD_CTRL_VOLUME = 0x03,
};

#define GIP_AUD_VOLUME_UNMUTED 0x04
#define GIP_AUD_FORMAT_12KHZ_STEREO 0x04
#define GIP_AUD_FORMAT_48KHZ_STEREO 0x10
#define GIP_HS_PID_CHAT 0x0111
#define GIP_HS_POWER_MAX_RETRIES 6
#define GIP_HS_POWER_DELAY_MS 500
#define GIP_HS_NEGOTIATE_RETRY_MS 1000

static const u32 gip_audio_rates[17] = {
	0,     8000,  8000,  12000, 12000, 16000, 16000, 20000, 20000,
	24000, 24000, 32000, 32000, 40000, 40000, 48000, 48000,
};

enum gip_option {
	GIP_OPT_ACKNOWLEDGE = BIT(4),
	GIP_OPT_INTERNAL = BIT(5),
	GIP_OPT_CHUNK_START = BIT(6),
	GIP_OPT_CHUNK = BIT(7),
};

struct gip_header {
	u8 command;
	u8 options;
	u8 sequence;
	u32 packet_length;
	u32 chunk_offset;
};

/* ---- framing -------------------------------------------------------------------- */

static int encode_varint(u8 *buf, u32 val)
{
	int i;

	for (i = 0; i < 4; i++) {
		buf[i] = val;
		if (val > GENMASK(6, 0))
			buf[i] |= BIT(7);
		val >>= 7;
		if (!val)
			break;
	}
	return i + 1;
}

static int decode_varint(const u8 *data, int len, u32 *val)
{
	int i;

	for (i = 0; i < 4 && i < len; i++) {
		*val |= (u32)(data[i] & GENMASK(6, 0)) << (i * 7);
		if (!(data[i] & BIT(7)))
			break;
	}
	return i + 1;
}

static int actual_header_length(const struct gip_header *hdr)
{
	u32 pkt_len = hdr->packet_length, chunk_offset = hdr->chunk_offset;
	int len = GIP_HDR_MIN_LENGTH;

	do {
		len++;
		pkt_len >>= 7;
	} while (pkt_len);

	if (hdr->options & GIP_OPT_CHUNK) {
		while (chunk_offset) {
			len++;
			chunk_offset >>= 7;
		}
	}
	return len;
}

static int header_length(const struct gip_header *hdr)
{
	int len = actual_header_length(hdr);

	/* round up to an even length */
	return len + (len % 2);
}

static void encode_header(const struct gip_header *hdr, u8 *buf)
{
	int len = 0;

	buf[len++] = hdr->command;
	buf[len++] = hdr->options;
	buf[len++] = hdr->sequence;
	len += encode_varint(buf + len, hdr->packet_length);

	/* header length must be even */
	if (actual_header_length(hdr) % 2) {
		buf[len - 1] |= BIT(7);
		buf[len++] = 0;
	}

	if (hdr->options & GIP_OPT_CHUNK)
		encode_varint(buf + len, hdr->chunk_offset);
}

static int decode_header(struct gip_header *hdr, const u8 *data, int len)
{
	int hdr_len = 0;

	hdr->command = data[hdr_len++];
	hdr->options = data[hdr_len++];
	hdr->sequence = data[hdr_len++];
	hdr->packet_length = 0;
	hdr->chunk_offset = 0;

	hdr_len += decode_varint(data + hdr_len, len - hdr_len, &hdr->packet_length);
	if (hdr->options & GIP_OPT_CHUNK)
		hdr_len += decode_varint(data + hdr_len, len - hdr_len, &hdr->chunk_offset);
	return hdr_len;
}

/* ---- sending -------------------------------------------------------------------- */

static void client_chunks(struct gip_client *gc, u8 cid, struct gip_chunk_buf **in,
			  struct gip_chunk_buf **out)
{
	if (cid) {
		*in = &gc->hs.in;
		*out = &gc->hs.out;
	} else {
		*in = &gc->in;
		*out = &gc->out;
	}
}

static int send_simple(struct gip_client *gc, struct gip_header *hdr, const u8 *data)
{
	u8 buf[16 + GIP_PKT_MAX_LENGTH];
	int hdr_len = header_length(hdr);

	if (hdr_len + hdr->packet_length > sizeof(buf))
		return -XA_ENOSPC;

	/* sequence numbers are never zero */
	while (!hdr->sequence)
		hdr->sequence = gc->sequence++;

	encode_header(hdr, buf);
	if (data && hdr->packet_length)
		memcpy(buf + hdr_len, data, hdr->packet_length);

	return xa_dongle_send(gc->xc, buf, hdr_len + hdr->packet_length, XA_DONGLE_QUEUE_DATA);
}

static void free_chunk(struct gip_chunk_buf *buf)
{
	free(buf->data);
	memset(buf, 0, sizeof(*buf));
}

static int send_pkt(struct gip_client *gc, u8 cid, struct gip_header *hdr, const u8 *data)
{
	struct gip_chunk_buf *in_buf, *out_buf;
	u32 total = hdr->packet_length;
	int err;

	hdr->options = (hdr->options & ~GIP_HDR_CLIENT_ID) | (cid & GIP_HDR_CLIENT_ID);
	if (total <= GIP_PKT_MAX_LENGTH)
		return send_simple(gc, hdr, data);

	/* the first chunk's offset is the total length; the rest follow its acknowledgment */
	hdr->options |= GIP_OPT_ACKNOWLEDGE | GIP_OPT_CHUNK_START | GIP_OPT_CHUNK;
	hdr->chunk_offset = total;
	hdr->packet_length = GIP_PKT_MAX_LENGTH;

	err = send_simple(gc, hdr, data);
	if (err)
		return err;

	client_chunks(gc, cid, &in_buf, &out_buf);
	free_chunk(out_buf);
	out_buf->data = malloc(total);
	if (!out_buf->data)
		return -XA_ENOMEM;
	memcpy(out_buf->data, data, total);
	out_buf->command = hdr->command;
	out_buf->options = hdr->options & ~(GIP_OPT_ACKNOWLEDGE | GIP_OPT_CHUNK_START);
	out_buf->sequence = hdr->sequence;
	out_buf->length = total;
	return 0;
}

static int send_cmd(struct gip_client *gc, u8 cid, u8 command, u8 options, const void *data, u32 len)
{
	struct gip_header hdr = {
		.command = command,
		.options = options,
		.packet_length = len,
	};

	return send_pkt(gc, cid, &hdr, data);
}

static int acknowledge(struct gip_client *gc, u8 cid, const struct gip_header *ack)
{
	struct gip_chunk_buf *in_buf, *out_buf;
	u32 len = ack->chunk_offset + ack->packet_length;
	struct gip_header hdr = {
		.command = GIP_CMD_ACKNOWLEDGE,
		.options = GIP_OPT_INTERNAL,
		.sequence = ack->sequence,
		.packet_length = 9,
	};
	u8 pkt[9] = { 0 };

	client_chunks(gc, cid, &in_buf, &out_buf);
	pkt[1] = ack->command;
	pkt[2] = GIP_OPT_INTERNAL | (cid & GIP_HDR_CLIENT_ID);
	put_le16(pkt + 3, len);
	if ((ack->options & GIP_OPT_CHUNK) && in_buf->data)
		put_le16(pkt + 7, in_buf->length - len);

	return send_pkt(gc, cid, &hdr, pkt);
}

static int send_remaining_chunks(struct gip_client *gc, u8 cid, u32 offset)
{
	struct gip_chunk_buf *in_buf, *out_buf;
	struct gip_header hdr;
	u32 left;
	int err;

	client_chunks(gc, cid, &in_buf, &out_buf);
	hdr = (struct gip_header){
		.command = out_buf->command,
		.options = out_buf->options,
		.sequence = out_buf->sequence,
	};
	left = out_buf->length - offset;

	for (int n = GIP_PKT_COALESCE_COUNT; left && n; n--) {
		/* the last chunk asks for an acknowledgment */
		if (left <= GIP_PKT_MAX_LENGTH)
			hdr.options |= GIP_OPT_ACKNOWLEDGE;

		hdr.packet_length = MIN(left, (u32)GIP_PKT_MAX_LENGTH);
		hdr.chunk_offset = out_buf->length - left;
		err = send_simple(gc, &hdr, out_buf->data + hdr.chunk_offset);
		if (err)
			return err;
		left -= hdr.packet_length;
	}
	return 0;
}

static int handle_acknowledge(struct gip_client *gc, u8 cid, const u8 *data, u32 len)
{
	struct gip_chunk_buf *in_buf, *out_buf;
	struct gip_header hdr;
	u32 acked;

	client_chunks(gc, cid, &in_buf, &out_buf);
	if (len != 9 || !out_buf->data || data[1] != out_buf->command)
		return 0;

	/* the length comes from the device: never trust it to index the buffer */
	acked = get_le16(data + 3);
	if (acked < out_buf->length)
		return send_remaining_chunks(gc, cid, acked);

	/* an empty chunk completes the transfer */
	hdr = (struct gip_header){
		.command = out_buf->command,
		.options = out_buf->options,
		.sequence = out_buf->sequence,
		.packet_length = 0,
		.chunk_offset = out_buf->length,
	};
	free_chunk(out_buf);
	return send_simple(gc, &hdr, NULL);
}

/* ---- security handshake (auth v2) ------------------------------------------------- */

enum gip_auth_command {
	GIP_AUTH_CMD_HOST_HELLO = 0x01,
	GIP_AUTH_CMD_CLIENT_HELLO = 0x02,
	GIP_AUTH_CMD_CLIENT_CERTIFICATE = 0x03,
	GIP_AUTH_CMD_HOST_SECRET = 0x05,
	GIP_AUTH_CMD_HOST_FINISH = 0x07,
	GIP_AUTH_CMD_CLIENT_FINISH = 0x08,

	GIP_AUTH2_CMD_HOST_HELLO = 0x21,
	GIP_AUTH2_CMD_CLIENT_HELLO = 0x22,
	GIP_AUTH2_CMD_CLIENT_CERTIFICATE = 0x23,
	GIP_AUTH2_CMD_CLIENT_PUBKEY = 0x24,
	GIP_AUTH2_CMD_HOST_PUBKEY = 0x25,
	GIP_AUTH2_CMD_HOST_FINISH = 0x26,
	GIP_AUTH2_CMD_CLIENT_FINISH = 0x27,
};

#define GIP_AUTH_OPT_ACKNOWLEDGE BIT(0)
#define GIP_AUTH_OPT_REQUEST BIT(1)
#define GIP_AUTH_OPT_FROM_HOST BIT(6)

#define AUTH_HS_LEN 6      /* context, options, error, command, be16 length */
#define AUTH_DATA_HDR_LEN 4 /* command, version, be16 length */
#define AUTH_HDR_LEN (AUTH_HS_LEN + AUTH_DATA_HDR_LEN)
#define AUTH_TRAILER_LEN 8

/* sizes of the client messages that are requested */
#define AUTH2_CLIENT_HELLO_LEN (32 + 108 + 32)
#define AUTH2_CLIENT_CERT_LEN (4 + 136 + 32 + 20 + 576)
#define AUTH2_CLIENT_PUBKEY_LEN (64 + 64)
#define AUTH2_CLIENT_FINISH_LEN (32 + 32)
#define AUTH_CLIENT_HELLO_LEN (32 + 48)

#define AUTH_TRANSCRIPT_LEN 32
#define AUTH_SESSION_KEY_LEN 16

static void put_be16(u8 *p, u16 v)
{
	p[0] = v >> 8;
	p[1] = v;
}

/* pkt has room for the headers in front and the trailer behind */
static int auth_send(struct gip_client *gc, u8 cmd, u8 *pkt, u16 len)
{
	u16 data_len = len - AUTH_HS_LEN - AUTH_TRAILER_LEN;

	pkt[0] = 0x00; /* handshake context */
	pkt[1] = GIP_AUTH_OPT_ACKNOWLEDGE | GIP_AUTH_OPT_FROM_HOST;
	pkt[2] = 0x00;
	pkt[3] = cmd;
	put_be16(pkt + 4, data_len);
	pkt[6] = cmd;
	pkt[7] = cmd >= GIP_AUTH2_CMD_HOST_HELLO ? 0x02 : 0x01;
	put_be16(pkt + 8, data_len - AUTH_DATA_HDR_LEN);

	gc->auth.last_sent = cmd;
	sha256_update(&gc->auth.transcript, pkt + AUTH_HS_LEN, data_len);

	return send_cmd(gc, 0, GIP_CMD_AUTHENTICATE, GIP_OPT_INTERNAL | GIP_OPT_ACKNOWLEDGE, pkt, len);
}

static int auth_request(struct gip_client *gc, u8 cmd, u16 len)
{
	u8 req[AUTH_HS_LEN + AUTH_TRAILER_LEN] = { 0 };

	req[1] = GIP_AUTH_OPT_REQUEST | GIP_AUTH_OPT_FROM_HOST;
	req[3] = cmd;
	put_be16(req + 4, len + AUTH_DATA_HDR_LEN);
	return send_cmd(gc, 0, GIP_CMD_AUTHENTICATE, GIP_OPT_INTERNAL | GIP_OPT_ACKNOWLEDGE,
			req, sizeof(req));
}

static int auth_send_hello(struct gip_client *gc, bool v2)
{
	/* random, then 8 (v1) or 4 (v2) unknown bytes */
	u8 pkt[AUTH_HDR_LEN + GIP_AUTH_RANDOM_LEN + 8 + AUTH_TRAILER_LEN] = { 0 };
	u16 len = AUTH_HDR_LEN + GIP_AUTH_RANDOM_LEN + (v2 ? 4 : 8) + AUTH_TRAILER_LEN;
	int err = xa_random(gc->auth.random_host, GIP_AUTH_RANDOM_LEN);

	if (err)
		return err;
	memcpy(pkt + AUTH_HDR_LEN, gc->auth.random_host, GIP_AUTH_RANDOM_LEN);
	return auth_send(gc, v2 ? GIP_AUTH2_CMD_HOST_HELLO : GIP_AUTH_CMD_HOST_HELLO, pkt, len);
}

static void auth_randoms(struct gip_client *gc, u8 out[2 * GIP_AUTH_RANDOM_LEN])
{
	memcpy(out, gc->auth.random_host, GIP_AUTH_RANDOM_LEN);
	memcpy(out + GIP_AUTH_RANDOM_LEN, gc->auth.random_client, GIP_AUTH_RANDOM_LEN);
}

static int auth_send_finish(struct gip_client *gc, u8 cmd)
{
	u8 pkt[AUTH_HDR_LEN + AUTH_TRANSCRIPT_LEN + AUTH_TRAILER_LEN] = { 0 };
	u8 transcript[SHA256_LEN];

	sha256_peek(&gc->auth.transcript, transcript);
	gip_prf("Host Finished", gc->auth.master_secret, GIP_AUTH_SECRET_LEN, transcript,
		sizeof(transcript), pkt + AUTH_HDR_LEN, AUTH_TRANSCRIPT_LEN);
	return auth_send(gc, cmd, pkt, sizeof(pkt));
}

static int auth_handle_ack(struct gip_client *gc)
{
	switch (gc->auth.last_sent) {
	case GIP_AUTH2_CMD_HOST_HELLO:
		return auth_request(gc, GIP_AUTH2_CMD_CLIENT_HELLO, AUTH2_CLIENT_HELLO_LEN);
	case GIP_AUTH2_CMD_HOST_PUBKEY:
		return auth_send_finish(gc, GIP_AUTH2_CMD_HOST_FINISH);
	case GIP_AUTH2_CMD_HOST_FINISH:
		return auth_request(gc, GIP_AUTH2_CMD_CLIENT_FINISH, AUTH2_CLIENT_FINISH_LEN);
	case GIP_AUTH_CMD_HOST_HELLO:
		return auth_request(gc, GIP_AUTH_CMD_CLIENT_HELLO, AUTH_CLIENT_HELLO_LEN);
	default:
		return -XA_EINVAL;
	}
}

static int rng(uint8_t *dest, unsigned size)
{
	return xa_random(dest, size) == 0;
}

/* ECDH P-256 with the client's key, then the master secret; answers with our key */
static int auth2_exchange(struct gip_client *gc, const u8 *client_pubkey)
{
	const struct uECC_Curve_t *curve = uECC_secp256r1();
	u8 pkt[AUTH_HDR_LEN + GIP_AUTH2_PUBKEY_LEN + AUTH_TRAILER_LEN] = { 0 };
	u8 priv[32], secret[32], secret_hash[SHA256_LEN], randoms[2 * GIP_AUTH_RANDOM_LEN];
	struct sha256 sha;

	uECC_set_rng(rng);
	if (!uECC_valid_public_key(client_pubkey, curve)) {
		xa_log("gip: client public key not on P-256\n");
		return -XA_EINVAL;
	}
	if (!uECC_make_key(pkt + AUTH_HDR_LEN, priv, curve) ||
	    !uECC_shared_secret(client_pubkey, priv, secret, curve))
		return -XA_EIO;

	sha256_init(&sha);
	sha256_update(&sha, secret, sizeof(secret));
	sha256_final(&sha, secret_hash);

	auth_randoms(gc, randoms);
	gip_prf("Master Secret", secret_hash, sizeof(secret_hash), randoms, sizeof(randoms),
		gc->auth.master_secret, GIP_AUTH_SECRET_LEN);

	memset(priv, 0, sizeof(priv));
	memset(secret, 0, sizeof(secret));
	return auth_send(gc, GIP_AUTH2_CMD_HOST_PUBKEY, pkt, sizeof(pkt));
}

static int auth_complete(struct gip_client *gc)
{
	static const u8 control_complete[2] = { 0x01, 0x00 }; /* control context, complete */
	u8 randoms[2 * GIP_AUTH_RANDOM_LEN], key[AUTH_SESSION_KEY_LEN];
	int err;

	auth_randoms(gc, randoms);
	gip_prf("EXPORTER DAWN data channel session key for controller", gc->auth.master_secret,
		GIP_AUTH_SECRET_LEN, randoms, sizeof(randoms), key, sizeof(key));

	err = send_cmd(gc, 0, GIP_CMD_AUTHENTICATE, GIP_OPT_INTERNAL, control_complete,
		       sizeof(control_complete));
	if (!err)
		err = xa_dongle_set_key(gc->xc, key, sizeof(key));
	memset(key, 0, sizeof(key));
	if (err)
		return err;

	gc->auth.done = true;
	xa_log("gip: client %d authenticated\n", gc->xc->wcid);
	if (gc->ops && gc->ops->ready)
		gc->ops->ready(gc);
	return 0;
}

static int auth_rx(struct gip_client *gc, const u8 *data, u32 len)
{
	const u8 *body = data + AUTH_HDR_LEN;
	u32 body_len = len - AUTH_HDR_LEN;
	u8 cmd;

	if (len < AUTH_HS_LEN)
		return -XA_EINVAL;
	if (data[2]) {
		xa_log("gip: client %d reports handshake error %02x\n", gc->xc->wcid, data[2]);
		return -XA_EIO;
	}

	if (data[1] & GIP_AUTH_OPT_ACKNOWLEDGE) {
		if (data[3] == 0x01)
			return auth_handle_ack(gc);
		xa_log("gip: client %d handshake failed: %02x\n", gc->xc->wcid, data[3]);
		return -XA_EIO;
	}

	if (len < AUTH_HDR_LEN)
		return -XA_EINVAL;

	/* the client answers a v1 hello with a v2 one: restart the transcript */
	if (data[3] == GIP_AUTH_CMD_CLIENT_HELLO && data[6] == GIP_AUTH2_CMD_CLIENT_HELLO) {
		sha256_init(&gc->auth.transcript);
		return auth_send_hello(gc, true);
	}

	cmd = data[6];
	if (cmd == GIP_AUTH2_CMD_CLIENT_FINISH || cmd == GIP_AUTH_CMD_CLIENT_FINISH) {
		u8 transcript[SHA256_LEN], finished[AUTH_TRANSCRIPT_LEN];

		if (body_len < AUTH2_CLIENT_FINISH_LEN)
			return -XA_EINVAL;
		sha256_peek(&gc->auth.transcript, transcript);
		gip_prf("Device Finished", gc->auth.master_secret, GIP_AUTH_SECRET_LEN, transcript,
			sizeof(transcript), finished, sizeof(finished));
		if (memcmp(body, finished, sizeof(finished))) {
			xa_log("gip: client %d transcript mismatch\n", gc->xc->wcid);
			return -XA_EIO;
		}
		sha256_update(&gc->auth.transcript, data + AUTH_HS_LEN, len - AUTH_HS_LEN);
		return auth_complete(gc);
	}

	sha256_update(&gc->auth.transcript, data + AUTH_HS_LEN, len - AUTH_HS_LEN);

	switch (cmd) {
	case GIP_AUTH2_CMD_CLIENT_HELLO:
		if (body_len < AUTH2_CLIENT_HELLO_LEN)
			return -XA_EINVAL;
		memcpy(gc->auth.random_client, body, GIP_AUTH_RANDOM_LEN);
		return auth_request(gc, GIP_AUTH2_CMD_CLIENT_CERTIFICATE, AUTH2_CLIENT_CERT_LEN);
	case GIP_AUTH2_CMD_CLIENT_CERTIFICATE:
		if (body_len < AUTH2_CLIENT_CERT_LEN)
			return -XA_EINVAL;
		return auth_request(gc, GIP_AUTH2_CMD_CLIENT_PUBKEY, AUTH2_CLIENT_PUBKEY_LEN);
	case GIP_AUTH2_CMD_CLIENT_PUBKEY:
		if (body_len < AUTH2_CLIENT_PUBKEY_LEN)
			return -XA_EINVAL;
		return auth2_exchange(gc, body);
	case GIP_AUTH_CMD_CLIENT_HELLO:
	case GIP_AUTH_CMD_CLIENT_CERTIFICATE:
		xa_log("gip: client %d uses the v1 (RSA) handshake, not supported yet\n",
		       gc->xc->wcid);
		return -XA_EINVAL;
	}
	return -XA_EINVAL;
}

/* ---- headset attachment (client_id 1) -------------------------------------------- */

static void hs_reset(struct gip_client *gc)
{
	free_chunk(&gc->hs.in);
	free_chunk(&gc->hs.out);
	memset(&gc->hs, 0, sizeof(gc->hs));
}

static int hs_suggest_format(struct gip_client *gc, u8 fmt_in, u8 fmt_out)
{
	int err;

	if (gc->hs.chat_headset) {
		u8 pkt[2] = { GIP_AUD_CTRL_FORMAT_CHAT, GIP_AUD_FORMAT_12KHZ_STEREO };
		err = send_cmd(gc, 1, GIP_CMD_AUDIO_CONTROL, GIP_OPT_INTERNAL, pkt, sizeof(pkt));
		fmt_in = fmt_out = GIP_AUD_FORMAT_12KHZ_STEREO;
	} else {
		u8 pkt[3] = { GIP_AUD_CTRL_FORMAT, fmt_in, fmt_out };
		err = send_cmd(gc, 1, GIP_CMD_AUDIO_CONTROL, GIP_OPT_INTERNAL, pkt, sizeof(pkt));
	}
	gc->hs.fmt_in = fmt_in;
	gc->hs.fmt_out = fmt_out;
	gc->hs.next_negotiate_ms = xa_now_ms() + GIP_HS_NEGOTIATE_RETRY_MS;
	return err;
}

static int hs_request_identify(struct gip_client *gc, u64 now)
{
	if (gc->hs.identified || now < gc->hs.next_negotiate_ms)
		return 0;
	gc->hs.next_negotiate_ms = now + GIP_HS_NEGOTIATE_RETRY_MS;
	return send_cmd(gc, 1, GIP_CMD_IDENTIFY, GIP_OPT_INTERNAL, NULL, 0);
}

static int hs_handle_announce(struct gip_client *gc, const u8 *data, u32 len)
{
	struct gip_headset *hs = &gc->hs;

	if (len != 28)
		return -XA_EINVAL;

	if (!hs->vendor && !hs->product) {
		hs->present = true;
		hs->vendor = get_le16(data + 8);
		hs->product = get_le16(data + 10);
		xa_log("gip: client %d headset %04x:%04x attached\n", gc->xc->wcid,
		       hs->vendor, hs->product);
	}
	return hs_request_identify(gc, xa_now_ms());
}

static int hs_handle_identify(struct gip_client *gc, const u8 *data, u32 len)
{
	struct gip_headset *hs = &gc->hs;
	const u8 *base = data + 16;
	u32 blen, off;
	u8 count, sel_in = 0, sel_out = 0;

	if (len < 32 || !hs->present || hs->identified)
		return 0;

	blen = len - 16;
	off = get_le16(data + 26); /* classes */
	if (off + 1 > blen)
		return -XA_EINVAL;

	count = base[off++];
	for (u8 i = 0; i < count; i++) {
		u16 str_len;

		if (off + 2 > blen)
			return -XA_EINVAL;
		str_len = get_le16(base + off);
		off += 2;
		if (!str_len || off + str_len > blen)
			return -XA_EINVAL;

		xa_log("gip: client %d hs class %.*s\n", gc->xc->wcid, str_len,
		       (const char *)base + off);
		if (str_len == 26 && !memcmp(base + off, "Windows.Xbox.Input.Headset", 26))
			hs->is_headset = true;
		off += str_len;
	}

	off = get_le16(data + 20); /* audio_formats_offset */
	if (off && off + 1 <= blen) {
		u8 fmt_count = base[off++];

		if (off + (u32)fmt_count * 2 <= blen) {
			for (u8 i = 0; i < fmt_count; i++) {
				u8 f_in = base[off + i * 2];
				u8 f_out = base[off + i * 2 + 1];

				if (f_out && f_out <= GIP_AUD_FORMAT_48KHZ_STEREO &&
				    (!sel_out || f_out == GIP_AUD_FORMAT_48KHZ_STEREO)) {
					sel_in = f_in;
					sel_out = f_out;
					if (f_out == GIP_AUD_FORMAT_48KHZ_STEREO)
						break;
				}
			}
		}
	}

	hs->identified = true;
	if (!hs->is_headset || !sel_out)
		return 0;

	xa_log("gip: client %d headset format cap in=%02x out=%02x\n",
	       gc->xc->wcid, sel_in, sel_out);
	hs->chat_headset = (hs->vendor == 0x045e && hs->product == GIP_HS_PID_CHAT);
	hs->fmt_in = sel_in;
	hs->fmt_out = sel_out;
	hs->next_negotiate_ms = xa_now_ms() + GIP_HS_NEGOTIATE_RETRY_MS;

	/* Put headset in idle/sleep first, then suggest audio format (matches xone) */
	{
		static const u8 pwr_sleep[1] = { GIP_PWR_SLEEP };
		int err = send_cmd(gc, 1, GIP_CMD_POWER, GIP_OPT_INTERNAL, pwr_sleep,
				   sizeof(pwr_sleep));
		if (err)
			return err;
	}
	return hs_suggest_format(gc, sel_in, sel_out);
}

static int hs_handle_audio_ctrl(struct gip_client *gc, const u8 *data, u32 len)
{
	struct gip_headset *hs = &gc->hs;
	u8 sub;

	if (!hs->present || !hs->identified || !hs->is_headset || !hs->fmt_out)
		return 0;
	if (len < 2)
		return -XA_EINVAL;

	sub = data[0];
	if (sub == GIP_AUD_CTRL_FORMAT || sub == GIP_AUD_CTRL_FORMAT_CHAT) {
		u8 ack_in, ack_out;
		u32 frag;

		if (hs->audio_ready)
			return 0;
		if (sub == GIP_AUD_CTRL_FORMAT_CHAT) {
			ack_in = ack_out = data[1];
		} else {
			if (len < 3)
				return -XA_EINVAL;
			ack_in = data[1];
			ack_out = data[2];
		}
		if (!ack_out || ack_out > GIP_AUD_FORMAT_48KHZ_STEREO)
			return -XA_EINVAL;
		if (sub == GIP_AUD_CTRL_FORMAT && (ack_in != hs->fmt_in || ack_out != hs->fmt_out))
			return hs_suggest_format(gc, ack_in, ack_out);

		hs->channels = 2u - (ack_out & 1u);
		hs->sample_rate = gip_audio_rates[ack_out];
		frag = hs->sample_rate * hs->channels * 2u * GIP_AUDIO_INTERVAL_MS / 1000u;
		if (!frag || frag > GIP_AUDIO_MAX_FRAGMENT)
			return -XA_EINVAL;

		hs->fragment_size = (u16)frag;
		hs->flow_rate = (u16)frag;
		hs->got_vol_or_rx = false;
		hs->audio_ready = true;
		hs->power_retries = 0;
		hs->next_power_ms = xa_now_ms();
		xa_log("gip: client %d headset ready (%u Hz, %u ch, %u B/pkt)\n",
		       gc->xc->wcid, hs->sample_rate, hs->channels, hs->fragment_size);
		if (gc->auth.done) {
			static const u8 pwr_on[1] = { GIP_PWR_ON };

			hs->power_retries = 1;
			hs->next_power_ms += GIP_HS_POWER_DELAY_MS;
			xa_log("gip: client %d hs power on #1\n", gc->xc->wcid);
			return send_cmd(gc, 1, GIP_CMD_POWER, GIP_OPT_INTERNAL,
					pwr_on, sizeof(pwr_on));
		}
		return 0;
	}

	if (sub == GIP_AUD_CTRL_VOLUME || sub == GIP_AUD_CTRL_VOLUME_CHAT) {
		xa_log("gip: client %d hs vol sub=%02x len=%u [%02x %02x %02x %02x]\n",
		       gc->xc->wcid, sub, len, len > 1 ? data[1] : 0, len > 2 ? data[2] : 0,
		       len > 3 ? data[3] : 0, len > 4 ? data[4] : 0);
		hs->got_vol_or_rx = true;
		return 0;
	}
	xa_log("gip: client %d hs audio ctrl sub=%02x len=%u\n", gc->xc->wcid, sub, len);
	return 0;
}

static int hs_handle_audio_samples(struct gip_client *gc, const u8 *data, u32 len)
{
	struct gip_headset *hs = &gc->hs;

	if (!hs->present || !hs->audio_ready)
		return 0;
	if (len < 2)
		return -XA_EINVAL;
	if (!hs->got_vol_or_rx)
		xa_log("gip: client %d hs rx samples len=%u flow=%u\n",
		       gc->xc->wcid, len, get_le16(data));
	hs->got_vol_or_rx = true;
	hs->flow_rate = get_le16(data);
	return 0;
}

static int hs_handle_status(struct gip_client *gc, const u8 *data, u32 len)
{
	if (len < 4)
		return -XA_EINVAL;
	if (!(data[0] & GIP_STATUS_CONNECTED)) {
		if (gc->hs.present)
			xa_log("gip: client %d headset unplugged\n", gc->xc->wcid);
		hs_reset(gc);
		return 0;
	}
	gc->hs.present = true;
	return hs_request_identify(gc, xa_now_ms());
}

static void hs_poll(struct gip_client *gc, u64 now)
{
	struct gip_headset *hs = &gc->hs;

	if (!gc->auth.done || !hs->present || hs->active)
		return;
	if (!hs->identified) {
		hs_request_identify(gc, now);
		return;
	}
	if (!hs->audio_ready) {
		if (hs->fmt_out && now >= hs->next_negotiate_ms)
			hs_suggest_format(gc, hs->fmt_in, hs->fmt_out);
		return;
	}

	if (hs->power_retries > 0 &&
	    (hs->got_vol_or_rx || hs->power_retries >= GIP_HS_POWER_MAX_RETRIES)) {
		hs->active = true;
		if (!hs->chat_headset) {
			static const u8 vol[8] = {
				GIP_AUD_CTRL_VOLUME, GIP_AUD_VOLUME_UNMUTED,
				100, 50, 100, 0, 0, 0,
			};
			send_cmd(gc, 1, GIP_CMD_AUDIO_CONTROL, GIP_OPT_INTERNAL, vol, sizeof(vol));
		}
		xa_log("gip: client %d headset audio active (retries=%u vol_rx=%u)\n",
		       gc->xc->wcid, hs->power_retries, hs->got_vol_or_rx ? 1u : 0u);
		return;
	}

	if (now >= hs->next_power_ms) {
		static const u8 pwr_on[1] = { GIP_PWR_ON };

		hs->power_retries++;
		xa_log("gip: client %d hs power on #%u\n", gc->xc->wcid, hs->power_retries);
		send_cmd(gc, 1, GIP_CMD_POWER, GIP_OPT_INTERNAL, pwr_on, sizeof(pwr_on));
		hs->next_power_ms = now + GIP_HS_POWER_DELAY_MS;
	}
}

bool gip_headset_streaming(const struct gip_client *gc)
{
	return gc && gc->auth.done && gc->hs.present && gc->hs.active &&
	       gc->hs.fragment_size > 0 && gc->hs.fragment_size <= GIP_AUDIO_MAX_FRAGMENT;
}

int gip_headset_send_audio(struct gip_client *gc, const u8 *pcm_48k_stereo, u32 frames)
{
	static u8 audio_pkt[16 + GIP_AUDIO_MAX_FRAGMENT];
	struct gip_headset *hs = &gc->hs;
	struct gip_header hdr;
	int hdr_len;

	if (!gip_headset_streaming(gc) || frames != 384u)
		return -XA_EINVAL;

	if (!++hs->sequence)
		++hs->sequence;

	hdr = (struct gip_header){
		.command = GIP_CMD_AUDIO_SAMPLES,
		.options = 1u | GIP_OPT_INTERNAL,
		.sequence = hs->sequence,
		.packet_length = hs->fragment_size,
	};
	hdr_len = header_length(&hdr);
	encode_header(&hdr, audio_pkt);

	if (hs->sample_rate == 48000u && hs->channels == 2u && hs->fragment_size == 1536u) {
		memcpy(audio_pkt + hdr_len, pcm_48k_stereo, 1536u);
	} else {
		u32 dst_frames = hs->fragment_size / (hs->channels * 2u);
		u8 *dst = audio_pkt + hdr_len;

		for (u32 i = 0; i < dst_frames; i++) {
			u32 src_idx = (i * frames) / dst_frames;
			const u8 *sp = pcm_48k_stereo + src_idx * 4u;

			if (hs->channels == 2u) {
				memcpy(dst + i * 4u, sp, 4u);
			} else {
				s16 l = (s16)((u16)sp[0] | ((u16)sp[1] << 8));
				s16 r = (s16)((u16)sp[2] | ((u16)sp[3] << 8));
				s16 m = (s16)(((s32)l + (s32)r) >> 1);
				dst[i * 2u] = (u8)(m & 0xff);
				dst[i * 2u + 1u] = (u8)((m >> 8) & 0xff);
			}
		}
	}

	return xa_dongle_send(gc->xc, audio_pkt, hdr_len + hs->fragment_size,
			      XA_DONGLE_QUEUE_AUDIO);
}

/* ---- client lifecycle ------------------------------------------------------------ */

static int start_gamepad(struct gip_client *gc)
{
	static const u8 power_on[1] = { 0x00 };
	static const u8 led_on[3] = { 0x00, 0x01, GIP_LED_BRIGHTNESS_DEFAULT };
	/* all motors off; also required by some gamepads before they send input */
	static const u8 rumble_stop[9] = { 0x00, 0x0f, 0, 0, 0, 0, 0xff, 0x00, 0xeb };
	int err;

	err = send_cmd(gc, 0, GIP_CMD_POWER, GIP_OPT_INTERNAL, power_on, sizeof(power_on));
	if (!err)
		err = send_cmd(gc, 0, GIP_CMD_LED, GIP_OPT_INTERNAL, led_on, sizeof(led_on));
	if (!err) {
		gc->auth_started_ms = xa_now_ms();
		sha256_init(&gc->auth.transcript);
		err = auth_send_hello(gc, true);
	}
	if (!err)
		err = send_cmd(gc, 0, GIP_CMD_RUMBLE, 0, rumble_stop, sizeof(rumble_stop));
	return err;
}

static int handle_announce(struct gip_client *gc, const u8 *data, u32 len)
{
	if (len != 28)
		return -XA_EINVAL;

	if (!gc->vendor && !gc->product) {
		gc->vendor = get_le16(data + 8);
		gc->product = get_le16(data + 10);
		gc->version = get_le16(data + 12) << 8 | get_le16(data + 14);
		xa_log("gip: client %d is %04x:%04x, firmware %u.%u.%u.%u\n", gc->xc->wcid,
		       gc->vendor, gc->product, get_le16(data + 12), get_le16(data + 14),
		       get_le16(data + 16), get_le16(data + 18));
	}

	if (gc->identified)
		return 0;
	return send_cmd(gc, 0, GIP_CMD_IDENTIFY, GIP_OPT_INTERNAL, NULL, 0);
}

static int handle_identify(struct gip_client *gc, const u8 *data, u32 len)
{
	const u8 *base = data + 16; /* offsets are relative to after the unknown header */
	u32 blen, off;
	u8 count;

	if (len < 32 || gc->identified)
		return 0;

	blen = len - 16;
	off = get_le16(data + 26); /* classes */
	if (off + 1 > blen)
		return -XA_EINVAL;

	count = base[off++];
	for (u8 i = 0; i < count; i++) {
		u16 str_len;

		if (off + 2 > blen)
			return -XA_EINVAL;
		str_len = get_le16(base + off);
		off += 2;
		if (!str_len || off + str_len > blen)
			return -XA_EINVAL;

		xa_log("gip: client %d class %.*s\n", gc->xc->wcid, str_len, (const char *)base + off);
		if (str_len == 26 && !memcmp(base + off, "Windows.Xbox.Input.Gamepad", 26))
			gc->gamepad = true;
		off += str_len;
	}

	gc->identified = true;
	return gc->gamepad ? start_gamepad(gc) : 0;
}

/* forget the session; the controller announces itself again when it comes back */
static void reset_session(struct gip_client *gc)
{
	free_chunk(&gc->in);
	free_chunk(&gc->out);
	hs_reset(gc);
	gc->identified = gc->gamepad = false;
	gc->vendor = gc->product = gc->version = 0;
	gc->auth_started_ms = 0;
	gc->auth_retries = 0;
	memset(&gc->auth, 0, sizeof(gc->auth));
	memset(&gc->state, 0, sizeof(gc->state));
	memset(gc->rumble, 0, sizeof(gc->rumble));
	memset(gc->rumble_sent, 0, sizeof(gc->rumble_sent));
}

static int handle_status(struct gip_client *gc, const u8 *data, u32 len)
{
	if (len < 4)
		return -XA_EINVAL;

	if (!(data[0] & GIP_STATUS_CONNECTED)) {
		xa_log("gip: client %d turned off\n", gc->xc->wcid);
		gc->xc->disconnected = true;
		reset_session(gc);
		if (gc->ops && gc->ops->gone)
			gc->ops->gone(gc);
	}
	return 0;
}

/* ---- rumble ----------------------------------------------------------------------- */

#define GIP_GP_RUMBLE_DELAY_MS 10
#define GIP_GP_RUMBLE_MAX 100

void gip_set_rumble(struct gip_client *gc, u8 left, u8 right, u8 trigger_left,
		    u8 trigger_right)
{
	gc->rumble[0] = MIN(left, GIP_GP_RUMBLE_MAX);
	gc->rumble[1] = MIN(right, GIP_GP_RUMBLE_MAX);
	gc->rumble[2] = MIN(trigger_left, GIP_GP_RUMBLE_MAX);
	gc->rumble[3] = MIN(trigger_right, GIP_GP_RUMBLE_MAX);
}

void gip_poll(struct gip_client *gc)
{
	u64 now = xa_now_ms();
	u8 pkt[9];

	if (!gc->auth.done) {
		if (gc->identified && gc->gamepad && gc->auth_started_ms &&
		    now >= gc->auth_started_ms + 1800 && gc->auth_retries < 3) {
			gc->auth_retries++;
			xa_log("gip: client %d auth timeout, retrying (%u)\n",
			       gc->xc->wcid, gc->auth_retries);
			free_chunk(&gc->in);
			free_chunk(&gc->out);
			memset(&gc->auth, 0, sizeof(gc->auth));
			start_gamepad(gc);
		}
		return;
	}
	hs_poll(gc, now);
	if (!memcmp(gc->rumble, gc->rumble_sent, sizeof(gc->rumble)))
		return;

	/* the controller firmware drops rumble packets sent back to back */
	if (now < gc->rumble_last + GIP_GP_RUMBLE_DELAY_MS)
		return;

	/* all four motors, the values, then duration, delay, repeat (as xone) */
	pkt[0] = 0x00;
	pkt[1] = 0x0f;
	pkt[2] = gc->rumble[2];
	pkt[3] = gc->rumble[3];
	pkt[4] = gc->rumble[0];
	pkt[5] = gc->rumble[1];
	pkt[6] = 0xff;
	pkt[7] = 0x00;
	pkt[8] = 0xeb;
	if (!send_cmd(gc, 0, GIP_CMD_RUMBLE, 0, pkt, sizeof(pkt)))
		memcpy(gc->rumble_sent, gc->rumble, sizeof(gc->rumble));
	gc->rumble_last = now;
}

static void report(struct gip_client *gc)
{
	if (gc->ops && gc->ops->input)
		gc->ops->input(gc, &gc->state);
}

static int handle_virtual_key(struct gip_client *gc, const u8 *data, u32 len)
{
	if (len != 2 || data[1] != GIP_VKEY_LEFT_WIN)
		return -XA_EINVAL;
	gc->state.guide = data[0];
	report(gc);
	return 0;
}

static int handle_input(struct gip_client *gc, const u8 *data, u32 len)
{
	if (len < 14 || !gc->gamepad)
		return -XA_EINVAL;

	gc->state.buttons = get_le16(data);
	gc->state.trigger_left = get_le16(data + 2);
	gc->state.trigger_right = get_le16(data + 4);
	gc->state.stick_left_x = (s16)get_le16(data + 6);
	gc->state.stick_left_y = (s16)get_le16(data + 8);
	gc->state.stick_right_x = (s16)get_le16(data + 10);
	gc->state.stick_right_y = (s16)get_le16(data + 12);
	report(gc);
	return 0;
}

static int dispatch(struct gip_client *gc, u8 cid, const struct gip_header *hdr,
		    const u8 *data, u32 len)
{
	if (cid == 1) {
		if (!(hdr->options & GIP_OPT_INTERNAL))
			return 0;
		switch (hdr->command) {
		case GIP_CMD_ACKNOWLEDGE:
			return handle_acknowledge(gc, 1, data, len);
		case GIP_CMD_ANNOUNCE:
			return hs_handle_announce(gc, data, len);
		case GIP_CMD_STATUS:
			return hs_handle_status(gc, data, len);
		case GIP_CMD_IDENTIFY:
			return hs_handle_identify(gc, data, len);
		case GIP_CMD_AUDIO_CONTROL:
			return hs_handle_audio_ctrl(gc, data, len);
		case GIP_CMD_AUDIO_SAMPLES:
			return hs_handle_audio_samples(gc, data, len);
		}
		return 0;
	}

	if (hdr->options & GIP_OPT_INTERNAL) {
		switch (hdr->command) {
		case GIP_CMD_ACKNOWLEDGE:
			return handle_acknowledge(gc, 0, data, len);
		case GIP_CMD_ANNOUNCE:
			return handle_announce(gc, data, len);
		case GIP_CMD_STATUS:
			return handle_status(gc, data, len);
		case GIP_CMD_IDENTIFY:
			return handle_identify(gc, data, len);
		case GIP_CMD_AUTHENTICATE:
			return auth_rx(gc, data, len);
		case GIP_CMD_VIRTUAL_KEY:
			return handle_virtual_key(gc, data, len);
		}
		return 0;
	}

	if (hdr->command == GIP_CMD_INPUT)
		return handle_input(gc, data, len);
	return 0;
}

/* ---- receiving -------------------------------------------------------------------- */

static int process_chunked(struct gip_client *gc, u8 cid, struct gip_header *hdr, const u8 *data)
{
	struct gip_chunk_buf *in_buf, *out_buf;
	u32 len;
	int err;

	client_chunks(gc, cid, &in_buf, &out_buf);
	if (!in_buf->data)
		/* older gamepads occasionally send spurious completions */
		return hdr->packet_length ? -XA_EINVAL : 0;
	if (hdr->command != in_buf->command)
		return -XA_EINVAL;

	len = hdr->chunk_offset + hdr->packet_length;
	if (in_buf->length < len)
		return -XA_EINVAL;

	if (hdr->packet_length) {
		/* acknowledge the last chunk even when not asked to */
		if ((hdr->options & GIP_OPT_ACKNOWLEDGE) || in_buf->length == len) {
			err = acknowledge(gc, cid, hdr);
			if (err)
				return err;
		}
		memcpy(in_buf->data + hdr->chunk_offset, data, hdr->packet_length);
		return 0;
	}

	/* an empty chunk completes the transfer */
	struct gip_header full = *hdr;
	u8 *buf = in_buf->data;
	u32 buf_len = in_buf->length;

	full.options = in_buf->options;
	in_buf->data = NULL;
	free_chunk(in_buf);
	err = dispatch(gc, cid, &full, buf, buf_len);
	free(buf);
	return err;
}

static int process_pkt(struct gip_client *gc, u8 cid, struct gip_header *hdr, const u8 *data)
{
	struct gip_chunk_buf *in_buf, *out_buf;
	int err;

	if (hdr->options & GIP_OPT_CHUNK_START) {
		/* the first chunk's offset is the total length */
		if (hdr->chunk_offset > GIP_CHUNK_BUF_MAX_LENGTH)
			return -XA_EINVAL;
		client_chunks(gc, cid, &in_buf, &out_buf);
		free_chunk(in_buf);
		in_buf->data = calloc(1, hdr->chunk_offset ? hdr->chunk_offset : 1);
		if (!in_buf->data)
			return -XA_ENOMEM;
		in_buf->command = hdr->command;
		in_buf->options = hdr->options & ~(GIP_OPT_ACKNOWLEDGE | GIP_OPT_CHUNK_START);
		in_buf->length = hdr->chunk_offset;
		hdr->chunk_offset = 0;
	}

	if (hdr->options & GIP_OPT_CHUNK)
		return process_chunked(gc, cid, hdr, data);

	if (hdr->options & GIP_OPT_ACKNOWLEDGE) {
		err = acknowledge(gc, cid, hdr);
		if (err)
			return err;
	}
	return dispatch(gc, cid, hdr, data, hdr->packet_length);
}

void gip_rx(struct gip_client *gc, const u8 *data, int len)
{
	while (!gc->xc->disconnected && len > GIP_HDR_MIN_LENGTH) {
		struct gip_header hdr;
		int hdr_len = decode_header(&hdr, data, len);
		int err;
		u8 cid;

		if (len < hdr_len + (int)hdr.packet_length) {
			if (xa_debug)
				xa_log("gip: client %d truncated packet (cmd %02x, %u of %d bytes)\n",
				       gc->xc->wcid, hdr.command, hdr.packet_length, len - hdr_len);
			return;
		}

		/* input arrives ~125 times a second: only level 2 shows it */
		if (xa_debug > (hdr.command == GIP_CMD_INPUT ? 1 : 0))
			xa_log("gip: client %d rx cmd %02x opt %02x seq %02x len %u off %u\n",
			       gc->xc->wcid, hdr.command, hdr.options, hdr.sequence,
			       hdr.packet_length, hdr.chunk_offset);

		/* client 0 is the controller itself; client 1 handles 3.5 mm headset attachments */
		cid = hdr.options & GIP_HDR_CLIENT_ID;
		if (cid <= 1) {
			err = process_pkt(gc, cid, &hdr, data + hdr_len);
			if (err && xa_debug)
				xa_log("gip: client %d sub %u command %02x failed: %d\n",
				       gc->xc->wcid, cid, hdr.command, err);
		}

		data += hdr_len + hdr.packet_length;
		len -= hdr_len + hdr.packet_length;
	}
}

struct gip_client *gip_client_new(struct xa_client *xc, const struct gip_ops *ops, void *user)
{
	struct gip_client *gc = calloc(1, sizeof(*gc));

	if (!gc)
		return NULL;
	gc->xc = xc;
	gc->ops = ops;
	gc->user = user;
	return gc;
}

void gip_client_free(struct gip_client *gc)
{
	if (!gc)
		return;
	free_chunk(&gc->in);
	free_chunk(&gc->out);
	hs_reset(gc);
	memset(&gc->auth, 0, sizeof(gc->auth));
	free(gc);
}
