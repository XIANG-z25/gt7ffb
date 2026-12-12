// SPDX-License-Identifier: GPL-2.0-only
// padscan.h - finds SDL2's haptic effect functions inside libScePad.prx without fixed offsets.
//
// RyGT's libScePad.prx (and builds based on it, such as TuberGT7) links SDL2 statically with SDL's
// dynamic API. Every public SDL function there is a small thunk, "[rex.w] jmp qword ptr [rip+X]",
// through one jump table of function pointers in a writable data section. The table follows
// SDL_dynapi_procs.h, which SDL2 only ever appends to, so the slot of a function is the same in every
// SDL2 build: SDL_HapticNewEffect .. SDL_HapticDestroyEffect are slots 137..141 (checked against
// SDL2 2.0.14, 2.31 and the 2.33 inside libScePad.prx).
//
// The table is the longest run of code pointers in a writable section of the module. The match is
// accepted only if the module has thunks for slots 137 and 138 and calls both of them.
#pragma once
#include <windows.h>
#include <stdint.h>
#include <string.h>

enum { kSdlSlotHapticNew = 137, kHapticFuncs = 5 };  // New, Update, Run, Stop, Destroy

struct PadHaptics {
    void** slot[kHapticFuncs];          // jump table entries (what the hooks replace)
    const uint8_t* thunk[kHapticFuncs];  // the module's thunk for each (NULL if the linker dropped it)
    int calls[kHapticFuncs];             // direct calls / tail jumps to that thunk in the module's code
    int tableSlots;
};

// `readable(p, len)` must say whether memory can be read (the image may be mapped with gaps).
// `foreignCode(v)` says whether v, which is not in this module's code, still points to code: entries
// another hook (or an SDL_DYNAMIC_API override) moved elsewhere. Return false when scanning a file.
// `unrelocated`: the image was mapped without applying relocations (LOAD_LIBRARY_AS_IMAGE_RESOURCE), so
// pointers in it are still relative to the preferred image base.
template <class Readable, class ForeignCode>
inline bool PadFindHaptics(const uint8_t* base, Readable readable, ForeignCode foreignCode, PadHaptics* out,
                           const char** why, bool unrelocated = false) {
    memset(out, 0, sizeof *out);
    *why = "";
    if (!readable(base, 0x400) || base[0] != 'M' || base[1] != 'Z') return *why = "no PE header", false;
    LONG lf = ((const IMAGE_DOS_HEADER*)base)->e_lfanew;
    if (lf <= 0 || lf > 0x1000 || !readable(base + lf, sizeof(IMAGE_NT_HEADERS64))) return *why = "bad PE header", false;
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(base + lf);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        return *why = "not an x64 image", false;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    int nsec = nt->FileHeader.NumberOfSections;
    if (!readable(sec, nsec * sizeof *sec)) return *why = "bad section table", false;

    const uintptr_t ptrBase = unrelocated ? (uintptr_t)nt->OptionalHeader.ImageBase : (uintptr_t)base;
    auto isCode = [&](uintptr_t v) {
        for (int i = 0; i < nsec; i++)
            if ((sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) && v >= ptrBase + sec[i].VirtualAddress &&
                v < ptrBase + sec[i].VirtualAddress + sec[i].Misc.VirtualSize)
                return true;
        return v >= 0x10000 && v < 0x800000000000ull && foreignCode(v);
    };

    // 1. the jump table
    const uint8_t* table = NULL;
    int best = 0;
    for (int i = 0; i < nsec; i++) {
        DWORD ch = sec[i].Characteristics;
        if (!(ch & IMAGE_SCN_MEM_WRITE) || (ch & IMAGE_SCN_MEM_EXECUTE)) continue;
        const uint8_t* p = base + sec[i].VirtualAddress;
        size_t n = sec[i].Misc.VirtualSize / 8;
        if (!readable(p, n * 8)) continue;
        int run = 0;
        for (size_t k = 0; k < n; k++) {
            uintptr_t v;
            memcpy(&v, p + 8 * k, 8);
            run = isCode(v) ? run + 1 : 0;
            if (run > best) {
                best = run;
                table = p + 8 * (k - run + 1);
            }
        }
    }
    out->tableSlots = best;
    if (best < 600 || best <= kSdlSlotHapticNew + kHapticFuncs) return *why = "no SDL2 dynamic-API jump table", false;
    for (int f = 0; f < kHapticFuncs; f++) out->slot[f] = (void**)(table + 8 * (kSdlSlotHapticNew + f));

    // 2. thunks jumping through those slots, 3. calls to the thunks
    const uint8_t* cand[kHapticFuncs][4] = {};
    int ncand[kHapticFuncs] = {}, ccalls[kHapticFuncs][4] = {};
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < nsec; i++) {
            if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const uint8_t* p = base + sec[i].VirtualAddress;
            size_t n = sec[i].Misc.VirtualSize;
            if (n < 8 || !readable(p, n)) continue;
            for (size_t k = 0; k + 6 <= n; k++) {
                int32_t rel;
                if (pass == 0 && p[k] == 0xFF && p[k + 1] == 0x25) {
                    memcpy(&rel, p + k + 2, 4);
                    const uint8_t* tgt = p + k + 6 + rel;
                    for (int f = 0; f < kHapticFuncs; f++)
                        if (tgt == (const uint8_t*)out->slot[f] && ncand[f] < 4)
                            cand[f][ncand[f]++] = (k > 0 && p[k - 1] == 0x48) ? p + k - 1 : p + k;
                } else if (pass == 1 && (p[k] == 0xE8 || p[k] == 0xE9) && k + 5 <= n) {
                    memcpy(&rel, p + k + 1, 4);
                    const uint8_t* tgt = p + k + 5 + rel;
                    for (int f = 0; f < kHapticFuncs; f++)
                        for (int c = 0; c < ncand[f]; c++)
                            if (tgt == cand[f][c]) ccalls[f][c]++;
                }
            }
        }
    }
    // the thunk of a function is the candidate the module calls (other hits are stray bytes)
    for (int f = 0; f < kHapticFuncs; f++) {
        int pick = -1;
        for (int c = 0; c < ncand[f]; c++)
            if (pick < 0 || ccalls[f][c] > ccalls[f][pick]) pick = c;
        if (pick >= 0 && ccalls[f][pick] > 0) {
            out->thunk[f] = cand[f][pick];
            out->calls[f] = ccalls[f][pick];
        } else {
            for (int c = 0; c < ncand[f]; c++)  // not called directly: take the 16-byte aligned one
                if (((uintptr_t)cand[f][c] & 15) == 0) out->thunk[f] = cand[f][c];
        }
    }
    if (!out->calls[0] || !out->calls[1]) return *why = "SDL_HapticNewEffect / UpdateEffect are not used", false;
    return true;
}

// The module's file name as written in its export directory ("libScePad.prx"), or "" if none.
template <class Readable>
inline const char* PadExportName(const uint8_t* base, Readable readable) {
    if (!readable(base, 0x400) || base[0] != 'M' || base[1] != 'Z') return "";
    LONG lf = ((const IMAGE_DOS_HEADER*)base)->e_lfanew;
    if (lf <= 0 || lf > 0x1000 || !readable(base + lf, sizeof(IMAGE_NT_HEADERS64))) return "";
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(base + lf);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return "";
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress || !readable(base + dir.VirtualAddress, sizeof(IMAGE_EXPORT_DIRECTORY))) return "";
    const IMAGE_EXPORT_DIRECTORY* ed = (const IMAGE_EXPORT_DIRECTORY*)(base + dir.VirtualAddress);
    const char* nm = (const char*)base + ed->Name;
    return ed->Name && readable(nm, 32) ? nm : "";
}
