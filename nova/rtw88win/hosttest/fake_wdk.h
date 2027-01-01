/* rtw88win host tests: what fake_wdk.c records and can inject (plain C types: the test programs include it). */
#pragma once
#include <stdint.h>

struct fake_cmd {
	uint8_t cmd, write, fn, block, incr;
	uint32_t addr, count, len;
	int32_t status;
};
#define FAKE_LOG_MAX 4096
extern struct fake_cmd fake_log[FAKE_LOG_MAX];
extern unsigned fake_log_n;            /* commands since the last reset (the log keeps the first FAKE_LOG_MAX) */

struct fake_stats {
	unsigned requests, cmd52, cmd53, cmd53_tail, bad_requests, concurrent, opened, initialized, dereferences;
	unsigned callbacks, acks, spurious_acks, callback_without_ack, masked_while_pending, int_enable_sets;
	unsigned injected;
	int inject_cmd_fail;            /* > 0: the n-th next CMD52/CMD53 fails with STATUS_IO_TIMEOUT */
	int inject_r5_error;            /* > 0: the n-th next CMD52 comes back with the R5 ERROR flag */
	int inject_property_fail;       /* > 0: the n-th next function block length set fails */
	int pool_live, mdl_live;
};
extern struct fake_stats fk;
extern uint8_t fake_irql;
void fake_sdbus_deliver (void);
