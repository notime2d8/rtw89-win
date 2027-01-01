// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win host tests: probe and remove through the real driver/sdio.c, in the order driver\probe.c and
 * driver\driver.c run them (PrepareHardware: RtwHwMap; RtwProbe: RtwOsAttach, RtwSdioFillInfo, Probed,
 * rtw_linux_probe_sdio; RtwRemove: rtw_linux_remove, Probed = FALSE, RtwOsDetach; ReleaseHardware: RtwHwUnmap).
 * Built against wdk/ (the fake kernel headers) so it sees the real RTW_DEVICE.
 */
#include "../port/driver/rtw89win.h"
#include "../port/compat/include/rtw/os.h"
#include "../port/compat/include/rtw/glue.h"
#include "fake_wdk.h"
#include "host.h"

static RTW_DEVICE dev;
RTW_DEVICE *harness_dev = &dev;

int harness_map (void)
{
	sim_irq_deliver = fake_sdbus_deliver;
	dev.Device = (WDFDEVICE)&dev;
	return NT_SUCCESS(RtwHwMap(&dev, NULL, NULL)) ? 0 : -1;
}

int harness_probe (struct rtw_sdio_info *info)
{
	int ret;

	if (!dev.SdOpen && harness_map())
		return -19;
	if (!NT_SUCCESS(RtwOsAttach(&dev)))
		return -19;
	RtwSdioFillInfo(&dev, info);
	dev.Probed = TRUE;
	ret = rtw_linux_probe_sdio(info);
	if (ret) {
		dev.Probed = FALSE;
		RtwOsDetach(&dev);
	}
	return ret;
}

void harness_remove (void)
{
	rtw_linux_remove();
	dev.Probed = FALSE;
	RtwOsDetach(&dev);
	RtwHwUnmap(&dev);
}

const char *harness_name (void)
{
	return "transport (driver/sdio.c over the fake sdbus)";
}

void *harness_os_func (void)
{
	return &dev;
}
