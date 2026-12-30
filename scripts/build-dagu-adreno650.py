#!/usr/bin/env python3
"""Adreno650 (drivers/Adreno650, NativeAdreno for pipa's Adreno 650: a6xx with a GMU): build/adreno650/libAdreno650.a, the
archive that CONFIG_XNU_NATIVE_ADRENO links (CONFIG_XNU_NATIVE_ADRENO_ARCHIVE). After UniXNU-tb128fu's build-native-adreno-a6xx.py
(the Adreno 610 half: GPU context, ring, submission, timer, user client and publication objects with the SMMU and PM4 kits;
Adreno650 began as the pipa branch of the NativeAdreno fork, off its tb128fu branch), plus what the A650's GMU needs: the GMU's
SMMU context and memory (NativeAdrenoGmuContext/Memory), the HFI kit (kits/AdrenoFirmware) and the A650 cold start
(package/A650Gmu.c). NativeAdrenoService.cpp (sheng's A740 service) stays out; the board probe (package/GpuProbe.cpp,
pipa-gpu=<mode>) drives these objects. No firmware is embedded here: the GMU, SQE and zap images are the board probe's
(build-gop-legacy-display.py)."""
import json, os, re, shutil, subprocess, sys
from pathlib import Path
ROOT = (
    Path(os.environ['UNIXNU_ROOT']).expanduser().resolve()
    if os.environ.get('UNIXNU_ROOT')
    else (
        Path.cwd().resolve()
        if ((Path.cwd() / 'scripts/kernel_target.py').is_file() or (Path.cwd() / 'build/xnu').is_dir() or (Path.cwd() / 'unixnu').is_file())
        else Path(__file__).resolve().parents[1]
    )
)
DEVICE = Path(os.environ['UNIXNU_DEVICE']).expanduser().resolve() if os.environ.get('UNIXNU_DEVICE') else Path(__file__).resolve().parents[1]
c_recipe = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json').read_text().strip().rstrip(','))
cxx_recipe = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
out = ROOT / 'build/adreno650'
out.mkdir(parents=True, exist_ok=True)
driver = next((p for p in (DEVICE / 'scripts/dagu-gpu/Adreno650', ROOT / 'scripts/dagu-gpu/Adreno650', DEVICE / 'drivers/Adreno650', ROOT / 'drivers/Adreno650') if (p / 'NativeAdrenoGpuContext.cpp').is_file()), DEVICE / 'scripts/dagu-gpu/Adreno650')
turnip_dir = next((p for p in (DEVICE / 'scripts/dagu-gpu/TurnipMetalCore', ROOT / 'scripts/dagu-gpu/TurnipMetalCore') if (p / 'GpuDevice.cpp').is_file()), DEVICE / 'scripts/dagu-gpu/TurnipMetalCore')
smmu_dir = next((p for p in (DEVICE / 'scripts/dagu-gpu/ArmSmmu4K', ROOT / 'scripts/dagu-gpu/ArmSmmu4K', ROOT / 'kits/ArmSmmu4K', DEVICE / 'kits/ArmSmmu4K') if list(p.glob('ArmSmmu4K*.c'))), DEVICE / 'scripts/dagu-gpu/ArmSmmu4K')
gmu_c = next((p for p in (DEVICE / 'scripts/dagu-gpu/A650Gmu.c', ROOT / 'scripts/dagu-gpu/A650Gmu.c') if p.is_file()), DEVICE / 'scripts/dagu-gpu/A650Gmu.c')
sources = sorted(smmu_dir.glob('ArmSmmu4K*.c')) + [ROOT / 'kits/AdrenoPM4/AdrenoPM4.c']
# The HFI kit and the A650 cold start that uses it.
sources += [ROOT / 'kits/AdrenoFirmware' / (name + '.c') for name in ('AdrenoFirmware', 'AdrenoHfi', 'AdrenoHfiStartup', 'AdrenoHfiVotes')]
sources += [gmu_c]
# Legacy NativeAdreno A650 stack + GMU SMMU context + TurnipMetalCore dual-track Adreno 650 bridge.
sources += [driver / (name + '.cpp') for name in (
    'NativeAdrenoGpuContext', 'NativeAdrenoSmmuContext', 'NativeAdrenoSmmuMemory',
    'NativeAdrenoMemory', 'NativeAdrenoCpu', 'NativeAdrenoVm', 'NativeAdrenoRing', 'NativeAdrenoSubmit', 'NativeAdrenoTimer',
    'NativeAdrenoUserClient', 'NativeAdrenoPublish', 'NativeAdrenoCpInit', 'NativeAdrenoIrq',
    'NativeAdrenoGmuContext', 'NativeAdrenoGmuMemory', 'NativeAdrenoA650Pipeline',
    'DaguTurnipRings', 'DaguTurnipDevice')]
if turnip_dir.is_dir():
    sources += [turnip_dir / (name + '.cpp') for name in (
        'DaguIOSurfaceBridge', 'GpuCache', 'GpuDevice', 'GpuMemory', 'GpuResidency',
        'GpuScheduler', 'GpuSpace', 'GpuSurfaceCache', 'GpuUserClient', 'GpuWindows')]
objects = []
is_macos = (
    os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
    or any(a in ('-DXNU_TARGET_OS_OSX', '-DXNU_TARGET_OS_OSX=1') for a in cxx_recipe['arguments'])
)
for source in sources:
    if is_macos and source.name == 'NativeAdrenoPublish.cpp':
        staged = out / 'NativeAdrenoPublish.macos.cpp'
        text = source.read_text(encoding='utf-8')
        if '"WindowServer"' not in text:
            if '"backboardd"' not in text:
                sys.exit('NativeAdrenoPublish.cpp missing expected render-server checks')
            text = text.replace('"backboardd"', '"WindowServer"')
        staged.write_text(text, encoding='utf-8')
        source = staged
    recipe = c_recipe if source.suffix == '.c' else cxx_recipe
    obj = out / (source.stem + ('.kit.o' if source.suffix == '.c' else '.o'))
    command, i = [], 0
    while i < len(recipe['arguments']):
        value = recipe['arguments'][i]
        if value == recipe['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(obj)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and i + 1 < len(recipe['arguments']) and recipe['arguments'][i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W') and value not in ('-MD', '-MP'):
            command.append(value)
        i += 1
    command += ['-I', str(ROOT / 'kits/AdrenoPM4'), '-I', str(smmu_dir), '-I', str(ROOT / 'kits/AdrenoFirmware'),
                '-I', str(gmu_c.parent), '-I', str(ROOT / '.cache/xnu-work/osfmk'),
                '-I', str(driver), '-I', str(turnip_dir), '-Wall', '-Wextra', '-Werror',
                '-Wno-unused-parameter', '-Wno-incompatible-sysroot', '-Wno-c99-designator',
                '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier',
                '-Wno-missing-designated-field-initializers', '-Wno-unknown-warning-option']
    result = subprocess.run(command, cwd=recipe['directory'], capture_output=True, text=True)
    if result.returncode:
        sys.exit(str(source) + ':\n' + result.stderr[-2500:])
    objects.append(obj)
archive = out / 'libAdreno650.a'
archive.unlink(missing_ok=True)
for ar in (['xcrun', 'ar'], ['ar']):
    try:
        subprocess.run(ar + ['rcs', archive, *objects], check=True)
        break
    except (subprocess.CalledProcessError, FileNotFoundError):
        continue
else:
    sys.exit('build-dagu-adreno650: no usable ar tool found')
# build-xnu-4k-baseline.sh hardcodes build/adreno740/libAdreno740.a when XNU_NATIVE_ADRENO=1.
compat_dir = ROOT / 'build/adreno740'
compat_dir.mkdir(parents=True, exist_ok=True)
shutil.copyfile(archive, compat_dir / 'libAdreno740.a')
# Every NativeAdreno or kit symbol the objects use must be defined by them; the rest is the kernel's.
nm_out = None
for nm_cmd in (['xcrun', 'nm', '-gP', archive], ['llvm-nm', '-gP', archive], ['nm', '-gP', archive]):
    try:
        nm_out = subprocess.run(nm_cmd, capture_output=True, text=True, check=True).stdout
        break
    except (subprocess.CalledProcessError, FileNotFoundError):
        continue
if nm_out is None:
    sys.exit('build-dagu-adreno650: no usable nm tool found')
nm = nm_out.splitlines()
defined = {f.split()[0] for f in nm if len(f.split()) > 1 and f.split()[1] in 'TSDBC'}
undefined = {f.split()[0] for f in nm if len(f.split()) > 1 and f.split()[1] == 'U'}
missing = sorted(s for s in undefined - defined if re.search(r'NativeAdreno|native_adreno|ArmSmmu4K|AdrenoPM4|AdrenoHfi|AdrenoFirmware|A650Gmu|Sheng|DaguTurnip|DaguIOSurface|GpuStart|GpuNewUserClient|GpuWindows|GpuSurfaceCache', s))
if missing:
    sys.exit('NativeAdreno/TurnipMetal symbols used but not built here: ' + ', '.join(missing))
required = ('_NativeAdrenoGpuContextBringup', '_NativeAdrenoGpuContextBuffers', '_NativeAdrenoGpuContextVm', '_native_adreno_publish',
            '_NativeAdrenoA650StartAndPublish',
            '_DaguTurnipA650StartAndPublish', '_DaguTurnipA650HandleIrq', '_DaguTurnipA650Tick',
            '_ArmSmmu4KAttachStreams', '_ArmSmmu4KPagedInit', '_AdrenoPM4Type7',
            '_NativeAdrenoGmuContextBringupRoutes', '_NativeAdrenoGmuContextPayloads',
            '_A650GmuColdStart', '_A650GmuBuildStartup')
absent = [s for s in required if s not in defined]
if absent:
    sys.exit('Required definitions absent: ' + ', '.join(absent))
print('PASS: %d Adreno 650 + TurnipMetalCore objects archived' % len(objects))
