// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win host tests, transport part: the real driver/sdio.c (rtwk_sdio_*) and compat/sdio.c (the Linux sdio_func
 * API rtw88 uses) over the fake sdbus (fake_wdk.c) and the simulated chip. Compiled with the Linux-side headers, so
 * it can build a struct sdio_func like compat/sdio.c's probe does. The scratch area is WLAN MAC register space at
 * 0x8000-0xFFFF (17-bit address 0x18000 and up), which the simulator keeps as plain bytes.
 */
#include <rtw/linux.h>
#include <rtw/glue.h>
#include <linux/mmc/sdio_func.h>
#include "fake_wdk.h"

int host_printf (const char *fmt, ...);   /* stdio: compat maps printf to the driver log */

void sim_chip_on (void);
int harness_map (void);
void *harness_os_func (void);

static int checks, failures;
#define CHK(c) do { checks++; if (!(c)) { failures++; host_printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define SCRATCH 0x18000u

static u8 pat (unsigned i, unsigned seed) { return (u8)(i * 31 + seed * 7 + 1); }

/* the commands logged since mark */
static unsigned mark;
static void mark_log (void) { mark = fake_log_n; }
static unsigned logged (void) { return fake_log_n - mark; }
static const struct fake_cmd *cmd (unsigned i) { return &fake_log[mark + i]; }

static void test_direct (void *os)
{
	static u8 w[9 * 512], r[9 * 512];
	u8 v;
	unsigned len, k, tails = fk.cmd53_tail;
	int ok = 1;

	host_printf("transport: rtwk_sdio_* (driver/sdio.c) against the fake sdbus\n");
	CHK(rtwk_sdio_set_block_size(os, 512) == 0);

	/* CMD52 */
	mark_log();
	CHK(rtwk_sdio_rw_direct(os, 1, 1, SCRATCH, 0x5a, NULL) == 0);
	CHK(rtwk_sdio_rw_direct(os, 1, 0, SCRATCH, 0, &v) == 0 && v == 0x5a);
	CHK(logged() == 2 && cmd(0)->cmd == 52 && cmd(0)->write && cmd(0)->fn == 1 && cmd(0)->addr == SCRATCH &&
	    cmd(1)->cmd == 52 && !cmd(1)->write);

	/* CMD53 byte mode, every length 1..512 (1-3 byte tails included), written and read back */
	for (len = 1; len <= 512 && ok; len++) {
		for (k = 0; k < len; k++)
			w[k] = pat(k, len);
		memset(r, 0, len);
		mark_log();
		ok &= rtwk_sdio_rw_extended(os, 1, 1, SCRATCH, 1, 0, w, len) == 0;
		ok &= rtwk_sdio_rw_extended(os, 1, 0, SCRATCH, 1, 0, r, len) == 0;
		ok &= !memcmp(w, r, len);
		ok &= logged() == 2 && cmd(0)->cmd == 53 && cmd(0)->write && !cmd(0)->block && cmd(0)->incr &&
		      cmd(0)->count == (len & 0x1ff) && cmd(0)->len == len && !cmd(1)->write && cmd(1)->len == len;
		if (!ok)
			host_printf("  byte mode failed at %u\n", len);
	}
	CHK(ok);
	CHK(fk.cmd53_tail - tails == 2 * (512 - 128));        /* the lengths that are not whole words, both ways */

	/* CMD53 block mode, 1..9 blocks of 512 (the reserved-page packets are up to 9) */
	for (k = 1, ok = 1; k <= 9; k++) {
		unsigned i, n = k * 512;

		for (i = 0; i < n; i++)
			w[i] = pat(i, k + 1000);
		mark_log();
		ok &= rtwk_sdio_rw_extended(os, 1, 1, SCRATCH, 1, 1, w, n) == 0;
		ok &= rtwk_sdio_rw_extended(os, 1, 0, SCRATCH, 1, 1, r, n) == 0;
		ok &= !memcmp(w, r, n) && logged() == 2 && cmd(0)->block && cmd(0)->count == k && cmd(0)->len == n;
	}
	CHK(ok);

	/* lengths the driver refuses before anything is sent */
	mark_log();
	CHK(rtwk_sdio_rw_extended(os, 1, 1, SCRATCH, 1, 1, w, 700) == -22);       /* block, not whole blocks */
	CHK(rtwk_sdio_rw_extended(os, 1, 1, SCRATCH, 1, 0, w, 513) == -22);       /* byte mode above 512 */
	CHK(rtwk_sdio_rw_extended(os, 1, 1, SCRATCH, 1, 1, w, 512 * 512) == -22); /* more than 511 blocks */
	CHK(rtwk_sdio_rw_extended(os, 1, 1, SCRATCH, 1, 0, w, 0) == -5);
	CHK(logged() == 0);

	/* above PASSIVE_LEVEL: refused, nothing submitted (Linux would sleep in sdio_claim_host there) */
	mark_log();
	fake_irql = 2;
	CHK(rtwk_sdio_rw_direct(os, 1, 0, SCRATCH, 0, &v) == -5);
	CHK(rtwk_sdio_rw_extended(os, 1, 0, SCRATCH, 1, 0, r, 4) == -5);
	fake_irql = 0;
	CHK(logged() == 0);

	/* errors: a timed-out command and an R5 error flag fail that call only; no retry in the transport */
	fk.inject_cmd_fail = 1;
	CHK(rtwk_sdio_rw_extended(os, 1, 0, SCRATCH, 1, 0, r, 8) == -5);
	CHK(rtwk_sdio_rw_extended(os, 1, 0, SCRATCH, 1, 0, r, 8) == 0);
	fk.inject_cmd_fail = 1;
	CHK(rtwk_sdio_rw_direct(os, 1, 0, SCRATCH, 0, &v) == -5);
	fk.inject_r5_error = 1;
	CHK(rtwk_sdio_rw_direct(os, 1, 0, SCRATCH, 0, &v) == -5);
	CHK(rtwk_sdio_rw_direct(os, 1, 0, SCRATCH, 0, &v) == 0);
	fk.inject_property_fail = 1;
	CHK(rtwk_sdio_set_block_size(os, 512) == -5);
	CHK(rtwk_sdio_set_block_size(os, 512) == 0);
	CHK(fk.mdl_live == 0 && fk.bad_requests == 0);
}

/* compat/sdio.c: Linux sdio_io_rw_ext_helper splitting on top */
static void test_split (void *os)
{
	static struct mmc_host host;
	static struct mmc_card card;
	static struct sdio_func f;
	static u8 w[30000], r[30000];
	static const unsigned sizes[] = { 1, 2, 3, 4, 5, 31, 32, 33, 63, 511, 512, 513, 1000, 1024, 4144, 4608, 16000,
					  16383, 30000 };
	unsigned bs, si, i;
	int err;

	host_printf("transport: compat sdio_func API (Linux sdio_io_rw_ext_helper splitting)\n");
	memset(&f, 0, sizeof(f));
	host.max_blk_size = 512;
	host.max_blk_count = 511;
	host.max_req_size = 512 * 511;
	card.host = &host;
	card.cccr.multi_block = 1;
	f.card = &card;
	f.num = 1;
	f.max_blksize = 512;
	f.os_func = os;
	mutex_init(&f.host_lock);

	for (bs = 32; bs <= 512; bs *= 4) {             /* 32 makes 30000 bytes need more than 511 blocks */
		CHK(sdio_set_block_size(&f, bs) == 0 && f.cur_blksize == bs);
		for (si = 0; si < ARRAY_SIZE(sizes); si++) {
			unsigned s = sizes[si], sum = 0, addr = SCRATCH, blocks_done = 0, n;
			int ok = 1, in_bytes = 0;

			if (SCRATCH - 0x10000 + s > 0x10000)
				continue;
			for (i = 0; i < s; i++)
				w[i] = pat(i, s + bs);
			mark_log();
			sdio_claim_host(&f);
			ok &= sdio_memcpy_toio(&f, SCRATCH, w, (int)s) == 0;
			sdio_release_host(&f);
			n = logged();
			for (i = 0; i < n && i < FAKE_LOG_MAX; i++) {
				const struct fake_cmd *c = cmd(i);

				ok &= c->cmd == 53 && c->write && c->incr && c->addr == addr;
				if (c->block) {
					ok &= !in_bytes && c->count >= 1 && c->count <= 511 && c->len == c->count * bs;
					blocks_done += c->count;
				} else {
					in_bytes = 1;   /* byte chunks only after the blocks */
					ok &= c->len >= 1 && c->len <= 512;
				}
				sum += c->len;
				addr += c->len;
			}
			/* Linux: one byte-mode transfer up to 512 bytes; above that whole blocks, then the rest */
			ok &= sum == s && blocks_done == (s > 512 ? s / bs : 0);
			memset(r, 0, s);
			ok &= sdio_memcpy_fromio(&f, r, SCRATCH, (int)s) == 0 && !memcmp(w, r, s);
			if (!ok) {
				host_printf("  split failed: block %u, size %u (%u commands, bad %u)\n", bs, s, n, fk.bad_requests);
				for (i = 0; i < n && i < 4; i++)
					host_printf("    cmd%u %s blk %u count %u len %u addr %#x st %#x\n", cmd(i)->cmd,
						    cmd(i)->write ? "w" : "r", cmd(i)->block, cmd(i)->count, cmd(i)->len,
						    cmd(i)->addr, (unsigned)cmd(i)->status);
			}
			CHK(ok);
		}
	}
	CHK(sdio_set_block_size(&f, 512) == 0);
	CHK(sdio_align_size(&f, 1) == 4 && sdio_align_size(&f, 512) == 512 && sdio_align_size(&f, 513) == 1024 &&
	    sdio_align_size(&f, 4144) == 4608);

	/* 2- and 4-byte registers through CMD53: sdio_readw/writew send a 2-byte byte-mode transfer */
	mark_log();
	sdio_writew(&f, 0xbeef, SCRATCH + 0x100, &err);
	CHK(!err && sdio_readw(&f, SCRATCH + 0x100, &err) == 0xbeef && !err);
	CHK(logged() == 2 && cmd(0)->len == 2 && !cmd(0)->block);
	sdio_writel(&f, 0x12345678, SCRATCH + 0x104, &err);
	CHK(!err && sdio_readl(&f, SCRATCH + 0x104, &err) == 0x12345678 && !err);
	/* a FIFO-style transfer keeps its address (OP code 0) */
	mark_log();
	CHK(sdio_writesb(&f, SCRATCH + 0x200, w, 64) == 0);
	CHK(logged() == 1 && cmd(0)->incr == 0 && cmd(0)->len == 64);
	/* a failure reaches the caller as an error (rtw88 logs and goes on) */
	fk.inject_cmd_fail = 2;                         /* the second command of the transfer */
	CHK(sdio_memcpy_toio(&f, SCRATCH, w, 1024 + 100) == -5);
	CHK(fk.mdl_live == 0 && fk.bad_requests == 0);
}

void transport_tests (int *n_checks, int *n_failures)
{
	void *os;

	CHK(harness_map() == 0);
	sim_chip_on();          /* these reach the MAC's registers without the driver's power sequence */
	os = harness_os_func();
	CHK(fk.opened == 1 && fk.initialized == 1);
	test_direct(os);
	test_split(os);
	host_printf("transport: %d checks, %d failures; %u requests, %u CMD53 with a byte tail\n", checks, failures,
	       fk.requests, fk.cmd53_tail);
	*n_checks += checks;
	*n_failures += failures;
}
