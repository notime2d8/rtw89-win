# Wi-Fi driver for the Indiedroid Nova

Realtek RTL8821CS over SDIO, for Windows 11 ARM64: Linux's rtw88 on the base of
[Meari-Prototype/rtw89-win](https://github.com/Meari-Prototype/rtw89-win). The
`rg-vita-pro` branch is the RTL8852BE driver of the RG Vita Pro.

**To install Windows, use
[windows-on-rk35xx](https://github.com/notime2d8/windows-on-rk35xx).**

Works: 2.4 and 5 GHz with WPA2. WPA3 is on but tested on a PC only.

> **Never install, update or disable this driver while it runs**: Windows stops
> with a blue screen. Add it with `pnputil /add-driver` without `/install`, point
> the service's `ImagePath` at the new file, restart.

It needs the `dwmshcsdio` driver of
[woa-rockchip](https://github.com/notime2d8/woa-rockchip) and
`rtw88/rtw8821c_fw.bin` of
[linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware). Building:
[nova/](nova/README.md). rtw89-win's own page: [README.en.md](README.en.md).

BSD-3-Clause ([LICENSE](LICENSE)); rtw88 is used under BSD-3-Clause too.
