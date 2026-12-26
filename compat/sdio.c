// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win compat: the Linux SDIO function API (linux/mmc/sdio_func.h) over the driver layer's rtwk_sdio_*
 * (driver\sdio.c: CMD52/CMD53 submitted to the Windows SD bus), and the SDIO probe of the chip's sdio_driver.
 *
 * CMD53 splitting follows Linux drivers/mmc/core/sdio_io.c sdio_io_rw_ext_helper(): whole blocks first (block mode,
 * at most max_blk_count per command), then the rest in byte mode chunks of at most min(block size, 512) bytes.
 * Like Linux, an incrementing transfer advances the address by each chunk; a FIFO (fixed address) does not.
 *
 * The card interrupt arrives from the SD bus's callback at PASSIVE_LEVEL (rtw_linux_sdio_irq); the handler runs
 * with the host claimed, as in Linux's sdio_irq_thread, so rtw88 can tell its own interrupt context by current.
 */
#include <rtw/linux.h>
#include <rtw/glue.h>
#include <linux/mmc/sdio_func.h>

static struct mmc_host sdio_host;
static struct mmc_card sdio_card;
static struct sdio_func sdio_fn;
static bool sdio_probed;

void sdio_claim_host (struct sdio_func *f)
{
	if (READ_ONCE(f->claimer) == (void *)current) {         /* only this thread can have written that */
		f->claim_cnt++;
		return;
	}
	mutex_lock(&f->host_lock);
	WRITE_ONCE(f->claimer, (void *)current);
	f->claim_cnt = 1;
}

void sdio_release_host (struct sdio_func *f)
{
	if (--f->claim_cnt)
		return;
	WRITE_ONCE(f->claimer, NULL);
	mutex_unlock(&f->host_lock);
}

int sdio_enable_func (struct sdio_func *f)
{
	int ret = rtwk_sdio_enable(f->os_func, 1);

	f->enabled = (ret == 0);
	return ret;
}

int sdio_disable_func (struct sdio_func *f)
{
	f->enabled = false;
	return rtwk_sdio_enable(f->os_func, 0);
}

/* sdio_set_block_size(): 0 picks the default, min(function maximum, host maximum, 512) */
int sdio_set_block_size (struct sdio_func *f, unsigned int blksz)
{
	unsigned int max = min(f->max_blksize, f->card->host->max_blk_size);
	int ret;

	if (blksz > max)
		return -EINVAL;
	if (!blksz)
		blksz = min(max, 512u);
	ret = rtwk_sdio_set_block_size(f->os_func, blksz);
	if (!ret)
		f->cur_blksize = blksz;
	return ret;
}

/* sdio_max_byte_size(): the host's and the function's maximum block size, at most 512; not the current block size
   (that is Linux's MMC_QUIRK_BLKSZ_FOR_BYTE_MODE, which no card here needs) */
static unsigned int max_byte_size (struct sdio_func *f)
{
	unsigned int mval = min(f->card->host->max_blk_size, f->max_blksize);

	return min(mval, 512u);
}

/* sdio_align_size() for a host that wants 4-byte multiples (mmc_align_data_size) and a card with multi-block */
unsigned int sdio_align_size (struct sdio_func *f, unsigned int sz)
{
	unsigned int orig_sz = sz, blk_sz, byte_sz, chunk_sz;

	sz = ALIGN(sz, 4u);
	if (sz <= max_byte_size(f))
		return sz;
	if (f->card->cccr.multi_block && f->cur_blksize) {
		if ((sz % f->cur_blksize) == 0)
			return sz;
		blk_sz = ((sz + f->cur_blksize - 1) / f->cur_blksize) * f->cur_blksize;
		blk_sz = ALIGN(blk_sz, 4u);
		if ((blk_sz % f->cur_blksize) == 0)
			return blk_sz;
		byte_sz = ALIGN(sz % f->cur_blksize, 4u);
		if (byte_sz <= max_byte_size(f)) {
			blk_sz = sz / f->cur_blksize;
			return blk_sz * f->cur_blksize + byte_sz;
		}
	} else {
		chunk_sz = ALIGN(max_byte_size(f), 4u);
		if (chunk_sz == max_byte_size(f)) {
			byte_sz = orig_sz % chunk_sz;
			if (byte_sz)
				byte_sz = ALIGN(byte_sz, 4u);
			return (orig_sz / chunk_sz) * chunk_sz + byte_sz;
		}
	}
	return orig_sz;
}

/* sdio_io_rw_ext_helper() */
static int rw_ext (struct sdio_func *f, int write, unsigned int addr, int incr, u8 *buf, unsigned int size)
{
	unsigned int remainder = size, max_blocks, blocks, sz;
	int ret;

	if (!f || !f->os_func)
		return -EINVAL;
	if (f->card->cccr.multi_block && size > max_byte_size(f) && f->cur_blksize) {
		max_blocks = min(f->card->host->max_blk_count, 511u);
		while (remainder >= f->cur_blksize) {
			blocks = min(remainder / f->cur_blksize, max_blocks);
			sz = blocks * f->cur_blksize;
			ret = rtwk_sdio_rw_extended(f->os_func, f->num, write, addr, incr, 1, buf, sz);
			if (ret)
				return ret;
			remainder -= sz;
			buf += sz;
			if (incr)
				addr += sz;
		}
	}
	while (remainder > 0) {
		sz = min(remainder, max_byte_size(f));
		ret = rtwk_sdio_rw_extended(f->os_func, f->num, write, addr, incr, 0, buf, sz);
		if (ret)
			return ret;
		remainder -= sz;
		buf += sz;
		if (incr)
			addr += sz;
	}
	return 0;
}

u8 sdio_readb (struct sdio_func *f, unsigned int addr, int *err_ret)
{
	u8 v = 0xff;
	int ret = rtwk_sdio_rw_direct(f->os_func, f->num, 0, addr, 0, &v);

	if (err_ret)
		*err_ret = ret;
	return ret ? 0xff : v;
}

void sdio_writeb (struct sdio_func *f, u8 b, unsigned int addr, int *err_ret)
{
	int ret = rtwk_sdio_rw_direct(f->os_func, f->num, 1, addr, b, NULL);

	if (err_ret)
		*err_ret = ret;
}

u8 sdio_f0_readb (struct sdio_func *f, unsigned int addr, int *err_ret)
{
	u8 v = 0xff;
	int ret = rtwk_sdio_rw_direct(f->os_func, 0, 0, addr, 0, &v);

	if (err_ret)
		*err_ret = ret;
	return ret ? 0xff : v;
}

void sdio_f0_writeb (struct sdio_func *f, unsigned char b, unsigned int addr, int *err_ret)
{
	int ret = rtwk_sdio_rw_direct(f->os_func, 0, 1, addr, b, NULL);

	if (err_ret)
		*err_ret = ret;
}

/* sdio_readw/readl: one byte-mode CMD53 from a bounce in the function (aligned, non-paged) */
u16 sdio_readw (struct sdio_func *f, unsigned int addr, int *err_ret)
{
	__le16 v = 0;
	int ret = rw_ext(f, 0, addr, 1, (u8 *)&v, 2);

	if (err_ret)
		*err_ret = ret;
	return ret ? 0xffff : le16_to_cpu(v);
}

void sdio_writew (struct sdio_func *f, u16 b, unsigned int addr, int *err_ret)
{
	__le16 v = cpu_to_le16(b);
	int ret = rw_ext(f, 1, addr, 1, (u8 *)&v, 2);

	if (err_ret)
		*err_ret = ret;
}

u32 sdio_readl (struct sdio_func *f, unsigned int addr, int *err_ret)
{
	__le32 v = 0;
	int ret = rw_ext(f, 0, addr, 1, (u8 *)&v, 4);

	if (err_ret)
		*err_ret = ret;
	return ret ? 0xffffffff : le32_to_cpu(v);
}

void sdio_writel (struct sdio_func *f, u32 b, unsigned int addr, int *err_ret)
{
	__le32 v = cpu_to_le32(b);
	int ret = rw_ext(f, 1, addr, 1, (u8 *)&v, 4);

	if (err_ret)
		*err_ret = ret;
}

int sdio_memcpy_fromio (struct sdio_func *f, void *dst, unsigned int addr, int count)
{
	return count < 0 ? -EINVAL : rw_ext(f, 0, addr, 1, dst, (unsigned int)count);
}

int sdio_memcpy_toio (struct sdio_func *f, unsigned int addr, void *src, int count)
{
	return count < 0 ? -EINVAL : rw_ext(f, 1, addr, 1, src, (unsigned int)count);
}

int sdio_readsb (struct sdio_func *f, void *dst, unsigned int addr, int count)
{
	return count < 0 ? -EINVAL : rw_ext(f, 0, addr, 0, dst, (unsigned int)count);
}

int sdio_writesb (struct sdio_func *f, unsigned int addr, void *src, int count)
{
	return count < 0 ? -EINVAL : rw_ext(f, 1, addr, 0, src, (unsigned int)count);
}

int sdio_claim_irq (struct sdio_func *f, sdio_irq_handler_t *handler)
{
	int ret;

	if (f->irq_handler)
		return -EBUSY;
	WRITE_ONCE(f->irq_handler, handler);
	ret = rtwk_sdio_irq_enable(f->os_func, 1);
	if (ret)
		WRITE_ONCE(f->irq_handler, NULL);
	return ret;
}

int sdio_release_irq (struct sdio_func *f)
{
	int ret = rtwk_sdio_irq_enable(f->os_func, 0);

	WRITE_ONCE(f->irq_handler, NULL);
	return ret;
}

void rtw_linux_sdio_irq (void)
{
	sdio_irq_handler_t *h = READ_ONCE(sdio_fn.irq_handler);

	/* set by sdio_claim_irq() during the probe already: the chip may interrupt before probe() returns */
	if (!h)
		return;
	sdio_claim_host(&sdio_fn);
	h(&sdio_fn);
	sdio_release_host(&sdio_fn);
}

/* ---- probe and remove (compat/glue.c calls these) ---- */
int rtw_sdio_probe_func (const struct rtw_sdio_info *info)
{
	const struct sdio_device_id *id;
	int ret;

	if (sdio_probed)
		return -EBUSY;
	for (id = rtwk_sdio_driver->id_table; id->vendor; id++)
		if (id->vendor == info->vendor && id->device == info->device)
			break;
	if (!id->vendor) {
		pr_err("rtw88: no driver for SDIO %04x:%04x", info->vendor, info->device);
		return -ENODEV;
	}

	memset(&sdio_host, 0, sizeof(sdio_host));
	memset(&sdio_card, 0, sizeof(sdio_card));
	memset(&sdio_fn, 0, sizeof(sdio_fn));
	sdio_host.max_blk_size = info->max_blk_size ? info->max_blk_size : 512;
	sdio_host.max_blk_count = info->max_blk_count ? info->max_blk_count : 511;
	sdio_host.max_req_size = sdio_host.max_blk_size * sdio_host.max_blk_count;
	sdio_host.max_seg_size = sdio_host.max_req_size;
	sdio_host.uhs = info->uhs != 0;
	sdio_card.host = &sdio_host;
	sdio_card.cccr.multi_block = 1;
	sdio_card.cccr.high_speed = info->clock_khz > 25000;
	sdio_fn.card = &sdio_card;
	sdio_fn.num = info->function ? info->function : 1;
	sdio_fn.class = SDIO_CLASS_WLAN;
	sdio_fn.vendor = info->vendor;
	sdio_fn.device = info->device;
	sdio_fn.max_blksize = sdio_host.max_blk_size;
	sdio_fn.os_func = info->os_func;
	mutex_init(&sdio_fn.host_lock);
	INIT_LIST_HEAD(&sdio_fn.dev.devres);
	sdio_fn.dev.init_name = rtwk_sdio_driver->name;

	pr_info("rtw88: probing %s for SDIO %04x:%04x function %u, %u-bit, %u kHz", rtwk_sdio_driver->name,
		info->vendor, info->device, sdio_fn.num, info->bus_width, info->clock_khz);
	ret = rtwk_sdio_driver->probe(&sdio_fn, id);
	if (ret) {
		pr_err("rtw88: probe failed: %d", ret);
		devres_release_all(&sdio_fn.dev);
		return ret;
	}
	sdio_probed = true;
	return 0;
}

void rtw_sdio_remove_func (void)
{
	if (!sdio_probed)
		return;
	rtwk_sdio_driver->remove(&sdio_fn);
	devres_release_all(&sdio_fn.dev);
	sdio_probed = false;
}
