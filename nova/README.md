# Building rtw88win

`rtw88win/third_party/rtw88` is rtw88 of Linux 19a5241d15ae; our changes are
marked `rtw88win`. The scripts expect this repository at `rtw88win/port`:

```sh
cp -r nova ../wifi-sdio && cd ../wifi-sdio
git clone -b indiedroid-nova https://github.com/notime2d8/rtw89-win rtw88win/port
python3 tools/build_rtw88win.py     # package/rtw88win
make -C rtw88win/hosttest           # PC tests with a simulated chip
```

It needs the toolchain of woa-rockchip's `tools/driver-build/README.md`,
`rtw8821c_fw.bin` with its licence in `firmware/`, and the system files of the
import check in `../ref-26300`.
