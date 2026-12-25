// SPDX-License-Identifier: BSD-3-Clause
/*
 * mac/pmf.c as a program for the build PC (tools-dev/pmf-test.sh, Linux, clang and OpenSSL): received management
 * frames under protection, each with and without the chip's "decrypted" flag, which must never replace the MIC check.
 * pmf.c is included, so its static functions make the frames; the rest of the mac layer is stubbed below.
 */
#include "../mac/pmf.c"

#undef printf
int printf (const char *fmt, ...);

/* libcrypto, declared here: its headers do not go together with the Linux ones of compat */
typedef struct evp_cipher_ctx_st EVP_CIPHER_CTX;
typedef struct evp_cipher_st EVP_CIPHER;
EVP_CIPHER_CTX *EVP_CIPHER_CTX_new (void);
void EVP_CIPHER_CTX_free (EVP_CIPHER_CTX *c);
const EVP_CIPHER *EVP_aes_128_ccm (void);
int EVP_CIPHER_CTX_ctrl (EVP_CIPHER_CTX *c, int type, int arg, void *p);
int EVP_CipherInit_ex (EVP_CIPHER_CTX *c, const EVP_CIPHER *t, void *e, const u8 *key, const u8 *iv, int enc);
int EVP_CipherUpdate (EVP_CIPHER_CTX *c, u8 *out, int *outl, const u8 *in, int inl);
unsigned char *EVP_Q_mac (void *ctx, const char *name, const char *propq, const char *sub, const void *params,
	const void *key, size_t keylen, const u8 *data, size_t len, u8 *out, size_t outsize, size_t *outlen);
#define CCM_SET_IVLEN   0x9
#define CCM_GET_TAG     0x10
#define CCM_SET_TAG     0x11

static int ccm (int enc, const u8 *key, const u8 *nonce, const u8 *aad, u32 aad_len, u8 *data, u32 len, u8 *mic)
{
	EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
	u8 out[2048];
	int n, ok;

	ok = len <= sizeof(out) && EVP_CipherInit_ex(c, EVP_aes_128_ccm(), NULL, NULL, NULL, enc) &&
	     EVP_CIPHER_CTX_ctrl(c, CCM_SET_IVLEN, 13, NULL) && EVP_CIPHER_CTX_ctrl(c, CCM_SET_TAG, 8, enc ? NULL : mic) &&
	     EVP_CipherInit_ex(c, NULL, NULL, key, nonce, enc) && EVP_CipherUpdate(c, NULL, &n, NULL, (int)len) &&
	     EVP_CipherUpdate(c, NULL, &n, aad, (int)aad_len);
	if (ok && EVP_CipherUpdate(c, out, &n, data, (int)len) <= 0)
		ok = -1;
	if (ok > 0 && enc)
		ok = EVP_CIPHER_CTX_ctrl(c, CCM_GET_TAG, 8, mic);
	EVP_CIPHER_CTX_free(c);
	if (ok > 0)
		memcpy(data, out, len);
	else if (ok < 0)
		memset(data, 0, len);           /* as CNG may: nothing of a refused frame is left */
	return ok > 0 ? 0 : ok < 0 ? -EBADMSG : -EIO;
}

int rtwk_crypto_ready (void) { return 1; }
int rtwk_aes_ccm_encrypt (const uint8_t *k, const uint8_t *n, const uint8_t *a, uint32_t al, uint8_t *d, uint32_t l,
	uint8_t *m) { return ccm(1, k, n, a, al, d, l, m); }
int rtwk_aes_ccm_decrypt (const uint8_t *k, const uint8_t *n, const uint8_t *a, uint32_t al, uint8_t *d, uint32_t l,
	const uint8_t *m) { u8 t[8]; memcpy(t, m, 8); return ccm(0, k, n, a, al, d, l, t); }
int rtwk_aes_cmac (const uint8_t *k, const uint8_t *d, uint32_t l, uint8_t *m)
{
	size_t n;

	return EVP_Q_mac(NULL, "CMAC", NULL, "AES-128-CBC", NULL, k, 16, d, l, m, 16, &n) && n == 16 ? 0 : -EIO;
}

/* ---- the rest of the driver (skbuff.c is the real one) ---- */
void *malloc (size_t n);
void *calloc (size_t n, size_t m);
void free (void *p);
void *rtwk_alloc (size_t n, int zero) { return zero ? calloc(1, n) : malloc(n); }
void rtwk_free (void *p) { free(p); }
uint64_t rtwk_time_ns (void) { static u64 t; return t += NSEC_PER_MSEC; }
void rtw_printk (int level, const char *fmt, ...) { }
u32 get_random_u32 (void) { return 4; }
void linuxkpi_wiphy_delayed_work_queue (struct wiphy *w, struct wiphy_delayed_work *d, unsigned long t) { }
struct sk_buff *mac_mlme_frame (struct mac_hw *m, u16 stype, unsigned int len, u8 **body) { return NULL; }
int mac_tx_mgmt (struct mac_hw *m, struct sk_buff *s, struct mac_sta *sta, u32 flags, enum mac_txt txt) { return 0; }

/* ---- the frames ---- */
#define DEAUTH  0x00c0
#define ACTION  0x00d0
enum form {
	SEALED,         /* as on the air */
	OPENED,         /* the body decrypted by the chip, CCMP header and MIC left as received */
	BAD_MIC,        /* sealed with another key */
	CLEAR_FORGED,   /* clear text with a made-up MIC */
};
static const u8 me[6] = { 0x00, 0xe0, 0x4c, 0x88, 0x52, 0xbe }, ap[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const u8 bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static struct mac_hw mh;
static struct mac_key *ptk, *igtk;      /* the key bytes come after the struct */
struct rtw_link_stats mac_st;
static int fails, checks;
static u64 pn;

#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static u8 buf[256];
static struct sk_buff skb;

static void frame (u16 fc, const u8 *da, unsigned int len, u32 flags)
{
	memset(&skb, 0, sizeof(skb));
	put_unaligned_le16(fc, buf);
	memcpy(buf + 4, da, 6);
	memcpy(buf + 10, ap, 6);
	memcpy(buf + 16, ap, 6);
	put_unaligned_le16(0x1230, buf + 22);
	skb.head = skb.data = buf;
	skb.len = len;
	skb_set_tail_pointer(&skb, len);
	IEEE80211_SKB_RXCB(&skb)->flag = flags;
}

/* a protected unicast frame with packet number n goes through mac_pmf_rx(); on success the body must be the plain one */
static bool rx (u16 fc, const u8 *body, unsigned int blen, enum form how, u64 n, u32 flags)
{
	static const u8 other[16] = { 1, 2, 3 };
	u8 *b = buf + MAC_HDR_LEN + CCMP_HDR_LEN;
	unsigned int len = MAC_HDR_LEN + CCMP_HDR_LEN + blen + CCMP_MIC_LEN;

	memset(buf, 0, sizeof(buf));
	frame(fc | FC_PROTECTED, me, len, flags);
	buf[24] = (u8)n; buf[25] = (u8)(n >> 8); buf[27] = CCMP_EXT_IV; buf[28] = (u8)(n >> 16);
	memcpy(b, body, blen);
	if (how == CLEAR_FORGED)
		memset(b + blen, 0xa5, CCMP_MIC_LEN);
	else
		CHECK(pmf_ccmp_seal(how == BAD_MIC ? other : ptk->conf.key, buf, blen) == 0);
	if (how == OPENED)
		memcpy(b, body, blen);
	if (!mac_pmf_rx(&mh, &skb))
		return false;
	CHECK(skb.len == MAC_HDR_LEN + blen && !memcmp(skb.data + MAC_HDR_LEN, body, blen));
	CHECK(get_unaligned_le16(skb.data) == fc && !memcmp(skb.data + 4, me, 6) && !memcmp(skb.data + 10, ap, 6));
	return true;
}

static bool rx_group (bool good, u64 ipn, u32 flags)
{
	unsigned int len = MAC_HDR_LEN + 2 + MMIE_LEN;
	u8 *m = buf + MAC_HDR_LEN + 2;

	memset(buf, 0, sizeof(buf));
	frame(DEAUTH, bcast, len, flags);
	buf[MAC_HDR_LEN] = 3;
	m[0] = EID_MMIE; m[1] = MMIE_LEN - 2; m[2] = 4; m[4] = (u8)ipn;
	CHECK(pmf_bip_mic(igtk->conf.key, buf, len, m + 10) == 0);
	if (!good)
		m[10] ^= 1;
	if (!mac_pmf_rx(&mh, &skb))
		return false;
	CHECK(skb.len == MAC_HDR_LEN + 2);
	return true;
}

int main (void)
{
	static const u8 reason[2] = { 3, 0 }, saq[4] = { 8, 0, 0x12, 0x34 };
	static const u32 flag[2] = { 0, RX_FLAG_DECRYPTED };
	u64 mic, before;

	CHECK(rtw_linux_set_pmf(RTW_PMF_SAE) == RTW_PMF_SAE);   /* with the self-tests: J.6.4 CCMP, BIP */
	ptk = calloc(1, sizeof(*ptk) + 16);
	igtk = calloc(1, sizeof(*igtk) + 16);
	memset(ptk->conf.key, 0x31, 16);
	memset(igtk->conf.key, 0x44, 16);
	mh.conn.mfp = true;
	mh.conn.ptk = ptk;
	mh.conn.igtk[0] = igtk;

	for (int i = 0; i < 2; i++) {
		/* genuine frames, still cipher text whatever the flag says */
		CHECK(rx(DEAUTH, reason, 2, SEALED, ++pn, flag[i]));
		CHECK(rx(ACTION, saq, 4, SEALED, ++pn, flag[i]));
		CHECK(rx(DEAUTH | FC_RETRY, reason, 2, SEALED, ++pn, flag[i]));
		CHECK(ptk->rx_pn[MAC_PN_MGMT] == pn);
		/* the same one again */
		before = mac_st.mgmt_dropped_mic;
		CHECK(!rx(ACTION, saq, 4, SEALED, pn, flag[i]));
		CHECK(mac_st.mgmt_dropped_mic == before);
		/* forged: dropped, counted, and the packet number does not move on */
		mic = mac_st.mgmt_dropped_mic;
		CHECK(!rx(DEAUTH, reason, 2, BAD_MIC, pn + 1000, flag[i]));
		CHECK(!rx(DEAUTH, reason, 2, CLEAR_FORGED, pn + 1000, flag[i]));
		CHECK(!rx(ACTION, saq, 4, CLEAR_FORGED, pn + 1000, flag[i]));
		CHECK(mac_st.mgmt_dropped_mic == mic + 3 && ptk->rx_pn[MAC_PN_MGMT] == pn);
		/* group addressed (BIP) */
		CHECK(rx_group(true, 1 + 2 * i, flag[i]));
		CHECK(!rx_group(false, 2 + 2 * i, flag[i]));
		CHECK(mac_st.mgmt_dropped_mic == mic + 4 && igtk->rx_pn[0] == 1 + 2 * i);
	}
	/* the body really decrypted by the chip: not decrypted a second time; without the flag it is a forgery */
	CHECK(rx(DEAUTH, reason, 2, OPENED, ++pn, RX_FLAG_DECRYPTED));
	CHECK(rx(ACTION, saq, 4, OPENED, ++pn, RX_FLAG_DECRYPTED));
	CHECK(!rx(ACTION, saq, 4, OPENED, pn + 1, 0));

	/* an unprotected disconnection posing as decrypted */
	before = mac_st.mgmt_dropped_unprot;
	frame(DEAUTH, me, MAC_HDR_LEN + 2, RX_FLAG_DECRYPTED);
	CHECK(!mac_pmf_rx(&mh, &skb) && mac_st.mgmt_dropped_unprot == before + 1);

	printf("%d checks, %d failed\n%s\n", checks, fails, fails ? "FAIL" : "PASS");
	free(ptk);
	free(igtk);
	return fails != 0;
}
