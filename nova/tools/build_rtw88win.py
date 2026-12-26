#!/usr/bin/env python3
"""Build, check and test-sign rtw88win: the RTL8821CS SDIO WiFiCx driver for the Indiedroid Nova.

    python3 tools/build_rtw88win.py

Two halves, as rtw89-win builds them (docs/en/architecture.md, build.md):
  Linux side   rtw88win/third_party/rtw88 (Linux mainline 19a5241d15ae rtw88: 8821C core and SDIO), rtw88win/port/compat and
               rtw88win/port/mac, compiled by rtw88win/hal.sh with clang-22 (aarch64-w64-mingw32, GCC bitfields,
               no FP registers), archived with llvm-lib into build/rtw88win/rtw88hal.lib.
  Windows side rtw88win/port/driver (KMDF, SDIO in sdio.c instead of hw.c) and rtw88win/port/wificx (WiFiCx front
               end), compiled with Microsoft's ARM64 cl under the toolchain folder's Wine with the Vita Pro
               rtw89win settings, but KMDF 1.33, NetAdapterCx 2.4 and WiFiCx 1.1 (rtw89-win's own choice; WPA3-SAE
               needs WiFiCx 1.1), model section 10.0...26100.
Then the same checks as tools/build_package.py: CFG, Inf2Cat /os:10_NI_ARM64, catalog, Vita Pro test signer,
every signature verified, every file hashed in the catalog, and every import resolved against the ARM64
system binaries of the Nova's Windows (26300) in ../ref-26300.  Output: package/rtw88win.
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

VERSION = '0.3.1.14'
here = Path(__file__).resolve().parent.parent
port = here / 'rtw88win/port'
spec = importlib.util.spec_from_file_location('bp', here / 'tools/build_package.py')
bp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bp)            # toolchain (bv), signing, Inf2Cat, catalog, stamp_inf
bv = bp.bv
bp.VERSION = VERSION                   # stamp_inf and the report use the package's version

out = here / 'build/rtw88win'
pkg = here / 'package/rtw88win'
ref = here.parent / 'ref-26300'
KMDF, NETCX, WIFICX = '33', '4', '1'


def hal():
    r = subprocess.run([here / 'rtw88win/hal.sh'], capture_output=True, text=True)
    print(r.stdout.strip().splitlines()[-1])
    if 'failed: 0' not in r.stdout:
        raise SystemExit(r.stdout)
    objs = sorted((here / 'rtw88win/build/hal').glob('*.obj'))
    lib = out / 'rtw88hal.lib'
    subprocess.run(['llvm-lib-22', '/nologo', f'/out:{lib}', *map(str, objs)], check=True)
    return lib, len(objs)


def compile_windows():
    km = bv.km
    includes = [port / 'driver', km, bv.wdk / f'Include/wdf/kmdf/1.{KMDF}', km / 'crt', bv.sdk / 'shared',
                bv.wdk / 'Include/10.0.26100.0/shared', bv.sdk / 'um', bv.crt, bv.sdk / 'ucrt',
                km / f'netcx/kmdf/adapter/2.{NETCX}', km / f'wificx/1.{WIFICX}', km / 'wlan/2.0', bv.sdk / 'shared/netcx/shared/1.0']
    flags = ['/nologo', '/c', '/kernel', '/Zl', '/O2', '/GS', '/guard:cf', '/Zc:wchar_t', '/GR-', '/D_ARM64_',
             '/D_ARM64_WINAPI_PARTITION_DESKTOP_SDK_AVAILABLE=1', '/D_WIN32_WINNT=0x0A00',
             '/DNTDDI_VERSION=0x0a000010', '/DKMDF_VERSION_MAJOR=1', f'/DKMDF_VERSION_MINOR={KMDF}',
             '/DSPB_VERSION_MAJOR=1', '/DSPB_VERSION_MINOR=0', '/DNET_VERSION_MAJOR=2', f'/DNET_VERSION_MINOR={NETCX}',
             '/DWIFI_VERSION_MAJOR=1', f'/DWIFI_VERSION_MINOR={WIFICX}', '/DRpcNO_WINDOWS_H', f'/DRTW_VERSION_RAW={VERSION}']
    files = [f for f in sorted((port / 'driver').glob('*.c')) if f.name != 'hw.c'] + \
        sorted((port / 'wificx').glob('*.cpp'))

    def one(f):
        obj = out / f'{f.parent.name}_{f.stem}.obj'
        extra = ['/Zc:sizedDealloc-'] if f.suffix == '.cpp' else ['/std:c11']
        bv.wine(bv.tools / 'cl.exe', [*flags, *extra, *[f'/I{bv.win(d)}' for d in includes], bv.win(f),
                                     '/Fo' + bv.win(obj)], out / f'{f.parent.name}_{f.stem}.log', check=False)
        return obj

    with ThreadPoolExecutor(max_workers=3) as pool:
        return list(pool.map(one, files)), len(files)


def link(objs, lib):
    wdf = bv.wdk / f'Lib/wdf/kmdf/ARM64/1.{KMDF}'
    libs = [wdf / 'wdfdriverentry.lib', wdf / 'wdfldr.lib'] + [bv.lib / x for x in [
        'bufferoverflowfastfailk.lib', 'ntoskrnl.lib', 'hal.lib', 'libcntpr.lib', 'ndis.lib', 'wdmguid.lib',
        'ksecdd.lib', 'sdbus.lib', 'ntstrsafe.lib', f'wificx/1.{WIFICX}/wificxstub.lib',
        f'netcx/kmdf/adapter/2.{NETCX}/netadaptercxstub.lib', 'wlan/2.0/WificxTLVGenParse.lib']]
    sysraw = out / 'rtw88win.sys'
    bv.wine(bv.tools / 'link.exe',
            ['/nologo', '/machine:arm64', '/driver', '/subsystem:native,10.00', '/osversion:10.0',
             '/entry:FxDriverEntry', '/nodefaultlib', '/dynamicbase', '/nxcompat', '/guard:cf', '/opt:ref',
             '/opt:icf', '/release', '/map:' + bv.win(out / 'rtw88win.map'), '/out:' + bv.win(sysraw),
             *map(bv.win, objs), bv.win(lib), *map(bv.win, libs)], out / 'link.log', check=False)
    bad = []
    for log in sorted(out.glob('*.log')):
        for line in log.read_text(errors='replace').splitlines():
            if re.search(r'\b(fatal )?error [A-Z]*\d{4}', line) or re.search(r'warning LNK\d{4}', line):
                bad.append(f'{log.name}: {line.strip()[:300]}')
    if bad or not sysraw.exists():
        raise SystemExit('\n'.join(bad[:60]) + f'\nbuild failed, logs in {out}')
    info = subprocess.check_output(['llvm-readobj-22', '--file-headers', '--coff-load-config', sysraw])
    assert b'IMAGE_FILE_MACHINE_ARM64' in info and b'IMAGE_DLL_CHARACTERISTICS_GUARD_CF' in info
    return sysraw


def check_imports(sysf):
    text = subprocess.check_output(['llvm-readobj-22', '--coff-imports', sysf], text=True)
    imports, cur = {}, None
    for l in text.splitlines():
        m = re.match(r'\s*Name: (\S+)', l)
        if m:
            cur = m.group(1)
            imports[cur] = []
            continue
        m = re.match(r'\s*Symbol: (\S+)', l)
        if m and cur:
            imports[cur].append(m.group(1))
    files = {f.name.lower(): f for f in ref.iterdir()} if ref.exists() else {}
    report, unresolved = [], 0
    for dll, syms in imports.items():
        path = files.get(dll.lower())
        if path is None:
            report.append(f'{dll}: {len(syms)} imports, no 26300 copy to check against')
            unresolved += len(syms)
            continue
        names = set(re.findall(r'Name: (\S+)', subprocess.check_output(
            ['llvm-readobj-22', '--coff-exports', path], text=True)))
        miss = [s for s in syms if s not in names]
        unresolved += len(miss)
        report.append(f'{dll}: {len(syms) - len(miss)}/{len(syms)}' + (f' MISSING {miss}' if miss else ''))
    return report, unresolved


def main():
    for p in (out, pkg):
        if p.exists():
            shutil.rmtree(p)
        p.mkdir(parents=True)
    lib, nhal = hal()
    objs, nwin = compile_windows()
    sysraw = link(objs, lib)
    print(f'rtw88win: {nhal} Linux-side objects (clang) + {nwin} Windows-side files (MSVC) linked')
    text = bp.stamp_inf((port / 'driver/rtw88win.inf').read_text())
    shutil.copyfile(here / 'firmware/LICENCE.rtlwifi_firmware.txt', pkg / 'LICENCE.rtlwifi_firmware.txt')
    for name in ('LICENSE', 'THIRD_PARTY_NOTICES'):
        shutil.copyfile(port / name, pkg / name)
    bp.package('rtw88win', out, pkg, text, False, sysraw, [here / 'firmware/rtw8821c_fw.bin'])
    report, unresolved = check_imports(pkg / 'rtw88win.sys')
    (out / 'imports.txt').write_text('\n'.join(report) + '\n')
    for line in report:
        print('  imports', line)
    if unresolved:
        print(f'  {unresolved} imports not confirmed against 26300 binaries (see build/rtw88win/imports.txt)')
    # the rtw89-win changes as one patch, for review and provenance
    base = subprocess.check_output(['git', '-C', port, 'rev-list', '--max-parents=0', 'HEAD'], text=True).strip()
    patch = subprocess.check_output(['git', '-C', port, 'diff', base], text=True)
    (here / 'rtw88win/0001-rtw89-win-to-rtw88win.patch').write_text(patch)
    if (here / 'tools/Get-NovaWifiBringup.ps1').exists():   # not in the public tree
        zip_all()


def zip_all():
    import zipfile
    z = here / 'package/Nova-WiFi-SDIO-ARM64-TestSigned.zip'
    if z.exists():
        z.unlink()
    with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED) as zf:
        for d in ('dwmshcsdio', 'rtw88win', 'rtw8821cs'):
            if not (here / 'package' / d).is_dir():
                continue
            for f in sorted((here / 'package' / d).iterdir()):
                zf.write(f, f'{d}/{f.name}')
        zf.write(here / 'tools/Get-NovaWifiBringup.ps1', 'Get-NovaWifiBringup.ps1')
        zf.write(port / 'tools/rtwdiag-rtw88win.ps1', 'rtwdiag-rtw88win.ps1')
    print(f'zip: {z}')


if __name__ == '__main__':
    main()
