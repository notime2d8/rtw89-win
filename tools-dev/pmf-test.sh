#!/bin/bash
# SPDX-License-Identifier: BSD-3-Clause
# Build mac/pmf.c (management frame protection) with tools-dev/pmf-test.c for this Linux PC and run its checks.
# Needs clang (CC to choose) and OpenSSL 3. The program goes to a temporary folder.
#   tools-dev/pmf-test.sh
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=$(mktemp -d)
trap 'rm -r "$out"' EXIT
"${CC:-clang-22}" -O1 -g -std=gnu11 -fms-extensions -fno-strict-aliasing -fwrapv -ffunction-sections -fdata-sections \
  -fsanitize=address,undefined -fno-sanitize=alignment,function -w -D__KERNEL__ -DCONFIG_RTW89_8852BE=1 \
  -DCONFIG_RTW89_PCI=1 -I "$root/compat/include" -I "$root/third_party/rtw89" \
  "$root/tools-dev/pmf-test.c" "$root/compat/skbuff.c" -o "$out/pmf-test" -Wl,--gc-sections -lcrypto
"$out/pmf-test"
