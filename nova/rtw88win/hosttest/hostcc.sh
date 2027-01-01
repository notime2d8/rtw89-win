#!/bin/bash
# Compile the Linux side (rtw88 subset, compat, mac) natively for the host tests. Same sources and defines as hal.sh;
# x86-64 instead of aarch64-w64-mingw32, with ASan/UBSan. hostcc.sh <outdir>
set -u
here=$(cd "$(dirname "$0")/.." && pwd); out=$1; mkdir -p "$out"
up=$here/third_party/rtw88
RTW88="main mac80211 util rx tx fw ps sec bf sar phy coex efuse regd mac sdio rtw8821c rtw8821c_table rtw8821cs"
FLAGS=(-c -O1 -g -std=gnu11 -fno-common -fms-extensions -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks
  -fsanitize=address,undefined -fno-sanitize=alignment,function -fno-omit-frame-pointer
  -ferror-limit=0 -w -D__KERNEL__ -DCONFIG_RTW88_8821CS=1 -DCONFIG_RTW88_SDIO=1 -DRTW_RTW88=1 -DRTW_HOST_TEST=1
  -I "$here/port/compat/include" -I "$up")
names=($RTW88)
for f in "$here"/port/compat/*.c; do names+=("compat_$(basename "$f" .c)"); done
for f in "$here"/port/mac/*.c; do names+=("mac_$(basename "$f" .c)"); done
fail=0
for n in "${names[@]}"; do
  case $n in compat_*) src=$here/port/compat/${n#compat_}.c;; mac_*) src=$here/port/mac/${n#mac_}.c;; *) src=$up/$n.c;; esac
  clang-22 "${FLAGS[@]}" "$src" -o "$out/$n.o" > "$out/$n.log" 2>&1 || { fail=$((fail+1)); echo "FAIL $n: $(grep -m3 'error:' "$out/$n.log")"; }
done
echo "host objects: ${#names[@]}, failed $fail"
