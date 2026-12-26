// SPDX-License-Identifier: BSD-3-Clause
/* rtw88win host tests: probe and remove with the simulated chip behind rtwk_sdio_* directly (sim8821cs.c). */
#include "../port/compat/include/rtw/os.h"
#include "../port/compat/include/rtw/glue.h"
#include "host.h"

int harness_probe (struct rtw_sdio_info *info)
{
	info->os_func = (void *)1;
	return rtw_linux_probe_sdio(info);
}

void harness_remove (void)
{
	rtw_linux_remove();
}

const char *harness_name (void)
{
	return "direct (sim8821cs.c rtwk_sdio_*)";
}
