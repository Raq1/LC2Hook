#include "birth.h"

#include "features.h"
#include "game.h"
#include "log.h"
#include "zones.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <iterator>
#include <mutex>

// (0.1.3) What LC2.exe (Steam 1.1.240.4) does to birth an object (file addresses):
//   An object is a zone (its ID the zone's; zones.h). GetLoadedZone (0x5C1F00, cdecl: the ID) gives its handle once it is
//   loaded; GetOrRequestZone (0x5C21C0, cdecl: the ID) asks for "<name>.drm" to be loaded when it is not (the game's
//   spawners call it each frame until it is). A loaded zone's handle +4 its data: +0x34 its type (an object's: the hash
//   at [0x393BC20]).
//   Spawn (0x832700, cdecl: the zone ID, 0, 0, the stream unit (> 0), the position (vec4), the rotation (Euler radians,
//   x y z 0), 0 -> the new instance) as the enemy spawner (0x89F0FF) and the AI (0x79D3A4) call it: not on an online
//   client (the session's virtual +0x80). The stream unit: InstanceUnit (0x799040, cdecl: an instance), the player's.
//   The player's instance: +0x10 its position, +0x30 its rotation (Euler, +0x38 its yaw).
namespace Birth {
namespace {
constexpr std::uint32_t kSpawn = 0x832700, kGetLoadedZone = 0x5C1F00, kRequestZone = 0x5C21C0, kInstanceUnit = 0x799040,
                        kObjectType = 0x393BC20;
using SpawnFn = void*(__cdecl*)(int zone, int a2, int a3, int unit, const float* position, const float* rotation, int a7);
using ZoneFn = void*(__cdecl*)(int zone);
using InstanceUnitFn = int(__cdecl*)(void* instance);
SpawnFn g_spawn = nullptr;
ZoneFn g_getLoadedZone = nullptr, g_requestZone = nullptr;
InstanceUnitFn g_instanceUnit = nullptr;
std::uintptr_t g_objectType = 0;
bool g_available = false;
std::mutex g_lock;
char g_status[160] = "";
ULONGLONG g_statusUntil = 0;   // (a success's message: 3 s)
std::atomic<std::uint32_t> g_pending{0};   // the zone asked for
std::string g_pendingName;
bool g_loadAsked = false;
ULONGLONG g_askedAt = 0;

template <typename T> bool Read(std::uintptr_t address, T& out) {
    __try {
        out = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void SetStatus(const char* text, ULONGLONG showFor = 0) {
    std::lock_guard<std::mutex> guard(g_lock);
    std::snprintf(g_status, sizeof(g_status), "%s", text);
    g_statusUntil = showFor ? GetTickCount64() + showFor : 0;
}

void* CallZone(ZoneFn fn, std::uint32_t zone) {
    __try {
        return fn(static_cast<int>(zone));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* CallSpawn(std::uint32_t zone, std::uintptr_t player, bool& faulted) {
    faulted = false;
    alignas(16) float position[4]{}, rotation[4]{};
    __try {
        const auto* p = reinterpret_cast<const float*>(player + 0x10);
        position[0] = p[0], position[1] = p[1], position[2] = p[2], position[3] = 1.0f;
        rotation[2] = *reinterpret_cast<const float*>(player + 0x38);   // her yaw
        const int unit = g_instanceUnit(reinterpret_cast<void*>(player));
        if (unit <= 0) return nullptr;
        return g_spawn(static_cast<int>(zone), 0, 0, unit, position, rotation, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        faulted = true;
        return nullptr;
    }
}

void GameThreadTick(bool paused) {
    const std::uint32_t zone = g_pending.load(std::memory_order_acquire);
    if (!zone || paused) return;
    std::string name;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        name = g_pendingName;
    }
    void* handle = CallZone(g_getLoadedZone, zone);
    if (!handle) {
        const ULONGLONG now = GetTickCount64();
        if (!g_loadAsked) {
            CallZone(g_requestZone, zone);
            g_loadAsked = true;
            g_askedAt = now;
            char text[160];
            std::snprintf(text, sizeof(text), "Loading %s...", name.c_str());
            SetStatus(text);
            Log::Writef("Birth: %s (zone %u) is not loaded: its load asked for", name.c_str(), zone);
        } else if (now - g_askedAt > 15000) {
            g_pending = 0;
            char text[160];
            std::snprintf(text, sizeof(text), "Birth cancelled: %s did not load", name.c_str());
            SetStatus(text);
            Log::Writef("Birth: cancelled: %s (zone %u) did not load in 15 s", name.c_str(), zone);
        }
        return;
    }
    g_pending = 0;
    std::uintptr_t data = 0;
    std::uint32_t type = 0, objectType = 0;
    if (!Read(reinterpret_cast<std::uintptr_t>(handle) + 4, data) || !data || !Read(data + 0x34, type) ||
        !Read(g_objectType, objectType) || type != objectType) {
        char text[160];
        std::snprintf(text, sizeof(text), "Birth cancelled: %s is not an object (a level or unit)", name.c_str());
        SetStatus(text);
        Log::Writef("Birth: cancelled: %s (zone %u) is not an object", name.c_str(), zone);
        return;
    }
    const std::uintptr_t player = Features::LocalPlayerInstance();
    if (!player) {
        SetStatus("Birth cancelled: no player of this machine in the game now");
        return;
    }
    bool faulted = false;
    const ULONGLONG start = GetTickCount64();
    void* instance = CallSpawn(zone, player, faulted);
    char text[160];
    if (instance) {
        std::uint32_t slot = 0;
        Read(reinterpret_cast<std::uintptr_t>(instance) + 0xD8, slot);
        std::snprintf(text, sizeof(text), "Birthed %s as instance #%u", name.c_str(), slot);
        SetStatus(text, 3000);
        Log::Writef("Birth: birthed %s (zone %u) as instance #%u at the player (%llu ms)", name.c_str(), zone, slot,
                    GetTickCount64() - start);
    } else {
        std::snprintf(text, sizeof(text), "Birth cancelled: the game's spawn %s", faulted ? "faulted" : "returned none (an online client?)");
        SetStatus(text);
        Log::Writef("Birth: the game's spawn %s for %s (zone %u)", faulted ? "faulted" : "returned none", name.c_str(), zone);
    }
}
}  // namespace

void Init() {
    static const std::uint16_t kSpawnStart[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B,
                                                0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                                0x81, 0xEC, 0x58, 0x01, 0x00, 0x00, 0x8B, 0x01, 0x56, 0x8B, 0x80, 0x80, 0x00, 0x00, 0x00};
    static const std::uint16_t kLoaded[] = {0x55, 0x8B, 0xEC, 0x56, 0x8B, 0x75, 0x08, 0x85, 0xF6, 0x74, 0x36, 0x8B, 0x0D};
    static const std::uint16_t kLoadedCheck[] = {0x8B, 0x48, 0x04, 0x80, 0x79, 0x5F, 0x00};   // 0x5C1F38
    static const std::uint16_t kRequest[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x04, 0x01, 0x00, 0x00, 0x56, 0x8B, 0x75, 0x08, 0x57, 0x8B,
                                             0x3D};
    static const std::uint16_t kUnit[] = {0x55, 0x8B, 0xEC, 0x56, 0x8B, 0x75, 0x08, 0x8B, 0xCE, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                          0x85, 0xC0, 0x74, 0x0A, 0x0F, 0xB7, 0x80, 0xE8, 0x01, 0x00, 0x00};
    static const std::uint16_t kType[] = {0x8B, 0x41, 0x34, 0x3B, 0x05};   // 0x5A3319: mov eax, [ecx+0x34]; cmp eax, [type]
    const bool ok = Game::Matches(kSpawn, kSpawnStart, std::size(kSpawnStart)) && Game::Points(0x832718, 0x54E1F60) &&
                    Game::Matches(kGetLoadedZone, kLoaded, std::size(kLoaded)) && Game::Points(0x5C1F0D, 0x27EEA58) &&
                    Game::Matches(0x5C1F38, kLoadedCheck, std::size(kLoadedCheck)) &&
                    Game::Matches(kRequestZone, kRequest, std::size(kRequest)) && Game::Points(0x5C21D0, 0x27EEA58) &&
                    Game::Matches(kInstanceUnit, kUnit, std::size(kUnit)) && Game::Matches(0x5A3319, kType, std::size(kType)) &&
                    Game::Points(0x5A331E, kObjectType);
    if (!ok || !Zones::Available()) {
        SetStatus("Unavailable: LC2.exe differs at the game's spawn (0x832700, 0x5C1F00; another build?)");
        Log::Write("Birth: unavailable: LC2.exe differs at the game's spawn (0x832700, 0x5C1F00) or the zone names");
        return;
    }
    if (!Features::GameThreadAvailable() || !Features::InstanceHasHealthAvailable()) {
        SetStatus("Unavailable: the game's thread or the players are not found");
        Log::Write("Birth: unavailable: the game's thread or the players are not found");
        return;
    }
    g_spawn = reinterpret_cast<SpawnFn>(Game::At(kSpawn));
    g_getLoadedZone = reinterpret_cast<ZoneFn>(Game::At(kGetLoadedZone));
    g_requestZone = reinterpret_cast<ZoneFn>(Game::At(kRequestZone));
    g_instanceUnit = reinterpret_cast<InstanceUnitFn>(Game::At(kInstanceUnit));
    g_objectType = Game::At(kObjectType);
    Features::AddGameThreadTick(&GameThreadTick);
    g_available = true;
    Log::Write("Birth: ready (the game's spawn 0x832700, on the game's thread)");
}

bool Available() { return g_available; }
bool Busy() { return g_pending.load(std::memory_order_relaxed) != 0; }
bool Request(const char* nameOrId) {
    if (!g_available || Busy()) return false;
    const std::uint32_t zone = Zones::IdByName(nameOrId);
    std::string name = zone ? Zones::Name(zone) : std::string();
    if (!zone || name.empty()) {
        char text[160];
        std::snprintf(text, sizeof(text), "Birth cancelled: no object named \"%s\"", nameOrId ? nameOrId : "");
        SetStatus(text);
        return false;
    }
    {
        std::lock_guard<std::mutex> guard(g_lock);
        g_pendingName = name;
    }
    g_loadAsked = false;
    char text[160];
    std::snprintf(text, sizeof(text), "Birthing %s...", name.c_str());
    SetStatus(text);
    g_pending = zone;
    return true;
}
const char* Status() {
    static char copy[160];
    std::lock_guard<std::mutex> guard(g_lock);
    if (g_statusUntil && GetTickCount64() > g_statusUntil) {
        g_status[0] = 0;
        g_statusUntil = 0;
    }
    std::snprintf(copy, sizeof(copy), "%s", g_status);
    return copy;
}
}  // namespace Birth
