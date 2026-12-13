// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Meari
/*
 * rtw89win mac: the station's channel width, VHT and HE capabilities as pure functions (wide.h). No locks, no
 * allocation, no kernel calls: tools-dev\wide-test.c builds this file on the PC as well (RTW_WIDE_HOST).
 */
#include "wide.h"

static u16 get16 (const u8 *p)
{
	return (u16)(p[0] | p[1] << 8);
}

static u32 get32 (const u8 *p)
{
	return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

static void put16 (u8 *p, u16 v)
{
	p[0] = (u8)v;
	p[1] = (u8)(v >> 8);
}

static void put32 (u8 *p, u32 v)
{
	put16(p, (u16)v);
	put16(p + 2, (u16)(v >> 16));
}

void wide_parse_ie (struct wide_bss *w, u8 id, const u8 *d, u8 len, bool resp)
{
	switch (id) {
	case WIDE_EID_HT_CAP:
		if (!resp && len >= WIDE_HT_CAP_LEN)
			w->ht_cap = true;
		break;
	case WIDE_EID_HT_OPER:
		/* the channel comes from the beacon/probe response only (some APs get it wrong in the association
		   response; mac80211 mlme.c ieee80211_assoc_config_link) */
		if (!resp && len >= WIDE_HT_OPER_LEN) {
			w->ht_oper = true;
			w->ht_primary = d[0];
			w->ht_param = d[1];
		}
		break;
	case WIDE_EID_VHT_CAP:
		if (len >= WIDE_VHT_CAP_LEN) {
			w->vht_cap = true;
			memcpy(w->vht_cap_ie, d, WIDE_VHT_CAP_LEN);
		}
		break;
	case WIDE_EID_VHT_OPER:
		if (!resp && len >= WIDE_VHT_OPER_LEN) {
			w->vht_oper = true;
			memcpy(w->vht_oper_ie, d, WIDE_VHT_OPER_LEN);
		}
		break;
	case WIDE_EID_OPMODE_NOTIF:
		if (resp && len >= 1) {
			w->opmode = true;
			w->opmode_val = d[0];
		}
		break;
	case WIDE_EID_EXT:
		if (len < 1)
			break;
		if (d[0] == WIDE_EXT_HE_CAP) {
			size_t n = wide_he_cap_size(d + 1, (size_t)len - 1);

			/* a malformed one in the response leaves the beacon's */
			if (!resp || n) {
				w->he_cap = true;
				w->he_cap_len = (u8)n;
				memcpy(w->he_cap_ie, d + 1, n);
			}
		} else if (d[0] == WIDE_EXT_HE_OPER && len >= 1 + WIDE_HE_OPER_LEN) {
			w->he_oper = true;
			memcpy(w->he_oper_ie, d + 1, WIDE_HE_OPER_LEN);
		} else if (d[0] == WIDE_EXT_MU_EDCA && len >= 1 + WIDE_MU_EDCA_LEN) {
			w->mu_edca = true;
			memcpy(w->mu_edca_ie, d + 1, WIDE_MU_EDCA_LEN);
		}
		break;
	default:
		break;
	}
}

/* 5 GHz 40 MHz channel pairs and 80 MHz blocks by center channel (802.11-2020 Annex E, Table E-4; 149-177 too) */
static const u8 centers40[] = { 38, 46, 54, 62, 102, 110, 118, 126, 134, 142, 151, 159, 167, 175 };
static const u8 centers80[] = { 42, 58, 106, 122, 138, 155, 171 };

u8 wide_center40 (u8 primary, bool above)
{
	int c = above ? primary + 2 : primary - 2;

	for (size_t i = 0; i < sizeof(centers40); i++)
		if (centers40[i] == c)
			return (u8)c;
	return 0;
}

u8 wide_center80 (u8 primary)
{
	for (size_t i = 0; i < sizeof(centers80); i++)
		if (primary + 6 == centers80[i] || primary + 2 == centers80[i] || primary == centers80[i] + 2 ||
		    primary == centers80[i] + 6)
			return centers80[i];
	return 0;
}

bool wide_usable (u8 primary, u8 width, u8 center, wide_flags_fn fn, void *ctx)
{
	unsigned int n = width / 20, first;
	bool seen = false;

	if (n != 1 && n != 2 && n != 4)
		return false;
	if (center < 2 * (n - 1))
		return false;
	first = center - 2 * (n - 1);           /* channel numbers are 5 MHz apart, 20 MHz channels 4 apart */
	for (unsigned int i = 0; i < n; i++) {
		u8 ch = (u8)(first + 4 * i);
		u32 f = fn(ctx, ch);

		if (f & WIDE_CH_DISABLED)
			return false;
		if (width == 80 && (f & WIDE_CH_NO_80MHZ))
			return false;
		seen = seen || ch == primary;
	}
	if (!seen)
		return false;
	if (width == 40 && (fn(ctx, primary) & (center > primary ? WIDE_CH_NO_HT40PLUS : WIDE_CH_NO_HT40MINUS)))
		return false;
	return true;
}

static void narrow (struct wide_chan *o, u8 why)
{
	if (!o->why)
		o->why = why;
}

void wide_choose (const struct wide_bss *w, u8 primary, u32 max_mhz, bool vht_ok, wide_flags_fn fn, void *ctx,
	struct wide_chan *o)
{
	u8 sec, c40 = 0, c80, chw, s0, s1;
	bool match;

	memset(o, 0, sizeof(*o));
	o->mode = WIDE_MODE_HT;
	o->width = 20;
	o->center = primary;
	o->bss_width = 20;
	if (!w->ht_cap || !w->ht_oper) {
		o->mode = WIDE_MODE_LEGACY;
		return;
	}
	/* mac80211 disables HT for a primary channel mismatch; we keep an HT20 connection on our primary */
	if (w->ht_primary != primary) {
		narrow(o, WIDE_WHY_PRIMARY);
		return;
	}

	/* HT: the secondary channel offset (ieee80211_chandef_ht_oper) */
	sec = w->ht_param & WIDE_HT_SEC_MASK;
	if (sec == WIDE_HT_SEC_ABOVE || sec == WIDE_HT_SEC_BELOW) {
		o->bss_width = 40;
		c40 = wide_center40(primary, sec == WIDE_HT_SEC_ABOVE);
		if (!c40)
			narrow(o, WIDE_WHY_PAIR);
		else if (max_mhz < 40)
			narrow(o, WIDE_WHY_SETTING);
		else if (!wide_usable(primary, 40, c40, fn, ctx))
			narrow(o, WIDE_WHY_FLAGS);
		else {
			o->width = 40;
			o->center = c40;
		}
	}

	/* VHT (ieee80211_chandef_vht_oper): 80 MHz, or the 80 MHz of a 160/80+80 MHz BSS that holds the primary */
	if (!w->vht_cap || !w->vht_oper)
		return;
	if (!vht_ok) {
		narrow(o, WIDE_WHY_NO_VHT);
		return;
	}
	if (get16(w->vht_cap_ie + 4) == 0xffff) {
		narrow(o, WIDE_WHY_VHT_MCS);     /* vht.c: a VHT station must support MCS 0-7 on one stream */
		return;
	}
	o->mode = WIDE_MODE_VHT;
	chw = w->vht_oper_ie[0];
	s0 = w->vht_oper_ie[1];
	s1 = w->vht_oper_ie[2];
	if (chw == 0) {
		/* VHT20/VHT40: the HT width; narrower than the BSS: HT (ieee80211_chandef_downgrade 40 -> 20) */
		if (o->width < o->bss_width)
			o->mode = WIDE_MODE_HT;
		return;
	}
	c80 = wide_center80(primary);
	switch (chw) {
	case 1:         /* 80 MHz; CCFS1 8 away: 160 MHz, else not zero: 80+80 MHz (both with CCFS0 = our 80 MHz) */
		match = c80 && c80 == s0;
		o->bss_width = s1 ? 160 : 80;
		break;
	case 2:         /* 160 MHz, deprecated encoding: CCFS0 is its center */
		match = c80 && (c80 == s0 + 8 || s0 == c80 + 8 || c80 == s0);
		o->bss_width = 160;
		break;
	case 3:         /* 80+80 MHz, deprecated encoding */
		match = c80 && (c80 == s0 || c80 == s1);
		o->bss_width = 160;
		break;
	default:
		match = false;
		break;
	}
	/* the VHT channel must hold the HT one (mlme.c: "AP VHT information doesn't match HT, disabling VHT") */
	if (match && o->width == 40 && (c40 + 4 != c80 && c80 + 4 != c40))
		match = false;
	if (!match) {
		o->mode = WIDE_MODE_HT;
		narrow(o, WIDE_WHY_VHT_OPER);
		return;
	}
	if (max_mhz < 80)
		narrow(o, WIDE_WHY_SETTING);
	else if (!wide_usable(primary, 80, c80, fn, ctx))
		narrow(o, WIDE_WHY_FLAGS);
	else {
		o->width = 80;
		o->center = c80;
		o->why = WIDE_WHY_NONE;         /* as wide as we go (an HT pair problem no longer matters) */
		return;
	}
	/* below the 80 MHz of a VHT80/160 BSS: HT, as ieee80211_chandef_downgrade() does from 80 MHz. Our VHT
	   Capabilities would say we receive 80 MHz (a VHT station does), and we send no Operating Mode Notification. */
	o->mode = WIDE_MODE_HT;
}

u16 wide_ht_cap_ours (u16 own, u8 width)
{
	u16 cap = own;

	cap &= (u16)~(WIDE_HT_DSSSCCK40 | WIDE_HT_MAX_AMSDU | WIDE_HT_SM_PS);
	if (width < 40)
		cap &= (u16)~(WIDE_HT_SUP_WIDTH_20_40 | WIDE_HT_SGI_40);
	return (u16)(cap | WIDE_HT_SM_PS_DISABLED);
}

u32 wide_vht_cap_ours (u32 own, const u8 *ap_vht_cap)
{
	u32 ap = get32(ap_vht_cap), cap = own;

	cap &= ~(WIDE_VHT_SHORT_GI_160 | WIDE_VHT_SUPP_WIDTH_MASK | WIDE_VHT_EXT_NSS_BW_MASK);
	if (!(ap & WIDE_VHT_SU_BEAMFORMER))
		cap &= ~(WIDE_VHT_SU_BEAMFORMEE | WIDE_VHT_MU_BEAMFORMEE);
	cap &= ~(WIDE_VHT_MU_BEAMFORMEE | WIDE_VHT_HTC_VHT | WIDE_VHT_MAX_MPDU_MASK);
	if ((ap & WIDE_VHT_BEAMFORMEE_STS_MASK) < (cap & WIDE_VHT_BEAMFORMEE_STS_MASK))
		cap = (cap & ~WIDE_VHT_BEAMFORMEE_STS_MASK) | (ap & WIDE_VHT_BEAMFORMEE_STS_MASK);
	return cap;
}

void wide_vht_sta (u32 ours, u16 own_rx, u16 own_tx, const u8 *ap_vht_cap, struct wide_vht *o)
{
	u32 ci = get32(ap_vht_cap);
	u16 peer_rx = get16(ap_vht_cap + 4), peer_tx = get16(ap_vht_cap + 8);

	memset(o, 0, sizeof(*o));
	/* some as they are */
	o->cap = ci & (WIDE_VHT_RXLDPC | WIDE_VHT_TXOP_PS | WIDE_VHT_HTC_VHT | WIDE_VHT_MAX_AMPDU_EXP_MASK |
		       WIDE_VHT_LINK_ADAPT_MASK | WIDE_VHT_RX_ANT_PATTERN | WIDE_VHT_TX_ANT_PATTERN);
	o->cap |= (ci & WIDE_VHT_MAX_MPDU_MASK) < (ours & WIDE_VHT_MAX_MPDU_MASK) ? (ci & WIDE_VHT_MAX_MPDU_MASK) :
		  (ours & WIDE_VHT_MAX_MPDU_MASK);
	/* some by our own (we advertise no 160 MHz, so none of those) */
	if ((ours & WIDE_VHT_SUPP_WIDTH_MASK) == WIDE_VHT_SUPP_WIDTH_160)
		o->cap |= ci & WIDE_VHT_SUPP_WIDTH_160;
	else if ((ours & WIDE_VHT_SUPP_WIDTH_MASK) == WIDE_VHT_SUPP_WIDTH_160_80P80)
		o->cap |= ci & WIDE_VHT_SUPP_WIDTH_MASK;
	o->cap |= ci & ours & (WIDE_VHT_SHORT_GI_80 | WIDE_VHT_SHORT_GI_160);
	if (ours & WIDE_VHT_SU_BEAMFORMEE)
		o->cap |= ci & (WIDE_VHT_SU_BEAMFORMER | WIDE_VHT_SOUNDING_DIM_MASK);
	if (ours & WIDE_VHT_SU_BEAMFORMER)
		o->cap |= ci & (WIDE_VHT_SU_BEAMFORMEE | WIDE_VHT_BEAMFORMEE_STS_MASK);
	if (ours & WIDE_VHT_MU_BEAMFORMER)
		o->cap |= ci & WIDE_VHT_MU_BEAMFORMEE;
	if (ours & WIDE_VHT_MU_BEAMFORMEE)
		o->cap |= ci & WIDE_VHT_MU_BEAMFORMER;
	if (ours & WIDE_VHT_TXSTBC)
		o->cap |= ci & WIDE_VHT_RXSTBC_MASK;
	if (ours & WIDE_VHT_RXSTBC_MASK)
		o->cap |= ci & WIDE_VHT_TXSTBC;
	o->rx_highest = get16(ap_vht_cap + 6);
	o->tx_highest = get16(ap_vht_cap + 10) & (u16)~WIDE_VHT_EXT_NSS_BW_CAPABLE;

	/* the MCS sets: what it receives limited by what we send, and the other way round */
	for (int i = 0; i < 8; i++) {
		u16 orx = (own_rx >> (2 * i)) & 3, otx = (own_tx >> (2 * i)) & 3;
		u16 prx = (peer_rx >> (2 * i)) & 3, ptx = (peer_tx >> (2 * i)) & 3;

		if (ptx != WIDE_VHT_MCS_NONE && (orx == WIDE_VHT_MCS_NONE || orx < ptx))
			ptx = orx;
		if (prx != WIDE_VHT_MCS_NONE && (otx == WIDE_VHT_MCS_NONE || otx < prx))
			prx = otx;
		o->rx_mcs_map |= (u16)(prx << (2 * i));
		o->tx_mcs_map |= (u16)(ptx << (2 * i));
	}
	o->ok = o->rx_mcs_map != 0xffff;
}

u8 wide_vht_nss (u16 map)
{
	for (int i = 7; i >= 0; i--)
		if (((map >> (2 * i)) & 3) != WIDE_VHT_MCS_NONE)
			return (u8)(i + 1);
	return 0;
}

u16 wide_vht_amsdu_len (u32 cap)
{
	switch (cap & WIDE_VHT_MAX_MPDU_MASK) {
	case 2:
		return 11454;
	case 1:
		return 7991;
	default:
		return 3895;
	}
}

bool wide_opmode (u8 opmode, u8 *bw, u8 *nss)
{
	u8 b = opmode & 0x03, n = (u8)(((opmode >> 4) & 7) + 1);

	if (opmode & 0x80)
		return false;                   /* RX NSS type 1: about beamforming only (vht.c) */
	if ((opmode & 0x04) && b == 2)
		b = 3;                          /* 160/80+80 MHz: only with 80 MHz in the width field (vht.c) */
	if (b < *bw)
		*bw = b;
	if (n < *nss)
		*nss = n;
	return true;
}

size_t wide_put_vht_cap (u8 *out, u32 cap, u16 rx_map, u16 rx_highest, u16 tx_map, u16 tx_highest)
{
	out[0] = WIDE_EID_VHT_CAP;
	out[1] = WIDE_VHT_CAP_LEN;
	put32(out + 2, cap);
	put16(out + 6, rx_map);
	put16(out + 8, rx_highest);
	put16(out + 10, tx_map);
	put16(out + 12, tx_highest);
	return 2 + WIDE_VHT_CAP_LEN;
}

/* ---- HE ---- */
size_t wide_he_cap_size (const u8 *d, size_t len)
{
	size_t n = WIDE_HE_MAC_LEN + WIDE_HE_PHY_LEN + 4;
	const u8 *phy = d + WIDE_HE_MAC_LEN;

	if (len < n)
		return 0;
	if (phy[0] & WIDE_HE_PHY0_160)
		n += 4;
	if (phy[0] & WIDE_HE_PHY0_80P80)
		n += 4;
	if (len < n)
		return 0;
	if (phy[6] & WIDE_HE_PHY6_PPE_PRESENT) {
		unsigned int rus = 0, bits;
		u8 hdr;

		/* ieee80211_he_ppe_size(): 3 bits NSTS - 1, 4 bits RU index bitmask, then 6 bits per RU and stream */
		if (len < n + 1)
			return 0;
		hdr = d[n];
		for (unsigned int i = 3; i < 7; i++)
			rus += (hdr >> i) & 1;
		bits = 7 + rus * ((hdr & 7u) + 1) * 6;
		n += (bits + 7) / 8;
		if (len < n)
			return 0;
	}
	return n;
}

/* every stream the basic set names: supported in map at that MCS range or better */
static bool he_map_covers (u16 map, u16 basic)
{
	for (int i = 0; i < 8; i++) {
		u16 need = (basic >> (2 * i)) & 3, have = (map >> (2 * i)) & 3;

		if (need == WIDE_VHT_MCS_NONE)
			continue;
		if (have == WIDE_VHT_MCS_NONE || have < need)
			return false;
	}
	return true;
}

u8 wide_he_check (const struct wide_bss *w, u16 own_rx, u16 own_tx)
{
	const u8 *mcs = w->he_cap_ie + WIDE_HE_MAC_LEN + WIDE_HE_PHY_LEN;
	u16 basic;

	if (!w->he_cap_len || !w->he_oper)
		return WIDE_WHY_HE_ELEM;
	basic = get16(w->he_oper_ie + 4);
	if (!basic)
		return WIDE_WHY_NONE;           /* seen from some APs: no requirement (mac80211) */
	if (!he_map_covers(get16(mcs), basic) || !he_map_covers(get16(mcs + 2), basic))
		return WIDE_WHY_HE_MCS;         /* the AP is not consistent with itself */
	if (!he_map_covers(own_rx, basic) || !he_map_covers(own_tx, basic))
		return WIDE_WHY_HE_MCS;
	return WIDE_WHY_NONE;
}

size_t wide_put_he_cap (u8 *out, const u8 *own_mac, const u8 *own_phy, u16 rx_mcs_80, u16 tx_mcs_80,
	const u8 *ap_he_cap)
{
	u8 *phy = out + 3 + WIDE_HE_MAC_LEN;

	out[0] = WIDE_EID_EXT;
	out[1] = 1 + WIDE_HE_MAC_LEN + WIDE_HE_PHY_LEN + 4;
	out[2] = WIDE_EXT_HE_CAP;
	memcpy(out + 3, own_mac, WIDE_HE_MAC_LEN);
	memcpy(phy, own_phy, WIDE_HE_PHY_LEN);
	phy[0] &= (u8)~(WIDE_HE_PHY0_160 | WIDE_HE_PHY0_80P80);
	phy[5] &= (u8)~(WIDE_HE_PHY5_NG16_SU | WIDE_HE_PHY5_NG16_MU);
	phy[6] &= (u8)~WIDE_HE_PHY6_PPE_PRESENT;
	if (ap_he_cap && !(ap_he_cap[WIDE_HE_MAC_LEN + 4] & WIDE_HE_PHY4_MU_BEAMFORMER))
		phy[2] &= (u8)~(WIDE_HE_PHY2_UL_MU_FULL | WIDE_HE_PHY2_UL_MU_PARTIAL);
	put16(phy + WIDE_HE_PHY_LEN, rx_mcs_80);
	put16(phy + WIDE_HE_PHY_LEN + 2, tx_mcs_80);
	return 3 + WIDE_HE_MAC_LEN + WIDE_HE_PHY_LEN + 4;
}

void wide_he_sta (u16 own_rx, u16 own_tx, const u8 *ap, size_t len, struct wide_he *o)
{
	size_t n = wide_he_cap_size(ap, len), mcs = WIDE_HE_MAC_LEN + WIDE_HE_PHY_LEN, ppe;
	u16 peer_rx, peer_tx;

	memset(o, 0, sizeof(*o));
	o->rx_mcs_80 = o->tx_mcs_80 = 0xffff;
	if (!n)
		return;
	memcpy(o->mac, ap, WIDE_HE_MAC_LEN);
	memcpy(o->phy, ap + WIDE_HE_MAC_LEN, WIDE_HE_PHY_LEN);
	peer_rx = get16(ap + mcs);
	peer_tx = get16(ap + mcs + 2);
	/* ieee80211_he_mcs_intersection(): what it receives limited by what we send, and the other way round */
	o->rx_mcs_80 = o->tx_mcs_80 = 0;
	for (int i = 0; i < 8; i++) {
		u16 orx = (own_rx >> (2 * i)) & 3, otx = (own_tx >> (2 * i)) & 3;
		u16 prx = (peer_rx >> (2 * i)) & 3, ptx = (peer_tx >> (2 * i)) & 3;

		if (ptx != WIDE_VHT_MCS_NONE && (orx == WIDE_VHT_MCS_NONE || orx < ptx))
			ptx = orx;
		if (prx != WIDE_VHT_MCS_NONE && (otx == WIDE_VHT_MCS_NONE || otx < prx))
			prx = otx;
		o->rx_mcs_80 |= (u16)(prx << (2 * i));
		o->tx_mcs_80 |= (u16)(ptx << (2 * i));
	}
	/* the PPE thresholds follow the MCS sets */
	ppe = mcs + 4 + ((o->phy[0] & WIDE_HE_PHY0_160) ? 4 : 0) + ((o->phy[0] & WIDE_HE_PHY0_80P80) ? 4 : 0);
	if ((o->phy[6] & WIDE_HE_PHY6_PPE_PRESENT) && n > ppe && n - ppe <= WIDE_HE_PPE_MAX) {
		o->ppe_len = (u8)(n - ppe);
		memcpy(o->ppe, ap + ppe, n - ppe);
	}
	/* we have no 160/80+80 MHz: the station is not told it has them */
	o->phy[0] &= (u8)~(WIDE_HE_PHY0_160 | WIDE_HE_PHY0_80P80);
	o->ok = (o->rx_mcs_80 & 3) != WIDE_VHT_MCS_NONE && (o->tx_mcs_80 & 3) != WIDE_VHT_MCS_NONE;
}

void wide_he_oper (const u8 *d, struct wide_he_op *o)
{
	memset(o, 0, sizeof(*o));
	o->params = get32(d);
	o->color = (u8)((o->params & WIDE_HE_OP_COLOR_MASK) >> WIDE_HE_OP_COLOR_SHIFT);
	o->color_enabled = !(o->params & WIDE_HE_OP_COLOR_DISABLED);
	o->pe_dur = (u8)(o->params & WIDE_HE_OP_PE_DUR_MASK);
	o->rts_thr = (u16)((o->params & WIDE_HE_OP_RTS_THR_MASK) >> WIDE_HE_OP_RTS_THR_SHIFT);
	o->basic_mcs = get16(d + 4);
}

const char *wide_why_str (u8 why)
{
	switch (why) {
	case WIDE_WHY_SETTING:
		return "Parameters\\Bandwidth";
	case WIDE_WHY_PRIMARY:
		return "HT Operation names another primary channel";
	case WIDE_WHY_PAIR:
		return "no 40 MHz channel pair that way";
	case WIDE_WHY_VHT_OPER:
		return "VHT Operation does not match";
	case WIDE_WHY_FLAGS:
		return "regulatory (channel flags)";
	case WIDE_WHY_NO_VHT:
		return "VHT not allowed (OS or band)";
	case WIDE_WHY_SHARED:
		return "the GO's channel context";
	case WIDE_WHY_VHT_MCS:
		return "VHT MCS map empty";
	case WIDE_WHY_HE_SETTING:
		return "Parameters\\He";
	case WIDE_WHY_HE_OS:
		return "HE not allowed (OS or band)";
	case WIDE_WHY_HE_ELEM:
		return "HE Capabilities or HE Operation missing or malformed";
	case WIDE_WHY_HE_MCS:
		return "basic HE-MCS set not supported";
	case WIDE_WHY_HE_WMM:
		return "no WMM";
	case WIDE_WHY_HE_MODE:
		return "not a VHT connection at the BSS's width";
	default:
		return "";
	}
}

const char *wide_mode_str (u8 mode)
{
	return mode == WIDE_MODE_HE ? "HE" : mode == WIDE_MODE_VHT ? "VHT" : mode == WIDE_MODE_HT ? "HT" : "legacy";
}
