// SPDX-License-Identifier: BSD-3-Clause
/* SAE (IEEE 802.11-2020 12.4, group 19) for the host tests: the OS's part and the access point's part. The driver
   itself computes nothing of SAE; both sides here are this code, checked against the standard's vectors. */
#pragma once
#include <stddef.h>
#include <stdint.h>

struct sae_peer {
	uint8_t pwe[64], rnd[32], scalar[32], element[64];
	uint8_t kck[32], pmk[32], pmkid[16];
	uint8_t peer_scalar[32], peer_element[64];
};
void sae_pwe_hnp (uint8_t pwe[64], const uint8_t *mac1, const uint8_t *mac2, const char *pw);
void sae_pwe_h2e (uint8_t pwe[64], const uint8_t *mac1, const uint8_t *mac2, const char *ssid, const char *pw,
	const char *pwid);
void sae_commit (struct sae_peer *p, const uint8_t *rnd, const uint8_t *mask);  /* from p->pwe; NULL: random */
int sae_process (struct sae_peer *p, const uint8_t *scalar, const uint8_t *element, const uint8_t *salt, size_t salt_len);
void sae_confirm (const struct sae_peer *p, int peers, uint16_t send_confirm, uint8_t out[32]);
int sae_vectors (void);                         /* number of vectors that do not match */
void tst_ptk (const uint8_t *pmk, uint8_t tk[16]);      /* a stand-in for the 4-way handshake's key derivation */
int tst_ccm (int seal, const uint8_t *k, const uint8_t *nonce, const uint8_t *aad, uint32_t alen, uint8_t *data,
	uint32_t len, uint8_t *mic);
void tst_cmac (const uint8_t *k, const uint8_t *d, uint32_t len, uint8_t mac[16]);
