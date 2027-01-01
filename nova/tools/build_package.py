#!/usr/bin/env python3
"""Build, check and test-sign the Indiedroid Nova SDIO Wi-Fi packages.

    python3 tools/build_package.py [dwmshcsdio] [rtw8821cs]   (default: both)

  dwmshcsdio  WoR dwcmshc (refs/Rockchip-Windows-Drivers, SOURCE_REV) with
              dwmshcsdio/0001-dwcmshc-sdio.patch applied: the SD host driver
              for the RK3588 SDIO controller, ACPI\\RKCPFE2D only.
  rtw8821cs   src/rtw8821cs: the RTL8821CS bring-up driver (KMDF 1.31) and
              firmware/rtw8821c_fw.bin.

Same toolchain and steps as woa-rockchip's tools/driver-build/build.py and the
Vita Pro builds: Microsoft's ARM64 cl/link (MSVC 14.44, WDK/SDK 10.0.26100)
under the toolchain folder's Wine, /W4 /WX for our own code, CFG on,
Inf2Cat /os:10_NI_ARM64 signability check, the Python catalog writer of
build_vitarmi.py, and osslsigncode with the Vita Pro test signer.  Every
signature is verified, and every file's hash is checked in the catalog.

Output: package/<name> (INF, SYS, CAT, firmware, licences), build/<name>
(objects and logs), package/Nova-WiFi-SDIO-ARM64-TestSigned.zip.
"""
from datetime import datetime, timezone
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import zipfile

SOURCE_REV = 'e00e70d'
VERSION = '0.1.0.1'
here = Path(__file__).resolve().parent.parent
wor = here.parents[1] / 'refs/Rockchip-Windows-Drivers/drivers'
# WOA_ROOT holds woa-rockchip and vita-toolchain (WOA_TOOLCHAIN: another place for that one)
root = Path(os.environ.get('WOA_ROOT', Path.home() / 'windows'))
os.environ.setdefault('VITA_WINE_RUNNER', str(Path(os.environ.get('WOA_TOOLCHAIN', root / 'vita-toolchain')) / 'wine/wine.sh'))
spec = importlib.util.spec_from_file_location('bv', root / 'woa-rockchip/tools/driver-build/build_vitarmi.py')
bv = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bv)


def _sign(before, after):
    subprocess.run([bv.osslsign, 'sign', '-certs', bv.pem, '-key', bv.key, '-h', 'sha256', '-n',
                    'Indiedroid Nova test drivers', '-in', before, '-out', after],
                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)


bv.sign = _sign

COMMON_DEFINES = ['_ARM64_', '_ARM64_WINAPI_PARTITION_DESKTOP_SDK_AVAILABLE=1',
                  '_WIN32_WINNT=0x0A00', 'NTDDI_VERSION=0x0a00000c', 'POOL_NX_OPTIN=1']


def includes(extra):
    return [*extra, bv.km, bv.km / 'crt', bv.sdk / 'shared', bv.wdk / 'Include/10.0.26100.0/shared',
            bv.sdk / 'um', bv.crt, bv.sdk / 'ucrt']


def compile_all(out, files, incs, defines, extra_flags):
    flags = ['/nologo', '/c', '/kernel', '/Zl', '/O2', '/GS', '/guard:cf', '/Zc:wchar_t', '/GR-',
             *extra_flags, *[f'/D{x}' for x in COMMON_DEFINES + defines]]
    objs = []
    for f in files:
        obj = out / f'{f.stem}.obj'
        std = ['/Zc:sizedDealloc-', '/std:c++17'] if f.suffix == '.cpp' else ['/std:c11']
        bv.wine(bv.tools / 'cl.exe', [*flags, *std, *[f'/I{bv.win(x)}' for x in includes(incs)], bv.win(f),
                                     '/Fo' + bv.win(obj)], out / f'{f.stem}.log', check=False)
        objs.append(obj)
    return objs


def link(out, name, objs, libs, kmdf_minor=None):
    libs = [bv.lib / x for x in ['bufferoverflowfastfailk.lib', 'ntoskrnl.lib', 'hal.lib', 'libcntpr.lib', *libs]]
    if kmdf_minor:
        wdf = bv.wdk / f'Lib/wdf/kmdf/ARM64/1.{kmdf_minor}'
        libs = [wdf / 'wdfdriverentry.lib', wdf / 'wdfldr.lib', *libs]
        entry = 'FxDriverEntry'
    else:
        entry = 'GsDriverEntry'
    sysraw = out / f'{name}.sys'
    bv.wine(bv.tools / 'link.exe',
            ['/nologo', '/machine:arm64', '/driver', '/subsystem:native,10.00', '/osversion:10.0',
             f'/entry:{entry}', '/nodefaultlib', '/dynamicbase', '/nxcompat', '/guard:cf', '/opt:ref',
             '/opt:icf', '/release', '/out:' + bv.win(sysraw), *map(bv.win, objs), *map(bv.win, libs)],
            out / 'link.log', check=False)
    bad = 0
    for log in sorted(out.glob('*.log')):
        for line in log.read_text(errors='replace').splitlines():
            if re.search(r'\b(fatal )?error [A-Z]*\d{4}', line) or re.search(r'warning LNK\d{4}', line):
                print(f'  {name}/{log.name}: {line.strip()[:240]}')
                bad += 1
    if bad or not sysraw.exists():
        raise SystemExit(f'{name}: build failed, logs in {out}')
    info = subprocess.check_output(['llvm-readobj-22', '--file-headers', '--coff-load-config', sysraw])
    assert b'IMAGE_FILE_MACHINE_ARM64' in info and b'IMAGE_DLL_CHARACTERISTICS_GUARD_CF' in info
    return sysraw


def stamp_inf(text):
    today = datetime.now(timezone.utc).strftime('%m/%d/%Y')
    text = text.replace('\r\n', '\n').replace('$ARCH$', 'ARM64')
    if re.search(r'(?im)^DriverVer\s*=', text):
        return re.sub(r'(?im)^DriverVer\s*=.*$', f'DriverVer   = {today},{VERSION}', text, count=1)
    return re.sub(r'(?im)^\[Version\]\s*\n', f'[Version]\nDriverVer = {today},{VERSION}\n', text, count=1)


def package(name, out, pkg, inf_text, utf16, sysraw, extra_files):
    inf = pkg / f'{name}.inf'
    body = inf_text.replace('\n', '\r\n')
    inf.write_bytes(b'\xff\xfe' + body.encode('utf-16-le') if utf16 else body.encode('ascii'))
    models = [l.split(';', 1)[0] for l in inf_text.splitlines() if not l.lstrip().startswith(';')]
    hwids = sorted(set(m.group(0) for line in models if '=' in line and ',' in line.split('=', 1)[1]
                       for m in re.finditer(r'(?:ACPI|SD)\\[A-Za-z0-9_&]+', line.split('=', 1)[1])))
    assert hwids, name
    sysf = pkg / f'{name}.sys'
    bv.sign(sysraw, sysf)
    for f in extra_files:
        shutil.copyfile(f, pkg / f.name)

    log = out / 'inf2cat.log'
    bv.wine(bv.inf2cat, ['/driver:' + bv.win(pkg), '/os:10_NI_ARM64', '/verbose'], log, check=False)
    report = log.read_text(errors='replace').replace('\r', '')
    assert 'Signability test complete' in report, report[-1500:]
    assert 'Errors:\nNone' in report, report[-2500:]
    warnings = 'Warnings:\nNone' not in report
    for stray in pkg.glob('*.cat'):
        stray.unlink()

    files = [inf, sysf, *[pkg / f.name for f in extra_files if f.suffix.lower() not in ('.txt', '.md')]]
    cat = pkg / f'{name}.cat'
    bv.add_catalog(files, hwids, out / f'{name}.unsigned.cat')
    bv.sign(out / f'{name}.unsigned.cat', cat)
    for args in (['-in', cat], ['-in', sysf], ['-catalog', cat, '-in', sysf]):
        assert b'Succeeded' in subprocess.check_output([bv.osslsign, 'verify', '-CAfile', bv.pem, *map(str, args)])
    blob = cat.read_bytes()
    for f in files:
        content = subprocess.check_output([bv.strip, f]) if f.suffix == '.sys' else f.read_bytes()
        assert hashlib.sha256(content).digest() in blob, f
    # the public test certificate (DER of the signer's PEM), as in the Bluetooth kit
    der = subprocess.check_output(['openssl', 'x509', '-in', str(bv.pem), '-outform', 'der'])
    (pkg / 'RG-Vita-Pro-test-signer.cer').write_bytes(der)
    sums = ''.join(f'{hashlib.sha256(f.read_bytes()).hexdigest()}  {f.name}\n'
                   for f in sorted(pkg.iterdir()) if f.name != 'SHA256SUMS.txt')
    (pkg / 'SHA256SUMS.txt').write_text(sums)
    print(f'{name} {VERSION}: HWIDs {", ".join(hwids)}; Inf2Cat '
          f'{"warnings, see " + str(log) if warnings else "clean"}; catalog covers '
          f'{", ".join(f.name for f in files)}; signed and verified', flush=True)


def fresh(*dirs):
    for p in dirs:
        if p.exists():
            shutil.rmtree(p)
        p.mkdir(parents=True)


def build_dwmshcsdio():
    name = 'dwmshcsdio'
    work, out, pkg = here / 'build/work' / name, here / 'build' / name, here / 'package' / name
    fresh(work, out, pkg)
    stage = work / 'drivers'
    shutil.copytree(wor, stage, ignore=shutil.ignore_patterns('.git'))
    subprocess.run(['patch', '-s', '-p1', '-d', stage / 'sd', '-i', here / 'dwmshcsdio/0001-dwcmshc-sdio.patch'],
                   check=True)
    src = stage / 'sd/dwcmshc'
    # WPP compiled out, as in work/drivers/build.py (no tracewpp.exe in the toolchain)
    shutil.copyfile(root / 'woa-rockchip/tools/nova-drivers/trace_stub.h', src / 'trace.h')
    for f in src.glob('*.cpp'):
        (src / f'{f.stem}.tmh').write_text('// WPP compiled out (trace_stub.h)\n')
    files = [stage / 'shared/acpiutil.cpp', src / 'dwcmshc.cpp', src / 'rockchip_ops.cpp',
             stage / 'sd/rk_sip_sdmmc_lib/rk_sip_sdmmc_lib.c']
    objs = compile_all(out, files, [src, stage / 'sd/rk_sip_sdmmc_lib', stage / 'lib/arm_smc_lib',
                                    stage / 'include', stage / 'shared'], [], [])
    asm = out / 'ArmSmc.obj'
    # Visual Studio runs .asm through the C preprocessor first; armasm64 alone
    # rejects the file's // comments, so turn them into ; comments.
    asm_src = stage / 'lib/arm_smc_lib/arm64/ArmSmc.asm'
    asm_src.write_text(re.sub(r'//', ';', asm_src.read_text()))
    bv.wine(bv.tools / 'armasm64.exe', ['-nologo', bv.win(asm_src), '-o',
                                        bv.win(asm)], out / 'ArmSmc.log', check=False)
    sysraw = link(out, name, objs + [asm], ['sdport.lib', 'ntstrsafe.lib'])
    raw = (Path.home() / 'windows/woa-rockchip/drivers/sd/dwcmshc/dwmshcsdio.inx').read_bytes()
    text = stamp_inf(raw.decode('utf-16'))
    for lic in (src / 'LICENSE', wor.parent / 'LICENSE'):
        if lic.exists():
            shutil.copyfile(lic, pkg / 'LICENSE')
            break
    package(name, out, pkg, text, True, sysraw, [])
    shutil.rmtree(work)


def build_rtw8821cs():
    name = 'rtw8821cs'
    out, pkg = here / 'build' / name, here / 'package' / name
    fresh(out, pkg)
    src = here / 'src/rtw8821cs'
    minor = '31'
    objs = compile_all(out, [src / 'driver.c', src / 'rtwhw.c'],
                       [src, bv.wdk / f'Include/wdf/kmdf/1.{minor}'],
                       ['KMDF_VERSION_MAJOR=1', f'KMDF_VERSION_MINOR={minor}'],
                       ['/W4', '/WX', '/wd4324', '/wd5103'])
    sysraw = link(out, name, objs, ['sdbus.lib', 'ntstrsafe.lib', 'wdmsec.lib'], kmdf_minor=minor)
    text = stamp_inf((src / 'rtw8821cs.inf').read_text())
    package(name, out, pkg, text, False, sysraw,
            [here / 'firmware/rtw8821c_fw.bin', here / 'firmware/LICENCE.rtlwifi_firmware.txt'])


def zip_all():
    z = here / 'package/Nova-WiFi-SDIO-ARM64-TestSigned.zip'
    if z.exists():
        z.unlink()
    with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED) as zf:
        for d in ('dwmshcsdio', 'rtw8821cs'):
            for f in sorted((here / 'package' / d).iterdir()):
                zf.write(f, f'{d}/{f.name}')
        for t in ('tools/Get-NovaWifiBringup.ps1',):
            if (here / t).exists():
                zf.write(here / t, Path(t).name)
    print(f'zip: {z}')


if __name__ == '__main__':
    todo = sys.argv[1:] or ['dwmshcsdio', 'rtw8821cs']
    for n in todo:
        {'dwmshcsdio': build_dwmshcsdio, 'rtw8821cs': build_rtw8821cs}[n]()
    if set(todo) == {'dwmshcsdio', 'rtw8821cs'}:
        zip_all()
