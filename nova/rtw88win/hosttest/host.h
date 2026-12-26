/* rtw88win host tests: shared by host_os.c, sim8821cs.c and the test programs. */
#pragma once
#include <stdint.h>

void host_fail (const char *why);               /* aborts the test run */
void host_log (int level, const char *msg);     /* the driver's log lines */
uint64_t host_speedup (void);                   /* 1: real time */
int host_log_has (const char *needle);          /* a log line contains needle */

/* the simulated air (sim8821cs.c) */
struct sim_ap {
	uint8_t bssid[6];
	const char *ssid;
	uint8_t channel;                /* 1-14: 2.4 GHz, else 5 GHz */
	int rsn;                        /* WPA2-PSK/CCMP RSN element */
	int hidden;                     /* beacons carry an empty SSID; answers directed probes only */
	uint32_t sec;                   /* SIM_SEC_*, with rsn = 1: an AP that checks what the station does; 0 = as rsn says */
	const char *pw;                 /* SAE password */
};
#define SIM_SEC_PSK     0x01
#define SIM_SEC_SAE     0x02
#define SIM_SEC_MFPC    0x04
#define SIM_SEC_MFPR    0x08
#define SIM_SEC_H2E     0x10            /* hash-to-element offered (RSNXE) */
#define SIM_SEC_H2EONLY 0x20
#define SIM_SEC_CLOG    0x40            /* always wants an anti-clogging token */
/* how such an AP behaves, and what it saw */
struct sim_sec {
	int drop_commits, drop_confirms;        /* our next answers get lost */
	int early_confirm;                      /* the confirm right after the commit */
	int comeback;                           /* refuse the next associations with status 30 */
	int saq_answer;
	unsigned commits, confirms, open_auth, h2e_commits, tokens_asked, tokens_ok, rejected_ok, groups_refused;
	unsigned confirm_bad, assoc_ok, assoc_refused, pmksa_ok, pmksa_refused, bad_rsnxe;
	uint32_t akm;                           /* of the last association: suite type */
	uint16_t rsn_caps;
	int mfp;
	uint8_t pmk[32], pmkid[16];             /* the PMKSA (one station) */
	int has_pmksa;
	unsigned prot_mgmt, bad_mgmt, clear_robust, prot_deauth, saq_req, saq_resp;
	uint8_t saq_id[2];                      /* of the last response */
};
extern struct sim_sec sec;
#define SIM_M_CLEAR     0               /* unprotected */
#define SIM_M_PROT      1               /* protected: CCMP, or an MMIE for a group address */
#define SIM_M_BAD       2               /* the same with a wrong MIC */
#define SIM_M_REPLAY    3               /* the PN/IPN of the last one again */
#define SIM_M_HWCLEAR   4               /* CCMP, but the body clear with the MIC as received */
#define SIM_M_HWFLAG    0x10            /* the RX descriptor names a cipher: rtw88 sets RX_FLAG_DECRYPTED */
#define SIM_M_BCAST     0x20
void sim_ap_mgmt (int ap, uint16_t fc, const uint8_t *body, uint32_t len, int how);
void sim_sec_keys (const uint8_t *tk, const uint8_t *igtk);     /* what the 4-way handshake gave the AP; NULL: none */

void sim_reset (void);
void sim_chip_on (void);
uint32_t sim_mac32 (uint32_t addr);            /* a MAC register, without a bus access */
void sim_ap_alive (int index, int alive);       /* a dead AP sends no beacons, answers nothing, ACKs nothing */
void sim_set_keys (int installed);              /* the AP protects (CCMP) what it sends from now on */
void sim_add_ap (const struct sim_ap *ap);
void sim_start_irq (void);
void sim_set_irq_enabled (int enable);
extern void (*sim_irq_deliver)(void);
/* the chip's side of the bus (function 1), for the fake sdbus */
int chip_cmd52 (int write, uint32_t addr, uint8_t *v);
int chip_cmd53 (int write, uint32_t addr, int incr, int block, void *buf, uint32_t len);
/* the test harness's probe and remove: directly, or through driver/sdio.c (transport_glue.c) */
struct rtw_sdio_info;
int harness_probe (struct rtw_sdio_info *info);
void harness_remove (void);
const char *harness_name (void);
void sim_stop_irq (void);

struct sim_stats {
	unsigned cmd52, cmd53, cmd53_block, bad_addr, bad_len, tx_overrun, txpg_reads, tx_data, off_access, off_cmd53;
	unsigned fw_packets, ddma, h2c_pkts, mgmt_tx, probe_req, data_tx;
	unsigned rx_frames, beacons_sent, presp_sent, interrupts, chan_switches;
	unsigned probe_req_on[200];     /* per channel number */
	unsigned visited[200];          /* RF channel set to this */
	unsigned power_on, power_off;
	uint8_t last_chan;
	uint8_t noisy_chan;             /* here the receiver fires on noise and hears nothing below IGI 0x30 */
	uint8_t noisy_igi;              /* the gain when a beacon there was heard */
	unsigned gain_low_elsewhere;    /* beacons on other channels at less than full coverage during a scan */
	int fw_ready;
	/* station side, as the AP saw it */
	unsigned auth_req, assoc_req, deauth, null_tx, acked, not_acked;
	unsigned eapol_from_sta, eapol_to_sta, dhcp_discover, dhcp_offer, data_protected, data_clear;
	unsigned bad_ccmp;              /* a protected frame without a CCMP header or without the hardware cipher set */
	uint8_t sta_addr[6];
	unsigned assoc_bad_rates;       /* associations refused with status 18 (the basic rates) */
	unsigned data_off_channel;      /* data frames to an AP sent while the radio was on another channel */
	int lose_reports;               /* the firmware sends no TX reports */
	unsigned iqk, auth_uncal;       /* RF calibrations; authentications on a channel not calibrated for */
	unsigned tx_bundles, tx_bundled; /* writes with several frames, and their frames */
	unsigned tx_ampdu, tx_ampdu_bare; /* data frames for an A-MPDU; those without RTS/CTS at 24 Mbit/s */
	uint64_t bus_ns;                /* modelled SDIO bus time (sim8821cs.c) */
};
extern struct sim_stats sim;

/* test_rtw88win.c, for test_wpa3.c */
struct rtw_connect_req;
void check (int ok, const char *file, int line, const char *what);
uint32_t wait_event (uint32_t mask, int ms);
void on_event (void *ctx, uint32_t ev);
int make_connect (struct rtw_connect_req *req, const struct sim_ap *ap, uint8_t auth);
int send_data (const uint8_t *bssid, const uint8_t *da, uint16_t ethertype, const uint8_t *pl, uint32_t len, uint32_t flags);
uint32_t rx_frame (uint8_t *buf, uint32_t cap, uint32_t *info, int ms);
void wpa3_stages (void);
