#!/bin/bash
# Compile the Linux side (rtw88 subset, compat/*.c, mac/*.c) with clang, like rtw89-win's buildhal.ps1.
# hal.sh [name...]   names: rtw88 base names, compat_X, mac_X; default all.  Logs: build/hal/<name>.log
set -u
here=$(cd "$(dirname "$0")" && pwd)
out=$here/build/hal; mkdir -p "$out"
up=$here/third_party/rtw88
RTW88="main mac80211 util rx tx fw ps sec bf sar phy coex efuse regd mac sdio rtw8821c rtw8821c_table rtw8821cs"
FLAGS=(--target=aarch64-w64-mingw32 -c -O2 -gcodeview -std=gnu11 -ffreestanding -fno-common
  -mno-ms-bitfields -mgeneral-regs-only -fms-extensions -fno-auto-import -fno-stack-protector
  -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks -ffunction-sections -fdata-sections
  -ferror-limit=0 -Wall -Wno-pointer-arith -Wno-gnu -Wno-microsoft -Wno-unused-parameter -Wno-sign-compare
  -Wno-missing-field-initializers -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable
  -Wno-format -Wno-implicit-fallthrough -Wno-address-of-packed-member -Wno-pointer-sign
  -Wno-incompatible-pointer-types-discards-qualifiers -Wno-tautological-constant-out-of-range-compare
  -Wno-c23-extensions -Wno-missing-braces -Wno-unused-const-variable
  -D__KERNEL__ -DCONFIG_RTW88_8821CS=1 -DCONFIG_RTW88_SDIO=1 -DRTW_RTW88=1
  -ffile-prefix-map="$here=rtw88win"   # no build machine paths in the driver
  -I "$here/port/compat/include" -I "$up")
names=("$@")
if [ ${#names[@]} -eq 0 ]; then
  names=($RTW88)
  for f in "$here"/port/compat/*.c; do names+=("compat_$(basename "$f" .c)"); done
  for f in "$here"/port/mac/*.c; do names+=("mac_$(basename "$f" .c)"); done
fi
fail=0
for n in "${names[@]}"; do
  case $n in compat_*) src=$here/port/compat/${n#compat_}.c;; mac_*) src=$here/port/mac/${n#mac_}.c;; *) src=$up/$n.c;; esac
  clang-22 "${FLAGS[@]}" "$src" -o "$out/$n.obj" > "$out/$n.log" 2>&1 && st=ok || { st=FAIL; fail=$((fail+1)); }
  printf '%-22s %-4s errors %4d warnings %4d\n' "$n" "$st" "$(grep -c ': error:' "$out/$n.log")" "$(grep -c ': warning:' "$out/$n.log")"
done
echo "failed: $fail"
