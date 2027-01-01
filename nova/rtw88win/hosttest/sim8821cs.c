// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win host tests: a simulated RTL8821CS on SDIO function 1, behind the rtwk_sdio_* primitives the driver layer
 * provides on Windows (driver/sdio.c). The Linux side (rtw88, compat, mac) runs unchanged on top of it.
 *
 * Address decode as the chip does (17-bit function-1 address): bit 16 set = WLAN MAC register (low 16 bits);
 * else bits 15:13 = 0 SDIO local register (low 12 bits), 4/5/6/7 = TX FIFO ports (high/normal/low/extra; on read 7
 * is the RX FIFO), whose low bits carry the length in dwords.
 *
 * Modelled, as far as rtw88's probe, start, scan and stop touch it:
 *  - power: local 0x86 suspend/resume handshake; MAC 0x05 power-on/off requests complete at once; REG_CR reads 0xEA
 *    while off; 0x06 power-ready; firmware state lost at power-off
 *  - firmware download: reserved-page packets (QSEL beacon) and DDMA into DMEM/IMEM/EMEM, checked against the file;
 *    FW_READY when the CPU is enabled after a good download; the C2H hardware feature report
 *  - efuse (a programmed 8821CS map with a MAC address), the auto-clearing poll bits rtw88 waits on, the H2C
 *    mailbox (always free), TX free pages
 *  - RF registers through the SIPI write port (0xC90/0xE90) and the direct read window (0x2800/0x2C00); the RF
 *    channel register (0x18) is the "current channel" of the air below
 *  - the air: access points that beacon every 100 ms on their channel and answer probe requests on it; frames go
 *    into the RX FIFO with an rtw88 RX descriptor; the card interrupt (HISR RX_REQUEST, CPWM1) is level-triggered and
 *    delivered from an interrupt thread through rtw_linux_sdio_irq(), like sdbus's callback
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../port/compat/include/rtw/os.h"
#include "../port/compat/include/rtw/glue.h"
#include "../../src/rtw8821cs/rtw88_regs.h"
#include "host.h"
#include "sae_peer.h"

struct sim_stats sim;
struct sim_sec sec;

static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t irq_cv = PTHREAD_COND_INITIALIZER;
static uint8_t mac[0x10000], local[0x1000];
static uint8_t dmem[0x10000], imem[0x10000], emem[0x10000];
static uint8_t rsvd[0x1100];
static uint32_t rsvd_len;
static uint32_t rf[2][0x100];
static uint8_t efuse[512];
static int mac_on;
static uint8_t c2h_req;

#define MAX_AP 16
static struct sim_ap aps[MAX_AP];
static int ap_alive[MAX_AP];
static int n_ap;
static int keys_on;
static int m1_ap = -1, m1_ticks, m1_tries;     /* EAPOL message 1 owed by this AP */
static uint64_t ap_pn = 1;
static uint16_t ap_seq;
static struct sae_peer ap_sae;                  /* the exchange of the one station with an AP */
static int ap_sae_state, ap_sae_h2e;            /* 1 committed, 2 confirmed */
static uint8_t ap_token[32] = "a token only this AP knows....";
static uint8_t ap_tk[16], ap_igtk[16];
static uint64_t ap_ipn = 1;
static uint8_t iqk_chan;

struct rxpkt {
	struct rxpkt *next;
	uint32_t len;
	uint8_t data[];
};
static struct rxpkt *rxq_head, *rxq_tail;
static unsigned rxq_n;

static int irq_enabled, irq_run, irq_in_cb;
static int rx_acked;                    /* HISR RX_REQUEST written since the last frame came in */
static pthread_t irq_thread, bcn_thread;

static uint32_t rd32 (const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32 (uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint16_t rd16 (const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* ---- the air ---- */
static int band5 (uint8_t ch) { return ch > 14; }

/* the primary 20 MHz channel: RF register 0x18 holds the center (bits 10-11: 01 = 80 MHz, 10 = 40, 11 = 20), and
   REG_DATA_SC which 20 MHz of it beacons, management frames and the AP's answers are on */
static uint8_t cur_chan (void)
{
	static const int8_t sc[5] = { 0, 2, -2, 6, -6 };
	uint32_t r18 = rf[0][0x18], bw = (r18 >> 10) & 3, i = mac[0x0483] & 0x0f;
	uint8_t center = (uint8_t)(r18 & 0xff);

	if (bw == 3 || !center)
		return center;
	if (i < 1 || i > (bw == 1 ? 4u : 2u))
		return 0;               /* no such 20 MHz channel in it: the radio hears nothing */
	return (uint8_t)(center + sc[i]);
}

/* RX FIFO: rtw88 RX descriptor (24 bytes, no driver info) + frame + FCS (RX_INCLUDES_FCS) */
static void rx_push_enc (const uint8_t *frame, uint32_t flen, uint8_t rate, uint32_t enc, int c2h)
{
	uint32_t pkt_len = c2h ? flen : flen + 4;
	struct rxpkt *p = calloc(1, sizeof(*p) + 24 + pkt_len + 8);

	wr32(p->data + 0, (pkt_len & 0x3fff) | (enc << 20));
	if (c2h)
		wr32(p->data + 8, 1u << 28);
	wr32(p->data + 12, rate & 0x7f);
	memcpy(p->data + 24, frame, flen);
	p->len = 24 + pkt_len;
	if (rxq_tail)
		rxq_tail->next = p;
	else
		rxq_head = p;
	rxq_tail = p;
	rxq_n++;
	sim.rx_frames++;
	rx_acked = 0;
	wr32(&local[0x18], rd32(&local[0x18]) | REG_SDIO_HISR_RX_REQUEST);
	pthread_cond_broadcast(&irq_cv);
}

static void rx_push (const uint8_t *frame, uint32_t flen, uint8_t rate)
{
	rx_push_enc(frame, flen, rate, 0, 0);
}

static uint32_t mgmt_frame (uint8_t *f, uint16_t fc, const uint8_t *da, const struct sim_ap *ap, int with_ssid)
{
	static const uint8_t rates24[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
	static const uint8_t rates5[] = { 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
	static const uint8_t rsn[] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
				       0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, 0x00, 0x00 };
	uint32_t n = 0;
	size_t sl = with_ssid ? strlen(ap->ssid) : 0;

	f[n++] = (uint8_t)fc;
	f[n++] = (uint8_t)(fc >> 8);
	f[n++] = 0;
	f[n++] = 0;
	memcpy(f + n, da, 6); n += 6;
	memcpy(f + n, ap->bssid, 6); n += 6;
	memcpy(f + n, ap->bssid, 6); n += 6;
	f[n++] = 0x10; f[n++] = 0x00;                   /* sequence */
	memset(f + n, 0, 8); n += 8;                    /* timestamp */
	f[n++] = 100; f[n++] = 0;                       /* beacon interval */
	f[n++] = ap->rsn ? 0x11 : 0x01; f[n++] = 0x04;  /* ESS (+ privacy), short slot */
	f[n++] = 0; f[n++] = (uint8_t)sl;
	memcpy(f + n, ap->ssid, sl); n += (uint32_t)sl;
	f[n++] = 1; f[n++] = 8;
	memcpy(f + n, band5(ap->channel) ? rates5 : rates24, 8); n += 8;
	f[n++] = 3; f[n++] = 1; f[n++] = ap->channel;   /* DS parameter set */
	if (ap->rsn && ap->sec) {
		uint32_t at = n, akms = 0;
		uint8_t caps = (uint8_t)(((ap->sec & SIM_SEC_MFPC) ? 0x80 : 0) | ((ap->sec & SIM_SEC_MFPR) ? 0x40 : 0));

		memcpy(f + n, rsn, 14); n += 14;
		n += 2;
		for (int a = 0; a < 2; a++) {
			if (!(ap->sec & (a ? SIM_SEC_SAE : SIM_SEC_PSK)))
				continue;
			f[n++] = 0; f[n++] = 0x0f; f[n++] = 0xac; f[n++] = a ? 8 : 2;
			akms++;
		}
		f[at + 14] = (uint8_t)akms; f[at + 15] = 0;
		f[n++] = caps; f[n++] = 0;
		f[at + 1] = (uint8_t)(n - at - 2);
		if (ap->sec & (SIM_SEC_H2E | SIM_SEC_H2EONLY)) {
			f[n++] = 0xf4; f[n++] = 1; f[n++] = 0x20;
		}
	} else if (ap->rsn) {
		memcpy(f + n, rsn, sizeof(rsn));
		n += sizeof(rsn);
	}
	if (band5(ap->channel) && ap->channel <= 48) {
		/* HT and VHT, 80 MHz of 160 at 36-48, as a home router sends them (seen from an ASUS on the board) */
		static const uint8_t htcap[] = { 45, 26, 0xef, 0x01, 0x17, 0xff, 0xff, 0xff, 0xff };
		static const uint8_t vhtcap[] = { 191, 12, 0xf5, 0x69, 0x8b, 0x0f, 0xaa, 0xff, 0, 0, 0xaa, 0xff, 0, 0x20 };
		static const uint8_t vhtop[] = { 192, 5, 1, 42, 50, 0, 0 };
		/* WMM parameters: best effort, background, video, voice */
		static const uint8_t wmm[] = { 221, 24, 0x00, 0x50, 0xf2, 2, 1, 1, 0x80, 0, 0x03, 0xa4, 0, 0,
					       0x27, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0 };

		memset(f + n, 0, 28); memcpy(f + n, htcap, sizeof(htcap)); n += 28;
		memset(f + n, 0, 24);
		f[n] = 61; f[n + 1] = 22; f[n + 2] = ap->channel;
		f[n + 3] = (ap->channel == 36 || ap->channel == 44) ? 0x05 : 0x07;      /* secondary above/below, any width */
		n += 24;
		memcpy(f + n, vhtcap, sizeof(vhtcap)); n += sizeof(vhtcap);
		memcpy(f + n, vhtop, sizeof(vhtop)); n += sizeof(vhtop);
		memcpy(f + n, wmm, sizeof(wmm)); n += sizeof(wmm);
	}
	return n;
}

/* the station must support every basic rate of the BSS, and name no rate the band does not have: else status 18 */
static int ap_rates_ok (int ai, const uint8_t *b, uint32_t n)
{
	int b5 = band5(aps[ai].channel), have6 = 0, have12 = 0, have24 = 0, cck = 0, nr = 0;

	for (const uint8_t *e = b + 4; e + 2 <= b + n && e + 2 + e[1] <= b + n; e += 2 + e[1]) {
		if (e[0] != 1 && e[0] != 50)
			continue;
		for (int i = 0; i < e[1]; i++, nr++) {
			uint8_t r = e[2 + i] & 0x7f;

			have6 += r == 12; have12 += r == 24; have24 += r == 48;
			cck += r == 2 || r == 4 || r == 11 || r == 22;
		}
	}
	return b5 ? have6 && have12 && have24 && !cck : nr > 0 && cck == 4;
}

static uint64_t fa_since;               /* the false alarm counters were cleared */
static int deaf (uint8_t ch) { return sim.noisy_chan && ch == sim.noisy_chan && (mac[0xc50] & 0x7f) < 0x30; }

static void beacons_on (uint8_t ch)
{
	static const uint8_t bc[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	uint8_t f[256];
	int i;

	for (i = 0; i < n_ap; i++) {
		if (aps[i].channel != ch || !ap_alive[i])
			continue;
		if (deaf(ch))
			continue;
		if (sim.noisy_chan && ch == sim.noisy_chan)
			sim.noisy_igi = mac[0xc50] & 0x7f;
		else if (sim.noisy_chan && (mac[0xc50] & 0x7f) > 0x1c)
			sim.gain_low_elsewhere++;
		rx_push(f, mgmt_frame(f, 0x0080, bc, &aps[i], !aps[i].hidden), band5(ch) ? 4 : 0);
		sim.beacons_sent++;
	}
}

static int ap_by_bssid (const uint8_t *a, uint8_t ch)
{
	for (int i = 0; i < n_ap; i++)
		if (!memcmp(aps[i].bssid, a, 6) && aps[i].channel == ch && ap_alive[i])
			return i;
	return -1;
}

/* a data frame from the AP (FromDS) to the station, protected when the keys are in */
static void ap_send_data (int ai, const uint8_t *payload, uint32_t len)
{
	uint8_t f[1600];
	uint32_t n = 0;

	f[n++] = 0x08;
	f[n++] = keys_on ? 0x42 : 0x02;                 /* FromDS (+ protected) */
	f[n++] = 0; f[n++] = 0;
	memcpy(f + n, sim.sta_addr, 6); n += 6;
	memcpy(f + n, aps[ai].bssid, 6); n += 6;
	memcpy(f + n, aps[ai].bssid, 6); n += 6;
	f[n++] = (uint8_t)(ap_seq << 4); f[n++] = (uint8_t)(ap_seq >> 4); ap_seq++;
	if (keys_on) {                                  /* CCMP header: PN0 PN1 rsvd (ExtIV|keyid 0) PN2..PN5 */
		f[n++] = (uint8_t)ap_pn; f[n++] = (uint8_t)(ap_pn >> 8); f[n++] = 0; f[n++] = 0x20;
		f[n++] = (uint8_t)(ap_pn >> 16); f[n++] = (uint8_t)(ap_pn >> 24);
		f[n++] = (uint8_t)(ap_pn >> 32); f[n++] = (uint8_t)(ap_pn >> 40);
		ap_pn++;
	}
	memcpy(f + n, payload, len); n += len;
	if (keys_on) {
		memset(f + n, 0x5a, 8);                 /* MIC (checked by the hardware, kept in the frame) */
		n += 8;
	}
	rx_push_enc(f, n, band5(aps[ai].channel) ? 4 : 0, keys_on ? 4 : 0, 0);
}

static void ap_send_mgmt (int ai, uint16_t fc, const uint8_t *body, uint32_t blen)
{
	uint8_t f[512];
	uint32_t n = 0;

	f[n++] = (uint8_t)fc; f[n++] = (uint8_t)(fc >> 8); f[n++] = 0; f[n++] = 0;
	memcpy(f + n, sim.sta_addr, 6); n += 6;
	memcpy(f + n, aps[ai].bssid, 6); n += 6;
	memcpy(f + n, aps[ai].bssid, 6); n += 6;
	f[n++] = (uint8_t)(ap_seq << 4); f[n++] = (uint8_t)(ap_seq >> 4); ap_seq++;
	memcpy(f + n, body, blen); n += blen;
	rx_push(f, n, band5(aps[ai].channel) ? 4 : 0);
}

/* the 8821C firmware's TX report (C2H CCX_TX_RPT, V0): status 0 = acknowledged */
static void tx_report (uint8_t sn, int acked)
{
	uint8_t c[16] = { 0x03, 0x00 };

	c[2 + 0] = acked ? 0x00 : 0x40;
	c[2 + 6] = sn & 0xfc;
	rx_push_enc(c, 2 + 12, 0, 0, 1);
	if (acked)
		sim.acked++;
	else
		sim.not_acked++;
}

/* ---- an AP with SIM_SEC_* ---- */
static void ccmp_aad (const uint8_t *f, uint64_t pn, uint8_t aad[22], uint8_t nonce[13])
{
	aad[0] = f[0];
	aad[1] = (uint8_t)((f[1] & ~0x38) | 0x40);
	memcpy(aad + 2, f + 4, 18);
	aad[20] = f[22] & 0x0f;
	aad[21] = 0;
	nonce[0] = 0x10;
	memcpy(nonce + 1, f + 10, 6);
	for (int i = 0; i < 6; i++)
		nonce[7 + i] = (uint8_t)(pn >> (40 - 8 * i));
}

void sim_sec_keys (const uint8_t *tk, const uint8_t *igtk)
{
	pthread_mutex_lock(&lk);
	keys_on = tk != NULL;
	if (tk) {
		memcpy(ap_tk, tk, 16);
		memcpy(ap_igtk, igtk, 16);
	}
	pthread_mutex_unlock(&lk);
}

static void ap_mgmt_locked (int ai, uint16_t fc, const uint8_t *body, uint32_t len, int how)
{
	uint8_t f[512], aad[22], nonce[13], t[512], m[16];
	uint32_t n = 24, enc = (how & SIM_M_HWFLAG) ? 4 : 0;
	int kind = how & 0xf, bc = how & SIM_M_BCAST;

	f[0] = (uint8_t)fc; f[1] = (uint8_t)(fc >> 8); f[2] = f[3] = 0;
	if (bc)
		memset(f + 4, 0xff, 6);
	else
		memcpy(f + 4, sim.sta_addr, 6);
	memcpy(f + 10, aps[ai].bssid, 6);
	memcpy(f + 16, aps[ai].bssid, 6);
	f[22] = (uint8_t)(ap_seq << 4); f[23] = (uint8_t)(ap_seq >> 4); ap_seq++;
	if (kind == SIM_M_CLEAR || bc) {
		memcpy(f + n, body, len); n += len;
		if (kind != SIM_M_CLEAR) {              /* MMIE */
			uint64_t ipn = kind == SIM_M_REPLAY ? ap_ipn - 1 : ap_ipn++;

			f[n++] = 76; f[n++] = 16; f[n++] = 4; f[n++] = 0;
			for (int i = 0; i < 6; i++)
				f[n++] = (uint8_t)(ipn >> (8 * i));
			memset(f + n, 0, 8); n += 8;
			memcpy(t, f, 2);
			memcpy(t + 2, f + 4, 18);
			memcpy(t + 20, f + 24, n - 24);
			tst_cmac(ap_igtk, t, n - 4, m);
			if (kind == SIM_M_BAD)
				m[3] ^= 1;
			memcpy(f + n - 8, m, 8);
		}
	} else {
		uint64_t pn = kind == SIM_M_REPLAY ? ap_pn - 1 : ap_pn++;

		f[1] |= 0x40;
		f[n++] = (uint8_t)pn; f[n++] = (uint8_t)(pn >> 8); f[n++] = 0; f[n++] = 0x20;
		for (int i = 2; i < 6; i++)
			f[n++] = (uint8_t)(pn >> (8 * i));
		memcpy(f + n, body, len);
		ccmp_aad(f, pn, aad, nonce);
		tst_ccm(1, ap_tk, nonce, aad, 22, f + n, len, m);
		if (kind == SIM_M_BAD)
			m[0] ^= 1;
		if (kind == SIM_M_HWCLEAR)
			memcpy(f + n, body, len);
		n += len;
		memcpy(f + n, m, 8); n += 8;
	}
	rx_push_enc(f, n, band5(aps[ai].channel) ? 4 : 0, enc, 0);
}

void sim_ap_mgmt (int ai, uint16_t fc, const uint8_t *body, uint32_t len, int how)
{
	pthread_mutex_lock(&lk);
	ap_mgmt_locked(ai, fc, body, len, how);
	pthread_mutex_unlock(&lk);
}

static void ap_auth (int ai, uint16_t alg, uint16_t seq, uint16_t status, const uint8_t *rest, uint32_t n)
{
	uint8_t b[400] = { (uint8_t)alg, 0, (uint8_t)seq, 0, (uint8_t)status, (uint8_t)(status >> 8) };

	if (n)
		memcpy(b + 6, rest, n);
	ap_send_mgmt(ai, 0x00b0, b, 6 + n);
}

static void ap_confirm (int ai)
{
	uint8_t r[34] = { 1, 0 };

	if (sec.drop_confirms > 0) {
		sec.drop_confirms--;
		return;
	}
	sae_confirm(&ap_sae, 0, 1, r + 2);
	ap_auth(ai, 3, 2, 0, r, sizeof(r));
}

/* an SAE authentication frame: b from the algorithm number on */
static void ap_sae_rx (int ai, const uint8_t *b, uint32_t n)
{
	const struct sim_ap *ap = &aps[ai];
	uint16_t seq = rd16(b + 2), status = rd16(b + 4), group = n >= 8 ? rd16(b + 6) : 0;
	uint8_t r[200], want[32];
	int h2e = status == 126;

	if (seq == 1) {
		const uint8_t *sc = b + 8, *token = NULL, *rej = NULL, *e;
		uint32_t tl = 0, rl = 0;

		sec.commits++;
		sec.h2e_commits += h2e;
		if (n < 8 || (h2e ? !(ap->sec & (SIM_SEC_H2E | SIM_SEC_H2EONLY)) : (ap->sec & SIM_SEC_H2EONLY) != 0)) {
			ap_auth(ai, 3, 1, 1, b + 6, 2);
			return;
		}
		if (group != 19) {
			sec.groups_refused++;
			ap_auth(ai, 3, 1, 77, b + 6, 2);
			return;
		}
		if (n < 8 + 96)
			return;
		if (!h2e && n > 8 + 96) {
			token = sc;
			tl = n - 8 - 96;
			sc += tl;
		}
		for (e = sc + 96; h2e && e + 3 <= b + n && e + 2 + e[1] <= b + n; e += 2 + e[1]) {
			if (e[0] == 255 && e[2] == 93) { token = e + 3; tl = e[1] - 1u; }
			if (e[0] == 255 && e[2] == 92) { rej = e + 3; rl = e[1] - 1u; }
		}
		if ((ap->sec & SIM_SEC_CLOG) && (tl != 32 || memcmp(token, ap_token, 32))) {
			sec.tokens_asked++;
			r[0] = 19; r[1] = 0;
			if (h2e) {
				r[2] = 255; r[3] = 33; r[4] = 93;
				memcpy(r + 5, ap_token, 32);
			} else {
				memcpy(r + 2, ap_token, 32);
			}
			ap_auth(ai, 3, 1, 76, r, h2e ? 37 : 34);
			return;
		}
		sec.tokens_ok += tl != 0;
		sec.rejected_ok += rl == 2 && rd16(rej) == 20;
		if (sec.drop_commits > 0) {
			sec.drop_commits--;
			return;
		}
		if (h2e)
			sae_pwe_h2e(ap_sae.pwe, sim.sta_addr, ap->bssid, ap->ssid, ap->pw, NULL);
		else
			sae_pwe_hnp(ap_sae.pwe, sim.sta_addr, ap->bssid, ap->pw);
		sae_commit(&ap_sae, NULL, NULL);
		if (sae_process(&ap_sae, sc, sc + 32, rej, rl))
			return;
		ap_sae_state = 1;
		ap_sae_h2e = h2e;
		r[0] = 19; r[1] = 0;
		memcpy(r + 2, ap_sae.scalar, 32);
		memcpy(r + 34, ap_sae.element, 64);
		ap_auth(ai, 3, 1, h2e ? 126 : 0, r, 98);
		if (sec.early_confirm)
			ap_confirm(ai);
		return;
	}
	if (seq != 2 || n != 8 + 32 || !ap_sae_state)
		return;
	sec.confirms++;
	sae_confirm(&ap_sae, 1, group, want);           /* the send-confirm is where a commit has the group */
	if (memcmp(want, b + 8, 32)) {
		sec.confirm_bad++;
		ap_auth(ai, 3, 2, 15, NULL, 0);
		return;
	}
	ap_sae_state = 2;
	memcpy(sec.pmk, ap_sae.pmk, 32);
	memcpy(sec.pmkid, ap_sae.pmkid, 16);
	sec.has_pmksa = 1;
	if (!sec.early_confirm)
		ap_confirm(ai);
}

/* the association request (b: from the capabilities on): the status code */
static uint16_t ap_assoc (int ai, const uint8_t *b, uint32_t n)
{
	const struct sim_ap *ap = &aps[ai];
	const uint8_t *rsn = NULL, *rsnxe = NULL, *e;
	int sae, pmkid = 0;

	for (e = b + 4; e + 2 <= b + n && e + 2 + e[1] <= b + n; e += 2 + e[1]) {
		if (e[0] == 48) rsn = e;
		if (e[0] == 0xf4) rsnxe = e;
	}
	if (e != b + n || !rsn || rsn[1] < 20)
		return 40;
	sec.akm = rsn[2 + 17];
	sec.rsn_caps = rd16(rsn + 2 + 18);
	sae = sec.akm == 8;
	if (sec.akm != 8 && sec.akm != 2)
		return 43;
	if (!(ap->sec & (sae ? SIM_SEC_SAE : SIM_SEC_PSK)))
		return 43;
	sec.mfp = (sec.rsn_caps & 0x80) && (ap->sec & (SIM_SEC_MFPC | SIM_SEC_MFPR));
	if (((ap->sec & SIM_SEC_MFPR) || sae) && !sec.mfp)
		return 31;
	if (sec.comeback > 0) {
		sec.comeback--;
		return 30;
	}
	if (rsn[1] == 38 && rd16(rsn + 2 + 20) == 1) {
		pmkid = sec.has_pmksa && !memcmp(rsn + 2 + 22, sec.pmkid, 16);
		if (pmkid) sec.pmksa_ok++; else sec.pmksa_refused++;
	} else if (rsn[1] != 20) {
		return 40;
	}
	if (sae && !pmkid && ap_sae_state != 2)
		return 53;
	if (sae && !pmkid && ap_sae_h2e != (rsnxe && rsnxe[1] == 1 && rsnxe[2] == 0x20)) {
		sec.bad_rsnxe++;
		return 1;
	}
	return 0;
}

/* a management frame from the station to an AP with SIM_SEC_*, after the association */
static void ap_mgmt_rx (int ai, const uint8_t *f, uint32_t len)
{
	uint8_t aad[22], nonce[13], b[256], mic[8];
	uint16_t fc = rd16(f);
	const uint8_t *h = f + 24;
	uint32_t n = len - 24;
	uint64_t pn;

	if ((fc & 0xfc) != 0xc0 && (fc & 0xfc) != 0xa0 && (fc & 0xfc) != 0xd0)
		return;
	if (!(fc & 0x4000)) {
		sec.clear_robust += keys_on && sec.mfp && n && !((fc & 0xfc) == 0xd0 && (h[0] == 4 || h[0] == 7));
		return;
	}
	if (n < 16 || n > 200)
		return;
	pn = h[0] | (uint64_t)h[1] << 8 | (uint64_t)h[4] << 16 | (uint64_t)h[5] << 24 | (uint64_t)h[6] << 32 | (uint64_t)h[7] << 40;
	ccmp_aad(f, pn, aad, nonce);
	n -= 16;
	memcpy(b, h + 8, n);
	memcpy(mic, h + 8 + n, 8);
	if (tst_ccm(0, ap_tk, nonce, aad, 22, b, n, mic)) {
		sec.bad_mgmt++;
		return;
	}
	sec.prot_mgmt++;
	if ((fc & 0xfc) == 0xc0)
		sec.prot_deauth++;
	if ((fc & 0xfc) == 0xd0 && n == 4 && b[0] == 8) {
		if (b[1] == 0) {
			sec.saq_req++;
			if (sec.saq_answer) {
				b[1] = 1;
				ap_mgmt_locked(ai, 0x00d0, b, 4, SIM_M_PROT);
			}
		} else {
			sec.saq_resp++;
			memcpy(sec.saq_id, b + 2, 2);
		}
	}
}

/* a frame the driver transmitted on the current channel; returns whether a peer acknowledges it */
static int air_tx (const uint8_t *f, uint32_t len, uint32_t cipher)
{
	static const uint8_t llc[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
	uint16_t fc;
	uint8_t ch = cur_chan();
	int i, ai;

	if (len < 24)
		return 0;
	fc = rd16(f);
	ai = ap_by_bssid(f + 4, ch);
	if ((fc & 0x0c) == 0x08) {                      /* data */
		uint32_t hl = 24 + ((fc & 0x80) ? 2 : 0);   /* QoS */
		const uint8_t *p;

		if ((fc & 0xf0) == 0x40 || (fc & 0xf0) == 0xc0) {      /* (QoS) Null */
			sim.null_tx++;
			return ai >= 0;
		}
		sim.data_tx++;
		for (i = 0; i < n_ap; i++)
			if (!memcmp(aps[i].bssid, f + 4, 6) && aps[i].channel != ch)
				sim.data_off_channel++;
		if (fc & 0x4000) {                      /* protected: CCMP header written by the mac layer, cipher in the
							   descriptor (the hardware encrypts) */
			sim.data_protected++;
			if (len < hl + 8 || !(f[hl + 3] & 0x20) || cipher != 3)
				sim.bad_ccmp++;
			hl += 8;
		} else {
			sim.data_clear++;
		}
		if (len < hl + 8 || memcmp(f + hl, llc, 6))
			return ai >= 0;
		p = f + hl + 6;
		if (p[0] == 0x88 && p[1] == 0x8e) {
			sim.eapol_from_sta++;
			m1_ap = -1;                     /* message 2: the AP stops resending message 1 */
		}
		if (p[0] == 0x08 && p[1] == 0x00 && len >= hl + 8 + 28 && p[2 + 9] == 17 && p[2 + 22] == 0 && p[2 + 23] == 67) {
			/* DHCP discover to the server port: offer (UDP 67 -> 68) */
			uint8_t r[8 + 28 + 240] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x08, 0x00 };
			uint8_t *ip = r + 8;

			sim.dhcp_discover++;
			ip[0] = 0x45; ip[2] = 0x01; ip[3] = 0x0c;     /* total length 268 */ ip[8] = 64; ip[9] = 17;
			ip[12] = 192; ip[13] = 168; ip[14] = 1; ip[15] = 1;
			ip[16] = 192; ip[17] = 168; ip[18] = 1; ip[19] = 23;
			ip[21] = 67; ip[23] = 68; ip[25] = 8 + 240;
			ip[28] = 2;                     /* BOOTREPLY */
			if (ai >= 0) {
				ap_send_data(ai, r, sizeof(r));
				sim.dhcp_offer++;
			}
		}
		return ai >= 0;
	}
	sim.mgmt_tx++;
	if (ai >= 0 && aps[ai].sec)
		ap_mgmt_rx(ai, f, len);
	switch (fc & 0xfc) {
	case 0x40: {                                    /* probe request */
		const uint8_t *ie = f + 24;
		uint32_t left = len - 24;
		uint8_t ssid_len = 0;
		const uint8_t *ssid = NULL;

		sim.probe_req++;
		sim.probe_req_on[ch]++;
		if (left >= 2 && ie[0] == 0) {
			ssid_len = ie[1];
			ssid = ie + 2;
		}
		for (i = 0; i < n_ap; i++) {
			uint8_t r[256];

			if (aps[i].channel != ch || !ap_alive[i])
				continue;
			if (ssid_len && (ssid_len != strlen(aps[i].ssid) || memcmp(ssid, aps[i].ssid, ssid_len)))
				continue;
			if (!ssid_len && aps[i].hidden)
				continue;
			rx_push(r, mgmt_frame(r, 0x0050, f + 10, &aps[i], 1), band5(ch) ? 4 : 0);
			sim.presp_sent++;
		}
		return 0;
	}
	case 0xb0:                                      /* authentication (open system) */
		if (ai < 0)
			return 0;
		sim.auth_req++;
		memcpy(sim.sta_addr, f + 10, 6);
		sim.auth_uncal += iqk_chan != ch;
		if (aps[ai].sec) {
			if (len >= 24 + 6 && rd16(f + 24) == 3) {
				ap_sae_rx(ai, f + 24, len - 24);
				return 1;
			}
			sec.open_auth++;
			ap_sae_state = 0;
		}
		{
			static const uint8_t body[6] = { 0, 0, 2, 0, 0, 0 };   /* algorithm 0, sequence 2, success */
			ap_send_mgmt(ai, 0x00b0, body, sizeof(body));
		}
		return 1;
	case 0x00: case 0x20: {                         /* (re)association request */
		static const uint8_t rates24[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
		static const uint8_t rates5[] = { 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
		uint8_t body[64] = { 0 };
		uint32_t n = 0;

		if (ai < 0)
			return 0;
		sim.assoc_req++;
		body[n++] = aps[ai].rsn ? 0x11 : 0x01; body[n++] = 0x04;      /* capability */
		if (!ap_rates_ok(ai, f + 24, len - 24)) {
			sim.assoc_bad_rates++;
			body[n++] = 18; body[n++] = 0; body[n++] = 0; body[n++] = 0;
			ap_send_mgmt(ai, 0x0010, body, n);
			return 1;
		}
		if (aps[ai].sec) {
			uint16_t st = ap_assoc(ai, f + 24, len - 24);

			if (st) {
				sec.assoc_refused++;
				body[n++] = (uint8_t)st; body[n++] = 0; body[n++] = 0; body[n++] = 0;
				if (st == 30) {         /* Timeout Interval: association comeback, 200 TU */
					static const uint8_t ti[7] = { 56, 5, 3, 200, 0, 0, 0 };

					memcpy(body + n, ti, 7);
					n += 7;
				}
				ap_send_mgmt(ai, 0x0010, body, n);
				return 1;
			}
			sec.assoc_ok++;
		}
		body[n++] = 0; body[n++] = 0;                                   /* status success */
		body[n++] = 0x01; body[n++] = 0xc0;                             /* AID 1 */
		memcpy(body + n, band5(ch) ? rates5 : rates24, 10); n += 10;
		ap_send_mgmt(ai, (fc & 0xfc) == 0x20 ? 0x0030 : 0x0010, body, n);
		if (aps[ai].rsn) {                      /* EAPOL-Key message 1 follows, from the beacon thread */
			m1_ap = ai;
			m1_ticks = 0;
			m1_tries = 0;
		}
		return 1;
	}
	case 0xd0:                                      /* ADDBA request in clear: accepted as asked for */
		if (ai >= 0 && len >= 24 + 9 && f[24] == 3 && f[25] == 0) {
			uint8_t r[9] = { 3, 1, f[26], 0, 0, f[27], f[28], f[29], f[30] };

			ap_send_mgmt(ai, 0x00d0, r, sizeof(r));
		}
		return ai >= 0;
	case 0xc0: case 0xa0:                           /* deauthentication, disassociation */
		sim.deauth++;
		return ai >= 0;
	}
	return ai >= 0;
}

static void *bcn_main (void *a)
{
	(void)a;
	while (irq_run) {
		usleep(100000);
		pthread_mutex_lock(&lk);
		if (mac_on && sim.fw_ready && cur_chan())
			beacons_on(cur_chan());
		/* like an AP: message 1 shortly after the association, again every second until message 2 */
		if (m1_ap >= 0 && ap_alive[m1_ap] && aps[m1_ap].channel == cur_chan() && (m1_ticks++ % 10) == 0 &&
		    m1_tries < 4) {
			uint8_t e[8 + 4 + 95] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e, 0x02, 0x03, 0x00, 95 };

			e[12] = 2;                      /* descriptor type RSN (contents not used) */
			ap_send_data(m1_ap, e, sizeof(e));
			sim.eapol_to_sta++;
			m1_tries++;
		}
		pthread_mutex_unlock(&lk);
	}
	return NULL;
}

/* ---- registers ---- */
static void mac_written (uint32_t off, uint8_t old)
{
	uint8_t v = mac[off];

	switch (off) {
	case 0xb58:                             /* REG_CNTRST */
		if (v & 0x01)
			fa_since = rtwk_time_ns();
		break;
	case 0x05:                              /* APFM_ONMAC / APFM_OFF */
		if (v & 0x01) {
			mac_on = 1;
			mac[REG_CR] = 0x00;
			sim.power_on++;
		}
		if (v & 0x02) {
			mac_on = 0;
			mac[REG_CR] = 0xea;
			memset(&mac[REG_MCUFW_CTRL], 0, 4);
			sim.fw_ready = 0;
			sim.power_off++;
		}
		mac[0x05] &= (uint8_t)~0x03;
		break;
	case REG_FIFOPAGE_CTRL_2 + 1:          /* BCN_VALID_V1 write-1-to-clear */
		if (v & 0x80)
			mac[off] &= 0x7f;
		break;
	case REG_SYS_FUNC_EN + 1:              /* CPU enable after a good download */
		if (!(old & BIT_FEN_CPUEN) && (v & BIT_FEN_CPUEN)) {
			uint16_t ctrl = rd16(&mac[REG_MCUFW_CTRL]);

			if ((ctrl & BIT_FW_DW_RDY) && (ctrl & BIT_CHECK_SUM_OK) == BIT_CHECK_SUM_OK) {
				ctrl = (uint16_t)((ctrl & ~FW_READY_MASK) | FW_READY);
				mac[REG_MCUFW_CTRL] = (uint8_t)ctrl;
				mac[REG_MCUFW_CTRL + 1] = (uint8_t)(ctrl >> 8);
				sim.fw_ready = 1;
				if (c2h_req == C2H_HW_FEATURE_DUMP || mac[REG_C2HEVT] == C2H_HW_FEATURE_DUMP) {
					mac[REG_C2HEVT] = 0x19;
					memset(&mac[REG_C2HEVT + 2], 0, 13);
					/* hw_cap word 1: hci sdio (2), bw 20/40/80 (code 2), 1 stream, 1 antenna, protocol AC */
					wr32(&mac[REG_C2HEVT + 2 + 4], 0x2u | (2u << 16) | (1u << 19) | (1u << 21) | (3u << 26));
				}
			}
		}
		break;
	case REG_C2HEVT:
		c2h_req = v;
		break;
	case REG_DDMA_CH0CTRL + 3:             /* OWN: run the copy */
		if (v & 0x80) {
			uint32_t ctrl = rd32(&mac[REG_DDMA_CH0CTRL]);
			uint32_t src = rd32(&mac[REG_DDMA_CH0SA]), dst = rd32(&mac[REG_DDMA_CH0DA]);
			uint32_t len = ctrl & BIT_MASK_DDMACH0_DLEN;
			uint8_t *mem = NULL;
			uint32_t base = 0;

			if (src != OCPBASE_TXBUF_88XX + 48 || len > rsvd_len)
				sim.bad_len++;
			if (dst >= 0x200000u) { mem = dmem; base = 0x200000u; }
			else if (dst >= 0x100000u) { mem = emem; base = 0x100000u; }
			else if (dst >= 0x30000u) { mem = imem; base = 0x30000u; }
			if (mem && dst - base + len <= 0x10000u)
				memcpy(mem + (dst - base), rsvd, len);
			sim.ddma++;
			mac[REG_DDMA_CH0CTRL + 3] &= 0x7f;
		}
		break;
	case REG_EFUSE_CTRL + 3:
		if (!(v & 0x80)) {
			uint32_t ctl = rd32(&mac[REG_EFUSE_CTRL]);
			uint32_t a = (ctl >> BIT_SHIFT_EF_ADDR) & BIT_MASK_EF_ADDR;

			mac[REG_EFUSE_CTRL] = a < 512 ? efuse[a] : 0xff;
			mac[REG_EFUSE_CTRL + 3] |= 0x80;
		}
		break;
	case 0xc93: case 0xe93: {               /* RF SIPI write port, path A/B: [27:20] address, [19:0] data */
		int path = off == 0xe93;
		uint32_t w = rd32(&mac[off - 3]);
		uint32_t ra = (w >> 20) & 0xff;

		rf[path][ra] = w & 0xfffff;
		if (!path && ra == 0x18 && (w & 0xff) != sim.last_chan) {
			sim.last_chan = (uint8_t)(w & 0xff);
			sim.chan_switches++;
			sim.visited[sim.last_chan]++;
			if (mac_on && sim.fw_ready)
				beacons_on(sim.last_chan);
		}
		break;
	}
	}
}

static uint8_t mac_read (uint32_t off)
{
	switch (off) {
	case 0x06:
		mac[0x06] |= 0x02;              /* power ready */
		break;
	case LTECOEX_ACCESS_CTRL + 3:
		mac[off] |= 0x20;               /* LTECOEX_READY */
		break;
	case 0xf48:                             /* REG_FA_OFDM, 16 bits: 20 a ms where the receiver fires on noise */
		wr32(&mac[0xf48], deaf(cur_chan()) ? (uint32_t)((rtwk_time_ns() - fa_since) / 50000) & 0xffff : 2);
		break;
	case 0x1cc:                             /* REG_HMETFR: every H2C box free */
		return 0;
	case 0x208:                             /* REG_AUTO_LLT_V1: BIT_AUTO_INIT_LLT_V1 auto-clears */
		mac[0x208] &= (uint8_t)~0x01;
		break;
	}
	if (off >= 0x2800 && off < 0x2c00 + 0x400) { /* RF direct read window */
		int path = off >= 0x2c00;
		uint32_t ra = ((off - (path ? 0x2c00 : 0x2800)) >> 2) & 0xff;
		uint32_t v = rf[path][ra];

		return (uint8_t)(v >> (8 * (off & 3)));
	}
	return mac[off];
}

static void local_written (uint32_t off, uint8_t v)
{
	switch (off) {
	case 0x86:                              /* HSUS: resume ready = !suspend request */
		local[0x86] = (uint8_t)((v & ~2u) | ((v & 1u) ? 0 : 2u));
		break;
	case 0x18: case 0x19: case 0x1a: case 0x1b:
		/* HISR: write 1 to clear. RX_REQUEST needs that write and an empty FIFO (Linux a468dc94161a, seen on
		   the RTL8821CS): never acknowledged, it stays and the line with it. */
		if (off == 0x18 && (v & REG_SDIO_HISR_RX_REQUEST))
			rx_acked = 1;
		local[off] = (uint8_t)(local[off] & ~v);
		if (rxq_n)
			local[0x18] |= REG_SDIO_HISR_RX_REQUEST;
		break;
	case 0x80:                              /* HRPWM1: the firmware answers on HCPWM1 with the toggle bit */
		local[0x80] = v;
		if (sim.fw_ready) {
			local[0x38] = (uint8_t)((local[0x38] & ~0x80) | (v & 0x80));
			local[0x1a] |= 0x04;    /* HISR CPWM1 (bit 18) */
			pthread_cond_broadcast(&irq_cv);
		}
		break;
	default:
		local[off] = v;
	}
}

/* The TX FIFO: free pages of 128 bytes in the high, normal, low, extra and public pools, and output queue entries for
 * data and for the rest. What was written comes back at the second read of the register after it, so a driver that
 * does not keep count runs over (sim.tx_overrun), and one that does sees the FIFO full. */
enum { PG_HI, PG_NORMAL, PG_LOW, PG_EXTRA, PG_PUB, OQT_AC, OQT_OTHER, TXF_N };
static int txf_free[TXF_N] = { 16, 16, 16, 14, 100, 32, 32 }, txf_used[2][TXF_N];

static void txf_take (uint32_t qsel, uint32_t len)
{
	int pg = (int)((len + 127) / 128), own, pool, oqt;

	pool = qsel < 4 ? PG_LOW : qsel < 8 ? PG_NORMAL : qsel == 0x12 ? PG_EXTRA : PG_HI;
	oqt = qsel < 8 ? OQT_AC : OQT_OTHER;
	own = pg < txf_free[pool] ? pg : txf_free[pool];
	if (pg - own > txf_free[PG_PUB] || !txf_free[oqt]) {
		sim.tx_overrun++;
		return;
	}
	txf_free[pool] -= own;
	txf_used[0][pool] += own;
	txf_free[PG_PUB] -= pg - own;
	txf_used[0][PG_PUB] += pg - own;
	txf_free[oqt]--;
	txf_used[0][oqt]++;
}

static uint8_t local_read (uint32_t off)
{
	if (off == 0x20) {
		sim.txpg_reads++;
		for (int i = 0; i < TXF_N; i++) {
			txf_free[i] += txf_used[1][i];
			txf_used[1][i] = txf_used[0][i];
			txf_used[0][i] = 0;
		}
	}
	if (off >= 0x20 && off < 0x2c) {
		const uint8_t fp[12] = { (uint8_t)txf_free[PG_HI], 0, (uint8_t)txf_free[PG_NORMAL], 0, (uint8_t)txf_free[PG_LOW], 0,
			(uint8_t)txf_free[PG_PUB], 0, (uint8_t)txf_free[PG_EXTRA], 0, (uint8_t)txf_free[OQT_AC], (uint8_t)txf_free[OQT_OTHER] };
		return fp[off - 0x20];
	}
	if (off >= 0x1c && off < 0x20)          /* RX0_REQ_LEN: the next packet */
		return (uint8_t)((rxq_head ? rxq_head->len : 0) >> (8 * (off - 0x1c)));
	return local[off];
}

static int always_on (uint32_t off)
{
	return off < 0x100 && (off & ~3u) != REG_MCUFW_CTRL;
}

static int reg_access (int write, uint32_t bus, uint8_t *v)
{
	if (bus & 0x10000u) {
		uint32_t off = bus & 0xffffu;

		/* As the board did on 2026-12-21: 0xea from the whole window while the chip is suspended (HSUS), and
		 * from the MAC's own registers (not the always-on 0x00-0xff, less the firmware control) while it is off */
		if ((local[0x86] & 1u) || (!mac_on && !always_on(off))) {
			if (!write)
				*v = 0xea;
			sim.off_access++;
			return 0;
		}
		if (write) {
			uint8_t old = mac[off];

			mac[off] = *v;
			mac_written(off, old);
		} else {
			*v = mac_read(off);
		}
		return 0;
	}
	if (((bus >> 13) & 7u) == 0) {
		uint32_t off = bus & 0xfffu;

		if (write)
			local_written(off, *v);
		else
			*v = local_read(off);
		return 0;
	}
	sim.bad_addr++;
	return -22;
}

uint32_t sim_mac32 (uint32_t addr)
{
	uint32_t v;

	pthread_mutex_lock(&lk);
	v = rd32(&mac[addr]);
	pthread_mutex_unlock(&lk);
	return v;
}

/* a TX FIFO packet: 48-byte descriptor (offset may include alignment padding), then the frame */
static void tx_frame (const uint8_t *b, uint32_t len, uint32_t charge)
{
	uint32_t w0 = rd32(b), w1 = rd32(b + 4), w2 = rd32(b + 8), w6 = rd32(b + 24);
	uint32_t size = w0 & 0xffff, ofs = (w0 >> 16) & 0xff, qsel = (w1 >> 8) & 0x1f, sec = (w1 >> 22) & 3;
	int acked;

	if (size + ofs > len) {
		sim.bad_len++;
		return;
	}
	txf_take(qsel, charge);
	if (qsel < 8)
		sim.tx_data++;
	if (qsel < 8 && (w2 & 1u << 12)) {
		sim.tx_ampdu++;
		if (!(rd32(b + 12) & 1u << 12) || (rd32(b + 16) >> 24 & 0x1f) != 8)
			sim.tx_ampdu_bare++;
	}
	switch (qsel) {
	case 0x10:                              /* beacon queue: reserved page */
		memcpy(rsvd, b + ofs, size < sizeof(rsvd) ? size : sizeof(rsvd));
		rsvd_len = size;
		mac[REG_FIFOPAGE_CTRL_2 + 1] |= 0x80;
		sim.fw_packets++;
		break;
	case 0x13:                              /* H2C packet */
		sim.h2c_pkts++;
		if ((rd32(b + 48) >> 16) == 0x0e) {     /* IQK (rtw88 gives H2C packets offset 0): done at once */
			rf[0][0x08] = 0xabcde;
			iqk_chan = cur_chan();
			sim.iqk++;
		}
		break;
	default:
		acked = air_tx(b + ofs, size, sec);
		if ((w2 & (1u << 19)) && !sim.lose_reports)                    /* RTW_TX_DESC_W2_SPE_RPT: the driver wants a TX report */
			tx_report((uint8_t)(w6 & 0xff), acked);
	}
}

/* one write to a TX FIFO: a frame, or as many as the first descriptor's DMA_TXAGG_NUM says, each at 8 bytes */
static void tx_packet (const uint8_t *b, uint32_t len)
{
	uint32_t num = len >= 48 ? rd32(b + 28) >> 24 : 0, pos = 0, qsel0 = 0;

	if (num < 2) {
		tx_frame(b, len, len);
		return;
	}
	sim.tx_bundles++;
	sim.tx_bundled += num;
	for (uint32_t i = 0; i < num; i++) {
		uint32_t w0, one;
		uint16_t sum = 0;

		pos = (pos + 7) & ~7u;
		if (pos + 48 > len) {
			sim.bad_len++;
			return;
		}
		w0 = rd32(b + pos);
		one = (w0 & 0xffff) + ((w0 >> 16) & 0xff);
		for (int j = 0; j < 32; j += 2)
			sum ^= (uint16_t)(b[pos + (uint32_t)j] | b[pos + (uint32_t)j + 1] << 8);
		if (!i)
			qsel0 = (rd32(b + pos + 4) >> 8) & 0x1f;
		if (((w0 >> 16) & 0xff) != 48 || pos + one > len || sum ||
		    ((rd32(b + pos + 4) >> 8) & 0x1f) != qsel0 || (i && rd32(b + pos + 28) >> 24)) {
			sim.bad_len++;
			return;
		}
		tx_frame(b + pos, one, i + 1 < num ? one : len - pos);
		pos += one;
	}
}

/* ---- the chip's side of the SDIO bus: function 1 ----
 * Bus time model (sim.bus_ns): what a command costs on the Nova as far as this kit can tell without the board:
 * ~30 us per CMD52 and ~40 us per CMD53 for the request turnaround through sdbus/sdport/dwmshcsdio, plus the data
 * at 4 bits x 50 MHz (25 MB/s). Not measured; STATUS.md says so. */
#define BUS_CMD52_NS    30000ull
#define BUS_CMD53_NS    40000ull
#define BUS_NS_PER_BYTE 40ull

int chip_cmd52 (int write, uint32_t addr, uint8_t *v)
{
	int ret;

	pthread_mutex_lock(&lk);
	sim.cmd52++;
	sim.bus_ns += BUS_CMD52_NS;
	ret = reg_access(write, addr, v);
	pthread_mutex_unlock(&lk);
	return ret;
}

int chip_cmd53 (int write, uint32_t addr, int incr, int block, void *buf, uint32_t len)
{
	uint8_t *b = buf;
	uint32_t i;
	int ret = 0;

	pthread_mutex_lock(&lk);
	sim.cmd53++;
	sim.bus_ns += BUS_CMD53_NS + len * BUS_NS_PER_BYTE;
	if (block)
		sim.cmd53_block++;
	/* byte mode may move any 1-512 bytes (dwmshcsdio's PIO tail); a FIFO port takes whole dwords */
	if ((block && (len == 0 || len % 4)) || (!block && (len == 0 || len > 512)) ||
	    (len % 4 && !(addr & 0x10000u) && ((addr >> 13) & 7u) >= 4)) {
		sim.bad_len++;
		ret = -22;
		goto out;
	}
	if (!(addr & 0x10000u) && ((addr >> 13) & 7u) >= 4) {
		if (write) {
			tx_packet(b, len);
		} else if (((addr >> 13) & 7u) == REG_SDIO_CMD_ADDR_RXFF) {
			struct rxpkt *p = rxq_head;

			memset(b, 0, len);
			if (p) {
				memcpy(b, p->data, p->len < len ? p->len : len);
				rxq_head = p->next;
				if (!rxq_head)
					rxq_tail = NULL;
				rxq_n--;
				free(p);
				if (!rxq_n && rx_acked)
					local[0x18] &= (uint8_t)~REG_SDIO_HISR_RX_REQUEST;
			}
		} else {
			sim.bad_addr++;
		}
		goto out;
	}
	/* no data phase from a MAC that is off: the host's data timeout, STATUS_IO_TIMEOUT on the board */
	if ((addr & 0x10000u) && ((local[0x86] & 1u) || !mac_on)) {
		sim.off_cmd53++;
		ret = -110;
		goto out;
	}
	for (i = 0; i < len && !ret; i++)
		ret = reg_access(write, incr ? addr + i : addr, &b[i]);
out:
	pthread_mutex_unlock(&lk);
	return ret;
}

void sim_set_irq_enabled (int enable)
{
	pthread_mutex_lock(&lk);
	irq_enabled = enable;
	pthread_cond_broadcast(&irq_cv);
	pthread_mutex_unlock(&lk);
}

/* who takes the card interrupt: rtw_linux_sdio_irq() directly, or the fake sdbus (fake_wdk.c) */
void (*sim_irq_deliver)(void) = rtw_linux_sdio_irq;

#ifndef SIM_TRANSPORT
/* ---- rtwk_sdio_*: the chip directly (the driver layer's sdio.c is replaced; test_rtw88win_direct) ---- */
int rtwk_sdio_rw_direct (void *os_func, uint32_t fn, int write, uint32_t addr, uint8_t val, uint8_t *out)
{
	uint8_t v = val;
	int ret;

	(void)os_func;
	if (fn != 1)
		return -22;
	ret = chip_cmd52(write, addr, &v);
	if (out && !ret)
		*out = v;
	return ret;
}

int rtwk_sdio_rw_extended (void *os_func, uint32_t fn, int write, uint32_t addr, int incr, int block, void *buf,
	uint32_t len)
{
	(void)os_func;
	if (fn != 1)
		return -22;
	return chip_cmd53(write, addr, incr, block, buf, len);
}

int rtwk_sdio_enable (void *os_func, int enable) { (void)os_func; (void)enable; return 0; }

int rtwk_sdio_set_block_size (void *os_func, uint32_t size)
{
	(void)os_func;
	return size == 512 ? 0 : -22;
}

int rtwk_sdio_irq_enable (void *os_func, int enable)
{
	(void)os_func;
	sim_set_irq_enabled(enable);
	return 0;
}
#endif

/* sdbus's callback: one at a time, at PASSIVE, while HISR & HIMR is non-zero (level) */
static void *irq_main (void *a)
{
	(void)a;
	pthread_mutex_lock(&lk);
	while (irq_run) {
		struct timespec ts;

		if (irq_enabled && (rd32(&local[0x18]) & rd32(&local[0x14]))) {
			irq_in_cb = 1;
			sim.interrupts++;
			pthread_mutex_unlock(&lk);
			sim_irq_deliver();
			pthread_mutex_lock(&lk);
			irq_in_cb = 0;
			pthread_cond_broadcast(&irq_cv);
			continue;
		}
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 2000000;
		if (ts.tv_nsec >= 1000000000) {
			ts.tv_sec++;
			ts.tv_nsec -= 1000000000;
		}
		pthread_cond_timedwait(&irq_cv, &lk, &ts);
	}
	pthread_mutex_unlock(&lk);
	return NULL;
}

#ifndef SIM_TRANSPORT
void rtwk_irq_synchronize (void)
{
	pthread_mutex_lock(&lk);
	while (irq_in_cb && !pthread_equal(pthread_self(), irq_thread))
		pthread_cond_wait(&irq_cv, &lk);
	pthread_mutex_unlock(&lk);
}
#endif

/* ---- setup ---- */
static void efuse_put (int *pos, unsigned blk, unsigned word_en, const uint8_t *w)
{
	int n = 0, i;

	if (blk < 15) {
		efuse[(*pos)++] = (uint8_t)((blk << 4) | word_en);
	} else {
		efuse[(*pos)++] = (uint8_t)(((blk & 7) << 5) | 0x0f);
		efuse[(*pos)++] = (uint8_t)(((blk >> 3) << 4) | word_en);
	}
	for (i = 0; i < 4; i++) {
		if (word_en & (1u << i))
			continue;
		efuse[(*pos)++] = w[2 * n];
		efuse[(*pos)++] = w[2 * n + 1];
		n++;
	}
}

void sim_reset (void)
{
	static const uint8_t addr[6] = { 0x00, 0xe0, 0x4c, 0x88, 0x21, 0xc5 };
	uint8_t w[8];
	int pos = 0;

	memset(mac, 0, sizeof(mac));
	memset(local, 0, sizeof(local));
	memset(rf, 0, sizeof(rf));
	memset(&sim, 0, sizeof(sim));
	for (int i = 0; i < TXF_N; i++) {
		txf_free[i] += txf_used[0][i] + txf_used[1][i];
		txf_used[0][i] = txf_used[1][i] = 0;
	}
	mac[REG_CR] = 0xea;
	local[0x86] = 0x01;
	wr32(&mac[REG_SYS_CFG1], 0x00410000u | (1u << BIT_SHIFT_CHIP_VER));      /* MP, cut B, 1T1R */
	mac_on = 0;
	n_ap = 0;
	keys_on = 0;
	m1_ap = -1;
	iqk_chan = 0;
	memset(&sec, 0, sizeof(sec));
	memset(efuse, 0xff, sizeof(efuse));
	w[0] = 0x29; w[1] = 0x81;
	efuse_put(&pos, 0, 0x0e, w);                                            /* rtl_id 0x8129 */
	w[0] = 0x20; w[1] = 0x20;
	efuse_put(&pos, 0xb8 / 8, 0x0e, w);                                     /* channel plan, crystal */
	w[0] = 0; w[1] = 0; w[2] = 0x00; w[3] = 'U'; w[4] = 'S'; w[5] = 0xff;
	efuse_put(&pos, 0xc8 / 8, 0x08, w);                                     /* RFE 0 (rtw8821c_rfe_defs: 0, 2, 4, 6), US */
	memcpy(w, addr, 6);
	efuse_put(&pos, 0x118 / 8, 0x01, w);                                    /* SDIO MAC at 0x11a */
}

/* resumed and powered, for tests below the driver's power sequence; sim_reset() puts it back to sleep */
void sim_chip_on (void)
{
	local[0x86] = 0x02;
	mac[REG_CR] = 0x00;
	mac_on = 1;
}

void sim_add_ap (const struct sim_ap *ap)
{
	pthread_mutex_lock(&lk);
	if (n_ap < MAX_AP) {
		ap_alive[n_ap] = 1;
		aps[n_ap++] = *ap;
	}
	pthread_mutex_unlock(&lk);
}

void sim_ap_alive (int index, int alive)
{
	pthread_mutex_lock(&lk);
	ap_alive[index] = alive;
	pthread_mutex_unlock(&lk);
}

void sim_set_keys (int installed)
{
	pthread_mutex_lock(&lk);
	keys_on = installed;
	pthread_mutex_unlock(&lk);
}

void sim_start_irq (void)
{
	irq_run = 1;
	pthread_create(&irq_thread, NULL, irq_main, NULL);
	pthread_create(&bcn_thread, NULL, bcn_main, NULL);
}

void sim_stop_irq (void)
{
	pthread_mutex_lock(&lk);
	irq_run = 0;
	pthread_cond_broadcast(&irq_cv);
	pthread_mutex_unlock(&lk);
	pthread_join(irq_thread, NULL);
	pthread_join(bcn_thread, NULL);
}
