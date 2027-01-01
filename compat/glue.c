// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Meari
/*
 * rtw89win compat: entry points for the KMDF driver (rtw/glue.h). rtw88win: the bound SDIO function is probed with
 * the chip's sdio_driver (rtw8821cs.c, module_sdio_driver) through compat/sdio.c.
 */
#include <rtw/linux.h>
#include <rtw/glue.h>

void rtw_device_init (void);
void rtw_irq_set_mmio (void __iomem *mmio);
int rtw_maclayer_init (void);
void rtw_maclayer_exit (void);
void rtw_mac_log_regulatory (void);

int rtw_sdio_probe_func (const struct rtw_sdio_info *info);
void rtw_sdio_remove_func (void);

static bool probed;

int rtw_linux_init (void)
{
	int ret;

	rtw_device_init();
	ret = rtw_workqueue_init();
	if (ret)
		return ret;
	rtw_rcu_init();
	ret = rtw_maclayer_init();   /* rtw88win: rtw88 has its own rtw_mac_init() */
	if (ret) {
		rtw_rcu_exit();
		rtw_workqueue_exit();
	}
	return ret;
}

void rtw_linux_exit (void)
{
	rtw_linux_remove();
	rtw_maclayer_exit();
	rtw_rcu_exit();
	rtw_workqueue_exit();
}

/* rtw88win has no PCI chip: the SDIO function is probed with rtw_linux_probe_sdio() */
int rtw_linux_probe (const struct rtw_pci_info *info)
{
	(void)info;
	return -ENODEV;
}

int rtw_linux_probe_sdio (const struct rtw_sdio_info *info)
{
	int ret;

	if (probed)
		return -EBUSY;
	ret = rtw_sdio_probe_func(info);
	if (ret) {
		rtw_skb_reclaim();
		return ret;
	}
	probed = true;
	pr_info("rtw88: probe done");
	rtw_mac_log_regulatory();
	return 0;
}

void rtw_linux_remove (void)
{
	if (!probed)
		return;
	/* mac80211 closes the interfaces before the driver goes; rtw88's remove frees the interrupt first */
	rtw_linux_stop();
	pr_info("rtw88: removing");
	rtw_sdio_remove_func();
	rtw_skb_reclaim();
	probed = false;
	pr_info("rtw88: removed");
}

int rtw_linux_probed (void)
{
	return probed;
}
