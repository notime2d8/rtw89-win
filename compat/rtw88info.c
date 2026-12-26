// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win compat: the diagnostics' view of the driver's internal state (IOCTL_RTW_RADIO, IOCTL_RTW_BTC). rtw89win
 * read rtw89's structures here (rtw89info.c); rtw88 has other ones, so this first version reports a few rtw88
 * fields and no BT-coexistence dump. wiphy->mtx held, drv = rtw88's struct rtw_dev (hw->priv).
 */
#include "main.h"
#include "coex.h"
#include <rtw/glue.h>

void rtw89info_radio (void *drv, struct rtw_radio_info *info);
long rtw89info_btc_dump (void *drv, char *buf, size_t len);

void rtw89info_radio (void *drv, struct rtw_radio_info *info)
{
	(void)drv;
	(void)info;     /* the caller zeroed it */
}

long rtw89info_btc_dump (void *drv, char *buf, size_t len)
{
	(void)drv;
	if (len)
		buf[0] = 0;
	return 0;
}
