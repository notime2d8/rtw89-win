// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win host tests: the rtwk_* primitives (compat/include/rtw/os.h) on Linux user space, in place of the
 * KMDF driver layer (driver/os.c, driver/sdio.c). The SDIO ones are in sim8821cs.c.
 *
 * Spin locks are test-and-set on the 8-byte slot the Linux side reserves; mutexes are pthread mutexes in their
 * 64-byte slot; events and timers keep a pointer to a heap object in their slot. One timer thread runs every
 * timer callback, one at a time, like DPCs on one CPU. IRQL is always 0 here.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../port/compat/include/rtw/os.h"
#include "host.h"

/* ---- memory ---- */
void *rtwk_alloc (size_t size, int zero)
{
	uint8_t *p = aligned_alloc(64, ((size + 64 + 63) / 64) * 64);

	if (!p)
		return NULL;
	*(size_t *)p = size;
	if (zero)
		memset(p + 64, 0, size);
	else
		memset(p + 64, 0xA5, size);   /* uninitialised memory is not zero, as in the kernel */
	return p + 64;
}

void rtwk_free (void *p)
{
	if (p)
		free((uint8_t *)p - 64);
}

size_t rtwk_alloc_size (void *p)
{
	return *(size_t *)((uint8_t *)p - 64);
}

/* ---- spin locks ---- */
uint8_t rtwk_spin_lock (uint64_t *lock)
{
	while (__atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE))
		sched_yield();
	return 0;
}

uint8_t rtwk_spin_lock_irq (uint64_t *lock)
{
	return rtwk_spin_lock(lock);
}

void rtwk_spin_unlock (uint64_t *lock, uint8_t old)
{
	(void)old;
	__atomic_store_n(lock, 0, __ATOMIC_RELEASE);
}

/* ---- mutex ---- */
_Static_assert(sizeof(pthread_mutex_t) <= RTWK_MUTEX_SIZE, "mutex slot");

void rtwk_mutex_init (void *m)
{
	pthread_mutexattr_t a;

	pthread_mutexattr_init(&a);
	pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
	pthread_mutex_init(m, &a);
}

void rtwk_mutex_lock (void *m)
{
	if (pthread_mutex_lock(m) == EDEADLK)
		host_fail("mutex locked twice by one thread");
}

int rtwk_mutex_trylock (void *m)
{
	return pthread_mutex_trylock(m) == 0;
}

void rtwk_mutex_unlock (void *m)
{
	if (pthread_mutex_unlock(m))
		host_fail("mutex unlocked by a thread that does not hold it");
}

int rtwk_mutex_is_locked (void *m)
{
	if (pthread_mutex_trylock(m) == 0) {
		pthread_mutex_unlock(m);
		return 0;
	}
	return 1;
}

/* ---- events ---- */
struct hev {
	pthread_mutex_t m;
	pthread_cond_t c;
	int state, notification;
};

static struct hev *ev (void *e)
{
	return *(struct hev **)e;
}

void rtwk_event_init (void *e, int notification)
{
	struct hev *h = calloc(1, sizeof(*h));

	pthread_mutex_init(&h->m, NULL);
	pthread_cond_init(&h->c, NULL);
	h->notification = notification;
	*(struct hev **)e = h;
}

void rtwk_event_set (void *e)
{
	struct hev *h = ev(e);

	pthread_mutex_lock(&h->m);
	h->state = 1;
	pthread_cond_broadcast(&h->c);
	pthread_mutex_unlock(&h->m);
}

void rtwk_event_clear (void *e)
{
	struct hev *h = ev(e);

	pthread_mutex_lock(&h->m);
	h->state = 0;
	pthread_mutex_unlock(&h->m);
}

int rtwk_event_state (void *e)
{
	return ev(e)->state;
}

int rtwk_event_wait (void *e, int64_t timeout_us)
{
	struct hev *h = ev(e);
	struct timespec ts;
	int ret = 1;

	clock_gettime(CLOCK_REALTIME, &ts);
	if (timeout_us >= 0) {
		ts.tv_sec += timeout_us / 1000000;
		ts.tv_nsec += (timeout_us % 1000000) * 1000;
		if (ts.tv_nsec >= 1000000000) {
			ts.tv_sec++;
			ts.tv_nsec -= 1000000000;
		}
	}
	pthread_mutex_lock(&h->m);
	while (!h->state) {
		if (timeout_us < 0)
			pthread_cond_wait(&h->c, &h->m);
		else if (pthread_cond_timedwait(&h->c, &h->m, &ts) == ETIMEDOUT) {
			ret = h->state;
			break;
		}
	}
	if (h->state && !h->notification)
		h->state = 0;
	pthread_mutex_unlock(&h->m);
	return ret;
}

/* ---- threads ---- */
struct hthr {
	pthread_t t;
	void (*fn)(void *);
	void *ctx;
};

static void *thr_main (void *a)
{
	struct hthr *t = a;

	t->fn(t->ctx);
	return NULL;
}

void *rtwk_thread_start (void (*fn)(void *ctx), void *ctx)
{
	struct hthr *t = calloc(1, sizeof(*t));

	t->fn = fn;
	t->ctx = ctx;
	if (pthread_create(&t->t, NULL, thr_main, t)) {
		free(t);
		return NULL;
	}
	return t;
}

void rtwk_thread_set_priority (void *thread, int priority)
{
	(void)thread;
	(void)priority;
}

void rtwk_thread_join (void *thread)
{
	struct hthr *t = thread;

	pthread_join(t->t, NULL);
	free(t);
}

int rtwk_current_irql (void)
{
	return 0;
}

void *rtwk_current_thread (void)
{
	return (void *)(uintptr_t)pthread_self();
}

/* ---- timers: one thread runs them all ---- */
struct htimer {
	void (*fn)(void *);
	void *ctx;
	uint64_t due_ns;
	int armed;
	struct htimer *next;
};
static pthread_mutex_t tm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tm_cond = PTHREAD_COND_INITIALIZER;
static struct htimer *tm_list;
static int tm_running_cb;
static pthread_t tm_thread;
static int tm_started;

static void *tm_main (void *a)
{
	(void)a;
	pthread_mutex_lock(&tm_lock);
	for (;;) {
		struct htimer *t, *best = NULL;
		uint64_t now = rtwk_time_ns();

		for (t = tm_list; t; t = t->next)
			if (t->armed && (!best || t->due_ns < best->due_ns))
				best = t;
		if (best && best->due_ns <= now) {
			best->armed = 0;
			tm_running_cb = 1;
			pthread_mutex_unlock(&tm_lock);
			best->fn(best->ctx);
			pthread_mutex_lock(&tm_lock);
			tm_running_cb = 0;
			pthread_cond_broadcast(&tm_cond);
			continue;
		}
		if (best) {
			struct timespec ts;
			uint64_t wait = best->due_ns - now;

			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_sec += wait / 1000000000ull;
			ts.tv_nsec += wait % 1000000000ull;
			if (ts.tv_nsec >= 1000000000) {
				ts.tv_sec++;
				ts.tv_nsec -= 1000000000;
			}
			pthread_cond_timedwait(&tm_cond, &tm_lock, &ts);
		} else {
			pthread_cond_wait(&tm_cond, &tm_lock);
		}
	}
	return NULL;
}

void rtwk_timer_init (void *t, void (*fn)(void *ctx), void *ctx)
{
	struct htimer *h = calloc(1, sizeof(*h));

	h->fn = fn;
	h->ctx = ctx;
	pthread_mutex_lock(&tm_lock);
	if (!tm_started) {
		tm_started = 1;
		pthread_create(&tm_thread, NULL, tm_main, NULL);
	}
	h->next = tm_list;
	tm_list = h;
	pthread_mutex_unlock(&tm_lock);
	*(struct htimer **)t = h;
}

void rtwk_timer_arm (void *t, uint64_t due_us)
{
	struct htimer *h = *(struct htimer **)t;

	pthread_mutex_lock(&tm_lock);
	h->due_ns = rtwk_time_ns() + due_us * 1000ull / host_speedup();
	h->armed = 1;
	pthread_cond_broadcast(&tm_cond);
	pthread_mutex_unlock(&tm_lock);
}

int rtwk_timer_cancel (void *t)
{
	struct htimer *h = *(struct htimer **)t;
	int was;

	pthread_mutex_lock(&tm_lock);
	was = h->armed;
	h->armed = 0;
	pthread_mutex_unlock(&tm_lock);
	return was;
}

void rtwk_timer_sync (void)
{
	pthread_mutex_lock(&tm_lock);
	while (tm_running_cb && !pthread_equal(pthread_self(), tm_thread))
		pthread_cond_wait(&tm_cond, &tm_lock);
	pthread_mutex_unlock(&tm_lock);
}

/* ---- time ---- */
uint64_t rtwk_time_ns (void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void rtwk_udelay (uint32_t us)
{
	(void)us;                       /* the simulated chip answers at once */
}

void rtwk_usleep (uint64_t us)
{
	us /= host_speedup();
	if (us)
		usleep((useconds_t)us);
	else
		sched_yield();
}

uint32_t rtwk_random (void)
{
	return (uint32_t)rand();
}

/* ---- log ---- */
void rtwk_log (int level, const char *msg)
{
	host_log(level, msg);
}

void rtwk_bugcheck (int line)
{
	fprintf(stderr, "BUG() at line %d\n", line);
	abort();
}

/* ---- firmware: <RTW_FW_DIR>/<basename> ---- */
int rtwk_firmware_load (const char *name, void **data, size_t *size)
{
	const char *base = strrchr(name, '/');
	const char *dir = getenv("RTW_FW_DIR");
	char path[1024];
	FILE *f;
	long n;
	void *p;

	snprintf(path, sizeof(path), "%s/%s", dir ? dir : "../firmware", base ? base + 1 : name);
	f = fopen(path, "rb");
	if (!f)
		return -2;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	p = rtwk_alloc((size_t)n, 0);
	if (fread(p, 1, (size_t)n, f) != (size_t)n) {
		fclose(f);
		rtwk_free(p);
		return -5;
	}
	fclose(f);
	*data = p;
	*size = (size_t)n;
	return 0;
}

#ifndef SIM_TRANSPORT  /* with the transport, driver/sdio.c has these */
/* ---- DMA and PCI: as driver/sdio.c (plain memory, no PCI) ---- */
void *rtwk_dma_alloc (size_t size, uint64_t *dma) { *dma = 0; return rtwk_alloc(size, 1); }
void rtwk_dma_free (void *va) { rtwk_free(va); }
void *rtwk_dma_heap_alloc (size_t size) { (void)size; return NULL; }
void rtwk_dma_heap_free (void *va) { (void)va; }
int rtwk_dma_lookup (const void *va, uint64_t *dma) { (void)va; *dma = 0; return -1; }
void rtwk_dma_sync (const void *va, size_t size, int to_device) { (void)va; (void)size; (void)to_device; }
uint32_t rtwk_pci_cfg_read (void *d, uint32_t o, void *b, uint32_t l) { (void)d; (void)o; memset(b, 0, l); return 0; }
uint32_t rtwk_pci_cfg_write (void *d, uint32_t o, const void *b, uint32_t l) { (void)d; (void)o; (void)b; (void)l; return 0; }

#endif

/* ---- crypto: OpenSSL in place of the kernel's CNG (driver/crypto.c) ---- */
#include "sae_peer.h"
int rtwk_crypto_ready (void) { return 1; }

int rtwk_aes_ccm_encrypt (const uint8_t *k, const uint8_t *n, const uint8_t *a, uint32_t al, uint8_t *d, uint32_t l,
	uint8_t *m)
{
	return tst_ccm(1, k, n, a, al, d, l, m);
}

int rtwk_aes_ccm_decrypt (const uint8_t *k, const uint8_t *n, const uint8_t *a, uint32_t al, uint8_t *d, uint32_t l,
	const uint8_t *m)
{
	uint8_t t[8];

	memcpy(t, m, 8);
	return tst_ccm(0, k, n, a, al, d, l, t);
}

int rtwk_aes_cmac (const uint8_t *k, const uint8_t *d, uint32_t l, uint8_t *m)
{
	tst_cmac(k, d, l, m);
	return 0;
}
