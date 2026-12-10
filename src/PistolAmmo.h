// PistolAmmo.h - ConvictionMagazines [Magazines] LimitedPistolAmmo: the original WeaponTuning.ini gives
// every pistol m_bUnlimitedAmmo=true. This sets it to false in the game's config cache right after the
// game reads WeaponTuning.ini (a chained hook on FConfigFile::Read, as ConvictionMaxQuality [Limits] and
// ConvictionINI do; notes\ini-overrides.md), so pistols use their m_CurrentSpareAmmo (24) like any gun
// and refill at a stash. Start-up only: the weapon defaults are built from the cache once.
//
// Included once, inside ConvictionMagazines.cpp's anonymous namespace (uses its Log / CheckBytes).
#pragma once

namespace pistolammo {

// (retail 1.04, Ubisoft Connect 2015); the same addresses ConvictionMaxQuality checks
const DWORD FN_ConfigFileRead = scc::VA(0x0043E7B0, 0x0043F072);  // void __thiscall(FConfigFile*, const char* name, FFileManager*)
const DWORD FN_MapFind = scc::VA(0x0043DD0E, 0x0043E85B);         // FConfigFile* __thiscall(TMap<FString,FConfigFile>*, FString*)
const DWORD VA_GConfig = scc::VA(0x013A0FE0, 0x013A20A0);         // FConfigCache* (char)
const DWORD VA_GConfig2 = scc::VA(0x013A0FE4, 0x013A20A4);        // second cache created right after it
const DWORD VT_ConfigCacheIni = scc::VA(0x00F40534, 0x00F40574);  // TConfigCacheIni<char>
constexpr DWORD CFG_Files = 0x4;                  // TMap<FString, FConfigFile>
constexpr DWORD FILE_Dirty = 0x18;
constexpr DWORD VF_GetSectionPrivate = 0x28;      // TMultiMap* (section, force, const, file)
constexpr DWORD VF_SetString = 0x3C;              // (section, key, value, file)

// The pistols of the original WeaponTuning.ini with m_bUnlimitedAmmo=true (the turret is not a pistol).
const char* const kPistols[] = {
    "Echelon.GI_Gun_Pistol_MK23",  "Echelon.GI_Gun_Pistol_MP446", "Echelon.GI_Gun_Pistol_FMP8",
    "Echelon.GI_Gun_Pistol_DesertEagle", "Echelon.GI_Gun_Pistol_P228", "Echelon.GI_Gun_Pistol_USP45",
    "Echelon.GI_Gun_Pistol_P99",
};

bool g_want = false;

struct FakeStr {  // read-only view laid out like FString (0x14 bytes)
    const char* data;
    int num;
    int max;
    int pad0, pad1;
};
static_assert(sizeof(FakeStr) == 0x14, "FString size");

inline FakeStr Str(const char* s) {
    FakeStr f{};
    f.data = s;
    f.num = f.max = static_cast<int>(strlen(s)) + 1;
    return f;
}

inline void** VT(void* obj) { return *reinterpret_cast<void***>(obj); }

using MapFindFn = void*(__thiscall*)(void* map, FakeStr* key);
using GetSectionFn = BYTE*(__thiscall*)(void* cfg, const char* sec, int force, int isConst, const char* file);
using SetStringFn = void(__thiscall*)(void* cfg, const char* sec, const char* key, const char* val, const char* file);

inline const char* BaseName(const char* p) {
    const char* b = p;
    for (const char* q = p; *q; ++q)
        if (*q == '\\' || *q == '/') b = q + 1;
    return b;
}

// The cache whose file map holds `file` under `name`, or null.
inline void* OwningCache(void* file, const char* name) {
    const DWORD globals[2] = {VA_GConfig, VA_GConfig2};
    for (DWORD g : globals) {
        void* cfg = *reinterpret_cast<void**>(g);
        if (!cfg || *reinterpret_cast<DWORD*>(cfg) != VT_ConfigCacheIni) continue;
        FakeStr key = Str(name);
        void* found = reinterpret_cast<MapFindFn>(FN_MapFind)(static_cast<BYTE*>(cfg) + CFG_Files, &key);
        if (found == file) return cfg;
    }
    return nullptr;
}

inline void Apply(void* file, const char* name) {
    if (!g_want || _stricmp(BaseName(name), "WeaponTuning.ini") != 0) return;
    void* cfg = OwningCache(file, name);
    if (!cfg) {
        Log("%s loaded, but no config cache owns it under that name; LimitedPistolAmmo not applied", name);
        return;
    }
    int& dirty = *reinterpret_cast<int*>(static_cast<BYTE*>(file) + FILE_Dirty);
    int wasDirty = dirty;
    int done = 0;
    for (const char* sec : kPistols) {
        // Only sections the file has (never add one).
        if (!reinterpret_cast<GetSectionFn>(VT(cfg)[VF_GetSectionPrivate / 4])(cfg, sec, 0, 1, name)) {
            Log("WeaponTuning.ini has no [%s]; left alone", sec);
            continue;
        }
        reinterpret_cast<SetStringFn>(VT(cfg)[VF_SetString / 4])(cfg, sec, "m_bUnlimitedAmmo", "false", name);
        ++done;
    }
    dirty = wasDirty;  // never write the merged INI back to disk
    Log("LimitedPistolAmmo: m_bUnlimitedAmmo=false in %d pistol section(s) of %s", done, name);
}

using ReadFn = void(__fastcall*)(void* file, void* edx, const char* name, void* fm);
ReadFn g_origRead;
volatile LONG g_depth = 0;

void __fastcall Hook_Read(void* file, void* edx, const char* name, void* fm) {
    g_origRead(file, edx, name, fm);
    if (!name) return;
    if (InterlockedIncrement(&g_depth) == 1) {
        __try {
            Apply(file, name);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log("%s: LimitedPistolAmmo faulted (code %08lX)", name, GetExceptionCode());
        }
    }
    InterlockedDecrement(&g_depth);
}

// Per build: the vtable slots and the sites that tie Find / Read / MapFind / GConfig together.
struct GameCheck {
    DWORD getSection, setString;  // TConfigCacheIni<char> slots
    DWORD find, read, ret, store;
    const char *findHex, *readHex, *storeHex;
};
const GameCheck kCheckRetail = {0x0043EFCC, 0x0043F0B1, 0x0043EBEC, 0x0043EC94, 0x0043EA3B, 0x0044552D,
                                "8D 7E 04 50 8B CF E8 17 F1 FF FF", "E8 17 FB FF FF", "A3 E0 0F 3A 01"};
const GameCheck kCheckUbi = {0x0043F86F, 0x0043F954, 0x0043F48F, 0x0043F537, 0x0043F2FD, 0x00445E0C,
                             "8D 7E 04 50 8B CF E8 C1 F3 FF FF", "E8 36 FB FF FF", "A3 A0 20 3A 01"};
const GameCheck kSteam = {scc::VA(0, 0x0043F86F), scc::VA(0, 0x0043F954), scc::VA(0, 0x0043F48F), scc::VA(0, 0x0043F537), scc::VA(0, 0x0043F2FD), scc::VA(0, 0x00445E0C),
                             "8D 7E 04 50 8B CF E8 C1 F3 FF FF", "E8 36 FB FF FF", "A3 A0 20 3A 01"};

inline bool CheckGame() {
    int build = scc::GameBuild();
    if (!build) return false;
    const GameCheck& k = build == scc::BUILD_RETAIL ? kCheckRetail : build == scc::BUILD_STEAM ? kSteam : kCheckUbi;
    const DWORD* vt = reinterpret_cast<const DWORD*>(VT_ConfigCacheIni);
    __try {
        if (vt[VF_GetSectionPrivate / 4] != k.getSection || vt[VF_SetString / 4] != k.setString) return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return CheckBytes(FN_MapFind, "53 56 8B D9 8B 73") && CheckBytes(k.find, k.findHex) &&
           CheckBytes(k.read, k.readHex) && CheckBytes(k.ret, "C2 08 00") && CheckBytes(k.store, k.storeHex);
}

// Entry hook that chains onto an existing jmp (another mod's) or relocates the prologue.
inline bool Install() {
    if (!CheckGame()) {
        Log("LimitedPistolAmmo: unexpected config code on this build; not installed");
        return false;
    }
    BYTE* at = reinterpret_cast<BYTE*>(FN_ConfigFileRead);
    if (at[0] == 0xE9) {
        DWORD prev = FN_ConfigFileRead + 5 + *reinterpret_cast<int*>(at + 1);
        g_origRead = reinterpret_cast<ReadFn>(prev);
        Log("FConfigFile::Read already hooked (-> %08lX); chaining", prev);
    } else {
        // push ebp; lea ebp,[esp-70h]  (5 bytes, position independent)
        if (!CheckBytes(FN_ConfigFileRead, "55 8D 6C 24 90 81 EC 94 00 00 00 53 89 4D 68 E8")) {
            Log("FConfigFile::Read at %08lX has unexpected bytes; LimitedPistolAmmo not installed", FN_ConfigFileRead);
            return false;
        }
        auto t = static_cast<BYTE*>(VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!t) return false;
        memcpy(t, at, 5);
        t[5] = 0xE9;
        *reinterpret_cast<DWORD*>(t + 6) = (FN_ConfigFileRead + 5) - reinterpret_cast<DWORD>(t + 10);
        FlushInstructionCache(GetCurrentProcess(), t, 16);
        g_origRead = reinterpret_cast<ReadFn>(t);
    }
    BYTE j[5] = {0xE9};
    *reinterpret_cast<DWORD*>(j + 1) = reinterpret_cast<DWORD>(&Hook_Read) - (FN_ConfigFileRead + 5);
    return scc::WriteCode(FN_ConfigFileRead, j, 5);
}

}  // namespace pistolammo
