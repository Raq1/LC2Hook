// LC2Hook.asi: loaded by faultrep.dll (bootstrap\faultrep_proxy.cpp) into Lara Croft and the Temple of Osiris.
#include "behind_camera.h"
#include "birth.h"
#include "character.h"
#include "draw.h"
#include "farprobe.h"
#include "features.h"
#include "game.h"
#include "gear.h"
#include "log.h"
#include "outfits.h"
#include "overlay.h"
#include "probe.h"
#include "ragdoll.h"
#include "render.h"
#include "rings.h"
#include "version.h"
#include "zones.h"

#include <MinHook.h>
#include <windows.h>

#include <string>

namespace {
// (0.1.12) faultrep.dll's rename of the game's start mutex (Underworld's L"TRUMUTEX", at 0xE40FD4), for the log
void LogStartMutex() {
    const wchar_t* name = reinterpret_cast<const wchar_t*>(Game::At(0xE40FD4));
    if (!Game::SteamBuild() || !Game::Readable(name, 18)) return;
    char text[9]{};
    for (int i = 0; i < 8; ++i) text[i] = (name[i] > 0 && name[i] < 128) ? char(name[i]) : '?';
    const std::string got(text);
    Log::Write(got == "LC2MUTEX" ? "Start mutex: LC2MUTEX (faultrep.dll renamed Underworld's TRUMUTEX: both games can run at once)"
               : got == "TRUMUTEX" ? "Start mutex: still TRUMUTEX (an older faultrep.dll? Underworld and this game keep refusing each other)"
                                   : "Start mutex: '" + got + "'");
}

// (0.1.13) whether faultrep.dll gave the game the Modding Suite's mod archive (bigfile._mod.lc2hook) as a ninth package
void LogModArchive() {
    const std::wstring nfo = Game::Folder() + L"\\bigfile._mod.lc2hook.000.000.nfo";
    const DWORD attributes = GetFileAttributesW(nfo.c_str());
    const bool there = attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
    using Given = int(WINAPI*)();
    HMODULE faultrep = GetModuleHandleW(L"faultrep.dll");
    const Given given = faultrep ? reinterpret_cast<Given>(GetProcAddress(faultrep, "LC2HookModPackage")) : nullptr;
    if (!there) Log::Write("Mod archive: none (no bigfile._mod.lc2hook.000.000.nfo: the Modding Suite applied no mods)");
    else if (!given) Log::Write("Mod archive: bigfile._mod.lc2hook.000.000 is there, but faultrep.dll is older than 0.1.13: not mounted (install both files)");
    else if (given()) Log::Write("Mod archive: bigfile._mod.lc2hook.000.000 given to the game (a ninth package of its table)");
    else Log::Write("Mod archive: bigfile._mod.lc2hook.000.000 is there, but the game's package table was not as expected: not mounted");
}

DWORD WINAPI InitThread(void*) {
    std::string error;
    const bool game = Game::Init(error);
    Log::Init();
    Log::Write("LC2Hook " LC2HOOK_VERSION " starting");
    if (!game) {
        Log::Write("Not Lara Croft and the Temple of Osiris (" + error + "): LC2Hook stays off");
        return 0;
    }
    LogStartMutex();
    LogModArchive();   // (0.1.13)
    if (MH_Initialize() != MH_OK) {
        Log::Write("MinHook could not start: LC2Hook stays off");
        return 0;
    }
    Features::InstallEarly();   // (0.1.27: the microphone, before the game's voice chat starts)
    Features::Init();
    // (0.1.3) the object names, the Draw menu's world drawing, F9's costumes, Birth
    Zones::Init();
    Draw::Init();
    Outfits::Init();
    Birth::Init();
    Rings::Init();   // (0.1.9) World > Hide character rings
    Gear::Init();    // (0.1.29) Player > Hide Upper / Lower Gear
    Ragdoll::Init();   // (0.1.38) Player > Death > LAU Ragdoll
    Render::Init();    // (0.1.41) F7 depth of field and motion blur, World > Extended draw distance
    Character::Init();   // (0.1.41) F1 the next character
    FarProbe::Init();    // (0.1.49) a diagnostic for Extended draw distance
    BehindCamera::Init();   // (0.1.14) Camera > Behind-Lara camera (F5)
    Probe::Install();   // (0.1.2: [Debug] Probe=1 only)
    Overlay::Install();
    return 0;
}
}  // namespace

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        if (HANDLE thread = CreateThread(nullptr, 0, &InitThread, nullptr, 0, nullptr)) CloseHandle(thread);
    }
    return TRUE;
}
