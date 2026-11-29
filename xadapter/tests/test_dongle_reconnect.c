// SPDX-License-Identifier: GPL-3.0-or-later
#include <assert.h>
#include <stdio.h>

#include "core/dongle.h"

static u64 now = 1000;
static unsigned associations, replies, removals, packets, pair_requests, switches;
static bool advertising;
static const u8 controller[ETH_ALEN] = { 0x02, 0x10, 0x20, 0x30, 0x40, 0x50 };
static const u8 other[ETH_ALEN] = { 0x02, 0x10, 0x20, 0x30, 0x40, 0x51 };

int xa_debug;
u64 xa_now_ms(void) { return now; }
void xa_sleep_ms(unsigned int ms) { now += ms; }
void xa_log(const char *fmt, ...) { (void)fmt; }

int xa_mt_init_radio(struct xa_mt *mt)
{
	mt->channels[0].index = 1;
	mt->channels[1].index = 6;
	mt->channel = &mt->channels[0];
	return 0;
}

void xa_mt_stop_radio(struct xa_mt *mt) { (void)mt; }
int xa_mt_set_led_mode(struct xa_mt *mt, enum xa_mt_led_mode mode)
{
	(void)mt;
	(void)mode;
	return 0;
}

int xa_mt_switch_channel(struct xa_mt *mt, struct xa_mt_channel *chan)
{
	(void)mt;
	(void)chan;
	switches++;
	return 0;
}

int xa_mt_set_pairing(struct xa_mt *mt, bool enable)
{
	(void)mt;
	advertising = enable;
	return 0;
}

int xa_mt_send_assoc_response(struct xa_mt *mt, const u8 *address)
{
	(void)mt;
	assert(!memcmp(address, controller, ETH_ALEN));
	replies++;
	return 0;
}

int xa_mt_associate_client(struct xa_mt *mt, u8 wcid, const u8 *address)
{
	assert(wcid == 1);
	associations++;
	return xa_mt_send_assoc_response(mt, address);
}

int xa_mt_remove_client(struct xa_mt *mt, u8 wcid)
{
	(void)mt;
	assert(wcid == 1);
	removals++;
	return 0;
}

int xa_mt_pair_client(struct xa_mt *mt, const u8 *address)
{
	(void)mt;
	assert(advertising && !memcmp(address, controller, ETH_ALEN));
	pair_requests++;
	return 0;
}

int xa_mt_send_client_command(struct xa_mt *mt, u8 wcid, const u8 *address,
			      enum xa_mt_client_command cmd, const u8 *data, int len)
{
	(void)mt;
	(void)wcid;
	(void)address;
	(void)cmd;
	(void)data;
	(void)len;
	return 0;
}

static void receive_data(struct xa_client *client, const u8 *body, int len)
{
	(void)client;
	(void)body;
	(void)len;
	packets++;
}

static void wlan(struct xa_dongle *dongle, u16 control, const u8 *sender, u8 wcid)
{
	u8 packet[MT_CMD_HDR_LEN * 2 + XA_MT_RXWI_LEN + IEEE80211_QOS_HDR_LEN + 2] = { 0 };
	u8 *rxwi = packet + MT_CMD_HDR_LEN;
	u8 *frame = rxwi + XA_MT_RXWI_LEN;
	unsigned header = ieee80211_hdrlen(control);
	unsigned length = header + 2;

	put_le32(packet, FIELD_PREP(MT_RX_FCE_INFO_D_PORT, MT_WLAN_PORT));
	put_le32(rxwi + 4, FIELD_PREP(MT_RXWI_CTL_MPDU_LEN, length) |
		 FIELD_PREP(MT_RXWI_CTL_WCID, wcid));
	put_le16(frame, control);
	memcpy(frame + 10, sender, ETH_ALEN);
	if (control == XA_MT_WLAN_RESERVED) {
		frame[header] = XA_MT_WLAN_RESERVED;
		frame[header + 1] = XA_MT_CLIENT_PAIR_REQ;
	}
	xa_dongle_rx(dongle, packet, MT_CMD_HDR_LEN * 2 + XA_MT_RXWI_LEN + length);
}

int main(void)
{
	static const struct xa_dongle_ops ops = { .client_data = receive_data };
	struct xa_dongle dongle = { .ops = &ops };
	u16 qos = IEEE80211_FTYPE_DATA | IEEE80211_STYPE_QOS_DATA;

	assert(!xa_dongle_start(&dongle) && dongle.pairing && advertising);
	now += XA_DONGLE_PAIRING_TIMEOUT_MS;
	xa_dongle_poll(&dongle);
	assert(!dongle.pairing && advertising);
	now += XA_DONGLE_PAIRING_TIMEOUT_MS;
	xa_dongle_poll(&dongle);
	assert(switches == 0 && advertising);

	/* The controller returns from a PC after the boot pairing window has closed. */
	wlan(&dongle, XA_MT_WLAN_RESERVED, controller, 0);
	assert(pair_requests == 1 && advertising);
	wlan(&dongle, IEEE80211_STYPE_ASSOC_REQ, controller, 0);
	wlan(&dongle, IEEE80211_STYPE_ASSOC_REQ, controller, 0);
	xa_dongle_poll(&dongle);
	assert(associations == 1 && replies == 2 && dongle.client_count == 1 && !advertising);

	/* An active controller stays connected while a peer's frames do not extend its lifetime. */
	now += XA_DONGLE_CLIENT_TIMEOUT_MS - 1;
	wlan(&dongle, qos, controller, 1);
	xa_dongle_poll(&dongle);
	assert(dongle.client_count == 1 && packets == 1);
	now += XA_DONGLE_CLIENT_TIMEOUT_MS;
	wlan(&dongle, qos, other, 1);
	xa_dongle_poll(&dongle);
	assert(!dongle.client_count && removals == 1 && advertising && packets == 1);

	/* Power-on creates a fresh radio session and can reuse the slot after GIP shutdown. */
	wlan(&dongle, IEEE80211_STYPE_ASSOC_REQ, controller, 0);
	assert(associations == 2 && !dongle.clients[0]->active);
	dongle.clients[0]->disconnected = true;
	wlan(&dongle, IEEE80211_STYPE_ASSOC_REQ, controller, 0);
	assert(associations == 3 && removals == 2 && !dongle.clients[0]->disconnected);
	wlan(&dongle, IEEE80211_STYPE_DEAUTH, other, 1);
	assert(dongle.client_count == 1);
	wlan(&dongle, IEEE80211_STYPE_DEAUTH, controller, 0);
	xa_dongle_poll(&dongle);
	assert(!dongle.client_count && removals == 3 && advertising);

	/* Pairing while scanning preserves the channel on which the controller replied. */
	assert(!xa_dongle_set_pairing(&dongle, true));
	now += XA_DONGLE_PAIR_HOME_DWELL_MS;
	xa_dongle_poll(&dongle);
	assert(switches == 1 && dongle.mt.channel->index == 6);
	wlan(&dongle, XA_MT_WLAN_RESERVED, controller, 0);
	assert(pair_requests == 2 && !dongle.pairing && advertising && switches == 1);
	assert(dongle.home_channel == dongle.mt.channel);

	/* Recovery requires two consecutive windows with sustained receive corruption. */
	for (int i = 1; i <= 2; i++) {
		dongle.rx_bad = 45;
		dongle.rx_good = 15;
		now = dongle.next_rx_check;
		xa_dongle_poll(&dongle);
		assert(dongle.rx_corrupt_windows == i);
	}
	dongle.rx_good = 60;
	now = dongle.next_rx_check;
	xa_dongle_poll(&dongle);
	assert(!dongle.rx_corrupt_windows);
	wlan(&dongle, IEEE80211_STYPE_ASSOC_REQ, controller, 0);
	dongle.rx_good = 60;
	xa_dongle_stop(&dongle, false);
	assert(dongle.client_count == 0 && removals == 3);
	xa_dongle_stop(&dongle, true);
	puts("Controller reconnect and pairing tests passed");
	return 0;
}
