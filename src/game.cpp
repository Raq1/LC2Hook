#include "game.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace Game {
namespace {
std::uintptr_t g_base = 0;
std::uint32_t g_timeStamp = 0;
std::wstring g_folder;
}  // namespace

bool Init(std::string& error) {
    HMODULE exe = GetModuleHandleW(nullptr);
    g_base = reinterpret_cast<std::uintptr_t>(exe);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(exe, path, MAX_PATH);
    g_folder = path;
    if (const auto slash = g_folder.find_last_of(L"\\/"); slash != std::wstring::npos) g_folder.resize(slash);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(g_base + dos->e_lfanew);
    g_timeStamp = nt->FileHeader.TimeDateStamp;
    std::wstring name = path;
    for (auto& c : name) c = static_cast<wchar_t>(towlower(c));
    if (name.size() < 7 || name.compare(name.size() - 7, 7, L"lc2.exe") != 0) {
        error = "not LC2.exe";
        return false;
    }
    return true;
}

std::uintptr_t Base() { return g_base; }
std::wstring Folder() { return g_folder; }
std::uint32_t TimeStamp() { return g_timeStamp; }
bool SteamBuild() { return g_timeStamp == kSteamTimeStamp; }

bool Readable(const void* address, std::size_t bytes) {
    MEMORY_BASIC_INFORMATION info{};
    const auto* p = static_cast<const std::uint8_t*>(address);
    while (bytes) {
        if (!VirtualQuery(p, &info, sizeof(info)) || info.State != MEM_COMMIT) return false;
        if (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
        const auto end = static_cast<const std::uint8_t*>(info.BaseAddress) + info.RegionSize;
        const std::size_t here = std::min<std::size_t>(bytes, static_cast<std::size_t>(end - p));
        p += here;
        bytes -= here;
    }
    return true;
}

bool Matches(std::uint32_t fileAddress, const std::uint16_t* pattern, std::size_t count) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(At(fileAddress));
    if (!Readable(p, count)) return false;
    for (std::size_t i = 0; i < count; ++i)
        if (pattern[i] != 0xFFFF && p[i] != pattern[i]) return false;
    return true;
}

bool Points(std::uint32_t fileAddress, std::uint32_t expected) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(At(fileAddress));
    if (!Readable(p, 4)) return false;
    std::uint32_t value = 0;
    std::memcpy(&value, p, 4);
    return value == At(expected);
}
}  // namespace Game
