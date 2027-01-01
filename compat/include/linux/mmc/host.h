/*
 * rtw88win compat: struct mmc_host and mmc_card, as far as rtw88 sdio.c looks at them. Filled by compat/sdio.c from
 * what the Windows SD bus reports (driver\sdio.c, rtwk_sdio_info).
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef _LINUX_MMC_HOST_H
#define _LINUX_MMC_HOST_H
#include <rtw/linux.h>

#define MMC_PM_KEEP_POWER       (1 << 0)
#define MMC_PM_WAKE_SDIO_IRQ    (1 << 1)
typedef unsigned int mmc_pm_flag_t;

struct mmc_host {
	unsigned int max_req_size;      /* bytes in one CMD53 the host accepts */
	unsigned int max_blk_size;
	unsigned int max_blk_count;
	unsigned int max_seg_size;
	unsigned int caps;
	bool uhs;                       /* SDIO 3.0 bus mode: false on the Nova (high speed, 50 MHz) */
};
struct mmc_card {
	struct mmc_host *host;
	unsigned int quirks;
	struct {
		unsigned int multi_block:1;
		unsigned int low_speed:1;
		unsigned int high_speed:1;
	} cccr;
};
static inline bool mmc_card_uhs (const struct mmc_card *c) { return c->host->uhs; }
#endif
