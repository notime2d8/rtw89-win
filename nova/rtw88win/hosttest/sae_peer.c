// SPDX-License-Identifier: BSD-3-Clause
/* See sae_peer.h. OpenSSL's big numbers and P-256; written from the standard. */
#include <stdlib.h>
#include <string.h>
#include <openssl/bn.h>
#include <openssl/cmac.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include "sae_peer.h"
#include "sae_vectors.h"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static __thread EC_GROUP *G;
static __thread BN_CTX *cx;
static __thread BIGNUM *P, *A, *B, *Q;

static void init (void)
{
	if (G)
		return;
	G = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
	cx = BN_CTX_new();
	P = BN_new(); A = BN_new(); B = BN_new(); Q = BN_new();
	EC_GROUP_get_curve(G, P, A, B, cx);
	EC_GROUP_get_order(G, Q, cx);
}

static void hmac (const void *k, size_t kl, const void *d, size_t dl, uint8_t out[32])
{
	unsigned n = 32;

	HMAC(EVP_sha256(), k, (int)kl, d, dl, out, &n);
}

/* 12.7.1.7.2 KDF-Hash-Length */
static void kdf (const uint8_t *k, size_t kl, const char *label, const uint8_t *ctx, size_t cl, uint8_t *out, unsigned bits)
{
	uint8_t m[256], h[32];
	size_t ll = strlen(label);

	for (unsigned i = 1; (i - 1) * 256 < bits; i++) {
		m[0] = (uint8_t)i; m[1] = 0;
		memcpy(m + 2, label, ll);
		memcpy(m + 2 + ll, ctx, cl);
		m[2 + ll + cl] = (uint8_t)bits; m[3 + ll + cl] = (uint8_t)(bits >> 8);
		hmac(k, kl, m, 4 + ll + cl, h);
		memcpy(out + (i - 1) * 32, h, 32);
	}
}

static void addrs (uint8_t o[12], const uint8_t *a, const uint8_t *b)
{
	int gt = memcmp(a, b, 6) > 0;

	memcpy(o, gt ? a : b, 6);
	memcpy(o + 6, gt ? b : a, 6);
}

static void put_xy (uint8_t o[64], const BIGNUM *x, const BIGNUM *y)
{
	BN_bn2binpad(x, o, 32);
	BN_bn2binpad(y, o + 32, 32);
}

static void put_pt (uint8_t o[64], const EC_POINT *p)
{
	BIGNUM *x = BN_new(), *y = BN_new();

	EC_POINT_get_affine_coordinates(G, p, x, y, cx);
	put_xy(o, x, y);
	BN_free(x); BN_free(y);
}

static EC_POINT *get_pt (const uint8_t i[64])
{
	BIGNUM *x = BN_bin2bn(i, 32, NULL), *y = BN_bin2bn(i + 32, 32, NULL);
	EC_POINT *p = EC_POINT_new(G);

	if (EC_POINT_set_affine_coordinates(G, p, x, y, cx) != 1) {
		EC_POINT_free(p);
		p = NULL;
	}
	BN_free(x); BN_free(y);
	return p;
}

/* x^3 + ax + b */
static void curve (BIGNUM *r, const BIGNUM *x)
{
	BN_mod_sqr(r, x, P, cx);
	BN_mod_add(r, r, A, P, cx);
	BN_mod_mul(r, r, x, P, cx);
	BN_mod_add(r, r, B, P, cx);
}

/* 12.4.4.2.2: hunting and pecking */
void sae_pwe_hnp (uint8_t pwe[64], const uint8_t *mac1, const uint8_t *mac2, const char *pw)
{
	uint8_t key[12], msg[128], seed[32], val[32], pb[32];
	size_t n = strlen(pw);
	BIGNUM *x, *g, *y;

	init();
	x = BN_new(); g = BN_new();
	addrs(key, mac1, mac2);
	BN_bn2binpad(P, pb, 32);
	memcpy(msg, pw, n);
	for (int c = 1; ; c++) {
		msg[n] = (uint8_t)c;
		hmac(key, 12, msg, n + 1, seed);
		kdf(seed, 32, "SAE Hunting and Pecking", pb, 32, val, 256);
		BN_bin2bn(val, 32, x);
		if (BN_cmp(x, P) >= 0)
			continue;
		curve(g, x);
		y = BN_mod_sqrt(NULL, g, P, cx);
		if (!y)
			continue;
		if (BN_is_odd(y) != (seed[31] & 1))
			BN_sub(y, P, y);
		put_xy(pwe, x, y);
		BN_free(y);
		break;
	}
	BN_free(x); BN_free(g);
}

/* 12.4.4.2.3 simplified SWU, z = -10 */
static EC_POINT *sswu (const uint8_t v[48])
{
	BIGNUM *u = BN_bin2bn(v, 48, NULL), *z = BN_new(), *zu2 = BN_new(), *t = BN_new(), *x = BN_new(), *g = BN_new(), *y;
	EC_POINT *p = EC_POINT_new(G);

	BN_nnmod(u, u, P, cx);
	BN_copy(z, P);
	BN_sub_word(z, 10);
	BN_mod_sqr(zu2, u, P, cx);
	BN_mod_mul(zu2, zu2, z, P, cx);
	BN_mod_sqr(t, zu2, P, cx);
	BN_mod_add(t, t, zu2, P, cx);           /* z^2 u^4 + z u^2 */
	if (BN_is_zero(t)) {
		BN_mod_mul(x, z, A, P, cx);
		BN_mod_inverse(x, x, P, cx);
		BN_mod_mul(x, x, B, P, cx);
	} else {
		BN_mod_inverse(t, t, P, cx);
		BN_add_word(t, 1);
		BN_mod_inverse(x, A, P, cx);
		BN_mod_mul(x, x, B, P, cx);
		BN_sub(x, P, x);
		BN_mod_mul(x, x, t, P, cx);     /* (-b/a)(1 + 1/t) */
	}
	curve(g, x);
	y = BN_mod_sqrt(NULL, g, P, cx);
	if (!y) {
		BN_mod_mul(x, x, zu2, P, cx);
		curve(g, x);
		y = BN_mod_sqrt(NULL, g, P, cx);
	}
	if (BN_is_odd(y) != BN_is_odd(u))
		BN_sub(y, P, y);
	EC_POINT_set_affine_coordinates(G, p, x, y, cx);
	BN_free(u); BN_free(z); BN_free(zu2); BN_free(t); BN_free(x); BN_free(g); BN_free(y);
	return p;
}

static void hkdf_expand (const uint8_t prk[32], const char *info, uint8_t out[48])
{
	uint8_t m[96], h[32];
	size_t n = strlen(info);

	memcpy(m, info, n);
	m[n] = 1;
	hmac(prk, 32, m, n + 1, h);
	memcpy(out, h, 32);
	memcpy(m, h, 32);
	memcpy(m + 32, info, n);
	m[32 + n] = 2;
	hmac(prk, 32, m, 33 + n, h);
	memcpy(out + 32, h, 16);
}

void sae_pwe_h2e (uint8_t pwe[64], const uint8_t *mac1, const uint8_t *mac2, const char *ssid, const char *pw,
	const char *pwid)
{
	uint8_t seed[32], v[48], m[128], a[12], zero[32] = { 0 };
	size_t n = strlen(pw), idl = pwid ? strlen(pwid) : 0;
	EC_POINT *p1, *p2;
	BIGNUM *val, *q1;

	init();
	memcpy(m, pw, n);
	memcpy(m + n, pwid ? pwid : "", idl);
	hmac(ssid, strlen(ssid), m, n + idl, seed);
	hkdf_expand(seed, "SAE Hash to Element u1 P1", v);
	p1 = sswu(v);
	hkdf_expand(seed, "SAE Hash to Element u2 P2", v);
	p2 = sswu(v);
	EC_POINT_add(G, p1, p1, p2, cx);
	addrs(a, mac1, mac2);
	hmac(zero, 32, a, 12, v);
	val = BN_bin2bn(v, 32, NULL);
	q1 = BN_dup(Q);
	BN_sub_word(q1, 1);
	BN_nnmod(val, val, q1, cx);
	BN_add_word(val, 1);
	EC_POINT_mul(G, p2, NULL, p1, val, cx);
	put_pt(pwe, p2);
	EC_POINT_free(p1); EC_POINT_free(p2); BN_free(val); BN_free(q1);
}

void sae_commit (struct sae_peer *p, const uint8_t *rnd, const uint8_t *mask)
{
	uint8_t m[32];
	BIGNUM *r, *k;
	EC_POINT *e;

	init();
	if (!rnd) {
		RAND_bytes(p->rnd, 32);
		RAND_bytes(m, 32);
		p->rnd[0] &= 0x7f;
		m[0] &= 0x7f;
	} else {
		memcpy(p->rnd, rnd, 32);
		memcpy(m, mask, 32);
	}
	r = BN_bin2bn(p->rnd, 32, NULL);
	k = BN_bin2bn(m, 32, NULL);
	e = get_pt(p->pwe);
	EC_POINT_mul(G, e, NULL, e, k, cx);
	EC_POINT_invert(G, e, cx);
	put_pt(p->element, e);
	BN_mod_add(r, r, k, Q, cx);
	BN_bn2binpad(r, p->scalar, 32);
	BN_free(r); BN_free(k); EC_POINT_free(e);
}

int sae_process (struct sae_peer *p, const uint8_t *scalar, const uint8_t *element, const uint8_t *salt, size_t salt_len)
{
	uint8_t zero[32] = { 0 }, xy[64], seed[32], sum[32], keys[64];
	EC_POINT *e, *pe;
	BIGNUM *s, *r;

	init();
	pe = get_pt(element);
	if (!pe)
		return -1;
	memcpy(p->peer_scalar, scalar, 32);
	memcpy(p->peer_element, element, 64);
	e = get_pt(p->pwe);
	s = BN_bin2bn(scalar, 32, NULL);
	r = BN_bin2bn(p->rnd, 32, NULL);
	EC_POINT_mul(G, e, NULL, e, s, cx);
	EC_POINT_add(G, e, e, pe, cx);
	EC_POINT_mul(G, e, NULL, e, r, cx);
	put_pt(xy, e);
	hmac(salt_len ? salt : zero, salt_len ? salt_len : 32, xy, 32, seed);
	BN_bin2bn(p->scalar, 32, r);
	BN_mod_add(r, r, s, Q, cx);
	BN_bn2binpad(r, sum, 32);
	kdf(seed, 32, "SAE KCK and PMK", sum, 32, keys, 512);
	memcpy(p->kck, keys, 32);
	memcpy(p->pmk, keys + 32, 32);
	memcpy(p->pmkid, sum, 16);
	BN_free(s); BN_free(r); EC_POINT_free(e); EC_POINT_free(pe);
	return 0;
}

/* the confirm we send, or (peers) the one the peer must send */
void sae_confirm (const struct sae_peer *p, int peers, uint16_t sc, uint8_t out[32])
{
	uint8_t m[2 + 192] = { (uint8_t)sc, (uint8_t)(sc >> 8) }, *own = m + 2 + (peers ? 96 : 0), *his = m + 2 + (peers ? 0 : 96);

	memcpy(own, p->scalar, 32);
	memcpy(own + 32, p->element, 64);
	memcpy(his, p->peer_scalar, 32);
	memcpy(his + 32, p->peer_element, 64);
	hmac(p->kck, 32, m, sizeof(m), out);
}

int sae_vectors (void)
{
	static const uint8_t a1[6] = { 0x4d, 0x3f, 0x2f, 0xff, 0xe3, 0x87 }, a2[6] = { 0xa5, 0xd8, 0xaa, 0x95, 0x8e, 0x3c };
	static const uint8_t b1[6] = { 0x00, 0x09, 0x5b, 0x66, 0xec, 0x1e }, b2[6] = { 0x00, 0x0b, 0x6b, 0xd9, 0x02, 0x46 };
	struct sae_peer p;
	uint8_t pwe[64];
	int bad = 0;

	sae_pwe_hnp(p.pwe, a1, a2, "mekmitasdigoat");
	sae_commit(&p, v_local_rand, v_local_mask);
	bad += memcmp(p.scalar, v_local_commit + 2, 32) != 0;
	bad += memcmp(p.element, v_local_commit + 34, 64) != 0;
	bad += sae_process(&p, v_peer_commit + 2, v_peer_commit + 34, NULL, 0) != 0;
	bad += memcmp(p.kck, v_kck, 32) != 0;
	bad += memcmp(p.pmk, v_pmk, 32) != 0;
	bad += memcmp(p.pmkid, v_pmkid, 16) != 0;
	sae_pwe_h2e(pwe, b1, b2, "byteme", "mekmitasdigoat", "psk4internet");
	bad += memcmp(pwe, v_pwe_19_x, 32) != 0;
	bad += memcmp(pwe + 32, v_pwe_19_y, 32) != 0;
	return bad;
}

void tst_ptk (const uint8_t *pmk, uint8_t tk[16])
{
	uint8_t h[32];

	hmac(pmk, 32, "test ptk", 8, h);
	memcpy(tk, h, 16);
}

/* AES-128-CCM, 13-byte nonce, 8-byte MIC, in place. 0, or -74 (-EBADMSG) when opening fails */
int tst_ccm (int seal, const uint8_t *k, const uint8_t *nonce, const uint8_t *aad, uint32_t alen, uint8_t *data,
	uint32_t len, uint8_t *mic)
{
	EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
	uint8_t none[1], *out = malloc(len + 16);
	int n, ok;

	EVP_CipherInit_ex(c, EVP_aes_128_ccm(), NULL, NULL, NULL, seal);
	EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_IVLEN, 13, NULL);
	EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 8, seal ? NULL : mic);
	EVP_CipherInit_ex(c, NULL, NULL, k, nonce, seal);
	EVP_CipherUpdate(c, NULL, &n, NULL, (int)len);
	EVP_CipherUpdate(c, NULL, &n, aad, (int)alen);
	ok = EVP_CipherUpdate(c, out, &n, len ? data : none, (int)len) > 0;
	if (seal) {
		EVP_CipherFinal_ex(c, out + n, &n);
		EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, 8, mic);
	}
	if (ok)
		memcpy(data, out, len);
	else
		memset(data, 0xdd, len);        /* like CNG: nothing useful is left */
	free(out);
	EVP_CIPHER_CTX_free(c);
	return ok ? 0 : -74;
}

void tst_cmac (const uint8_t *k, const uint8_t *d, uint32_t len, uint8_t mac[16])
{
	CMAC_CTX *c = CMAC_CTX_new();
	size_t n = 16;

	CMAC_Init(c, k, 16, EVP_aes_128_cbc(), NULL);
	CMAC_Update(c, d, len);
	CMAC_Final(c, mac, &n);
	CMAC_CTX_free(c);
}
