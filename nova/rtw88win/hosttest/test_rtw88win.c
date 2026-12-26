// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win host test: the whole Linux side (rtw88 8821C + SDIO, compat, mac layer) against the simulated RTL8821CS
 * (sim8821cs.c), through the same entry points the KMDF driver calls (rtw/glue.h).
 *   stage 1 (scan): probe, start, a software scan over every channel, the BSS table
 * Run: make -C hosttest   (RTW_VERBOSE=1 prints the driver log, RTW_WPA3_ONLY=1 runs stages 1 and 6)
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include "../port/compat/include/rtw/os.h"
#include "../port/compat/include/rtw/glue.h"
#include "host.h"
int table_tests (int *n_checks);
#ifdef RTW_TRANSPORT_TESTS
#include "fake_wdk.h"
void transport_tests (int *n_checks, int *n_failures);
#endif

static int checks, failures, verbose;
static double sim_idle_report;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

void check (int ok, const char *file, int line, const char *what)
{
	checks++;
	if (!ok) {
		failures++;
		printf("  FAIL %s:%d: %s\n", file, line, what);
	}
}

#define LOG_MAX 40000
static char *logl[LOG_MAX];
static int logn;
static pthread_mutex_t loglk = PTHREAD_MUTEX_INITIALIZER;

int host_printf (const char *fmt, ...)
{
	va_list a;
	int n;

	va_start(a, fmt);
	n = vprintf(fmt, a);
	va_end(a);
	return n;
}

void host_fail (const char *why) { fprintf(stderr, "HOST FAIL: %s\n", why); abort(); }
uint64_t host_speedup (void) { return 1; }

void host_log (int level, const char *msg)
{
	pthread_mutex_lock(&loglk);
	if (logn < LOG_MAX)
		logl[logn++] = strdup(msg);
	pthread_mutex_unlock(&loglk);
	if (verbose || level == 0)
		fprintf(stderr, "    %c| %s\n", "EWID"[level & 3], msg);
}

int host_log_has (const char *needle)
{
	int i, hit = 0;

	pthread_mutex_lock(&loglk);
	for (i = 0; i < logn && !hit; i++)
		hit = strstr(logl[i], needle) != NULL;
	pthread_mutex_unlock(&loglk);
	return hit;
}

static const struct sim_ap ap_wpa2 = { { 0x02, 0x11, 0x22, 0x33, 0x44, 0x01 }, "NovaTest", 6, 1, 0 };
static const struct sim_ap ap_open5 = { { 0x02, 0x11, 0x22, 0x33, 0x44, 0x02 }, "Open5G", 36, 0, 0 };
static const struct sim_ap ap_hidden = { { 0x02, 0x11, 0x22, 0x33, 0x44, 0x03 }, "Hidden", 11, 1, 1 };

static const struct rtw_bss *find_bss (const struct rtw_bss *b, uint32_t n, const uint8_t *bssid)
{
	for (uint32_t i = 0; i < n; i++)
		if (!memcmp(b[i].bssid, bssid, 6))
			return &b[i];
	return NULL;
}

static void stage_scan (void)
{
	struct rtw_sdio_info info = { 0 };
	struct rtw_scan_param sp = { 0 };
	struct rtw_scan_result res;
	struct rtw_bss_list list;
	static struct rtw_bss bss[64];
	const struct rtw_bss *b;
	struct rtw_caps caps;
	uint32_t n, active = 0, ch;
	int ret;

	printf("stage 1: probe, start, software scan\n");
	sim_reset();
	sim_add_ap(&ap_wpa2);
	sim_add_ap(&ap_open5);
	sim_add_ap(&ap_hidden);
	sim_start_irq();

	CHECK(rtw_linux_init() == 0);
	info.vendor = 0x024c;
	info.device = 0xc821;
	info.function = 1;
	info.bus_width = 4;
	info.clock_khz = 50000;
	info.max_blk_size = 512;
	info.max_blk_count = 511;
	ret = harness_probe(&info);
	CHECK(ret == 0);
	if (ret) {
		printf("  probe failed: %d\n", ret);
		return;
	}
	printf("  probe: %u fw packets, %u DDMA, power on %u / off %u\n", sim.fw_packets, sim.ddma, sim.power_on,
	       sim.power_off);
	CHECK(sim.ddma >= 35);
	CHECK(rtw_linux_get_caps(&caps) == 0);
	CHECK(!memcmp(caps.addr, "\x00\xe0\x4c\x88\x21\xc5", 6));
	CHECK(caps.tx_streams == 1 && caps.rx_streams == 1);
	CHECK(caps.n_chans[0] >= 11 && caps.n_chans[1] >= 4);
	CHECK(caps.vht[1]);
	printf("  caps: %u 2.4 GHz and %u 5 GHz channels, fw %s\n", caps.n_chans[0], caps.n_chans[1], caps.fw_version);

	ret = rtw_linux_start();
	CHECK(ret == 0);
	if (ret) {
		printf("  start failed: %d\n", ret);
		return;
	}
	sp.timeout_ms = 20000;
	ret = rtw_linux_scan(&sp, &res);
	CHECK(ret == 0 && res.result == 0 && !res.aborted);
	printf("  scan: result %d, %u ms, %u BSSs; %u channel switches, %u probe requests, %u probe responses,"
	       " %u beacons, %u interrupts\n", res.result, res.duration_ms, res.bss_count, sim.chan_switches,
	       sim.probe_req, sim.presp_sent, sim.beacons_sent, sim.interrupts);
	for (ch = 0; ch < 200; ch++)
		active += sim.probe_req_on[ch] != 0;
	CHECK(sim.visited[1] && sim.visited[6] && sim.visited[11] && sim.visited[36] && sim.visited[149]);
	CHECK(sim.probe_req_on[6] && sim.probe_req_on[1]);
	CHECK(active >= 11);

	n = rtw_linux_bss_get(&list, bss, 64);
	CHECK(n >= 3);
	b = find_bss(bss, n, ap_wpa2.bssid);
	CHECK(b && b->channel == 6 && b->band == 0 && b->ssid_len == 8 && !memcmp(b->ssid, "NovaTest", 8));
	CHECK(b && (b->security & RTW_BSS_SEC_RSN) && b->akm == RTW_BSS_AKM_PSK && b->pairwise == RTW_BSS_CIPHER_CCMP);
	b = find_bss(bss, n, ap_open5.bssid);
	CHECK(b && b->channel == 36 && b->band == 1 && !b->security);
	b = find_bss(bss, n, ap_hidden.bssid);
	CHECK(b && b->channel == 11 && (b->flags & RTW_BSS_F_HIDDEN));
	for (uint32_t i = 0; i < n; i++)
		printf("    BSS %02x:..:%02x ch %3u %.*s%s\n", bss[i].bssid[0], bss[i].bssid[5], bss[i].channel,
		       bss[i].ssid_len, bss[i].ssid, (bss[i].flags & RTW_BSS_F_HIDDEN) ? " (hidden)" : "");
	CHECK(sim.bad_addr == 0 && sim.bad_len == 0 && sim.tx_overrun == 0);
}

/* the front end's scan (wificx\scan.cpp): asynchronous, with the OS's SSID list; a directed probe finds the
   hidden network's name */
static pthread_mutex_t sdlk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sdcv = PTHREAD_COND_INITIALIZER;
static int scan_done_calls, scan_done_aborted;

static void on_scan_done (void *ctx, int32_t result, uint32_t aborted, uint64_t start_ns)
{
	(void)ctx; (void)result; (void)start_ns;
	pthread_mutex_lock(&sdlk);
	scan_done_calls++;
	scan_done_aborted = aborted;
	pthread_cond_broadcast(&sdcv);
	pthread_mutex_unlock(&sdlk);
}

static void stage_scan_directed (void)
{
	struct rtw_scan_req rq;
	struct rtw_bss_list list;
	static struct rtw_bss bss[64];
	const struct rtw_bss *b;
	struct timespec ts;
	unsigned presp0 = sim.presp_sent;
	uint32_t n;

	printf("stage 1b: the front end's scan with a directed SSID (hidden network)\n");
	memset(&rq, 0, sizeof(rq));
	rq.n_ssids = 2;                                 /* the wildcard and the hidden network, as Wlansvc sends */
	rq.ssids[1].len = 6;
	memcpy(rq.ssids[1].ssid, "Hidden", 6);
	CHECK(rtw_linux_scan_start(&rq, on_scan_done, NULL) == 0);
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 20;
	pthread_mutex_lock(&sdlk);
	while (!scan_done_calls)
		if (pthread_cond_timedwait(&sdcv, &sdlk, &ts))
			break;
	pthread_mutex_unlock(&sdlk);
	CHECK(scan_done_calls == 1 && !scan_done_aborted);
	n = rtw_linux_bss_get(&list, bss, 64);
	b = find_bss(bss, n, ap_hidden.bssid);
	CHECK(b && b->ssid_len == 6 && !memcmp(b->ssid, "Hidden", 6));
	CHECK(sim.presp_sent > presp0);
	printf("  done once (aborted %d); hidden BSS now named \"%.*s\"\n", scan_done_aborted, b ? b->ssid_len : 0,
	       b ? (const char *)b->ssid : "");
}

/* ---- connection events ---- */
static pthread_mutex_t evlk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t evcv = PTHREAD_COND_INITIALIZER;
static uint32_t events;

void on_event (void *ctx, uint32_t ev)
{
	(void)ctx;
	pthread_mutex_lock(&evlk);
	events |= ev;
	pthread_cond_broadcast(&evcv);
	pthread_mutex_unlock(&evlk);
}

uint32_t wait_event (uint32_t mask, int ms)
{
	struct timespec ts;
	uint32_t got;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += ms / 1000;
	ts.tv_nsec += (ms % 1000) * 1000000L;
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000L;
	}
	pthread_mutex_lock(&evlk);
	while (!(events & mask))
		if (pthread_cond_timedwait(&evcv, &evlk, &ts))
			break;
	got = events & mask;
	events &= ~mask;
	pthread_mutex_unlock(&evlk);
	return got;
}

uint32_t rx_frame (uint8_t *buf, uint32_t cap, uint32_t *info, int ms)
{
	uint32_t n;

	for (int i = 0; i < ms / 10; i++) {
		n = rtw_linux_rx_data(buf, cap, info);
		if (n)
			return n;
		usleep(10000);
	}
	return 0;
}

/* a candidate for rtw_linux_connect from the BSS table's export (its beacon or probe response body) */
static uint8_t bodies[4096];
int make_connect (struct rtw_connect_req *req, const struct sim_ap *ap, uint8_t auth)
{
	static uint8_t exp[16384];
	uint32_t cursor = 0, len, off = 0;

	memset(req, 0, sizeof(*req));
	len = rtw_linux_bss_export(0, &cursor, exp, sizeof(exp));
	while (off + sizeof(struct rtw_bss_rec) <= len) {
		const struct rtw_bss_rec *r = (const void *)(exp + off);
		uint32_t blen = (uint32_t)r->beacon_len + r->presp_len;

		if (!memcmp(r->bssid, ap->bssid, 6) && blen) {
			const uint8_t *body = (const uint8_t *)(r + 1) + (r->presp_len ? r->beacon_len : 0);
			uint32_t bl = r->presp_len ? r->presp_len : r->beacon_len;

			memcpy(bodies, body, bl);
			req->ssid_len = (uint8_t)strlen(ap->ssid);
			memcpy(req->ssid, ap->ssid, req->ssid_len);
			req->n_cands = 1;
			req->auth = auth;
			req->auths = auth == RTW_AUTH_RSN_PSK ? RTW_AUTH_BIT(RTW_AUTH_RSN_PSK) : RTW_AUTH_BIT(auth);
			memcpy(req->cands[0].bssid, ap->bssid, 6);
			req->cands[0].band = r->band;
			req->cands[0].channel = r->channel;
			req->cands[0].body_len = (uint16_t)bl;
			req->bodies = bodies;
			req->bodies_len = bl;
			return 0;
		}
		off += (uint32_t)((sizeof(*r) + blen + RTW_BSS_REC_ALIGN - 1) & ~(RTW_BSS_REC_ALIGN - 1));
	}
	return -1;
}

/* a native 802.11 data frame to the AP (ToDS), LLC/SNAP + payload, as the OS hands them to the driver */
int send_data (const uint8_t *bssid, const uint8_t *da, uint16_t ethertype, const uint8_t *pl, uint32_t len,
	uint32_t flags)
{
	static const uint8_t me[6] = { 0x00, 0xe0, 0x4c, 0x88, 0x21, 0xc5 };
	uint8_t f[1600] = { 0x08, 0x01 };
	struct rtw_frag fr;

	memcpy(f + 4, bssid, 6);
	memcpy(f + 10, me, 6);
	memcpy(f + 16, da, 6);
	memcpy(f + 24, "\xaa\xaa\x03\x00\x00\x00", 6);
	f[30] = (uint8_t)(ethertype >> 8);
	f[31] = (uint8_t)ethertype;
	memcpy(f + 32, pl, len);
	fr.p = f;
	fr.len = 32 + len;
	fr.reserved = 0;
	return rtw_linux_tx_data(&fr, 1, 0, flags);
}

/* ---- the front end's data path callbacks (wificx\adapter.cpp: DpDpc) ---- */
static volatile int tx_ready_calls, rx_ready_calls;
static void dp_tx_ready (void *ctx) { (void)ctx; __atomic_add_fetch(&tx_ready_calls, 1, __ATOMIC_SEQ_CST); }
static void dp_rx_ready (void *ctx) { (void)ctx; __atomic_add_fetch(&rx_ready_calls, 1, __ATOMIC_SEQ_CST); }
static const struct rtw_dp_ops dp_ops = { dp_tx_ready, dp_rx_ready, NULL };

static void stage_connect (void)
{
	struct rtw_connect_req req;
	struct rtw_conn_info ci;
	struct rtw_exemption ex = { 0x888e, RTW_EXEMPT_ALWAYS, RTW_EXEMPT_BOTH };
	struct rtw_key k;
	uint8_t buf[2048], eapol[99] = { 0x02, 0x03, 0x00, 95, 2 };
	uint32_t n, info;
	int ret;

	printf("stage 2: WPA2-PSK association\n");
	rtw_linux_dp_attach(&dp_ops);
	rtw_linux_set_exemptions(&ex, 1);
	CHECK(make_connect(&req, &ap_wpa2, RTW_AUTH_RSN_PSK) == 0);
	ret = rtw_linux_connect(&req, on_event, NULL);
	CHECK(ret == 0);
	CHECK(wait_event(RTW_CONN_EV_CONNECTED | RTW_CONN_EV_FAILED, 10000) == RTW_CONN_EV_CONNECTED);
	CHECK(rtw_linux_conn_get(&ci, NULL, 0) == 0);
	printf("  connected: status %d, aid %u, channel %u, auth %u, pairwise %u; AP saw %u auth, %u assoc, %u acked,"
	       " %u not acked\n", ci.status, ci.aid & 0x3fff, ci.channel, ci.auth, ci.pairwise, sim.auth_req,
	       sim.assoc_req, sim.acked, sim.not_acked);
	CHECK(ci.status == 0 && (ci.aid & 0x3fff) == 1 && ci.channel == 6 && ci.auth == RTW_AUTH_RSN_PSK);
	CHECK(sim.auth_req == 1 && sim.assoc_req == 1);
	CHECK(sim.iqk >= 1 && sim.auth_uncal == 0);     /* calibrated on the AP's channel before the first frame */

	/* the OS's 4-way handshake: EAPOL in clear (exempt) both ways */
	n = rx_frame(buf, sizeof(buf), &info, 3000);
	printf("  EAPOL message 1: %u bytes, type %02x%02x, info %#x\n", n, buf[30], buf[31], info);
	CHECK(n > 32 && buf[30] == 0x88 && buf[31] == 0x8e && (info & RTW_RX_EXEMPT) && !(info & RTW_RX_PROTECTED));
	CHECK(send_data(ap_wpa2.bssid, ap_wpa2.bssid, 0x888e, eapol, sizeof(eapol), RTW_TX_EAPOL) == 0);
	usleep(200000);
	CHECK(sim.eapol_from_sta == 1);
	printf("  EAPOL: %u to the station, %u from it (in clear)\n", sim.eapol_to_sta, sim.eapol_from_sta);

	memset(&k, 0, sizeof(k));
	k.type = RTW_KEY_PAIRWISE;
	k.cipher = RTW_CIPHER_CCMP;
	k.len = 16;
	memset(k.key, 0x11, 16);
	CHECK(rtw_linux_add_key(&k) == 0);
	memset(&k, 0, sizeof(k));
	k.type = RTW_KEY_GROUP;
	k.index = 1;
	k.cipher = RTW_CIPHER_CCMP;
	k.len = 16;
	memset(k.key, 0x22, 16);
	CHECK(rtw_linux_add_key(&k) == 0);
	sim_set_keys(1);
}

static void stage_data (void)
{
	static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	uint8_t ip[28 + 240] = { 0x45, 0, 0x01, 0x0c, 0, 0, 0, 0, 64, 17 };     /* total length 268 */
	uint8_t buf[2048];
	uint32_t n, info;
	unsigned prot0 = sim.data_protected;

	printf("stage 3: DHCP over CCMP\n");
	memset(ip + 16, 0xff, 4);
	ip[21] = 68; ip[23] = 67; ip[25] = 8 + 240;
	ip[28] = 1;                                     /* BOOTREQUEST */
	CHECK(send_data(ap_wpa2.bssid, bcast, 0x0800, ip, sizeof(ip), 0) == 0);
	n = rx_frame(buf, sizeof(buf), &info, 3000);
	printf("  AP saw %u discover (%u protected, %u in clear, %u bad CCMP); station got %u bytes, info %#x\n",
	       sim.dhcp_discover, sim.data_protected, sim.data_clear, sim.bad_ccmp, n, info);
	CHECK(sim.dhcp_discover == 1 && sim.data_protected == prot0 + 1 && sim.bad_ccmp == 0);
	CHECK(n == 24 + 8 + 28 + 240 && (info & RTW_RX_PROTECTED));
	CHECK(n > 32 && buf[30] == 0x08 && buf[31] == 0x00 && buf[32 + 21] == 67 && buf[32 + 23] == 68 && buf[32 + 28] == 2);
	CHECK((buf[1] & 0x40) == 0);                    /* the mac layer hands it up decrypted, without CCMP */
	CHECK(rx_ready_calls > 0);

	/* a scan while connected: data waits (-EBUSY) while the radio is off the channel, never goes out there, and
	   tx_ready tells the front end when to go on (wificx\adapter.cpp keeps the frame and waits for it) */
	{
		struct rtw_scan_req rq = { 0 };
		static const uint8_t gw[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x01 };
		uint8_t pl[64] = { 0x45 };
		int busy = 0, sent = 0, tx_ready_at_busy = 0, r;
		struct timespec ts;

		scan_done_calls = 0;
		sim.data_off_channel = 0;
		CHECK(rtw_linux_scan_start(&rq, on_scan_done, NULL) == 0);
		for (int i = 0; i < 400 && !__atomic_load_n(&scan_done_calls, __ATOMIC_SEQ_CST); i++) {
			r = send_data(gw, gw, 0x0800, pl, sizeof(pl), 0);
			if (r == -16) {
				busy++;
				tx_ready_at_busy = tx_ready_calls;
			} else if (r == 0) {
				sent++;
			}
			usleep(20000);
		}
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_sec += 20;
		pthread_mutex_lock(&sdlk);
		while (!scan_done_calls)
			if (pthread_cond_timedwait(&sdcv, &sdlk, &ts))
				break;
		pthread_mutex_unlock(&sdlk);
		usleep(100000);
		printf("  scan while connected: %d frames sent, %d held (-EBUSY), %u sent off the channel, tx_ready %d\n",
		       sent, busy, sim.data_off_channel, tx_ready_calls);
		CHECK(scan_done_calls == 1 && !scan_done_aborted);
		CHECK(busy > 0 && sent > 0);
		CHECK(sim.data_off_channel == 0);
		CHECK(tx_ready_calls > tx_ready_at_busy);
		CHECK(send_data(gw, gw, 0x0800, pl, sizeof(pl), 0) == 0);
		CHECK(wait_event(RTW_CONN_EV_LOST, 1) == 0);
	}

	/* 2000 full frames as fast as they go: every one arrives, the chip's TX FIFO never runs over, and its free
	   space is not read for each frame */
	{
		static const uint8_t gw[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x01 };
		static uint8_t pl[1480] = { 0x45 };
		unsigned data0, reads0, bad0 = sim.bad_ccmp, len0 = sim.bad_len, bun0 = sim.tx_bundles, in0 = sim.tx_bundled;
		unsigned long long bus0;
		int sent = 0;

		usleep(100000);
		data0 = sim.tx_data;
		reads0 = sim.txpg_reads;
		bus0 = sim.bus_ns;
		for (int i = 0; i < 100000 && sent < 2000; i++) {
			if (send_data(gw, gw, 0x0800, pl, sizeof(pl), 0) == 0)
				sent++;
			else
				usleep(100);
		}
		for (int i = 0; i < 100 && sim.tx_data - data0 < 2000; i++)
			usleep(20000);
		printf("  bulk: %d frames sent, %u at the chip, %u reads of its free space, %u overruns, %.0f us of bus time per frame\n",
		       sent, sim.tx_data - data0, sim.txpg_reads - reads0, sim.tx_overrun, (sim.bus_ns - bus0) / 1000.0 / 2000);
		printf("  %u of them in %u transfers of several frames\n", sim.tx_bundled - in0, sim.tx_bundles - bun0);
		CHECK(sim.bad_len == len0 && sim.tx_bundled - in0 > 400);
		CHECK(sent == 2000 && sim.tx_data - data0 == 2000 && sim.bad_ccmp == bad0);
		CHECK(sim.tx_overrun == 0 && sim.txpg_reads - reads0 < 1000);

		/* as Realtek: 3 ms of air time per turn from the next watchdog on while the station mostly sends, the
		   AP's own value again when it stops */
		unsigned was = sim_mac32(0x508) >> 16, now = 0, idle = 0;

		for (int i = 0; i < 500 && now != 0x5e; i++) {
			for (int j = 0; j < 8; j++)
				send_data(gw, gw, 0x0800, pl, sizeof(pl), 0);
			usleep(10000);
			now = sim_mac32(0x508) >> 16;
		}
		for (int i = 0; i < 500 && (i == 0 || idle == 0x5e); i++) {
			usleep(10000);
			idle = sim_mac32(0x508) >> 16;
		}
		printf("  air time per turn %#x, sending %#x, idle %#x\n", was, now, idle);
		CHECK(now == 0x5e && idle != 0x5e);
	}
}

static void stage_reconnect (void)
{
	struct rtw_connect_req req;
	struct rtw_conn_info ci;
	struct rtw_scan_param sp = { 0 };
	struct rtw_scan_result res;
	unsigned null0 = sim.null_tx;
	uint32_t got;

	printf("stage 4: beacon loss and reconnect\n");
	sim_ap_alive(0, 0);
	got = wait_event(RTW_CONN_EV_LOST, 15000);
	CHECK(got == RTW_CONN_EV_LOST);
	CHECK(rtw_linux_conn_get(&ci, NULL, 0) >= 0);
	printf("  lost after the AP went silent: Null frames %u, log %s\n", sim.null_tx - null0,
	       host_log_has("no beacon from") ? "has the beacon monitor's line" : "lacks the beacon monitor's line");
	CHECK(host_log_has("no beacon from"));
	CHECK(sim.null_tx > null0);
	sim_set_keys(0);

	sim_ap_alive(0, 1);
	sp.timeout_ms = 20000;
	sp.flags = RTW_SCAN_KEEP;
	CHECK(rtw_linux_scan(&sp, &res) == 0);
	CHECK(make_connect(&req, &ap_wpa2, RTW_AUTH_RSN_PSK) == 0);
	CHECK(rtw_linux_connect(&req, on_event, NULL) == 0);
	CHECK(wait_event(RTW_CONN_EV_CONNECTED | RTW_CONN_EV_FAILED, 10000) == RTW_CONN_EV_CONNECTED);
	CHECK(sim.assoc_req == 2);
	printf("  reconnected: %u associations in all\n", sim.assoc_req);

	rtw_linux_disconnect(3, 1);                     /* WLAN_REASON_DEAUTH_LEAVING, sent */
	CHECK(sim.deauth >= 1);
}

/* a 5 GHz router (HT, VHT80/160): the association names the band's rates and is 80 MHz wide */
static void stage_connect5 (void)
{
	struct rtw_connect_req req;
	struct rtw_conn_info ci;
	unsigned bad0 = sim.assoc_bad_rates;

	printf("stage 4b: association on 5 GHz\n");
	CHECK(make_connect(&req, &ap_open5, RTW_AUTH_OPEN) == 0);
	CHECK(rtw_linux_connect(&req, on_event, NULL) == 0);
	CHECK(wait_event(RTW_CONN_EV_CONNECTED | RTW_CONN_EV_FAILED, 10000) == RTW_CONN_EV_CONNECTED);
	CHECK(rtw_linux_conn_get(&ci, NULL, 0) == 0);
	printf("  status %d, channel %u, refused for its rates %u, %s\n", ci.status, ci.channel, sim.assoc_bad_rates - bad0,
	       host_log_has("channel 36, VHT80 (center 42)") ? "VHT80" : "not VHT80");
	CHECK(ci.status == 0 && ci.channel == 36 && sim.assoc_bad_rates == bad0);
	CHECK(host_log_has("channel 36, VHT80 (center 42)"));

	/* as Realtek: RTS/CTS before every A-MPDU, once the AP has agreed to a block ack session */
	{
		static const uint8_t gw[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x02 };
		static uint8_t pl[1480] = { 0x45 };
		unsigned a0 = sim.tx_ampdu;

		for (int i = 0; i < 1000 && sim.tx_ampdu - a0 < 200; i++) {
			send_data(gw, gw, 0x0800, pl, sizeof(pl), 0);
			usleep(5000);
		}
		printf("  %u frames for A-MPDUs, %u of them without RTS/CTS\n", sim.tx_ampdu - a0, sim.tx_ampdu_bare);
		CHECK(sim.tx_ampdu - a0 >= 200 && sim.tx_ampdu_bare == 0);
	}
	rtw_linux_disconnect(3, 1);
}

/* the front end's lifecycles: cancel, D0 exit order, start again, and the scan from idle the board will time */
static unsigned scan_cmd52, scan_cmd53;
static uint32_t scan_flags;
static double scan_async (uint32_t dwell, int cancel_after_ms, int *aborted, uint64_t *bus_ns, unsigned *pons)
{
	unsigned c52 = sim.cmd52, c53 = sim.cmd53;

	struct rtw_scan_req rq = { 0 };
	uint64_t t0, bus0 = sim.bus_ns;
	unsigned p0 = sim.power_on;
	struct timespec ts;

	rq.dwell_ms = dwell;
	rq.flags = scan_flags;
	scan_done_calls = 0;
	t0 = rtwk_time_ns();
	if (rtw_linux_scan_start(&rq, on_scan_done, NULL))
		return -1;
	if (cancel_after_ms) {
		usleep((useconds_t)cancel_after_ms * 1000);
		rtw_linux_scan_cancel();
		CHECK(scan_done_calls == 1);            /* "returns after done() ... has been called" (glue.h) */
	}
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 30;
	pthread_mutex_lock(&sdlk);
	while (!scan_done_calls)
		if (pthread_cond_timedwait(&sdcv, &sdlk, &ts))
			break;
	pthread_mutex_unlock(&sdlk);
	*aborted = scan_done_aborted;
	*bus_ns = sim.bus_ns - bus0;
	*pons = sim.power_on - p0;
	scan_cmd52 = sim.cmd52 - c52;
	scan_cmd53 = sim.cmd53 - c53;
	return (double)(rtwk_time_ns() - t0) / 1e6;
}

/* a channel where the receiver fires on noise at full sensitivity (the Nova next to its router): the scan turns it
   down there, hears the access point in every scan, and has full sensitivity everywhere else */
static void noisy_channel (int scans)
{
	uint64_t bus;
	unsigned pons;
	int aborted;
	double ms;

	sim.noisy_chan = ap_open5.channel;
	scan_flags = RTW_SCAN_PASSIVE;          /* as on 5 GHz without a country: only the beacons, 110 ms a channel */
	sim.gain_low_elsewhere = 0;
	for (int i = 0; i < scans; i++) {
		sim.noisy_igi = 0;
		ms = scan_async(80, 0, &aborted, &bus, &pons);
		printf("  scan with a noisy channel %u: heard at gain %#x, %.0f ms\n", sim.noisy_chan, sim.noisy_igi, ms);
		CHECK(scan_done_calls == 1 && !aborted);
		CHECK(sim.noisy_igi == 0x34);
		CHECK(sim.gain_low_elsewhere == 0);
	}
	sim.noisy_chan = 0;
	scan_flags = 0;
}

static void stage_frontend (void)
{
	struct rtw_connect_req req;
	struct rtw_bss_list list;
	static struct rtw_bss bss[64];
	uint64_t bus;
	unsigned pons;
	double ms, total;
	int aborted;

	printf("stage 5: front-end lifecycles\n");
	/* cancel: done exactly once, aborted, before scan_cancel returns; the next scan runs normally */
	ms = scan_async(0, 300, &aborted, &bus, &pons);
	CHECK(scan_done_calls == 1 && aborted == 1 && ms < 500);
	printf("  cancelled after 300 ms: done in %.0f ms, aborted %d\n", ms, aborted);

	/* Wlansvc's scan from idle (80 ms active dwell): the MAC powers up (firmware download) first; idle comes
	   5 s after the last activity (mac_recalc_idle) */
	usleep(6000000);
	ms = scan_async(80, 0, &aborted, &bus, &pons);
	total = ms + (double)bus / 1e6;
	printf("  scan from idle (dwell 80): %.0f ms here + %.0f ms modelled SDIO time = ~%.0f ms on the board; "
	       "%u power-up(s); %u CMD52 + %u CMD53\n", ms, (double)bus / 1e6, total, pons, scan_cmd52, scan_cmd53);
	CHECK(scan_done_calls == 1 && !aborted && pons == 1);
	CHECK(total < 9000);                            /* the front end's own limit: MaximumScanTime 4000 + 5000 */
	sim_idle_report = total;
	ms = scan_async(80, 0, &aborted, &bus, &pons);
	printf("  the next scan right after: %.0f ms + %.0f ms modelled = ~%.0f ms; %u power-up(s); %u CMD52 + %u CMD53\n",
	       ms, (double)bus / 1e6, ms + (double)bus / 1e6, pons, scan_cmd52, scan_cmd53);
	CHECK(scan_done_calls == 1 && !aborted && pons == 0);

	noisy_channel(2);

	/* D0 exit while connected and scanning (wificx\device.cpp RtwWifiD0Exit): disconnect, scan cancel, stop;
	   then D0 entry and the first scan (RtwWifiEnsureStarted starts the mac layer again) */
	CHECK(make_connect(&req, &ap_open5, RTW_AUTH_OPEN) == 0);  /* an RSN one without its PTK refuses scans */
	CHECK(rtw_linux_connect(&req, on_event, NULL) == 0);
	CHECK(wait_event(RTW_CONN_EV_CONNECTED | RTW_CONN_EV_FAILED, 10000) == RTW_CONN_EV_CONNECTED);
	{
		struct rtw_scan_req rq = { 0 };

		scan_done_calls = 0;
		CHECK(rtw_linux_scan_start(&rq, on_scan_done, NULL) == 0);
		usleep(200000);
		rtw_linux_disconnect(3, 1);
		rtw_linux_scan_cancel();
		CHECK(scan_done_calls == 1);
		rtw_linux_stop();
	}
	CHECK(rtw_linux_start() == 0);
	ms = scan_async(0, 0, &aborted, &bus, &pons);
	CHECK(scan_done_calls == 1 && !aborted && rtw_linux_bss_get(&list, bss, 64) >= 3);
	printf("  D0 exit while connected and scanning, D0 entry, scan: %.0f ms, %u BSSs\n", ms, list.total);
}

static void stage_stop (void)
{
	rtw_linux_stop();
	harness_remove();
	CHECK(!rtw_linux_probed());
	CHECK(sim.bad_addr == 0 && sim.bad_len == 0 && sim.tx_overrun == 0);
	sim_stop_irq();
	printf("stop: removed; %u CMD52, %u CMD53 (%u block), %u interrupts, MAC power on %u / off %u\n", sim.cmd52,
	       sim.cmd53, sim.cmd53_block, sim.interrupts, sim.power_on, sim.power_off);
}

int main (void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	verbose = getenv("RTW_VERBOSE") != NULL;
	printf("harness: %s\n", harness_name());
#ifdef RTW_TRANSPORT_TESTS
	transport_tests(&checks, &failures);
#endif
	printf("PHY tables against an independent parser\n");
	failures += table_tests(&checks);
	stage_scan();
	if (getenv("RTW_NOISY_ONLY"))
		noisy_channel(atoi(getenv("RTW_NOISY_ONLY")));
	else if (!failures && getenv("RTW_WPA3_ONLY")) {
		wpa3_stages();
	} else if (!failures) {
		stage_scan_directed();
		stage_connect();
		stage_data();
		stage_reconnect();
		stage_connect5();
		stage_frontend();
		wpa3_stages();
	}
	stage_stop();
#ifdef RTW_TRANSPORT_TESTS
	/* sdbus's rules over the whole run: every callback acknowledged once, nothing malformed, nothing leaked */
	printf("sdbus: %u requests (%u overlapping), %u CMD52, %u CMD53 (%u with a byte tail), %u callbacks, %u acks,"
	       " %u while masked\n", fk.requests, fk.concurrent, fk.cmd52, fk.cmd53, fk.cmd53_tail, fk.callbacks, fk.acks,
	       fk.masked_while_pending);
	CHECK(fk.bad_requests == 0);
	CHECK(fk.callbacks > 0 && fk.callbacks == fk.acks && fk.spurious_acks == 0 && fk.callback_without_ack == 0);
	CHECK(fk.mdl_live == 0 && fk.pool_live == 0 && fk.dereferences == 1);
#endif
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
