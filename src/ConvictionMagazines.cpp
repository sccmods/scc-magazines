// ConvictionMagazines - Ultimate ASI Loader plugin for Splinter Cell: Conviction (PC, Conviction_game.exe:
// retail 1.04 and the Ubisoft Connect 2015 build; any other build is left alone).
//
// Real magazines for the player's guns. In the retail game a reload only takes (capacity - rounds in
// the gun) from the reserve, so the rounds left in the old magazine are never lost: in effect they go
// back into the reserve. With this plugin a reload swaps the whole magazine:
//
//   Mode=Discard  the old magazine is dropped with whatever was left in it. The new one is filled from
//                 the reserve (a full magazine, or what is left).
//   Mode=Keep     the old magazine goes back into your pouch as a partly used magazine. A reload always
//                 takes the fullest magazine you carry. The reserve counter still shows every round you
//                 carry, but a reload can't top up from loose rounds any more.
//   Mode=Off      retail behaviour.
//
// A reload that would not give you more rounds than are already in the gun is refused (no animation),
// so a mistaken tap of the reload key never throws ammo away.
//
// How the game reloads (all thiscall, ecx = the weapon; ABasicWeapon vtable slots; retail 1.04 addresses,
// the Ubisoft Connect ones are in the table below):
//   +0x6E4 0x53F198  reload finished: if CanReload, magazine (+0x82C) += ReloadAmount()
//   +0x6E8 0x53E4E8  ReloadAmount: need = Capacity() - magazine; for a player-owned weapon (owner
//                    +0x7C, actor +0x64 bit 0x100000) that is not unlimited, need is taken from the
//                    reserve (+0x830), or all of the reserve if it is smaller. Returns the rounds added.
//   +0x6F0 0x53E55B  CanReload: owner set, magazine < Capacity(), and (owner +0x68 bit 0x4000 or the
//                    vtable +0x6FC count >= 1).
//   0x53D98D         Capacity (largest of +0x828 and the upgrades' extended capacity)
//   0x53CEBF         Unlimited ammo: weapon +0x854 bit 0x40 (m_bUnlimitedAmmo) or owner-side flag
// Shotguns override +0x6E8 with 0x54336D (one shell per reload step); they load shells one at a
// time already and are left alone. Weapons with unlimited ammo are left alone too: with the retail
// weapontuning.ini every pistol is unlimited, so this only affects pistols when update\weapontuning.ini
// sets m_bUnlimitedAmmo=false.
//
// Both functions are replaced with a jump to a C copy. The copies run the retail logic for everything
// except a player-owned magazine weapon. ReloadAmount only uses the new rules when it is called from
// the reload-finished handler (return address 0x53F1B7); any other caller gets the retail result.
//
// Co-op / online: the game runs a lockstep simulation, so different ammo on one machine desyncs the
// session. In a networked session the plugin uses retail rules unless [Magazines] Coop=1 (both players
// need the plugin; Conviction.Sync gives the guest the host's settings). The pouches only change in
// the reload-finished handler, which runs in the simulation on both PCs; CanReload (also asked by the
// HUD) only reads them. Its own INI watcher is off while networked.
//
// Every address is checked against its expected bytes first; on any mismatch (or an unknown game build)
// nothing is patched.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <share.h>
#include "scc.h"

using scc::g_log;
using scc::g_ini;
using scc::IsGameProcess;
using scc::OpenLog;
using scc::Log;
using scc::IniTime;
using scc::CheckBytes;

#pragma intrinsic(_ReturnAddress)

namespace {

// ---------------------------------------------------------------------------------------------
// Game addresses (Conviction_game.exe, image base 0x400000, no ASLR): scc::VA(retail 1.04, Ubisoft
// Connect 2015), 0 on any other build (Install refuses it).
// ---------------------------------------------------------------------------------------------
const DWORD FN_ReloadAmount = scc::VA(0x0053E4E8, 0x0053EC17);   // ABasicWeapon vtable +0x6E8
const DWORD FN_CanReload = scc::VA(0x0053E55B, 0x0053EC8A);      // ABasicWeapon vtable +0x6F0
const DWORD FN_Capacity = scc::VA(0x0053D98D, 0x0053E0BC);
const DWORD FN_Unlimited = scc::VA(0x0053CEBF, 0x0053D5EE);
const DWORD RET_ReloadDone = scc::VA(0x0053F1B7, 0x0053F8E6);    // after `call [eax+0x6E8]` in reload finished
const DWORD VT_BasicWeapon = scc::VA(0x00FAD7FC, 0x00FAD834);
constexpr DWORD SLOT_ReloadAmount = 0x6E8;
constexpr DWORD SLOT_Spare = 0x6FC;
const DWORD G_NetSession = scc::VA(0x0142DFC4, 0x0142F084);      // != 0: networked lockstep session

constexpr DWORD W_Owner = 0x7C;
constexpr DWORD W_Mag = 0x82C;
constexpr DWORD W_Spare = 0x830;
constexpr DWORD A_Flags64 = 0x64;               // bit 0x100000: player pawn
constexpr DWORD A_Flags68 = 0x68;               // word bit 0x4000: reload without reserve (NPCs)
constexpr DWORD A_Level = 0x130;                // actor -> LevelInfo
constexpr DWORD LI_TimeSeconds = 0x688;         // float, level time (the same on both co-op PCs)

struct Sig {
    DWORD va;
    const char* hex;
    const char* what;
};
const Sig kSigs[] = {
    {FN_ReloadAmount,
     "56 8B F1 E8 9D F4 FF FF 8B D0 8B 46 7C 2B 96 2C 08 00 00 F7 40 64 00 00 10 00 74 1B 8B CE E8 B4 E9 FF FF "
     "85 C0 75 10 8D 8E 30 08 00 00 8B 01 3B D0 7F 08 2B C2 89 01 8B C2 5E C3 83 21 00 5E C3",
     "ReloadAmount"},
    {FN_CanReload,
     "56 8B F1 83 7E 7C 00 74 2B E8 24 F4 FF FF 39 86 2C 08 00 00 7D 1E 8B 46 7C 66 F7 40 68 00 40 75 0E "
     "8B 06 8B CE FF 90 FC 06 00 00 85 C0 7E 05 33 C0 40 5E C3 33 C0 5E C3",
     "CanReload"},
    {FN_Unlimited, "F6 81 54 08 00 00 40 75 19 8B 81 30 01 00 00 85 C0 74 0C F7 80 84 0C 00 00 00 00 00 10",
     "Unlimited"},
    {FN_Capacity, "55 8B EC 51", "Capacity"},
    // reload finished: call ReloadAmount, then magazine += result
    {scc::VA(0x0053F1AF, 0x0053F8DE), "8B CE FF 90 E8 06 00 00 8D 8E 2C 08 00 00 01 01", "reload-finished call"},
};
// (The Ubisoft Connect bytes are the same as retail at every one of these: all five moved by +0x72F.)

// scc::InstallLevelGen() only knows the retail site. Same hook on either build: LoadMap's call
// 0x7A186A -> 0x795364 (retail) / 0x7A1D92 -> 0x7955A6 (Ubisoft Connect), same shared counter and stub.
bool InstallLevelGenAnyBuild() {
    if (scc::GameBuild() == scc::BUILD_RETAIL) return scc::InstallLevelGen();
    DWORD site = scc::VA(0x007A186A, 0x007A1D92), orig = scc::VA(0x00795364, 0x007955A6);
    scc::LevelShared* s = scc::LevelBlock();
    if (!s || !site) return false;
    if (s->hooked) return true;
    scc::PatchLock lock;
    if (s->hooked) return true;
    int r = scc::ChainCall5(site, orig, reinterpret_cast<void*>(&scc::LevelLoadStub), &scc::g_levelNext);
    if (r > 0) s->hooked = 1;
    return r > 0;
}

// ---------------------------------------------------------------------------------------------
// Config / log
// ---------------------------------------------------------------------------------------------
enum class Mode { Off, Discard, Keep };

struct Config {
    Mode mode = Mode::Discard;
    bool refuseUseless = true;
    bool coop = false;
    bool log = true;
    bool liveReload = true;
};
Config g_cfg;
char g_dir[MAX_PATH];
FILETIME g_iniTime = {};
DWORD g_lastIniCheck = 0;

const char* ModeName(Mode m) { return m == Mode::Off ? "Off" : m == Mode::Keep ? "Keep" : "Discard"; }

void LoadConfig() {
    char buf[32];
    GetPrivateProfileStringA("Magazines", "Mode", "Discard", buf, sizeof(buf), g_ini);
    char* sc = strchr(buf, ';');
    if (sc) *sc = 0;
    for (char* e = buf + strlen(buf); e > buf && (e[-1] == ' ' || e[-1] == '\t'); --e) e[-1] = 0;
    const char* s = buf;
    while (*s == ' ' || *s == '\t') ++s;
    if (_stricmp(s, "Off") == 0 || strcmp(s, "0") == 0) g_cfg.mode = Mode::Off;
    else if (_stricmp(s, "Keep") == 0 || strcmp(s, "2") == 0) g_cfg.mode = Mode::Keep;
    else g_cfg.mode = Mode::Discard;
    g_cfg.refuseUseless = GetPrivateProfileIntA("Magazines", "RefuseUselessReload", 1, g_ini) != 0;
    g_cfg.coop = GetPrivateProfileIntA("Magazines", "Coop", 0, g_ini) != 0;
    g_cfg.log = GetPrivateProfileIntA("Magazines", "Log", 1, g_ini) != 0;
    g_cfg.liveReload = GetPrivateProfileIntA("Magazines", "LiveReload", 1, g_ini) != 0;
}

bool Networked();

void MaybeReloadConfig() {
    // In a networked session only Conviction.Sync may change settings (both PCs at the same time).
    if (!g_cfg.liveReload || Networked()) return;
    DWORD now = GetTickCount();
    if (now - g_lastIniCheck < 1000) return;
    g_lastIniCheck = now;
    FILETIME t;
    if (!IniTime(&t) || CompareFileTime(&t, &g_iniTime) == 0) return;
    g_iniTime = t;
    Mode before = g_cfg.mode;
    LoadConfig();
    Log("INI reloaded: Mode=%s RefuseUselessReload=%d Coop=%d%s", ModeName(g_cfg.mode), g_cfg.refuseUseless,
        g_cfg.coop, before != g_cfg.mode ? " (mode changed: magazine pouches cleared)" : "");
}

inline int& I32(BYTE* p, DWORD off) { return *reinterpret_cast<int*>(p + off); }
inline DWORD& U32(BYTE* p, DWORD off) { return *reinterpret_cast<DWORD*>(p + off); }
inline BYTE* PTR(BYTE* p, DWORD off) { return reinterpret_cast<BYTE*>(U32(p, off)); }

#include "PistolAmmo.h"  // [Magazines] LimitedPistolAmmo

using IntFn = int(__fastcall*)(BYTE* self, void*);
const IntFn Capacity = reinterpret_cast<IntFn>(FN_Capacity);
const IntFn Unlimited = reinterpret_cast<IntFn>(FN_Unlimited);

int SpareCount(BYTE* w) {
    auto fn = reinterpret_cast<IntFn>(U32(PTR(w, 0), SLOT_Spare));
    return fn(w, nullptr);
}

bool Networked() {
    __try {
        return *reinterpret_cast<volatile DWORD*>(G_NetSession) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Class name of a polymorphic object from its MSVC RTTI, or "?".
const char* ClassName(BYTE* obj) {
    __try {
        DWORD vt = U32(obj, 0);
        if (vt < 0x00F00000 || vt >= 0x01400000) return "?";
        BYTE* col = reinterpret_cast<BYTE*>(*reinterpret_cast<DWORD*>(vt - 4));
        DWORD c = reinterpret_cast<DWORD>(col);
        if (c < 0x00F00000 || c >= 0x01400000) return "?";
        BYTE* td = PTR(col, 0xC);
        DWORD t = reinterpret_cast<DWORD>(td);
        if (t < 0x00F00000 || t >= 0x01600000) return "?";
        const char* n = reinterpret_cast<const char*>(td + 8);
        if (n[0] != '.' || n[1] != '?' || n[2] != 'A') return "?";
        return n + 4;  // skip ".?AV"
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "?";
    }
}

// ---------------------------------------------------------------------------------------------
// Magazine pouches (Mode=Keep). Per weapon object: the partly used magazines in the pouch. The rest
// of the reserve is loose / full-magazine rounds. If the reserve changed behind our back (ammo
// stash, pickup, checkpoint load), the pouch is repacked: every partial is forgotten and the whole
// reserve counts as full magazines again.
// ---------------------------------------------------------------------------------------------
constexpr int kMaxPartials = 16;
constexpr int kMaxWeapons = 32;

struct Pouch {
    BYTE* weapon = nullptr;
    DWORD vtable = 0;
    BYTE* level = nullptr;  // the owner's LevelInfo: a weapon at a reused address on a new map is new
    int spare = -1;      // reserve value the plugin last left behind
    int cap = 0;
    int n = 0;
    int partial[kMaxPartials] = {};
    DWORD used = 0;
    bool refusedLogged = false;
};
Pouch g_pouches[kMaxWeapons];
const Pouch kEmptyPouch;
Mode g_pouchMode = Mode::Discard;
DWORD g_useClock = 0;

void ClearPouches() {
    for (Pouch& p : g_pouches) p = Pouch();
}

int PartialSum(const Pouch& p) {
    int s = 0;
    for (int i = 0; i < p.n; ++i) s += p.partial[i];
    return s;
}

BYTE* LevelOf(BYTE* w) {
    BYTE* owner = PTR(w, W_Owner);
    return owner ? PTR(owner, A_Level) : nullptr;
}

// Pouches never outlive a map load, a checkpoint load (level time going back) or a change of networked
// session: a pouch left from before would exist on one co-op PC only. Checked before every pouch read or
// write; whichever call sees the change first clears them, before any use, so both PCs end up the same.
scc::LevelWatch g_pouchLevel;
bool g_pouchNet = false;

void CheckPouchEpoch(BYTE* w) {
    BYTE* level = LevelOf(w);
    if (!level) return;
    bool net = Networked();
    bool changed = g_pouchLevel.Changed(level, *reinterpret_cast<float*>(level + LI_TimeSeconds));
    if (net != g_pouchNet) changed = true;
    g_pouchNet = net;
    if (!changed) return;
    bool any = false;
    for (const Pouch& p : g_pouches) any = any || p.weapon;
    if (any && g_cfg.log) Log("New map, checkpoint load or session change: magazine pouches cleared");
    ClearPouches();
}

// Read-only lookup: the pouch of this weapon, or null (none yet, or the mode changed since).
Pouch* FindPouch(BYTE* w) {
    CheckPouchEpoch(w);
    if (g_pouchMode != g_cfg.mode) return nullptr;
    BYTE* level = LevelOf(w);
    for (Pouch& p : g_pouches)
        if (p.weapon == w && p.vtable == U32(w, 0) && p.level == level) return &p;
    return nullptr;
}

// True when the pouch still matches the weapon's reserve and capacity (PouchFor would not repack it).
bool InSync(const Pouch& p, int spare, int cap) { return p.spare == spare && p.cap == cap && PartialSum(p) <= spare; }

// The pouch of this weapon, synced with the weapon's current reserve and capacity. Only called from the
// reload-finished handler (simulation), never from CanReload.
Pouch& PouchFor(BYTE* w, int spare, int cap) {
    CheckPouchEpoch(w);
    if (g_pouchMode != g_cfg.mode) {
        ClearPouches();
        g_pouchMode = g_cfg.mode;
    }
    Pouch* found = FindPouch(w);
    if (!found) {
        Pouch* oldest = &g_pouches[0];
        for (Pouch& p : g_pouches)
            if (p.used < oldest->used) oldest = &p;
        *oldest = Pouch();
        oldest->weapon = w;
        oldest->vtable = U32(w, 0);
        oldest->level = LevelOf(w);
        found = oldest;
    }
    Pouch& p = *found;
    p.used = ++g_useClock;
    if (!InSync(p, spare, cap)) {
        if (p.n && g_cfg.log)
            Log("%s %p: reserve changed outside a reload (%d -> %d), %d partial magazine(s) repacked",
                ClassName(w), w, p.spare, spare, p.n);
        p.n = 0;
        p.spare = spare;
        p.cap = cap;
    }
    return p;
}

// Rounds the best available magazine holds, and which one it is (-1 = a magazine from the loose /
// full rounds).
int BestMagazine(const Pouch& p, int spare, int cap, int* index) {
    int loose = spare - PartialSum(p);
    int best = loose < cap ? loose : cap;
    *index = -1;
    for (int i = 0; i < p.n; ++i)
        if (p.partial[i] > best) {
            best = p.partial[i];
            *index = i;
        }
    return best < 0 ? 0 : best;
}

// Weapons the new rules apply to: player-owned, magazine-fed (vtable +0x6E8 is the shared
// ReloadAmount, so not a shotgun), limited ammo, not in a networked session (unless Coop=1).
bool Applies(BYTE* w) {
    if (g_cfg.mode == Mode::Off) return false;
    BYTE* owner = PTR(w, W_Owner);
    if (!owner || !(U32(owner, A_Flags64) & 0x100000)) return false;
    if (U32(PTR(w, 0), SLOT_ReloadAmount) != FN_ReloadAmount) return false;
    if (Unlimited(w, nullptr) != 0) return false;
    if (Networked() && !g_cfg.coop) return false;
    return true;
}

// Rounds the next reload would put in the gun under the current mode. Changes nothing: a pouch that
// is missing or out of step counts as repacked (no partial magazines), as PouchFor would make it.
int NextMagazine(BYTE* w, int cap, int* index) {
    int spare = I32(w, W_Spare);
    *index = -1;
    if (g_cfg.mode == Mode::Keep) {
        const Pouch* p = FindPouch(w);
        if (p && InSync(*p, spare, cap)) return BestMagazine(*p, spare, cap, index);
        return BestMagazine(kEmptyPouch, spare, cap, index);
    }
    return spare < cap ? (spare < 0 ? 0 : spare) : cap;
}

// ---------------------------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------------------------
int RetailReloadAmount(BYTE* w) {
    int need = Capacity(w, nullptr) - I32(w, W_Mag);
    BYTE* owner = PTR(w, W_Owner);
    if ((U32(owner, A_Flags64) & 0x100000) && Unlimited(w, nullptr) == 0) {
        int& spare = I32(w, W_Spare);
        if (need > spare) {
            int got = spare;
            spare = 0;
            return got;
        }
        spare -= need;
    }
    return need;
}

int __fastcall Hook_ReloadAmount(BYTE* w, void*) {
    if (reinterpret_cast<DWORD>(_ReturnAddress()) != RET_ReloadDone) return RetailReloadAmount(w);
    MaybeReloadConfig();
    if (!Applies(w)) return RetailReloadAmount(w);

    int cap = Capacity(w, nullptr);
    int mag = I32(w, W_Mag);
    int spareBefore = I32(w, W_Spare);
    int index;
    int next = NextMagazine(w, cap, &index);
    if (next <= mag) {
        // CanReload refuses this case; only reached with RefuseUselessReload=0. Keep the gun as it is.
        if (g_cfg.log)
            Log("%s %p: reload skipped, best magazine %d <= %d in the gun", ClassName(w), w, next, mag);
        return 0;
    }

    int& spare = I32(w, W_Spare);
    if (g_cfg.mode == Mode::Keep) {
        Pouch& p = PouchFor(w, spare, cap);  // same pouch state NextMagazine just read (or repacked to it)
        if (index >= 0) {
            p.partial[index] = p.partial[--p.n];
        }
        spare -= next;
        if (mag > 0) {
            spare += mag;
            if (mag < cap) {
                if (p.n == kMaxPartials) {
                    // Pouch full: drop the emptiest partial (its rounds are lost with it).
                    int lo = 0;
                    for (int i = 1; i < p.n; ++i)
                        if (p.partial[i] < p.partial[lo]) lo = i;
                    spare -= p.partial[lo];
                    p.partial[lo] = p.partial[--p.n];
                }
                p.partial[p.n++] = mag;
            }
        }
        p.spare = spare;
        p.refusedLogged = false;
        if (g_cfg.log) {
            char list[160] = "";
            for (int i = 0; i < p.n; ++i) {
                char one[16];
                snprintf(one, sizeof(one), i ? ",%d" : "%d", p.partial[i]);
                strncat_s(list, one, _TRUNCATE);
            }
            Log("%s %p: reload (Keep) cap %d, gun %d -> %d, reserve %d -> %d, partial magazines [%s]",
                ClassName(w), w, cap, mag, next, spareBefore, spare, list);
        }
    } else {
        spare -= next;
        if (g_cfg.log)
            Log("%s %p: reload (Discard) cap %d, gun %d -> %d, %d round(s) dropped, reserve %d -> %d",
                ClassName(w), w, cap, mag, next, mag, spareBefore, spare);
    }
    return next - mag;  // the caller adds this to the magazine
}

int RetailCanReload(BYTE* w) {
    BYTE* owner = PTR(w, W_Owner);
    if (!owner) return 0;
    if (I32(w, W_Mag) >= Capacity(w, nullptr)) return 0;
    if (!(*reinterpret_cast<WORD*>(owner + A_Flags68) & 0x4000) && SpareCount(w) < 1) return 0;
    return 1;
}

int __fastcall Hook_CanReload(BYTE* w, void*) {
    int ok = RetailCanReload(w);
    if (!ok || !g_cfg.refuseUseless) return ok;
    MaybeReloadConfig();
    if (!Applies(w)) return ok;
    int cap = Capacity(w, nullptr);
    int mag = I32(w, W_Mag);
    int index;
    int next = NextMagazine(w, cap, &index);
    if (next > mag) return 1;
    if (g_cfg.log && g_cfg.mode == Mode::Keep) {
        Pouch* p = FindPouch(w);  // log flag only; the pouch contents stay as they are
        if (p && !p->refusedLogged) {
            p->refusedLogged = true;
            Log("%s %p: reload refused, best magazine holds %d, gun has %d", ClassName(w), w, next, mag);
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Install
// ---------------------------------------------------------------------------------------------
bool WriteJump(DWORD at, void* to) {
    BYTE code[5] = {0xE9};
    *reinterpret_cast<DWORD*>(code + 1) = reinterpret_cast<DWORD>(to) - (at + 5);
    DWORD old;
    if (!VirtualProtect(reinterpret_cast<void*>(at), 5, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(reinterpret_cast<void*>(at), code, 5);
    VirtualProtect(reinterpret_cast<void*>(at), 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), 5);
    return true;
}

bool Install() {
    int build = scc::GameBuild();
    Log("Game build: %s", scc::BuildName(build));
    if (build == scc::BUILD_UNKNOWN) return false;
    bool ok = true;
    for (const Sig& s : kSigs)
        if (!CheckBytes(s.va, s.hex)) {
            Log("Signature mismatch at %08lX (%s)", s.va, s.what);
            ok = false;
        }
    const DWORD* vt = reinterpret_cast<const DWORD*>(VT_BasicWeapon);
    if (vt[SLOT_ReloadAmount / 4] != FN_ReloadAmount || vt[0x6F0 / 4] != FN_CanReload) {
        Log("ABasicWeapon vtable does not match (+0x6E8 %08lX, +0x6F0 %08lX)", vt[SLOT_ReloadAmount / 4],
            vt[0x6F0 / 4]);
        ok = false;
    }
    if (!ok) return false;
    return WriteJump(FN_ReloadAmount, reinterpret_cast<void*>(&Hook_ReloadAmount)) &&
           WriteJump(FN_CanReload, reinterpret_cast<void*>(&Hook_CanReload));
}

}  // namespace

// Re-reads this mod's INI and applies every setting that can change while the game runs.
// Called by Conviction.Sync on the game thread, outside a running co-op match. Returns 1.
// A mode change clears the magazine pouches at the next reload (PouchFor), as a live INI edit does.
extern "C" __declspec(dllexport) int __cdecl ConvictionReload() {
    if (!g_ini[0]) return 1;  // not running in Conviction_game.exe
    Mode before = g_cfg.mode;
    IniTime(&g_iniTime);  // the live INI check doesn't load the same edit again
    LoadConfig();
    Log("Settings reloaded (Conviction.Sync): Mode=%s RefuseUselessReload=%d Coop=%d%s", ModeName(g_cfg.mode),
        g_cfg.refuseUseless, g_cfg.coop, before != g_cfg.mode ? " (mode changed: magazine pouches cleared)" : "");
    return 1;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(module);

    if (!IsGameProcess()) return TRUE;

    GetModuleFileNameA(module, g_dir, MAX_PATH);
    if (char* slash = strrchr(g_dir, '\\')) *slash = '\0';
    snprintf(g_ini, sizeof(g_ini), "%s\\ConvictionMagazines.ini", g_dir);
    LoadConfig();
    IniTime(&g_iniTime);
    g_pouchMode = g_cfg.mode;
    if (g_cfg.log) {
        g_log = OpenLog(g_dir, "ConvictionMagazines");
    }
    Log("ConvictionMagazines 1 loaded: Mode=%s RefuseUselessReload=%d Coop=%d LiveReload=%d", ModeName(g_cfg.mode),
        g_cfg.refuseUseless, g_cfg.coop, g_cfg.liveReload);
    // LimitedPistolAmmo: start-up only (the game reads WeaponTuning.ini once, before WinMain is far).
    pistolammo::g_want = GetPrivateProfileIntA("Magazines", "LimitedPistolAmmo", 1, g_ini) != 0;
    if (pistolammo::g_want && scc::GameBuild() != scc::BUILD_UNKNOWN)
        Log(pistolammo::Install() ? "LimitedPistolAmmo: hook installed on FConfigFile::Read" : "LimitedPistolAmmo: not installed");
    else
        Log("LimitedPistolAmmo=0: pistols keep unlimited ammo");
    if (!Install()) {
        Log("Unsupported game build; nothing was changed");
        return TRUE;
    }
    if (!InstallLevelGenAnyBuild()) Log("Map load counter not hooked; pouches reset on LevelInfo or level time only");
    Log("Hooks installed (ReloadAmount %08lX, CanReload %08lX)", FN_ReloadAmount, FN_CanReload);
    return TRUE;
}
