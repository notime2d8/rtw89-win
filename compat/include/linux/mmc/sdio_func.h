/*
 * rtw88win compat: the SDIO function API rtw88 sdio.c uses (Linux include/linux/mmc/sdio_func.h). compat/sdio.c
 * implements it with CMD52/CMD53 through the driver layer (rtwk_sdio_*, rtw/os.h), which submits them to the
 * Windows SD bus (sdbus/sdport) for the function KMDF bound.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef _LINUX_MMC_SDIO_FUNC_H
#define _LINUX_MMC_SDIO_FUNC_H
#include <rtw/linux.h>
#include <linux/mmc/host.h>
#include <linux/mmc/sdio_ids.h>

struct sdio_func;
typedef void (sdio_irq_handler_t)(struct sdio_func *);

struct sdio_func {
	struct mmc_card *card;
	struct device dev;
	sdio_irq_handler_t *irq_handler;
	unsigned int num;               /* function number */
	unsigned char class;
	unsigned short vendor;
	unsigned short device;
	unsigned int max_blksize;
	unsigned int cur_blksize;
	unsigned int enable_timeout;
	void *os_func;                  /* driver\ context for rtwk_sdio_* */
	struct mutex host_lock;         /* sdio_claim_host */
	void *claimer;                  /* the thread that holds it, and how often: a claim nests, as in Linux */
	unsigned int claim_cnt;
	bool enabled;
};
#define dev_to_sdio_func(d)             container_of(d, struct sdio_func, dev)
static inline void *sdio_get_drvdata (struct sdio_func *f) { return dev_get_drvdata(&f->dev); }
static inline void sdio_set_drvdata (struct sdio_func *f, void *d) { dev_set_drvdata(&f->dev, d); }

struct sdio_device_id {
	unsigned char class;
	unsigned short vendor;
	unsigned short device;
	kernel_ulong_t driver_data;      /* pointer-sized (LLP64: unsigned long is 32 bits) */
};
#define SDIO_DEVICE(v, d)               .class = (unsigned char)SDIO_ANY_ID, .vendor = (v), .device = (d)
#define SDIO_DEVICE_CLASS(c)            .class = (c), .vendor = (unsigned short)SDIO_ANY_ID, .device = (unsigned short)SDIO_ANY_ID

struct sdio_driver {
	const char *name;
	const struct sdio_device_id *id_table;
	int (*probe)(struct sdio_func *, const struct sdio_device_id *);
	void (*remove)(struct sdio_func *);
	void (*shutdown)(struct sdio_func *);
	struct {
		const char *name;
		const struct dev_pm_ops *pm;
		void (*shutdown)(struct device *);
	} drv;
};
/* The chip module's sdio_driver (rtw8821cs.c, module_sdio_driver), picked up by compat/glue.c. */
extern struct sdio_driver *rtwk_sdio_driver;
#define module_sdio_driver(d)           struct sdio_driver *rtwk_sdio_driver = &(d)

void sdio_claim_host (struct sdio_func *f);
void sdio_release_host (struct sdio_func *f);
int sdio_enable_func (struct sdio_func *f);
int sdio_disable_func (struct sdio_func *f);
int sdio_set_block_size (struct sdio_func *f, unsigned int blksz);
int sdio_claim_irq (struct sdio_func *f, sdio_irq_handler_t *handler);
int sdio_release_irq (struct sdio_func *f);
unsigned int sdio_align_size (struct sdio_func *f, unsigned int sz);
u8 sdio_readb (struct sdio_func *f, unsigned int addr, int *err_ret);
void sdio_writeb (struct sdio_func *f, u8 b, unsigned int addr, int *err_ret);
u16 sdio_readw (struct sdio_func *f, unsigned int addr, int *err_ret);
void sdio_writew (struct sdio_func *f, u16 b, unsigned int addr, int *err_ret);
u32 sdio_readl (struct sdio_func *f, unsigned int addr, int *err_ret);
void sdio_writel (struct sdio_func *f, u32 b, unsigned int addr, int *err_ret);
int sdio_memcpy_fromio (struct sdio_func *f, void *dst, unsigned int addr, int count);
int sdio_memcpy_toio (struct sdio_func *f, unsigned int addr, void *src, int count);
int sdio_readsb (struct sdio_func *f, void *dst, unsigned int addr, int count);
int sdio_writesb (struct sdio_func *f, unsigned int addr, void *src, int count);
u8 sdio_f0_readb (struct sdio_func *f, unsigned int addr, int *err_ret);
void sdio_f0_writeb (struct sdio_func *f, unsigned char b, unsigned int addr, int *err_ret);
static inline int sdio_set_host_pm_flags (struct sdio_func *f, mmc_pm_flag_t flags) { (void)f; (void)flags; return 0; }
static inline mmc_pm_flag_t sdio_get_host_pm_caps (struct sdio_func *f) { (void)f; return MMC_PM_KEEP_POWER; }
#endif
