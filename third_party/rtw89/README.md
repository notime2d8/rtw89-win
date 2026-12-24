# rtw89 (Linux v7.2 plus later upstream fixes)

These files are copied from Linux:

- Repository: https://github.com/torvalds/linux.git
- Version: tag v7.2, commit 8d3ae59288f1e7d58d76558a6ee96d533bc5019f
- Path: `drivers/net/wireless/realtek/rtw89/`

They are the 26 `.c` files that `buildhal.ps1` compiles (the rtw89_core, rtw89_pci, rtw89_8852b_common,
rtw89_8852b and rtw89_8852be modules of the Makefile, without wow.c and debug.c) and the 23 `.h` files they
include.

Licence: every file has `SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause`. This project uses them under
BSD-3-Clause. Both licence texts are in `LICENSES/` (`LICENSES/preferred/BSD-3-Clause` and
`LICENSES/preferred/GPL-2.0` of the same Linux commit). Copyright (c) 2019-2026 Realtek Corporation; see the
header of each file.

On top of v7.2, these later commits of the same repository are applied (without the parts for chips that are not
built here), and nothing else is changed:

- 273b0a8be083 wifi: rtw89: cap firmware section_num before parsing
- 0bd0557aefe6 wifi: rtw89: 8852b: update default value for ANA SWR
- e1744a3a4e21 wifi: rtw89: enable low-latency power-save optimization for RTL8852B/RTL8852BT
- e3b3a9c1a56c wifi: rtw89: pci: reclaim TXBD before fully draining
- 4de83750b9ac wifi: rtw89: update PN state only from correctly decrypted frames
- 97eee380fd73 wifi: rtw89: leave PS mode before switching chanctx
- 889630e2196b wifi: rtw89: pci: reject oversized RX packets
- 697f31d8ed9e wifi: rtw89: pci: validate hardware index of BD ring
- 1797ba652033 wifi: rtw89: fw: check C2H event length
- 06240bebf2b2 wifi: rtw89: recover from RFK overflow on RTL8852B/RTL8852BT
- 75049d6b5199 wifi: rtw89: protect TXQ scheduling with RCU

The files that those commits change have the blob id of the changed file below, not that of v7.2.

To check a file against the upstream commit, compare `git hash-object <file>` with its blob id below.

| File | Bytes | Git blob id |
|---|---:|---|
| acpi.c | 33082 | ebb6cf5557473a7672c942deda7f4c5d2b11c0d6 |
| acpi.h | 7476 | 48a46f2005b199cecd082f3d77ec5461e7dd5e99 |
| cam.c | 40441 | 7c62ece137d01da835fba1f77ae04e9bb86bb077 |
| cam.h | 17813 | 22868f2622430fcec4d34166edddcabb7cfec8b7 |
| chan.c | 93092 | 6f11335b4968749507a354498b0a798adedc854d |
| chan.h | 6816 | a9a5f1b307a2785757874464f8190cd857ddc238 |
| coex.c | 362000 | 0f7ae572ef91510d169f2176a04174ba535c34fe |
| coex.h | 9956 | ea2c1e5d70f51841dac8c19c3412f0f6405ec46e |
| core.c | 227665 | ea1aa3ba956380499e5e3d2330fcbe67b7e4e779 |
| core.h | 204565 | a889c34c3260d59aa016b93d397f081c29476c60 |
| debug.h | 2678 | 7cdceb24f52dd8d839728dc7d81065201cdf481e |
| efuse_be.c | 13908 | 70c1b8be662e14e9a7c42ffcd58b22ac85e5fa54 |
| efuse.c | 13234 | 89d4b1b865f8ff6f6a9686e636ef51733740ff7f |
| efuse.h | 1182 | a14a9dfed8e8f23f8b408f807f759741c7aa7a56 |
| fw.c | 337172 | e148622636142d4f54ce1556737764be1090006f |
| fw.h | 177557 | 20721d5209aa3a1149ebe691bd41e008781cedfd |
| mac_be.c | 100211 | f24c119b99f1bd0b61b7168e4a7c7720e810c7c3 |
| mac.c | 223937 | 7876bce76e28dc9850989a4a3fc11953bc3d8f00 |
| mac.h | 58161 | 539061fc15e85bac6173d2137c3fce7e1ee244cd |
| mac80211.c | 55116 | 19e360dbded6a41df9615245f5370f65a4cd0fb0 |
| pci_be.c | 27909 | 6390980b8ee060bc1b4c6a14ff69328c6093a6d4 |
| pci.c | 135637 | 95d1be620d3bf75e21bae11a7585645ef0046a5f |
| pci.h | 60654 | 0a187213f9a91d2acc7f95849ae5a06fe52db821 |
| phy_be.c | 75531 | 99263355e2f158127056c15c5b19c9db1de2a571 |
| phy.c | 264297 | d0ab4fae98a14ac7512aff508d1e49c152ce6570 |
| phy.h | 37448 | 532232892831f0517c51630369a840aaf0de5e39 |
| ps.c | 15573 | 31bb5dcd284aeca6518e4595ccad04718b2c9907 |
| ps.h | 1880 | 729477153de66bf71be6bbcdd0832053e288c148 |
| reg.h | 405720 | 3aaf58ceba848fc714c6fa06ffe39a89c9d03502 |
| regd.c | 39639 | 14fab6b1a74a7588ca34979d58397ceacf8023df |
| rtw8852b_common.c | 72698 | df5fbae50ff5507e728042e078e20ace2f2f0af2 |
| rtw8852b_common.h | 10476 | 3dce5422f41e570c4e53d7c373762dd04e355853 |
| rtw8852b_rfk_table.c | 32539 | 0b8a210bb10b72f9549347ccbaa1ac25c7866462 |
| rtw8852b_rfk_table.h | 3735 | b4d6e9851ff99555882e21f668db3cae7435f962 |
| rtw8852b_rfk.c | 134765 | c7bfd03027e183e0a775b2620c396eab68b75ef9 |
| rtw8852b_rfk.h | 1524 | 7fd7fddcdab75f3c63f81f37d40ebbd399c0a2c1 |
| rtw8852b_table.c | 748750 | 07945d06dc59c9cf0f0964093560298e24004b82 |
| rtw8852b_table.h | 647 | da6c90e2ba9314446dbd0cca6a57a9fa14ba6bf4 |
| rtw8852b.c | 37581 | 76a9610889c168d3873013fef47efb39cb17763c |
| rtw8852b.h | 300 | 5ec7180fd355003b43e4e6404a3a19ba82db27ec |
| rtw8852be.c | 3229 | 5bc0a6a99d1d2b352c43044c80ad11d0c1ba076c |
| sar.c | 24305 | 6fe3822eb598701da2434478cd7f78c138e83f87 |
| sar.h | 1359 | 60b3aec5b3be1ffe27c62220f5b01596954bdc4f |
| ser.c | 20934 | a507ce1fcd6307b3af56798e6b601ad2792dc5b1 |
| ser.h | 387 | 6b8e62019942db5bf9f268321599b9ad627930c2 |
| txrx.h | 30896 | 4e7109fbe7c9919bea077a5b208c476c380c75a3 |
| util.c | 8871 | 073714db26f240a97d2e78ff10538819d03866c6 |
| util.h | 2869 | c16e7a7f8bc922f3de3e45e45c03876b0195dd7d |
| wow.h | 3485 | d7e67632efebbcd25435de6f127d3c967a6dfe4c |

49 files, 4189700 bytes.
