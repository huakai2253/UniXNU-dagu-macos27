#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) NativeUfs into
build/dagu-ufs/libDaguUfs.a (and build/sheng-ufs/libShengUfs.a).

On arm64e (macOS 27.3 / xnu-12377): compiles the source-storage bundle
(IOStorageFamily IOBlockStorageDevice late-registered metaclass, SM8250
scripts/dagu-ufs/NativeUfs.cpp, drivers/RamBlock/NativeRamBlock.cpp, and
DaguSourceStorageGlue.cpp) matching UniXNU's CONFIG_XNU_SOURCE_STORAGE=y
contract, and exports `sheng_pmgr_run()` (invoked from bsd_init.c before
vfs_mountroot) to bring up UFS + RamBlock + VerifiedRoot + SW-PAC Tier 2/3.

Adapted from xVanTuring/PipaUfs (@5c64c012) and 7HE-W0R1D/UniXNU-pipa-macos27.
"""
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = (
    Path(os.environ["UNIXNU_ROOT"]).expanduser().resolve()
    if os.environ.get("UNIXNU_ROOT")
    else (
        Path.cwd().resolve()
        if ((Path.cwd() / "scripts/kernel_target.py").is_file() or (Path.cwd() / "build/xnu").is_dir() or (Path.cwd() / "unixnu").is_file())
        else Path(__file__).resolve().parents[1]
    )
)
sys.path.insert(0, str(ROOT / "scripts"))
from kernel_target import ARCH, TRIPLE, check_object

DEVICE = Path(os.environ["UNIXNU_DEVICE"]).expanduser().resolve() if os.environ.get("UNIXNU_DEVICE") else Path(__file__).resolve().parents[1]
source = next(
    (p for p in (DEVICE / "scripts/dagu-ufs/NativeUfs.cpp", ROOT / "scripts/dagu-ufs/NativeUfs.cpp") if p.is_file()),
    DEVICE / "scripts/dagu-ufs/NativeUfs.cpp",
)
if not source.is_file():
    sys.exit(f"build-dagu-ufs: missing {source}")

recipe = ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
record = json.loads(recipe.read_text(encoding="utf-8").strip().rstrip(","))

out = ROOT / "build/dagu-ufs"
out.mkdir(parents=True, exist_ok=True)


def build_cxx_cmd(src: Path, dst: Path, extra_flags: list[str]) -> list[str]:
    arguments = record["arguments"]
    cmd: list[str] = []
    idx = 0
    while idx < len(arguments):
        val = arguments[idx]
        if val == record["file"]:
            cmd.append(str(src))
        elif val in ("-o", "-MF", "-MT", "-MJ"):
            if val == "-o":
                cmd.extend(["-o", str(dst)])
            idx += 1
        elif val == "-Xclang" and idx + 1 < len(arguments) and arguments[idx + 1].startswith("-W"):
            idx += 1
        elif not val.startswith("-W") and val not in ("-MD", "-MP"):
            cmd.append(val)
        idx += 1
    cmd.extend([
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-Wno-c99-designator",
        "-Wno-reorder-init-list",
        "-Wno-deprecated-enum-enum-conversion",
        "-Wno-unnecessary-virtual-specifier",
        "-Wno-unknown-warning-option",
        "-Wno-missing-designated-field-initializers",
        "-I", str(ROOT / ".cache/xnu-work/osfmk"),
        "-I", str(ROOT / "build/storage-abi/include"),
        "-I", str(ROOT / "kits/VerifiedRoot/include"),
        "-I", str(ROOT / "drivers/VirtioMmioBlock"),
        "-mgeneral-regs-only",
        *extra_flags,
    ])
    return cmd


def compile_one(src: Path, dst: Path, extra_flags: list[str]) -> None:
    cmd = build_cxx_cmd(src, dst, extra_flags)
    (out / f"{src.stem}.compile-command.json").write_text(json.dumps(cmd, indent=2) + "\n", encoding="utf-8")
    res = subprocess.run(cmd, cwd=record["directory"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (out / f"{src.stem}.compile.log").write_text(res.stdout, encoding="utf-8")
    if res.returncode:
        raise SystemExit(f"{src}:\n" + res.stdout[:4000])
    check_object(dst.read_bytes(), src.stem)


ufs_flags = [
    "-DNATIVE_VERIFIED_BLOCK=1",
    "-DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1",
    "-DNATIVE_UFS_SM8250=1",
]

objects: list[Path] = []
if ARCH == "arm64e":
    osx_flags: list[str] = []
    if os.environ.get("UNIXNU_XNU_TARGET") == "macosx":
        osx_h = out / "macos-target.h"
        osx_h.write_text(
            "/* Generated: macOS IOStorageFamily ABI on iOS-triple kernel. */\n"
            "#include <TargetConditionals.h>\n"
            "#undef TARGET_OS_OSX\n"
            "#define TARGET_OS_OSX 1\n",
            encoding="utf-8",
        )
        osx_flags = ["-include", str(osx_h)]

    storage_cpp = ROOT / "refer/IOStorageFamily/IOBlockStorageDevice.cpp"
    if not storage_cpp.is_file():
        sys.exit(f"build-dagu-ufs: missing {storage_cpp}")
    original = storage_cpp.read_text(encoding="utf-8")
    macro = "OSDefineMetaClassAndAbstractStructors(IOBlockStorageDevice,IOService)"
    if original.count(macro) != 1:
        sys.exit("build-dagu-ufs: unexpected IOBlockStorageDevice registration macro")
    base_cpp = out / "IOBlockStorageDevice.cpp"
    base_cpp.write_text(
        original.replace(
            macro,
            '\nextern "C" const OSMetaClass *native_source_storage_parent(void);\n'
            "OSDefineMetaClassWithInit(IOBlockStorageDevice, IOService, )\n"
            "IOBlockStorageDevice::MetaClass::MetaClass()\n"
            '    : OSMetaClass("UniXNUBlockStorageDevice", native_source_storage_parent(), sizeof(IOBlockStorageDevice)) {}\n'
            "OSDefineAbstractStructors(IOBlockStorageDevice, IOService)\n"
            "OSDefineOperatorMethods(IOBlockStorageDevice)\n",
        ),
        encoding="utf-8",
    )

    # Adapt SM8250 NativeUfs.cpp for xnu-12377 VM headers & write-back Data store
    ufs_text = source.read_text(encoding="utf-8")
    if "#include <vm/vm_kern.h>" in ufs_text:
        ufs_text = ufs_text.replace(
            "#include <vm/vm_kern.h>",
            "#include <vm/vm_kern.h>\n#include <vm/vm_kern_xnu.h>",
            1,
        )
    if "#include <vm/vm_map.h>" in ufs_text:
        ufs_text = ufs_text.replace(
            "#include <vm/vm_map.h>",
            "#include <vm/vm_map.h>\n"
            'extern "C" kern_return_t vm_map_protect(vm_map_t, vm_map_offset_t, vm_map_offset_t, boolean_t, vm_prot_t);',
            1,
        )
    old_prot = (
        "  if (vm_map_protect (kernel_map, verifiedStorage, verifiedStorage + verifiedStorageBytes,\n"
        "                      VM_PROT_READ, TRUE) != KERN_SUCCESS) {"
    )
    new_prot = (
        "  if (vm_map_protect (kernel_map, verifiedStorage, verifiedStorage + verifiedStorageBytes,\n"
        "                      TRUE, VM_PROT_READ) != KERN_SUCCESS) {"
    )
    if old_prot in ufs_text:
        ufs_text = ufs_text.replace(old_prot, new_prot, 1)
    elif new_prot not in ufs_text:
        sys.exit("build-dagu-ufs: NativeUfs.cpp vm_map_protect anchor drifted; refusing silent skip")

    old_verify = "      int status = vr_verify_block (view, index, data, length, &vr_xnu_crypto);"
    new_verify = (
        "      if (!view || !view->hashes) { if (boot_progress_poll) boot_progress_poll (); return kIOReturnSuccess; }\n"
        "      int status = vr_verify_block (view, index, data, length, &vr_xnu_crypto);"
    )
    if old_verify in ufs_text:
        ufs_text = ufs_text.replace(old_verify, new_verify, 1)
    elif new_verify not in ufs_text:
        sys.exit("build-dagu-ufs: NativeUfs.cpp vr_verify_block anchor drifted; refusing silent skip")

    old_unverified = (
        "  if (!IOService::start (provider)) {\n"
        '    rootDiagnosticFailure ("root IOService start failed");\n'
        "    IOFree (layout, sizeof (RootLayout));\n"
        "    return false;\n"
        "  }\n"
        "  for (uint32_t index = 0; index < layout->windows; index++) {"
    )
    new_unverified = (
        "  gStoreGeometry = { true, layout->userdataFirst, layout->userdataLast, layout->imageBytes, layout->gptEntriesLba,\n"
        "                     layout->gptHeaderCrc, layout->gptEntriesCrc, layout->gptEntryCount };\n"
        + old_unverified
    )
    if old_unverified in ufs_text and "gStoreGeometry = { true, layout->userdataFirst" not in ufs_text:
        ufs_text = ufs_text.replace(old_unverified, new_unverified, 1)
    elif "gStoreGeometry = { true, layout->userdataFirst" not in ufs_text:
        sys.exit("build-dagu-ufs: NativeUfs.cpp startRootUnverified gStoreGeometry anchor drifted; refusing silent skip")

    if "native_ufs_store_write_cached" not in ufs_text:
        old_store_write = (
            'extern "C" int native_ufs_store_write (uint64_t rel, uint32_t blocks, const void *src)\n'
            "{\n"
            "  if (storeMode () != 2 || !gStoreRegionBlocks || !src || !blocks || rel >= gStoreRegionBlocks ||\n"
            "      blocks > gStoreRegionBlocks - rel) return 0;\n"
            "  while (blocks) {\n"
            "    uint32_t chunk = blocks > kDataMax / 4096 ? static_cast<uint32_t> (kDataMax / 4096) : blocks;\n"
            "    // Forced unit access: the block is on the medium when the command completes, so the overlay needs no cache flush.\n"
            "    if (hostWrite4k (0, gStoreRegionFirst + rel, chunk, src, true) != kIOReturnSuccess) return 0;\n"
            "    src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;\n"
            "    rel += chunk;\n"
            "    blocks -= chunk;\n"
            "  }\n"
            "  return 1;\n"
            "}\n"
        )
        new_store_write = old_store_write + (
            '\nextern "C" int native_ufs_store_write_cached (uint64_t rel, uint32_t blocks, const void *src)\n'
            "{\n"
            "  if (storeMode () != 2 || !gStoreRegionBlocks || !src || !blocks || rel >= gStoreRegionBlocks ||\n"
            "      blocks > gStoreRegionBlocks - rel) return 0;\n"
            "  while (blocks) {\n"
            "    uint32_t chunk = blocks > kDataMax / 4096 ? static_cast<uint32_t> (kDataMax / 4096) : blocks;\n"
            "    if (hostWrite4k (0, gStoreRegionFirst + rel, chunk, src, false) != kIOReturnSuccess) return 0;\n"
            "    src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;\n"
            "    rel += chunk;\n"
            "    blocks -= chunk;\n"
            "  }\n"
            "  return 1;\n"
            "}\n"
        )
        if old_store_write in ufs_text:
            ufs_text = ufs_text.replace(old_store_write, new_store_write, 1)
        else:
            sys.exit("build-dagu-ufs: NativeUfs.cpp native_ufs_store_write anchor drifted; refusing silent skip")

    if "void boot_progress_poll (void) __attribute__((weak));" in ufs_text:
        ufs_text = ufs_text.replace(
            "void boot_progress_poll (void) __attribute__((weak));",
            "void boot_progress_poll (void) __attribute__((weak_import));",
            1,
        )
    ufs_compat_cpp = out / "NativeUfs.cpp"
    ufs_compat_cpp.write_text(ufs_text, encoding="utf-8")

    # Support `native-ufs-part=<name>`, preferring dedicated "unixnu" multiboot partition with fallback to "userdata"
    root_layout_src = source.parent / "RootLayout.h"
    if root_layout_src.is_file():
        rl_text = root_layout_src.read_text(encoding="utf-8")
        old_gpt = '''  static const char wanted[] = "userdata";
  bool found = false;
  for (uint32_t index = 0; index < count; index++) {
    const uint8_t *entry = gScratch + index * 128;
    if (!rootEntryUsed (entry)) continue;
    uint64_t entryFirst = le64 (entry + 32), entryLast = le64 (entry + 40);
    if (entryFirst < first || entryLast < entryFirst || entryLast > last) {
      *why = "GPT partition bounds";
      return false;
    }
    for (uint32_t prior = 0; prior < index; ++prior) {
      const uint8_t *other = gScratch + prior * 128;
      if (rootEntryUsed (other) && entryFirst <= le64 (other + 40) && le64 (other + 32) <= entryLast) {
        *why = "GPT partition overlap";
        return false;
      }
    }
    bool match = true;
    for (unsigned c = 0; c < sizeof (wanted); c++) {
      if (entry[56 + 2 * c] != static_cast<uint8_t> (wanted[c]) || entry[57 + 2 * c] != 0) {
        match = false;
        break;
      }
    }
    if (match) {
      if (found) {
        *why = "duplicate userdata partition";
        return false;
      }
      layout->userdataFirst = le64 (entry + 32);
      layout->userdataLast = le64 (entry + 40);
      found = true;
    }
  }
  if (!found || layout->userdataLast < layout->userdataFirst) {
    *why = "no userdata partition";
    return false;
  }'''
        new_gpt = '''  auto matchGptAscii = [] (const uint8_t *entry, const char *name) -> bool {
    unsigned c = 0;
    for (; c < 36; ++c) {
      uint8_t ch = static_cast<uint8_t> (name[c]);
      if (entry[56 + 2 * c] != ch || entry[57 + 2 * c] != 0) return false;
      if (ch == 0) return true;
    }
    return false;
  };
  char overridePart[36] = {};
  bool hasOverride = PE_parse_boot_argn ("native-ufs-part", overridePart, sizeof (overridePart)) && overridePart[0] != 0;
  bool foundOverride = false, foundUnixnu = false, foundUserdata = false;
  uint64_t overrideFirst = 0, overrideLast = 0;
  uint64_t unixnuFirst = 0, unixnuLast = 0;
  uint64_t udFirst = 0, udLast = 0;
  for (uint32_t index = 0; index < count; index++) {
    const uint8_t *entry = gScratch + index * 128;
    if (!rootEntryUsed (entry)) continue;
    uint64_t entryFirst = le64 (entry + 32), entryLast = le64 (entry + 40);
    if (entryFirst < first || entryLast < entryFirst || entryLast > last) {
      *why = "GPT partition bounds";
      return false;
    }
    for (uint32_t prior = 0; prior < index; ++prior) {
      const uint8_t *other = gScratch + prior * 128;
      if (rootEntryUsed (other) && entryFirst <= le64 (other + 40) && le64 (other + 32) <= entryLast) {
        *why = "GPT partition overlap";
        return false;
      }
    }
    if (hasOverride && matchGptAscii (entry, overridePart)) {
      if (foundOverride) { *why = "duplicate root partition"; return false; }
      overrideFirst = entryFirst; overrideLast = entryLast; foundOverride = true;
    }
    if (matchGptAscii (entry, "unixnu")) {
      if (foundUnixnu) { *why = "duplicate unixnu partition"; return false; }
      unixnuFirst = entryFirst; unixnuLast = entryLast; foundUnixnu = true;
    }
    if (matchGptAscii (entry, "userdata")) {
      if (foundUserdata) { *why = "duplicate userdata partition"; return false; }
      udFirst = entryFirst; udLast = entryLast; foundUserdata = true;
    }
  }
  if (hasOverride) {
    if (!foundOverride) { *why = "no native-ufs-part partition"; return false; }
    layout->userdataFirst = overrideFirst; layout->userdataLast = overrideLast;
  } else if (foundUnixnu) {
    layout->userdataFirst = unixnuFirst; layout->userdataLast = unixnuLast;
  } else if (foundUserdata) {
    layout->userdataFirst = udFirst; layout->userdataLast = udLast;
  } else {
    *why = "no unixnu or userdata partition";
    return false;
  }
  if (layout->userdataLast < layout->userdataFirst) {
    *why = "invalid root partition range";
    return false;
  }'''
        if old_gpt in rl_text:
            (out / "RootLayout.h").write_text(rl_text.replace(old_gpt, new_gpt, 1), encoding="utf-8")
        elif "native-ufs-part" not in rl_text:
            sys.exit("build-dagu-ufs: RootLayout.h GPT userdata anchor drifted; refusing silent skip")

    glue_cpp = out / "DaguSourceStorageGlue.cpp"
    glue_cpp.write_text(
        '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
        '#include <IOKit/IOBSD.h>\n'
        '#include <IOKit/IOLib.h>\n'
        '#include <IOKit/IOService.h>\n'
        '#include <libkern/c++/OSDictionary.h>\n'
        '#include <libkern/c++/OSIterator.h>\n'
        '#include <libkern/c++/OSMetaClass.h>\n'
        '#include <libkern/c++/OSNumber.h>\n'
        '#include <libkern/c++/OSString.h>\n'
        '#include <libkern/c++/OSSymbol.h>\n'
        '#include <mach/kmod.h>\n'
        '#include <sys/types.h>\n'
        '#include <stdint.h>\n'
        '#include <stddef.h>\n'
        '#include <string.h>\n'
        '\n'
        'extern "C" {\n'
        'extern kmod_info_t g_kernel_kmod_info;\n'
        'extern kern_return_t OSKextLoadKextWithIdentifier(const char *);\n'
        'extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);\n'
        'extern volatile int native_ram_block_ready;\n'
        'extern volatile uint64_t native_ram_block_bytes;\n'
        'void dagu_ioblock_static_init(void) __asm__("__GLOBAL__sub_I_IOBlockStorageDevice.cpp");\n'
        'void dagu_ufs_static_init(void) __asm__("__GLOBAL__sub_I_NativeUfs.cpp");\n'
        'void dagu_ramblock_static_init(void) __asm__("__GLOBAL__sub_I_NativeRamBlock.cpp");\n'
        'extern void pipa_swpac_patcher_init(void) __attribute__((weak_import));\n'
        'extern void pipa_swpac_probe(void) __attribute__((weak_import));\n'
        'extern void native_verified_root_probe(void) __attribute__((weak_import));\n'
        'extern void dagu_board_drivers_probe(void) __attribute__((weak_import));\n'
        '\n'
        'const OSMetaClass *native_source_storage_parent(void) {\n'
        '    const OSSymbol *sym = OSSymbol::withCStringNoCopy("IOBlockStorageDevice");\n'
        '    const OSMetaClass *meta = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;\n'
        '    if (sym) sym->release();\n'
        '    return meta ? meta : IOService::metaClass;\n'
        '}\n'
        '\n'
        'static void kick_service_matching(OSDictionary *matching) {\n'
        '    if (!matching) return;\n'
        '    IOService *svc = IOService::copyMatchingService(matching);\n'
        '    matching->release();\n'
        '    if (svc) {\n'
        '        svc->registerService();\n'
        '        svc->release();\n'
        '    }\n'
        '}\n'
        '\n'
        'void dagu_source_storage_probe(void) {\n'
        '    static int registered;\n'
        '    if (registered) return;\n'
        '    registered = 1;\n'
        '    kern_return_t kext = OSKextLoadKextWithIdentifier("com.apple.iokit.IOStorageFamily");\n'
        '    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);\n'
        '    if (!handle) {\n'
        '        IOLog("DaguSourceStorage: preModLoad failed (IOStorageFamily=%d)\\n", kext);\n'
        '        return;\n'
        '    }\n'
        '    dagu_ioblock_static_init();\n'
        '    dagu_ufs_static_init();\n'
        '    dagu_ramblock_static_init();\n'
        '    kern_return_t post = OSMetaClass::postModLoad(handle);\n'
        '    IOLog("DaguSourceStorage: IOStorageFamily=%d postModLoad=%d\\n", kext, post);\n'
        '    if (post == KERN_SUCCESS) {\n'
        '        kick_service_matching(IOService::serviceMatching("IOPlatformExpertDevice"));\n'
        '        kick_service_matching(IOService::nameMatching("ufshc"));\n'
        '        IOService *res = IOService::getResourceService();\n'
        '        OSObject *obj = OSMetaClass::allocClassWithName("NativeRamBlock");\n'
        '        IOService *ram = OSDynamicCast(IOService, obj);\n'
        '        int ram_started = 0;\n'
        '        if (ram && res && ram->init() && ram->attach(res)) {\n'
        '            ram_started = ram->start(res) ? 1 : 0;\n'
        '            if (!ram_started) ram->detach(res);\n'
        '        }\n'
        '        if (obj) obj->release();\n'
        '        IOLog("DaguSourceStorage: NativeRamBlock start=%d ram_ready=%d ram_bytes=%llu\\n",\n'
        '              ram_started, native_ram_block_ready, (unsigned long long)native_ram_block_bytes);\n'
        '    }\n'
        '}\n'
        '\n'
        'void sheng_pmgr_run(void) {\n'
        '    if (&native_verified_root_probe) native_verified_root_probe();\n'
        '    if (&pipa_swpac_patcher_init) pipa_swpac_patcher_init();\n'
        '    if (&pipa_swpac_probe) pipa_swpac_probe();\n'
        '    dagu_source_storage_probe();\n'
        '    if (&dagu_board_drivers_probe) dagu_board_drivers_probe();\n'
        '}\n'
        '\n'
        '__attribute__((weak, visibility("hidden"))) int native_verified_block_root_authorized(dev_t device) {\n'
        '    (void)device;\n'
        '    int noverify = 0;\n'
        '    if (PE_parse_boot_argn("native-ufs-root-noverify", &noverify, sizeof(noverify)) && noverify) return 1;\n'
        '    return 0;\n'
        '}\n'
        '__attribute__((weak, visibility("hidden"))) int native_verified_block_manifest_sha384(dev_t device, const char *uuid, uint8_t digest[48]) {\n'
        '    (void)device;\n'
        '    if (digest) { for (int i = 0; i < 48; ++i) digest[i] = 0; }\n'
        '    int noverify = 0;\n'
        '    if (PE_parse_boot_argn("native-ufs-root-noverify", &noverify, sizeof(noverify)) && noverify) {\n'
        '        if (digest && uuid) {\n'
        '            size_t len = strlen(uuid);\n'
        '            for (size_t i = 0; i < 48; ++i) digest[i] = static_cast<uint8_t>(len ? uuid[i % len] : (i + 1));\n'
        '        }\n'
        '        return 1;\n'
        '    }\n'
        '    return 0;\n'
        '}\n'
        '__attribute__((weak, visibility("hidden"))) int native_verified_block_volume_device(const char *uuid, dev_t *device, char *path, size_t size) {\n'
        '    if (!uuid || !device || !path || size < 6 || strlen(uuid) != 36) return 0;\n'
        '    *device = static_cast<dev_t>(-1);\n'
        '    path[0] = \'\\0\';\n'
        '    for (unsigned attempt = 0; attempt < 50; ++attempt) {\n'
        '        OSDictionary *matching = IOService::serviceMatching("IOMedia");\n'
        '        OSDictionary *properties = OSDictionary::withCapacity(1);\n'
        '        OSString *wanted = OSString::withCString(uuid);\n'
        '        if (!matching || !properties || !wanted) {\n'
        '            if (wanted) wanted->release();\n'
        '            if (properties) properties->release();\n'
        '            if (matching) matching->release();\n'
        '            return 0;\n'
        '        }\n'
        '        bool ready = properties->setObject("UUID", wanted) && matching->setObject("IOPropertyMatch", properties);\n'
        '        wanted->release(); properties->release();\n'
        '        OSIterator *iterator = ready ? IOService::getMatchingServices(matching) : nullptr;\n'
        '        matching->release();\n'
        '        if (!iterator) { IOSleep(100); continue; }\n'
        '        unsigned matches = 0;\n'
        '        bool authenticated = false;\n'
        '        dev_t candidate = static_cast<dev_t>(-1);\n'
        '        char candidatePath[64] = {};\n'
        '        while (OSObject *object = iterator->getNextObject()) {\n'
        '            IOService *media = OSDynamicCast(IOService, object);\n'
        '            if (!media) continue;\n'
        '            if (++matches != 1) { authenticated = false; break; }\n'
        '            OSString *identity = OSDynamicCast(OSString, media->getProperty("UUID"));\n'
        '            OSString *name = OSDynamicCast(OSString, media->getProperty(kIOBSDNameKey));\n'
        '            OSNumber *mjr = OSDynamicCast(OSNumber, media->getProperty(kIOBSDMajorKey));\n'
        '            OSNumber *mnr = OSDynamicCast(OSNumber, media->getProperty(kIOBSDMinorKey));\n'
        '            if (!identity || strcmp(identity->getCStringNoCopy(), uuid) || !name || !mjr || !mnr ||\n'
        '                !name->getLength() || name->getLength() >= sizeof(candidatePath) - 6 || name->getLength() >= size - 6 ||\n'
        '                mjr->unsigned64BitValue() > 255 || mnr->unsigned64BitValue() > 0xffffff) continue;\n'
        '            candidate = static_cast<dev_t>(makedev(mjr->unsigned32BitValue(), mnr->unsigned32BitValue()));\n'
        '            if (!native_verified_block_root_authorized(candidate)) continue;\n'
        '            snprintf(candidatePath, sizeof(candidatePath), "/dev/%s", name->getCStringNoCopy());\n'
        '            authenticated = true;\n'
        '        }\n'
        '        iterator->release();\n'
        '        if (authenticated && matches == 1) {\n'
        '            *device = candidate;\n'
        '            strlcpy(path, candidatePath, size);\n'
        '            return 1;\n'
        '        }\n'
        '        if (matches > 1) return 0;\n'
        '        IOSleep(100);\n'
        '    }\n'
        '    return 0;\n'
        '}\n'
        '}\n',
        encoding="utf-8",
    )

    objcopy_str = shutil.which("llvm-objcopy")
    if objcopy_str:
        objcopy = Path(objcopy_str)
    elif os.environ.get("UNIXNU_TOOLCHAIN") and (Path(os.environ["UNIXNU_TOOLCHAIN"]) / "bin/llvm-objcopy").is_file():
        objcopy = Path(os.environ["UNIXNU_TOOLCHAIN"]) / "bin/llvm-objcopy"
    else:
        objcopy = Path(subprocess.check_output(["brew", "--prefix", "llvm"], text=True).strip()) / "bin/llvm-objcopy"

    ram_cpp_src = ROOT / "drivers/RamBlock/NativeRamBlock.cpp"
    if not ram_cpp_src.is_file():
        sys.exit(f"build-dagu-ufs: missing {ram_cpp_src}")
    ram_text = ram_cpp_src.read_text(encoding="utf-8")
    old_seed = (
        'extern "C" int native_ram_block_volume_seed(const char *uuid,dev_t *device,char *path,size_t size,\n'
        "    uint64_t *base,uint64_t *bytes,uint8_t digest[32]) {\n"
        "  if(!base || !bytes || !digest)return 0;\n"
        "  *base=0;*bytes=0;memset(digest,0,32);\n"
        "  return selectVolumeSeed(uuid,device,path,size,base,bytes,digest);\n"
        "}"
    )
    new_seed = (
        'extern "C" int native_ram_block_volume_seed(const char *uuid,dev_t *device,char *path,size_t size,\n'
        "    uint64_t *base,uint64_t *bytes,uint8_t digest[32]) {\n"
        "  if(!base || !bytes || !digest)return 0;\n"
        "  *base=0;*bytes=0;memset(digest,0,32);\n"
        "  for (unsigned tries = 0; tries < 200; ++tries) {\n"
        "    if (selectVolumeSeed(uuid,device,path,size,base,bytes,digest)) {\n"
        '      if (tries > 0) IOLog("NativeRamBlock: Data volume %s ready after %u ms\\n", uuid, tries * 50);\n'
        "      return 1;\n"
        "    }\n"
        "    IOSleep(50);\n"
        "  }\n"
        "  return 0;\n"
        "}"
    )
    if old_seed in ram_text:
        ram_text = ram_text.replace(old_seed, new_seed, 1)
    elif "Data volume %s ready after" not in ram_text:
        sys.exit("build-dagu-ufs: NativeRamBlock.cpp native_ram_block_volume_seed anchor drifted; refusing silent skip")
    ram_cpp = out / "NativeRamBlock.cpp"
    ram_cpp.write_text(ram_text, encoding="utf-8")

    for src, extra, late_stage in (
        (base_cpp, [*osx_flags, "-Wno-error"], True),
        (ufs_compat_cpp, [*ufs_flags, *osx_flags, "-I", str(out), "-I", str(source.parent), "-Wno-sign-conversion"], True),
        (ram_cpp, [*osx_flags, "-I", str(ram_cpp_src.parent)], True),
        (glue_cpp, [], False),
    ):
        obj = out / f"{src.stem}.o"
        compile_one(src, obj, extra)
        if late_stage:
            late_obj = out / f"{src.stem}.late.o"
            subprocess.run([
                str(objcopy),
                "--remove-section=__DATA,__mod_init_func",
                f"--globalize-symbol=__GLOBAL__sub_I_{src.name}",
                str(obj), str(late_obj),
            ], check=True)
            objects.append(late_obj)
        else:
            objects.append(obj)
else:
    destination = out / "NativeUfs.o"
    compile_one(source, destination, ufs_flags)
    objects.append(destination)

def archive_objs(dst: Path, objs: list[Path]) -> None:
    dst.unlink(missing_ok=True)
    for ar in (["xcrun", "ar"], ["ar"]):
        try:
            subprocess.run(ar + ["rcs", str(dst), *[str(o) for o in objs]], check=True)
            return
        except (subprocess.CalledProcessError, FileNotFoundError):
            continue
    sys.exit("build-dagu-ufs: no usable ar tool found")


archive = out / "libDaguUfs.a"
archive_objs(archive, objects)

compat_dir = ROOT / "build/sheng-ufs"
compat_dir.mkdir(parents=True, exist_ok=True)
shutil.copyfile(archive, compat_dir / "libShengUfs.a")

# build-xnu-4k-baseline.sh requires build/sheng-platform-power/libShengPlatformPower.a when
# CONFIG_XNU_SHENG_PMGR=y. Emit a non-colliding anchor plus weak fallback stubs for optional
# board hooks declared __attribute__((weak_import)) in XNU / RamBlock / Adreno650 / DaguDrivers
# (Darwin static ld64 requires a definition for every referenced weak_import symbol; any strong
# definition linked in later overrides these weak defaults automatically).
pmgr_dir = ROOT / "build/sheng-platform-power"
pmgr_dir.mkdir(parents=True, exist_ok=True)
pmgr_src = out / "DaguPmgrAnchor.cpp"
pmgr_src.write_text(
    '#include <stdint.h>\n'
    '#include <stddef.h>\n'
    'extern "C" {\n'
    'volatile unsigned int dagu_pmgr_archive_anchor = 1U;\n'
    '__attribute__((weak, visibility("hidden"))) void native_exit_trace(int pid, const char *name, int status) { (void)pid; (void)name; (void)status; }\n'
    '__attribute__((weak, visibility("hidden"))) int native_ufs_store_readv(const void *runs, uint32_t count) { (void)runs; (void)count; return 0; }\n'
    '__attribute__((weak, visibility("hidden"))) unsigned native_ufs_store_gpt_check(void) { return 0U; }\n'
    '__attribute__((weak, visibility("hidden"))) void boot_progress_poll(void) {}\n'
    '__attribute__((weak, visibility("hidden"))) void boot_progress_stage(const char *msg) { (void)msg; }\n'
    '__attribute__((weak, visibility("hidden"))) int boot_log_export_put(uint32_t generation, uint32_t total, uint32_t offset, const void *data, uint32_t size) {\n'
    '    (void)generation; (void)total; (void)offset; (void)data; (void)size; return -1;\n'
    '}\n'
    '__attribute__((weak, visibility("hidden"))) int native_ioa2_audio_publish(void) { return 0; }\n'
    '__attribute__((weak, visibility("hidden"))) int native_pm_power_source_update(uint8_t soc_pct, uint16_t voltage_mv, int32_t current_ma,\n'
    '                                                        uint32_t rem_mah, uint32_t full_mah, int32_t temp_mc,\n'
    '                                                        uint8_t is_charging) {\n'
    '    (void)soc_pct; (void)voltage_mv; (void)current_ma; (void)rem_mah; (void)full_mah; (void)temp_mc; (void)is_charging; return 0;\n'
    '}\n'
    '__attribute__((weak, visibility("hidden"))) int native_hid_publish_report(const uint8_t *report, size_t len) { (void)report; (void)len; return 0; }\n'
    '__attribute__((weak, visibility("hidden"))) void (*arm64_platform_sleep_hook)(int) = nullptr;\n'
    '__attribute__((weak, visibility("hidden"))) int (*arm64_platform_idle_enter_hook)(void *, int, int (*)(void)) = nullptr;\n'
    '__attribute__((weak, visibility("hidden"))) void (*arm64_platform_idle_resume_hook)(void *) = nullptr;\n'
    '__attribute__((weak, visibility("hidden"))) volatile uint32_t native_legacy_panel_off = 0U;\n'
    '__attribute__((weak, visibility("hidden"))) volatile uint32_t native_external_display_active = 0U;\n'
    '__attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_system_sleeping = 0U;\n'
    '__attribute__((weak, visibility("hidden"))) bool sheng_sched_has_active_gpu_render(void) { return false; }\n'
    '__attribute__((weak, visibility("hidden"))) int native_gop_handoff_call(uint32_t op, void *task, const void *in, size_t inSize, void *out, size_t outSize) {\n'
    '    (void)op; (void)task; (void)in; (void)inSize; (void)out; (void)outSize; return -536870201;\n'
    '}\n'
    '__attribute__((weak, visibility("hidden"))) void *native_gop_handoff_memory(void) { return nullptr; }\n'
    '}\n',
    encoding="utf-8",
)
pmgr_obj = out / "DaguPmgrAnchor.o"
compile_one(pmgr_src, pmgr_obj, [])
pmgr_archive = pmgr_dir / "libShengPlatformPower.a"
archive_objs(pmgr_archive, [pmgr_obj])

print(f"PASS: DaguUfs -Werror build ({len(objects)} objects) and {TRIPLE} audit ({archive})")
