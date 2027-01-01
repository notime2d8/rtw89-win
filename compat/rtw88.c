// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win compat: the Linux helpers rtw88 needs beyond rtw89's set (rtw/rtw88.h), and the SDIO side of the
 * KMDF entry points (rtw/glue.h): probe and remove run the chip's sdio_driver through compat/sdio.c.
 */
#include <rtw/linux.h>
#include <rtw/glue.h>

int request_firmware_nowait (struct module *module, bool uevent, const char *name, struct device *device,
			     gfp_t gfp, void *context, void (*cont)(const struct firmware *fw, void *context))
{
	const struct firmware *fw = NULL;

	(void)module;
	(void)uevent;
	(void)gfp;
	/* rtw88 waits on its own completion after this returns; a missing file is reported to the callback as NULL */
	if (request_firmware(&fw, name, device))
		fw = NULL;
	cont(fw, context);
	return 0;
}

void *devm_kmemdup_array (struct device *dev, const void *src, size_t n, size_t size, gfp_t gfp)
{
	if (size && n > SIZE_MAX / size)
		return NULL;
	return devm_kmemdup(dev, src, n * size, gfp);
}

/* __copy_skb_header(): the metadata rtw88's RX split needs (control block, priority, protocol, device) */
void skb_copy_header (struct sk_buff *to, const struct sk_buff *from)
{
	memcpy(to->cb, from->cb, sizeof(to->cb));
	to->dev = from->dev;
	to->priority = from->priority;
	to->protocol = from->protocol;
	to->queue_mapping = from->queue_mapping;
}
