/*
 * rtw88win: the Linux API that rtw88 (8821C core and SDIO) uses beyond what rtw89 needed. Included at the end of
 * rtw/linux.h. Implementations are in compat/rtw88.c.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef RTW_RTW88_H
#define RTW_RTW88_H

/* sizes */
#ifndef SZ_1K
#define SZ_1K                           0x00000400
#define SZ_4K                           0x00001000
#define SZ_16K                          0x00004000
#define SZ_32K                          0x00008000
#define SZ_64K                          0x00010000
#endif

/* byte order spellings rtw88 uses (little-endian CPU) */
#define __le16_to_cpu(x)                ((u16)(x))
#define __le32_to_cpu(x)                ((u32)(x))
#define __cpu_to_le16(x)                ((__le16)(x))
#define __cpu_to_le32(x)                ((__le32)(x))

/* LEDs: CONFIG_RTW88_LEDS is off; struct rtw_dev still embeds a led_classdev */
enum led_brightness { LED_OFF = 0, LED_ON = 1, LED_HALF = 127, LED_FULL = 255 };
struct led_classdev {
	const char *name;
	enum led_brightness brightness;
	enum led_brightness max_brightness;
	int flags;
	void (*brightness_set)(struct led_classdev *led_cdev, enum led_brightness brightness);
	int (*brightness_set_blocking)(struct led_classdev *led_cdev, enum led_brightness brightness);
	const char *default_trigger;
};

/* firmware: loaded synchronously, then the callback runs (rtw88 waits on its completion afterwards) */
struct firmware;
int request_firmware_nowait (struct module *module, bool uevent, const char *name, struct device *device,
			     gfp_t gfp, void *context, void (*cont)(const struct firmware *fw, void *context));

/* no device tree / nvmem MAC address: rtw88 uses the efuse one */
static inline int device_get_mac_address (struct device *dev, char *addr) { (void)dev; (void)addr; return -ENODEV; }

void *devm_kmemdup_array (struct device *dev, const void *src, size_t n, size_t size, gfp_t gfp);

/* skb metadata copy for rtw88 sdio.c's RX aggregate split */
struct sk_buff;
void skb_copy_header (struct sk_buff *to, const struct sk_buff *from);

#endif
