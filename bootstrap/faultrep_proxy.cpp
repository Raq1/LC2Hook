// faultrep.dll for Lara Croft and the Temple of Osiris: LC2.exe imports ReportFault from faultrep.dll, which Windows
// looks for in the game's folder first (it is no KnownDLL). This one passes ReportFault on to Windows' own faultrep.dll
// (System32; SysWOW64 for this 32-bit process) and loads LC2Hook.asi from its own folder, on a thread of its own (not
// under the loader lock of the game's start).
// (LC2Hook 0.1.12) It also gives the game's start mutex a name of its own (RenameStartMutex, below), and (0.1.13) the
// game a ninth package to mount, the Modding Suite's mod archive (AddModPackage, below).
#include <windows.h>

namespace {
using ReportFaultFn = int(WINAPI*)(EXCEPTION_POINTERS*, DWORD);
HMODULE g_self = nullptr;
HMODULE g_real = nullptr;
ReportFaultFn g_reportFault = nullptr;

void LoadReal() {
    if (g_real) return;
    wchar_t path[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n + 16 >= MAX_PATH) return;
    lstrcatW(path, L"\\faultrep.dll");
    g_real = LoadLibraryW(path);
    if (g_real) g_reportFault = reinterpret_cast<ReportFaultFn>(GetProcAddress(g_real, "ReportFault"));
}

// (0.1.12) Temple of Osiris and Tomb Raider Underworld refuse to start while the other runs: LC2.exe's start (0x53F3E9)
// makes the named mutex L"TRUMUTEX" (the string at 0xE40FD4: Underworld's own name, left in the engine both games share)
// and, when it is there already, looks for a window of its class "TR2"; finding none (Underworld's is no "TR2"), it says
// another copy runs and quits. tru.exe makes the same mutex. Here, before LC2.exe's own code runs (an import's DllMain
// comes first), the name becomes L"LC2MUTEX" (as long): the two games no longer meet; a second Temple of Osiris still
// finds the first. Only on the Steam LC2.exe 1.1.240.4 (its PE time stamp) and only when the string is there.
void RenameStartMutex() {
    constexpr DWORD kSteamTimeStamp = 0x5492ACC1, kNameRva = 0xE40FD4 - 0x400000;
    static const wchar_t kOld[] = L"TRUMUTEX", kNew[] = L"LC2MUTEX";
    BYTE* base = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    if (!base) return;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.TimeDateStamp != kSteamTimeStamp ||
        kNameRva + sizeof(kOld) > nt->OptionalHeader.SizeOfImage)
        return;
    wchar_t* name = reinterpret_cast<wchar_t*>(base + kNameRva);
    for (int i = 0; i < 9; ++i)
        if (name[i] != kOld[i]) return;
    DWORD protect = 0;
    if (!VirtualProtect(name, sizeof(kNew), PAGE_READWRITE, &protect)) return;
    for (int i = 0; i < 9; ++i) name[i] = kNew[i];
    VirtualProtect(name, sizeof(kNew), protect, &protect);
}

// (0.1.13) The Modding Suite's mod archive, bigfile._mod.lc2hook.000.000.tiger + .nfo in the game's folder (as Rise's
// ROTTRFramework's bigfile._mod.rottrframework, which Rise's engine mounts by itself): LC2.exe mounts a fixed table of 8
// packages (0xD65DF8, 0x14 bytes each: the file name without .nfo / .tiger, the package name its .nfo must start with,
// a Steam app ID (the game's own, 289690: no DLC check), its license (chunk) name, a dependency). Two functions walk it,
// from `mov esi / eax, 0xD65DF8` to `cmp esi / eax, 0xD65E98`: 0x7EC6D0 reads each package's .nfo (0x7ED430), checks
// its name and app ID and mounts it (0x7EEAD0), 0x7ED5A3 looks one up by name. Here, before LC2.exe's own code runs
// and only when the .nfo is there, both are given a copy of the table with a ninth package, the mod archive's (its
// .nfo: "_mod.lc2hook ... dlcindex 11": the archive ID its .drm files name). Only on the Steam LC2.exe 1.1.240.4, and
// only when the four constants (and their instructions) are the game's.
struct Package {
    const char* file;
    const char* name;
    DWORD appId;
    const char* license;
    const char* dependency;
};
static_assert(sizeof(Package) == 0x14, "the game's package record");
Package g_packages[9];
const char kModFile[] = "bigfile._mod.lc2hook.000.000";
const char kModName[] = "_mod.lc2hook";
bool g_modPackage = false;   // (the table given: LC2Hook.asi logs it)

// base: LC2.exe's image; folder: the game's (ending with a slash). (A function of them: a test maps LC2.exe itself.)
void AddModPackageTo(BYTE* base, const wchar_t* folder) {
    constexpr DWORD kSteamTimeStamp = 0x5492ACC1, kTable = 0xD65DF8 - 0x400000, kEnd = 0xD65E98 - 0x400000;
    constexpr DWORD kStarts[2] = {0x7EC6E3 - 0x400000, 0x7ED5BD - 0x400000};   // (mov esi, imm32: BE; mov eax, imm32: B8)
    constexpr DWORD kEnds[2] = {0x7EC801 - 0x400000, 0x7ED68C - 0x400000};     // (cmp esi, imm32: 81 FE; cmp eax, imm32: 3D)
    if (!base || !folder) return;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.TimeDateStamp != kSteamTimeStamp || kTable + 0xB4 > nt->OptionalHeader.SizeOfImage)
        return;
    // the .nfo in the game's folder
    wchar_t path[MAX_PATH]{};
    if (lstrlenW(folder) + 40 >= MAX_PATH) return;
    lstrcpyW(path, folder);
    lstrcatW(path, L"bigfile._mod.lc2hook.000.000.nfo");
    const DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return;
    // the game's walkers as expected
    auto at = [&](DWORD rva) { return reinterpret_cast<DWORD*>(base + rva); };
    const DWORD table = DWORD(reinterpret_cast<UINT_PTR>(base + kTable)), end = DWORD(reinterpret_cast<UINT_PTR>(base + kEnd));
    if (base[kStarts[0] - 1] != 0xBE || base[kStarts[1] - 1] != 0xB8 || base[kEnds[0] - 2] != 0x81 || base[kEnds[0] - 1] != 0xFE ||
        base[kEnds[1] - 1] != 0x3D)
        return;
    for (int k = 0; k < 2; ++k)
        if (*at(kStarts[k]) != table || *at(kEnds[k]) != end) return;
    // the copy: the game's eight, then the mod archive's
    const Package* game = reinterpret_cast<const Package*>(base + kTable);
    for (int i = 0; i < 8; ++i) g_packages[i] = game[i];
    g_packages[8] = {kModFile, kModName, 289690, game[0].license, nullptr};
    const DWORD copy = DWORD(reinterpret_cast<UINT_PTR>(&g_packages[0])), copyEnd = DWORD(reinterpret_cast<UINT_PTR>(&g_packages[9]));
    // (all four or none: a walker started on the copy and ended on the game's table would never end) one change of the
    // pages' protection covers them (0x7EC6E3 .. 0x7ED690, both in .text)
    const DWORD from = kStarts[0], to = kEnds[1] + 4;
    DWORD protect = 0;
    if (!VirtualProtect(base + from, to - from, PAGE_EXECUTE_READWRITE, &protect)) return;
    for (int k = 0; k < 2; ++k) {
        *at(kStarts[k]) = copy;
        *at(kEnds[k]) = copyEnd;
    }
    VirtualProtect(base + from, to - from, protect, &protect);
    FlushInstructionCache(GetCurrentProcess(), base + from, to - from);
    g_modPackage = true;
}
void AddModPackage() {   // (LC2.exe, its folder: where LC2.exe is)
    wchar_t folder[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, folder, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    wchar_t* slash = folder;
    for (wchar_t* p = folder; *p; ++p)
        if (*p == L'\\' || *p == L'/') slash = p + 1;
    *slash = 0;
    AddModPackageTo(reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr)), folder);
}

DWORD WINAPI Boot(void*) {
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(g_self, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return 0;
    wchar_t* slash = path;
    for (wchar_t* p = path; *p; ++p)
        if (*p == L'\\' || *p == L'/') slash = p + 1;
    *slash = 0;
    if (lstrlenW(path) + 12 >= MAX_PATH) return 0;
    lstrcatW(path, L"LC2Hook.asi");
    LoadLibraryW(path);
    return 0;
}
}  // namespace

// (0.1.13) LC2Hook.asi's log: whether the mod archive's package was given to the game.
extern "C" int WINAPI LC2HookModPackage() { return g_modPackage ? 1 : 0; }

extern "C" int WINAPI ReportFaultProxy(EXCEPTION_POINTERS* exception, DWORD options) {
    LoadReal();
    return g_reportFault ? g_reportFault(exception, options) : 1;   // (1: frNoDebugger, nothing reported)
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = module;
        DisableThreadLibraryCalls(module);
        RenameStartMutex();   // (0.1.12, before LC2.exe's start)
        AddModPackage();      // (0.1.13, likewise: before the game mounts its packages)
        if (HANDLE thread = CreateThread(nullptr, 0, &Boot, nullptr, 0, nullptr)) CloseHandle(thread);
    }
    return TRUE;
}
