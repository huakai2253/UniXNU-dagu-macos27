/* SPDX-License-Identifier: MIT */
#include "DaguIOSurfaceBridge.h"
#include <mach/kmod.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <string.h>

#if defined(__has_feature) && __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif

extern "C" kmod_info_t *kmod;

namespace {

DaguIOSurfaceSymbols gSyms{};
volatile uint32_t gState = 0; /* 0 = unresolved, 1 = resolving, 2 = resolved */

template <typename Fn>
static Fn
wrapCodePointer(uint64_t addr)
{
    if (!addr) return nullptr;
#if defined(__has_feature) && __has_feature(ptrauth_calls)
    void *p = ptrauth_sign_unauthenticated(
        reinterpret_cast<void *>(static_cast<uintptr_t>(addr)),
        ptrauth_key_function_pointer,
        ptrauth_function_pointer_type_discriminator(Fn));
    return reinterpret_cast<Fn>(p);
#else
    return reinterpret_cast<Fn>(static_cast<uintptr_t>(addr));
#endif
}

static bool
resolveFromMachHeader(uintptr_t mh_addr, DaguIOSurfaceSymbols *out)
{
    if (!mh_addr) return false;
    const auto *mh = reinterpret_cast<const struct mach_header_64 *>(mh_addr);
    if (mh->magic != MH_MAGIC_64) return false;

    const struct symtab_command *symtab = nullptr;
    uintptr_t text_vmaddr = 0;
    bool      has_text = false;
    uintptr_t linkedit_vmaddr = 0;
    uint64_t  linkedit_fileoff = 0;
    bool      has_linkedit = false;

    const uint8_t *cmd_ptr = reinterpret_cast<const uint8_t *>(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; ++i) {
        const auto *lc = reinterpret_cast<const struct load_command *>(cmd_ptr);
        if (lc->cmdsize < sizeof(struct load_command)) break;
        if (lc->cmd == LC_SYMTAB && lc->cmdsize >= sizeof(struct symtab_command)) {
            symtab = reinterpret_cast<const struct symtab_command *>(lc);
        } else if (lc->cmd == LC_SEGMENT_64 && lc->cmdsize >= sizeof(struct segment_command_64)) {
            const auto *seg = reinterpret_cast<const struct segment_command_64 *>(lc);
            if (strncmp(seg->segname, SEG_TEXT, sizeof(seg->segname)) == 0) {
                text_vmaddr = static_cast<uintptr_t>(seg->vmaddr);
                has_text = true;
            } else if (strncmp(seg->segname, SEG_LINKEDIT, sizeof(seg->segname)) == 0) {
                linkedit_vmaddr = static_cast<uintptr_t>(seg->vmaddr);
                linkedit_fileoff = seg->fileoff;
                has_linkedit = true;
            }
        }
        cmd_ptr += lc->cmdsize;
    }

    if (!symtab || !has_text || !has_linkedit || !symtab->nsyms || symtab->symoff < linkedit_fileoff ||
        symtab->stroff < linkedit_fileoff) {
        return false;
    }

    /* Compute runtime KASLR slide (0 if XNU already slid segment vmaddrs in place, nonzero for MH_FILESET). */
    const intptr_t slide = static_cast<intptr_t>(mh_addr) - static_cast<intptr_t>(text_vmaddr);
    const uintptr_t slid_linkedit = static_cast<uintptr_t>(static_cast<intptr_t>(linkedit_vmaddr) + slide);
    const uintptr_t linkedit_base = slid_linkedit - static_cast<uintptr_t>(linkedit_fileoff);
    const auto *syms = reinterpret_cast<const struct nlist_64 *>(linkedit_base + symtab->symoff);
    const char *strs = reinterpret_cast<const char *>(linkedit_base + symtab->stroff);

    for (uint32_t i = 0; i < symtab->nsyms; ++i) {
        const uint32_t strx = syms[i].n_un.n_strx;
        const uint64_t raw_val = syms[i].n_value;
        if (!raw_val || strx == 0 || strx >= symtab->strsize) continue;
        const uint64_t val = static_cast<uint64_t>(static_cast<intptr_t>(raw_val) + slide);
        const char *name = strs + strx;
        if (name[0] != '_' || name[1] != '_') continue;

        if (strcmp(name, "__ZN13IOSurfaceRoot13lookupSurfaceEjP4task") == 0) {
            out->root_lookup = wrapCodePointer<decltype(out->root_lookup)>(val);
        } else if (strcmp(name, "__ZN13IOSurfaceRoot28copyPortNameForSurfaceInTaskEP4taskP9IOSurfacePj") == 0) {
            out->root_copy_port = wrapCodePointer<decltype(out->root_copy_port)>(val);
        } else if (strcmp(name, "__ZNK9IOSurface19getMemoryDescriptorEv") == 0) {
            out->surface_memory = wrapCodePointer<decltype(out->surface_memory)>(val);
        } else if (strcmp(name, "__ZNK9IOSurface14getAllocOffsetEv") == 0) {
            out->surface_offset = wrapCodePointer<decltype(out->surface_offset)>(val);
        } else if (strcmp(name, "__ZNK9IOSurface12getAllocSizeEv") == 0) {
            out->surface_bytes = wrapCodePointer<decltype(out->surface_bytes)>(val);
        } else if (strcmp(name, "__ZN9IOSurface25deviceCacheForAcceleratorEPvjj") == 0) {
            out->surface_device_cache = wrapCodePointer<decltype(out->surface_device_cache)>(val);
        } else if (strcmp(name, "__ZN20IOSurfaceDeviceCache14setControlFuncEPvPFvS0_PS_jyyE") == 0) {
            out->cache_set_control = wrapCodePointer<decltype(out->cache_set_control)>(val);
        } else if (strcmp(name, "__ZN20IOSurfaceDeviceCache10setCurrentEv") == 0) {
            out->cache_set_current = wrapCodePointer<decltype(out->cache_set_current)>(val);
        } else if (strcmp(name, "__ZN20IOSurfaceDeviceCache20processorDataUpdatedEb") == 0) {
            out->cache_memory_valid = wrapCodePointer<decltype(out->cache_memory_valid)>(val);
        } else if (strcmp(name, "__ZN20IOSurfaceSharedEvent15signalCompletedEy") == 0) {
            out->event_signal = wrapCodePointer<decltype(out->event_signal)>(val);
        }
    }
    return out->root_lookup != nullptr && out->surface_memory != nullptr;
}

} /* anonymous namespace */

const DaguIOSurfaceSymbols *
DaguIOSurfaceBridgeResolve(void)
{
    uint32_t st = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
    if (st == 2) return &gSyms;

    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gState, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        /* Another thread is resolving; wait briefly or return current snapshot */
        return (__atomic_load_n(&gState, __ATOMIC_ACQUIRE) == 2) ? &gSyms : nullptr;
    }

    DaguIOSurfaceSymbols tmp{};
    bool ok = false;
    for (kmod_info_t *k = kmod; k != nullptr; k = k->next) {
        if (strcmp(k->name, "com.apple.iokit.IOSurface") == 0) {
            ok = resolveFromMachHeader(static_cast<uintptr_t>(k->address), &tmp);
            break;
        }
    }

    if (ok) {
        gSyms = tmp;
        __atomic_store_n(&gState, 2, __ATOMIC_RELEASE);
        return &gSyms;
    }

    __atomic_store_n(&gState, 0, __ATOMIC_RELEASE);
    return nullptr;
}
