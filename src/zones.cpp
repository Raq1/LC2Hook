#include "zones.h"

#include "game.h"
#include "log.h"

#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>

namespace Zones {
namespace {
constexpr std::uint32_t kZoneManager = 0x27EEA58;
constexpr std::size_t kNameBytes = 0x64;
std::uintptr_t g_managerRef = 0;
bool g_available = false;
std::mutex g_lock;
std::vector<Zone> g_zones;
std::int32_t g_readCount = -1;

template <typename T> bool Read(std::uintptr_t address, T& out) {
    __try {
        out = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadName(std::uintptr_t names, std::uint32_t id, char (&out)[kNameBytes + 1]) {
    __try {
        const char* text = reinterpret_cast<const char*>(names + std::uintptr_t(id - 1) * kNameBytes);
        std::size_t i = 0;
        for (; i < kNameBytes && text[i]; ++i) out[i] = text[i];
        out[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}

void Refresh() {
    std::uintptr_t manager = 0, names = 0;
    std::int32_t count = 0;
    if (!Read(g_managerRef, manager) || !manager || !Read(manager + 0x50, count) || !Read(manager + 0x54, names) || !names ||
        count <= 0 || count > 200000)
        return;
    if (count == g_readCount) return;
    std::vector<Zone> zones;
    char name[kNameBytes + 1];
    for (std::int32_t id = 1; id <= count; ++id)
        if (ReadName(names, static_cast<std::uint32_t>(id), name) && name[0]) zones.push_back({static_cast<std::uint32_t>(id), name});
    g_zones.swap(zones);
    g_readCount = count;
    Log::Writef("Zones: %d named objects and zones (IDs 1 - %d)", static_cast<int>(g_zones.size()), count);
}
}  // namespace

bool Init() {
    // ZoneName (0x5C44C0): mov eax, [manager]; imul ecx, ecx, 0x64; mov eax, [eax+0x54]; add eax, -0x64
    static const std::uint16_t kName[] = {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x85, 0xC9, 0x75, 0x04, 0x33, 0xC0, 0x5D, 0xC3, 0xA1,
                                          0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x6B, 0xC9, 0x64, 0x8B, 0x40, 0x54, 0x83, 0xC0, 0x9C};
    g_available = Game::Matches(0x5C44C0, kName, std::size(kName)) && Game::Points(0x5C44CF, kZoneManager);
    if (g_available) g_managerRef = Game::At(kZoneManager);
    else Log::Write("Zones: LC2.exe differs at ZoneName (0x5C44C0): no object names");
    return g_available;
}
bool Available() { return g_available; }

const std::vector<Zone>& All() {
    std::lock_guard<std::mutex> guard(g_lock);
    if (g_available) Refresh();
    return g_zones;
}

std::string Name(std::uint32_t id) {
    std::uintptr_t manager = 0, names = 0;
    std::int32_t count = 0;
    char name[kNameBytes + 1];
    if (!g_available || !id || !Read(g_managerRef, manager) || !manager || !Read(manager + 0x50, count) ||
        id > static_cast<std::uint32_t>(count) || !Read(manager + 0x54, names) || !names || !ReadName(names, id, name))
        return {};
    return name;
}

std::uint32_t IdByName(const char* text) {
    if (!text || !*text) return 0;
    char* end = nullptr;
    const unsigned long number = std::strtoul(text, &end, 10);
    if (end && *end == 0 && number > 0) return static_cast<std::uint32_t>(number);
    for (const Zone& zone : All())
        if (_stricmp(zone.name.c_str(), text) == 0) return zone.id;
    return 0;
}
}  // namespace Zones
