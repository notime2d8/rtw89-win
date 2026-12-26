// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win host test, stage 6: WPA3-Personal and management frame protection on the simulated chip and air. The test
 * plays the OS (Windows computes SAE and does the 4-way handshake), sim8821cs.c the access points (SIM_SEC_*). Both
 * compute SAE with sae_peer.c, which is checked against the standard's vectors first. The 4-way handshake is
 * shortened: both sides derive the pairwise key from their own PMK, so different PMKs would not talk to each other.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../port/compat/include/rtw/os.h"
#include "../port/compat/include/rtw/glue.h"
#include "host.h"
#include "sae_peer.h"

#define CHECK(c) check(!!(c), __FILE__, __LINE__, #c)
#define DEAUTH  0x00c0
#define DISASS  0x00a0
#define ACTION  0x00d0

static const uint8_t me[6] = { 0x00, 0xe0, 0x4c, 0x88, 0x21, 0xc5 };
static const struct sim_ap
	w3only = { { 2, 0x11, 0x22, 0x33, 0x44, 0x10 }, "W3Only", 6, 1, 0, SIM_SEC_SAE | SIM_SEC_MFPC | SIM_SEC_MFPR, "correct horse" },
	w3h2e = { { 2, 0x11, 0x22, 0x33, 0x44, 0x11 }, "W3H2E", 36, 1, 0, SIM_SEC_SAE | SIM_SEC_MFPC | SIM_SEC_MFPR | SIM_SEC_H2EONLY,
		  "correct horse" },
	trans = { { 2, 0x11, 0x22, 0x33, 0x44, 0x12 }, "Transition", 11, 1, 0, SIM_SEC_PSK | SIM_SEC_SAE | SIM_SEC_MFPC | SIM_SEC_H2E,
		  "battery staple" },
	w2mfp = { { 2, 0x11, 0x22, 0x33, 0x44, 0x13 }, "W2Mfp", 1, 1, 0, SIM_SEC_PSK | SIM_SEC_MFPC, NULL },
	w2 = { { 2, 0x11, 0x22, 0x33, 0x44, 0x14 }, "W2", 1, 1, 0, SIM_SEC_PSK, NULL },
	clog = { { 2, 0x11, 0x22, 0x33, 0x44, 0x15 }, "Clogged", 6, 1, 0, SIM_SEC_SAE | SIM_SEC_MFPC | SIM_SEC_MFPR | SIM_SEC_H2E | SIM_SEC_CLOG,
		 "correct horse" };
static int first;                       /* index of w3only in the simulated air */
#define IDX(ap) (first + (ap)->bssid[5] - 0x10)

/* ---- the OS's side of SAE ---- */
static struct {
	const char *pw;
	int h2e, group20_first, mute;
	struct sae_peer p;
	uint16_t sc;
	uint8_t token[256], rejected[2];
	int token_len, rejected_len;
	int commits, confirms, resends, errors;
	uint32_t error;
	int done;                       /* SAE succeeded */
} os;

static void os_commit (const struct sim_ap *ap, const uint8_t *bssid, uint16_t group)
{
	struct rtw_sae_params q = { 0 };

	memcpy(q.bssid, bssid, 6);
	q.type = os.h2e ? RTW_SAE_REQ_COMMIT_H2E : RTW_SAE_REQ_COMMIT;
	q.akm = 8;
	q.group = group;
	q.scalar = os.p.scalar; q.scalar_len = 32;
	q.element = os.p.element; q.element_len = 64;
	q.token = os.token; q.token_len = (uint16_t)os.token_len;
	q.rejected = os.rejected; q.rejected_len = (uint16_t)os.rejected_len;
	os.commits++;
	CHECK(rtw_linux_sae_set(&q) == 0);
	(void)ap;
}

static void os_confirm (const uint8_t *bssid)
{
	struct rtw_sae_params q = { 0 };
	uint8_t c[32];

	sae_confirm(&os.p, 0, ++os.sc, c);
	memcpy(q.bssid, bssid, 6);
	q.type = RTW_SAE_REQ_CONFIRM;
	q.send_confirm = os.sc;
	q.confirm = c;
	q.confirm_len = 32;
	os.confirms++;
	CHECK(rtw_linux_sae_set(&q) == 0);
}

static void os_verdict (const uint8_t *bssid, int ok)
{
	struct rtw_sae_params q = { 0 };

	memcpy(q.bssid, bssid, 6);
	q.type = ok ? RTW_SAE_REQ_SUCCESS : RTW_SAE_REQ_FAILURE;
	q.sae_status = ok ? 0 : 1;
	os.done = ok;
	CHECK(rtw_linux_sae_set(&q) == 0);
}

static void os_sae (const struct sim_ap *ap)
{
	struct rtw_sae_ind ind;
	uint8_t b[1024], want[32];

	while (rtw_linux_sae_get(&ind, b, sizeof(b)) == 1) {
		uint16_t status = ind.frame_len >= 6 ? (uint16_t)(b[4] | b[5] << 8) : 0;

		switch (ind.type) {
		case RTW_SAE_IND_PARAMS:
			if (os.mute)
				break;
			os.token_len = os.rejected_len = 0;
			os.sc = 0;
			if (os.h2e)
				sae_pwe_h2e(os.p.pwe, me, ind.bssid, ap->ssid, os.pw, NULL);
			else
				sae_pwe_hnp(os.p.pwe, me, ind.bssid, os.pw);
			sae_commit(&os.p, NULL, NULL);
			os_commit(ap, ind.bssid, os.group20_first ? 20 : 19);
			break;
		case RTW_SAE_IND_COMMIT:
			if (status == 76) {             /* the token: after the group, in H2E inside its element */
				int at = os.h2e ? 11 : 8;

				os.token_len = ind.frame_len - at;
				memcpy(os.token, b + at, (size_t)os.token_len);
				os_commit(ap, ind.bssid, 19);
			} else if (status == 77) {
				os.rejected[0] = b[6]; os.rejected[1] = b[7];
				os.rejected_len = os.h2e ? 2 : 0;
				os_commit(ap, ind.bssid, 19);
			} else if (status == (os.h2e ? 126 : 0) && ind.frame_len >= 8 + 96 &&
				   !sae_process(&os.p, b + 8, b + 40, os.rejected, (size_t)os.rejected_len)) {
				os_confirm(ind.bssid);
			} else {
				os_verdict(ind.bssid, 0);
			}
			break;
		case RTW_SAE_IND_CONFIRM:
			sae_confirm(&os.p, 1, (uint16_t)(b[6] | b[7] << 8), want);
			os_verdict(ind.bssid, ind.frame_len == 40 && !memcmp(want, b + 8, 32));
			break;
		case RTW_SAE_IND_RESEND:
			os.resends++;
			os_confirm(ind.bssid);
			break;
		default:
			os.errors++;
			os.error = ind.status;
		}
	}
}

#define AUTHS_SAE       RTW_AUTH_BIT(RTW_AUTH_SAE)
#define AUTHS_PSK       RTW_AUTH_BIT(RTW_AUTH_RSN_PSK)
/* a connect task: 1 connected, 0 failed */
static int os_connect (const struct sim_ap *ap, uint8_t auths, const char *pw, int h2e, const uint8_t *pmkid, struct rtw_conn_info *ci)
{
	struct rtw_connect_req req;
	uint32_t ev;
	int saved20 = os.group20_first, mute = os.mute;

	memset(&os, 0, sizeof(os));
	os.pw = pw;
	os.h2e = h2e;
	os.group20_first = saved20;
	os.mute = mute;
	wait_event(~0u, 0);
	if (make_connect(&req, ap, (auths & AUTHS_SAE) ? RTW_AUTH_SAE : RTW_AUTH_RSN_PSK)) {
		CHECK(!"the AP is not in the BSS list");
		return 0;
	}
	req.auths = auths;
	req.flags = RTW_CONN_F_MFP;
	if (pmkid) {
		req.cands[0].has_pmkid = 1;
		memcpy(req.cands[0].pmkid, pmkid, 16);
	}
	CHECK(rtw_linux_connect(&req, on_event, NULL) == 0);
	for (;;) {
		ev = wait_event(RTW_CONN_EV_SAE | RTW_CONN_EV_CONNECTED | RTW_CONN_EV_FAILED, 15000);
		if (ev & RTW_CONN_EV_SAE)
			os_sae(ap);
		if (ev & (RTW_CONN_EV_CONNECTED | RTW_CONN_EV_FAILED) || !ev)
			break;
	}
	memset(ci, 0, sizeof(*ci));
	rtw_linux_conn_get(ci, NULL, 0);
	if (!ev)
		printf("  no connection event in 15 s\n");
	else if (ev & RTW_CONN_EV_FAILED)
		printf("  connection failed: status %d, 802.11 status %u\n", ci->status, ci->status_code);
	return (ev & RTW_CONN_EV_CONNECTED) != 0;
}

/* the 4-way handshake: message 1 in, message 2 out in clear, the keys on both sides */
static void handshake (const struct sim_ap *ap, const uint8_t *pmk, const uint8_t *ap_pmk)
{
	uint8_t buf[2048], eapol[99] = { 0x02, 0x03, 0x00, 95, 2 }, tk[16], ap_tk[16], igtk[16];
	struct rtw_key k = { 0 };
	uint32_t info, n;

	n = rx_frame(buf, sizeof(buf), &info, 3000);
	CHECK(n > 32 && buf[30] == 0x88 && buf[31] == 0x8e);
	CHECK(send_data(ap->bssid, ap->bssid, 0x888e, eapol, sizeof(eapol), RTW_TX_EAPOL) == 0);
	usleep(100000);
	tst_ptk(pmk, tk);
	tst_ptk(ap_pmk, ap_tk);
	memset(igtk, 0x44, 16);
	k.type = RTW_KEY_PAIRWISE;
	k.cipher = RTW_CIPHER_CCMP;
	k.len = 16;
	memcpy(k.key, tk, 16);
	CHECK(rtw_linux_add_key(&k) == 0);
	k.type = RTW_KEY_GROUP;
	k.index = 1;
	memset(k.key, 0x22, 16);
	CHECK(rtw_linux_add_key(&k) == 0);
	if (sec.mfp) {
		k.type = RTW_KEY_IGTK;
		k.index = 4;
		k.cipher = RTW_CIPHER_BIP;
		memcpy(k.key, igtk, 16);
		CHECK(rtw_linux_add_key(&k) == 0);
	}
	sim_sec_keys(ap_tk, igtk);
	while (rx_frame(buf, sizeof(buf), &info, 20))
		;
}

static void leave (void)
{
	rtw_linux_disconnect(3, 1);
	usleep(50000);
	sim_sec_keys(NULL, NULL);
}

static struct rtw_link_stats st0, st;
static void snap (void) { rtw_linux_link_stats(&st0); }
static void now (void) { usleep(150000); rtw_linux_link_stats(&st); }
#define D(f) (st.f - st0.f)
#define UP() (wait_event(RTW_CONN_EV_LOST, 1) == 0 && st.state == st0.state)

static int dhcp (const struct sim_ap *ap)
{
	static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	uint8_t ip[28 + 240] = { 0x45, 0, 0x01, 0x0c, 0, 0, 0, 0, 64, 17 }, buf[2048];
	uint32_t info;

	memset(ip + 16, 0xff, 4);
	ip[21] = 68; ip[23] = 67; ip[25] = 8 + 240;
	ip[28] = 1;
	return send_data(ap->bssid, bcast, 0x0800, ip, sizeof(ip), 0) == 0 && rx_frame(buf, sizeof(buf), &info, 3000) == 300;
}

/* attacks on a live connection with management frame protection; the last one, the AP's own, ends it */
static void pmf_attacks (const struct sim_ap *ap)
{
	static const uint8_t r1[2] = { 1, 0 }, r7[2] = { 7, 0 };
	uint8_t q[4] = { 8, 0, 0x12, 0x34 }, addba_bad[4] = { 8, 1, 0, 0 };
	int ai = IDX(ap);

	printf("  PMF: forged and genuine disconnections, SA Query\n");
	sec.saq_answer = 1;
	snap();
	sim_ap_mgmt(ai, DEAUTH, r1, 2, SIM_M_CLEAR);
	sim_ap_mgmt(ai, DISASS, r1, 2, SIM_M_CLEAR);
	sim_ap_mgmt(ai, DEAUTH, r1, 2, SIM_M_CLEAR | SIM_M_HWFLAG);
	now();
	CHECK(UP() && D(mgmt_dropped_unprot) == 3 && D(sa_query_started) == 0);

	/* "I do not know you": ask the AP; it answers, so the frame was forged */
	snap();
	sim_ap_mgmt(ai, DEAUTH, r7, 2, SIM_M_CLEAR);
	usleep(1300000);
	now();
	CHECK(UP() && D(sa_query_started) == 1 && D(sa_query_timeouts) == 0 && sec.saq_req >= 1);
	/* the same again at once: no second query (rate limit) */
	sim_ap_mgmt(ai, DEAUTH, r7, 2, SIM_M_CLEAR);
	now();
	CHECK(UP() && D(sa_query_started) == 1);

	/* wrong MIC, with and without the hardware's "decrypted" flag; clear text posing as decrypted by the hardware */
	snap();
	sim_ap_mgmt(ai, DEAUTH, r1, 2, SIM_M_BAD);
	sim_ap_mgmt(ai, DEAUTH, r1, 2, SIM_M_BAD | SIM_M_HWFLAG);
	now();
	CHECK(UP() && D(mgmt_dropped_mic) == 2 && D(mgmt_protected_rx) == 0);

	/* the AP's SA Query, as cipher text, with the flag set, and really decrypted by the hardware */
	for (int i = 0; i < 3; i++) {
		static const int how[3] = { SIM_M_PROT, SIM_M_PROT | SIM_M_HWFLAG, SIM_M_HWCLEAR | SIM_M_HWFLAG };
		unsigned r = sec.saq_resp;

		q[2] = (uint8_t)(0x20 + i);
		snap();
		sim_ap_mgmt(ai, ACTION, q, 4, how[i]);
		now();
		CHECK(UP() && D(sa_query_answered) == 1 && sec.saq_resp == r + 1 && sec.saq_id[0] == q[2] && sec.saq_id[1] == 0x34);
	}
	snap();
	sim_ap_mgmt(ai, ACTION, q, 4, SIM_M_REPLAY);
	sim_ap_mgmt(ai, DEAUTH, r1, 2, SIM_M_REPLAY);
	sim_ap_mgmt(ai, ACTION, q, 4, SIM_M_CLEAR);
	sim_ap_mgmt(ai, ACTION, addba_bad, 4, SIM_M_CLEAR);
	now();
	CHECK(UP() && D(mgmt_dropped_replay) == 2 && D(mgmt_dropped_unprot) == 2 && D(sa_query_answered) == 0);

	/* group addressed: no MMIE, a wrong one, the flag set */
	snap();
	sim_ap_mgmt(ai, DEAUTH, r1, 2, SIM_M_CLEAR | SIM_M_BCAST);
	sim_ap_mgmt(ai, DEAUTH, r1, 2, SIM_M_BAD | SIM_M_BCAST);
	sim_ap_mgmt(ai, DEAUTH, r1, 2, SIM_M_BAD | SIM_M_BCAST | SIM_M_HWFLAG);
	now();
	CHECK(UP() && D(mgmt_dropped_unprot) == 1 && D(mgmt_dropped_mic) == 2);
	CHECK(dhcp(ap));
	CHECK(sec.clear_robust == 0 && sec.bad_mgmt == 0);
}

static void lost_by (const struct sim_ap *ap, uint16_t fc, int how, int status)
{
	static const uint8_t r1[2] = { 3, 0 };
	struct rtw_conn_info ci;

	sim_ap_mgmt(IDX(ap), fc, r1, 2, how);
	CHECK(wait_event(RTW_CONN_EV_LOST, 3000) == RTW_CONN_EV_LOST);
	CHECK(rtw_linux_conn_get(&ci, NULL, 0) == 0 && ci.status == status && ci.status_code == 3);
	sim_sec_keys(NULL, NULL);
}

void wpa3_stages (void)
{
	static const uint8_t psk[32] = { 0x77, 1, 2, 3 }, r7[2] = { 7, 0 };
	struct rtw_scan_param sp = { 0 };
	struct rtw_scan_result res;
	struct rtw_conn_info ci;
	uint8_t pmk[32], pmkid[16];
	unsigned c0, o0;
	uint64_t t0;

	printf("stage 6: WPA3-Personal and management frame protection\n");
	CHECK(sae_vectors() == 0);              /* IEEE 802.11-2020 J.10: HnP commit, KCK, PMK, PMKID; H2E PWE */
	CHECK(rtw_linux_set_pmf(RTW_PMF_SAE) == RTW_PMF_SAE);   /* with the CCMP (J.6.4) and BIP frame self-tests */
	first = 3;                              /* after test_rtw88win.c's three */
	sim_add_ap(&w3only); sim_add_ap(&w3h2e); sim_add_ap(&trans); sim_add_ap(&w2mfp); sim_add_ap(&w2); sim_add_ap(&clog);
	sp.timeout_ms = 20000;
	CHECK(rtw_linux_scan(&sp, &res) == 0 && res.bss_count >= 9);

	printf("  WPA3-only, hunting and pecking\n");
	CHECK(os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, NULL, &ci));
	CHECK(ci.auth == RTW_AUTH_SAE && ci.mfp && ci.mgmt_group == RTW_CIPHER_BIP && ci.channel == 6);
	CHECK(os.done && sec.assoc_ok == 1 && sec.akm == 8 && (sec.rsn_caps & 0xc0) == 0xc0 && sec.open_auth == 0);
	CHECK(!memcmp(os.p.pmk, sec.pmk, 32) && !memcmp(os.p.pmkid, sec.pmkid, 16));
	handshake(&w3only, os.p.pmk, sec.pmk);
	CHECK(dhcp(&w3only));
	pmf_attacks(&w3only);
	lost_by(&w3only, DEAUTH, SIM_M_PROT, RTW_LOST_PEER_DEAUTH);
	memcpy(pmk, os.p.pmk, 32);
	memcpy(pmkid, os.p.pmkid, 16);

	printf("  reconnect with the cached PMK; the AP's group-addressed deauthentication\n");
	c0 = sec.commits;
	CHECK(os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, pmkid, &ci));
	CHECK(sec.commits == c0 && sec.open_auth == 1 && sec.pmksa_ok == 1 && os.commits == 0 && ci.auth == RTW_AUTH_SAE && ci.mfp);
	handshake(&w3only, pmk, sec.pmk);
	CHECK(dhcp(&w3only));
	lost_by(&w3only, DISASS, SIM_M_PROT | SIM_M_BCAST, RTW_LOST_PEER_DISASSOC);

	printf("  the AP forgot the PMK: full SAE with the same AP; then it really lost us (SA Query unanswered)\n");
	sec.has_pmksa = 0;
	CHECK(os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, pmkid, &ci));
	CHECK(sec.pmksa_refused == 1 && sec.commits == c0 + 1 && os.done && !memcmp(os.p.pmk, sec.pmk, 32));
	CHECK(memcmp(os.p.pmk, pmk, 32));
	handshake(&w3only, os.p.pmk, sec.pmk);
	sec.saq_answer = 0;
	usleep(9000000);                        /* one SA Query in 10 s */
	snap();
	c0 = sec.saq_req;
	t0 = rtwk_time_ns();
	sim_ap_mgmt(IDX(&w3only), DEAUTH, r7, 2, SIM_M_CLEAR);
	CHECK(wait_event(RTW_CONN_EV_LOST, 5000) == RTW_CONN_EV_LOST);
	printf("    lost after %u ms, %u SA Query requests\n", (unsigned)((rtwk_time_ns() - t0) / 1000000), sec.saq_req - c0);
	CHECK(sec.saq_req - c0 >= 3);
	now();
	CHECK(D(sa_query_timeouts) == 1);
	sim_sec_keys(NULL, NULL);

	printf("  WPA3-only, hash-to-element only, 5 GHz; the OS's first group refused\n");
	os.group20_first = 1;
	CHECK(os_connect(&w3h2e, AUTHS_SAE, w3h2e.pw, 1, NULL, &ci));
	os.group20_first = 0;
	CHECK(sec.groups_refused == 1 && sec.rejected_ok == 1 && sec.h2e_commits == 2 && sec.bad_rsnxe == 0 && ci.channel == 36);
	CHECK(!memcmp(os.p.pmk, sec.pmk, 32));
	handshake(&w3h2e, os.p.pmk, sec.pmk);
	CHECK(dhcp(&w3h2e));
	c0 = sec.prot_deauth;
	leave();
	CHECK(sec.prot_deauth == c0 + 1);       /* our deauthentication goes out protected */

	printf("  anti-clogging: plain token, then the token container (H2E)\n");
	CHECK(os_connect(&clog, AUTHS_SAE, clog.pw, 0, NULL, &ci) && sec.tokens_asked == 1 && sec.tokens_ok == 1);
	leave();
	CHECK(os_connect(&clog, AUTHS_SAE, clog.pw, 1, NULL, &ci) && sec.tokens_asked == 2 && sec.tokens_ok == 2);
	CHECK(sec.bad_rsnxe == 0);
	leave();

	printf("  wrong password\n");
	c0 = sec.assoc_ok;
	CHECK(!os_connect(&w3only, AUTHS_SAE, "wrong", 0, NULL, &ci));
	CHECK(ci.status == RTW_ASSOC_AUTH_REFUSED && ci.status_code == 15 && sec.confirm_bad == 1 && sec.assoc_ok == c0);
	CHECK(!os_connect(&w3h2e, AUTHS_SAE, "wrong", 1, NULL, &ci) && ci.status == RTW_ASSOC_AUTH_REFUSED && sec.assoc_ok == c0);

	printf("  lost frames: the AP's commit, its confirm; its confirm before ours; association comeback\n");
	sec.drop_commits = 1;
	CHECK(os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, NULL, &ci) && sec.drop_commits == 0);
	leave();
	sec.drop_confirms = 1;
	CHECK(os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, NULL, &ci) && os.resends == 1 && os.sc == 2);
	leave();
	sec.early_confirm = 1;
	sec.comeback = 1;
	CHECK(os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, NULL, &ci) && sec.comeback == 0);
	sec.early_confirm = 0;
	leave();

	printf("  the OS does not answer\n");
	os.mute = 1;
	CHECK(!os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, NULL, &ci));
	os.mute = 0;
	wait_event(~0u, 200);
	CHECK(ci.status == RTW_ASSOC_FAILURE);
	CHECK(os.errors == 1 && os.error == 51);

	printf("  transition network: WPA3 when the OS allows it (HnP and H2E), else WPA2 with MFP\n");
	CHECK(os_connect(&trans, AUTHS_SAE | AUTHS_PSK, trans.pw, 1, NULL, &ci));
	CHECK(ci.auth == RTW_AUTH_SAE && ci.mfp && sec.akm == 8 && sec.bad_rsnxe == 0);
	handshake(&trans, os.p.pmk, sec.pmk);
	CHECK(dhcp(&trans));
	leave();
	CHECK(os_connect(&trans, AUTHS_SAE | AUTHS_PSK, trans.pw, 0, NULL, &ci) && ci.auth == RTW_AUTH_SAE);
	leave();
	c0 = sec.commits;
	CHECK(os_connect(&trans, AUTHS_PSK, NULL, 0, NULL, &ci));
	CHECK(ci.auth == RTW_AUTH_RSN_PSK && ci.mfp && sec.akm == 2 && (sec.rsn_caps & 0xc0) == 0x80 && sec.commits == c0);
	handshake(&trans, psk, psk);
	CHECK(dhcp(&trans));
	leave();

	printf("  WPA2 networks, the OS allowing both: with MFP where the AP has it, as before where not\n");
	CHECK(os_connect(&w2mfp, AUTHS_SAE | AUTHS_PSK, NULL, 0, NULL, &ci));
	CHECK(ci.auth == RTW_AUTH_RSN_PSK && ci.mfp && sec.akm == 2);
	handshake(&w2mfp, psk, psk);
	usleep(9000000);
	pmf_attacks(&w2mfp);
	leave();
	CHECK(os_connect(&w2, AUTHS_SAE | AUTHS_PSK, NULL, 0, NULL, &ci));
	CHECK(ci.auth == RTW_AUTH_RSN_PSK && !ci.mfp && sec.akm == 2 && sec.rsn_caps == 0 && !sec.mfp);
	handshake(&w2, psk, psk);
	CHECK(dhcp(&w2));
	lost_by(&w2, DEAUTH, SIM_M_CLEAR, RTW_LOST_PEER_DEAUTH);        /* nothing protects a plain WPA2 network */

	printf("  refused before anything is sent: WPA3-only with WPA2 asked for, WPA3 without the setting\n");
	o0 = sim.auth_req;
	CHECK(!os_connect(&w3only, AUTHS_PSK, NULL, 0, NULL, &ci));
	CHECK(rtw_linux_set_pmf(RTW_PMF_OFF) == RTW_PMF_OFF);
	CHECK(!os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, NULL, &ci) && sim.auth_req == o0);
	CHECK(os_connect(&trans, AUTHS_SAE | AUTHS_PSK, trans.pw, 0, NULL, &ci));       /* Pmf 0: WPA2 as in 0.2.0.5 */
	CHECK(ci.auth == RTW_AUTH_RSN_PSK && !ci.mfp && sec.rsn_caps == 0);
	leave();

	printf("  25 connections without a TX report from the firmware, then one with\n");
	rtw_linux_set_pmf(RTW_PMF_SAE);
	sim.lose_reports = 1;
	for (int i = 0; i < 25; i++) {
		CHECK(os_connect(&w2, AUTHS_PSK, NULL, 0, NULL, &ci));
		leave();
		if (i % 5 == 4)
			usleep(4000000);                /* rtw88 gives up on the reports after 2.5 s; its timer is late on a busy PC,
			                                   and mac refuses a frame while 16 wait */
	}
	sim.lose_reports = 0;
	CHECK(os_connect(&w3only, AUTHS_SAE, w3only.pw, 0, NULL, &ci));
	leave();

	printf("  %u SAE commits and %u confirms at the APs, %u RF calibrations, %u authentications on an uncalibrated channel\n",
	       sec.commits, sec.confirms, sim.iqk, sim.auth_uncal);
	CHECK(sim.auth_uncal == 0 && sec.bad_mgmt == 0 && sec.clear_robust == 0);
	CHECK(sim.data_off_channel == 0 && sim.bad_addr == 0 && sim.bad_len == 0 && sim.tx_overrun == 0);
}
