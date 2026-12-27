# rtw89 (Linux v7.4 plus later fixes)

These files are copied from Linux:

- Repository: https://github.com/torvalds/linux.git
- Version: tag v7.4, commit 87b69755cfd30f028f8f8822a7f1ea88036f7d88
- Path: `drivers/net/wireless/realtek/rtw89/`

They are the 26 `.c` files that `buildhal.ps1` compiles (the rtw89_core, rtw89_pci, rtw89_8852b_common,
rtw89_8852b and rtw89_8852be modules of the Makefile, without wow.c and debug.c) and the 24 `.h` files they
include.

Licence: every file has `SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause`. This project uses them under
BSD-3-Clause. Both licence texts are in `LICENSES/` (`LICENSES/preferred/BSD-3-Clause` and
`LICENSES/preferred/GPL-2.0` of the same Linux commit). Copyright (c) 2019-2026 Realtek Corporation; see the
header of each file.

On top of v7.4, these later commits of the same repository are applied (without the parts for chips that are not
built here):

- e1744a3a4e21 wifi: rtw89: enable low-latency power-save optimization for RTL8852B/RTL8852BT
- e3b3a9c1a56c wifi: rtw89: pci: reclaim TXBD before fully draining
- 4de83750b9ac wifi: rtw89: update PN state only from correctly decrypted frames
- 97eee380fd73 wifi: rtw89: leave PS mode before switching chanctx
- 889630e2196b wifi: rtw89: pci: reject oversized RX packets
- 697f31d8ed9e wifi: rtw89: pci: validate hardware index of BD ring
- 1797ba652033 wifi: rtw89: fw: check C2H event length
- 06240bebf2b2 wifi: rtw89: recover from RFK overflow on RTL8852B/RTL8852BT
- 75049d6b5199 wifi: rtw89: protect TXQ scheduling with RCU
- 3e303ccc30f2 wifi: rtw89: read the beacon header from the skb data

This project also changes the files itself. The firmware in use (0.29.29) knows older Bluetooth coexistence commands
than the ones the v7.4 rewrite of `coex.c` was made for. These changes are in `coex.c`,
`fw.c` and `ps.c`; the comments in the code name the command versions:

- the firmware gets the number of links and the link mode again (role command, fwlrole 0 to 2)
- "connecting" ends when the connection is closed (all versions)
- the role is sent at every step, and an existing role counts as linked (fwlrole 0 to 2)
- Wi-Fi and Bluetooth share time while the firmware scans (all versions)
- the report switch uses the bit map form (fcxbtcrpt up to 5, and 105)
- the time sharing command carries no binding value (fcxtdma other than 8)
- the 2.4 GHz slot is 5 ms long (fcxslots 1)
- gain commands and scoreboard writes only when something changed (fcxtrx 0, chips with a scoreboard register)
- Wi-Fi gain and transmit power levels take a bit map, not an index (all versions)
- the decision uses the present link mode, not the last one (all versions)
- the state starts clean with each firmware start (fcxinit 0)
- the control command at start tells the firmware to ignore Bluetooth, as before (fcxctrl 0 and 1)
- Bluetooth's state is read from the scoreboard register, also when Wi-Fi starts (chips without BTC_FEAT_H2C_MACRO)
- entering power saving stops when Bluetooth audio needs Wi-Fi awake (all versions)

Three smaller changes: `core.h` takes received frames from cached memory, `core.c` offers the interface types and combinations of v7.2 (no P2P device, one station), and
`fw.c` uploads the wildcard probe requests of v7.4 only for Wi-Fi 7 chips, the only ones that use them.

The changed files have the blob id of the changed file below, not that of v7.4.

To check a file against the upstream commit, compare `git hash-object <file>` with its blob id below.

| File | Bytes | Git blob id |
|---|---:|---|
| acpi.c | 33082 | ebb6cf5557473a7672c942deda7f4c5d2b11c0d6 |
| acpi.h | 7476 | 48a46f2005b199cecd082f3d77ec5461e7dd5e99 |
| cam.c | 40399 | 22f21a04a96d21da8467f90ff68af1ab17188eb7 |
| cam.h | 17813 | 22868f2622430fcec4d34166edddcabb7cfec8b7 |
| chan.c | 93322 | a7ba47bd9abd8ac735400ac8d9847dbebe569dd4 |
| chan.h | 6882 | f99aca9ef6a44b5f0869951870894d3103b07f0f |
| coex.c | 452942 | e6b16b7f6651d9c3bf1b7058e43a93b60d25e17f |
| coex.h | 11943 | 38ffd0eff2c3781adb673cfaf2c5c47c500ac95b |
| core.c | 230570 | 492e040e734c5f916dcb9f64ed134c73c3998746 |
| core.h | 239557 | 09f7284218952fc9082d820c204585f18abae206 |
| debug.h | 2704 | f53d8acbd0d252202bb25f6e25de052655a37609 |
| efuse_be.c | 16603 | 825274bd7c4144c57f7bbc583ec24083bb4ab4f1 |
| efuse.c | 13234 | 89d4b1b865f8ff6f6a9686e636ef51733740ff7f |
| efuse.h | 1469 | 4eb629273ab90937155bbf0ae0084ebd2d33bdbb |
| fw.c | 388338 | eb54b915ce9dbcc9202ccf5b987538a7934b090f |
| fw.h | 183092 | e4d3331fc18f1ac0ea936717c0787562e0e3aea6 |
| led.h | 1042 | f5ccfe1d1752532e8b2d8b155c5a3facb9de5161 |
| mac_be.c | 101221 | fa35cafd707454422e5398e24a3ead5f4a133bcb |
| mac.c | 224946 | da9e503e3076a4be7bbeb364bcbd6ba02fe4082f |
| mac.h | 59333 | 8419bcd3956a93da74f91e90dc19cbe0527c72dc |
| mac80211.c | 55659 | aeb1d0b18addc91bd24a1b52e4544f69f8a2a6ec |
| pci_be.c | 28138 | d338bf633272762fab32f11e688de75dfa5563b7 |
| pci.c | 137016 | e84afc19f4229f965cab7e9532d45d9b9d8fbd41 |
| pci.h | 60751 | 3cc484bc1ca8e2b9af7d874c2f0c2453e0463802 |
| phy_be.c | 80956 | 0571e18f69c81d54baa8822ea5e9787e441fbb38 |
| phy.c | 266973 | 94cc5dcf3bff2088dda6e3e5978ecf79dc4420a0 |
| phy.h | 37352 | 84eb1defaaf2b18a3e44ac11995b99f7faa397dc |
| ps.c | 15520 | 3c50abe33b3c245c823f399bfdad7159af0a9576 |
| ps.h | 1880 | 729477153de66bf71be6bbcdd0832053e288c148 |
| reg.h | 410377 | 4829f9fd8eb53ac4b12bd43d185e33faee13d884 |
| regd.c | 39625 | ec345feed184d8cb595e9d6ae184be4eaa8db2f8 |
| rtw8852b_common.c | 72552 | 7c68260dce7035988a3ae22739fe3653798c55d0 |
| rtw8852b_common.h | 10476 | 3dce5422f41e570c4e53d7c373762dd04e355853 |
| rtw8852b_rfk_table.c | 32539 | 0b8a210bb10b72f9549347ccbaa1ac25c7866462 |
| rtw8852b_rfk_table.h | 3735 | b4d6e9851ff99555882e21f668db3cae7435f962 |
| rtw8852b_rfk.c | 134912 | 3abbe5e7b22e9bbb326f9a523222174101eca298 |
| rtw8852b_rfk.h | 1524 | 7fd7fddcdab75f3c63f81f37d40ebbd399c0a2c1 |
| rtw8852b_table.c | 748975 | 1485a8fc4bde7389b7c57830e4d88a0dfc72e63f |
| rtw8852b_table.h | 650 | d30a1fb43e962b771399bfff90a5f5914cb527d8 |
| rtw8852b.c | 37651 | 810645f094658527e365ea3799fb116e679ad850 |
| rtw8852b.h | 300 | 5ec7180fd355003b43e4e6404a3a19ba82db27ec |
| rtw8852be.c | 3278 | 9b48e70c2b562be612ccc562f04036e65042d372 |
| sar.c | 24305 | 6fe3822eb598701da2434478cd7f78c138e83f87 |
| sar.h | 1359 | 60b3aec5b3be1ffe27c62220f5b01596954bdc4f |
| ser.c | 21154 | 045dac0bd1db400e8c79810582273476a58a3b4b |
| ser.h | 387 | 6b8e62019942db5bf9f268321599b9ad627930c2 |
| txrx.h | 30896 | 4e7109fbe7c9919bea077a5b208c476c380c75a3 |
| util.c | 8871 | 073714db26f240a97d2e78ff10538819d03866c6 |
| util.h | 3056 | aa87a520bdc38168ade007f9dea5d9ae8aa6270f |
| wow.h | 3485 | d7e67632efebbcd25435de6f127d3c967a6dfe4c |

50 files, 4400154 bytes.
