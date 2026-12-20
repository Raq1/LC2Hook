#include "farprobe.h"

#include "draw.h"
#include "features.h"
#include "gear.h"
#include "game.h"
#include "log.h"
#include "render.h"
#include "settings.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <unordered_map>

// What it reads (file addresses; gear.cpp's and rings.cpp's findings): the instance array 0x4688870 (0xE0 bytes, 20000;
// +0x10 its place, +0xB8 its flags, +0xD8 / +0xDC its slot and generation); its drawable by 0x6E7A70 (thiscall): +0x78
// the flags (bit 2 NoDraw), +0x20 / +0x2C its entities' map (an entity +0x120 bit 0 hidden); its light component (handles
// 0x3034020, components 0x30822C0 + index x 0x30: +0xC the count, +0x14 the lights (16 bytes, the record at +8; a record's
// +0xD4 its disabled byte)); the particle emitters' list [0x34A6494] (+0x460 / +0x464 the owner's slot and generation,
// +0x458 the scene entity (+0x64 enabled), +0x478 the next), walked only while [0x34A6470] and [0x34A6474] are 0.
namespace FarProbe {
namespace {
constexpr std::uint32_t kInstanceArray = 0x4688870, kGetDrawable = 0x6E7A70, kLightHandles = 0x3034020,
                        kLightComponents = 0x30822C0, kEmitterList = 0x34A6494, kEmitterPool = 0x34A6470,
                        kEmitterBusy = 0x34A6474;
constexpr std::uint32_t kInstanceSlots = 20000, kInstanceStride = 0xE0;
constexpr float kRange = 6000.0f;   // 60 m
constexpr int kMaxLines = 300, kMaxPerInstance = 6;

using GetDrawableFn = std::uintptr_t(__thiscall*)(std::uintptr_t instance);
GetDrawableFn g_getDrawable = nullptr;
std::uintptr_t g_instances = 0, g_lightHandles = 0, g_lightComponents = 0, g_emitterList = 0, g_emitterPool = 0, g_emitterBusy = 0;
bool g_on = true;

struct State {
    std::uint32_t generation = 0;
    std::uint32_t instanceFlags = 0;
    std::uint8_t drawFlags = 0;
    std::uint16_t entities = 0, entitiesHidden = 0;
    std::uint16_t lights = 0, lightsOn = 0;
    std::uint16_t emitters = 0, emittersOn = 0;
    float player = 0.0f, camera = 0.0f;
    bool operator!=(const State& o) const {
        return generation != o.generation || instanceFlags != o.instanceFlags || drawFlags != o.drawFlags ||
               entities != o.entities || entitiesHidden != o.entitiesHidden || lights != o.lights || lightsOn != o.lightsOn ||
               emitters != o.emitters || emittersOn != o.emittersOn;
    }
};
std::unordered_map<std::uint32_t, State> g_seen;           // slot -> its state at the last look (in range only)
std::unordered_map<std::uint32_t, int> g_linesOf;          // slot -> its lines so far
std::unordered_map<std::uint64_t, std::string> g_names;    // (slot, generation) -> its object's name, read as it came in range
int g_lines = 0;
ULONGLONG g_last = 0;
std::uint32_t g_lastAll = 0, g_lastOn = 0;   // the game's emitters (all, enabled) at the last summary line
ULONGLONG g_lastSummary = 0;
int g_summaries = 0;

template <typename T> bool Read(std::uintptr_t address, T& out) {
    __try {
        out = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uintptr_t DrawableOf(std::uintptr_t instance) {
    __try {
        return g_getDrawable(instance);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void ReadEntities(std::uintptr_t drawable, State& s) {
    std::uintptr_t buckets = 0;
    std::uint32_t count = 0;
    if (!Read(drawable + 0x20, buckets) || !Read(drawable + 0x2C, count) || !buckets || !count || count > 4096) return;
    for (std::uint32_t b = 0; b < count; ++b) {
        std::uintptr_t node = 0;
        if (!Read(buckets + b * 4, node)) return;
        for (int chain = 0; node && chain < 256; ++chain) {
            std::uintptr_t entity = 0;
            std::uint8_t hidden = 0;
            if (Read(node + 8, entity) && entity) {
                ++s.entities;
                if (Read(entity + 0x120, hidden) && (hidden & 1)) ++s.entitiesHidden;
            }
            if (!Read(node, node)) break;
        }
    }
}

void ReadLights(std::uintptr_t instance, State& s) {
    std::uint32_t slot = 0, generation = 0, index = 0, handleGeneration = 0, ownIndex = 0, ownGeneration = 0;
    std::uintptr_t owner = 0, list = 0;
    std::int32_t count = 0;
    if (!Read(instance + 0x68, slot) || !Read(instance + 0x6C, generation) || !generation || slot >= kInstanceSlots) return;
    const std::uintptr_t handle = g_lightHandles + std::uintptr_t(slot) * 16;
    if (!Read(handle + 8, handleGeneration) || handleGeneration != generation || !Read(handle, index) || index >= 0x400) return;
    const std::uintptr_t component = g_lightComponents + std::uintptr_t(index) * 0x30;
    if (!Read(component + 0x28, ownIndex) || ownIndex != index || !Read(component + 0x2C, ownGeneration) ||
        ownGeneration != generation || !Read(component + 0x18, owner) || owner != instance)
        return;
    if (!Read(component + 0xC, count) || count <= 0 || count > 64 || !Read(component + 0x14, list) || !list) return;
    for (std::int32_t i = 0; i < count; ++i) {
        std::uintptr_t record = 0;
        std::uint8_t disabled = 1;
        if (!Read(list + std::uintptr_t(i) * 16 + 8, record) || !record) continue;
        ++s.lights;
        if (Read(record + 0xD4, disabled) && !disabled) ++s.lightsOn;
    }
}

// every emitter's owner and enabled state, once a look (slot -> counts)
void ReadEmitters(std::unordered_map<std::uint32_t, std::pair<std::uint16_t, std::uint16_t>>& out) {
    std::uint32_t pool = 1, busy = 1;
    std::uintptr_t emitter = 0;
    if (!Read(g_emitterPool, pool) || !Read(g_emitterBusy, busy) || pool || busy || !Read(g_emitterList, emitter)) return;
    for (int walked = 0; emitter && walked < 16384; ++walked) {
        std::uint32_t ownerSlot = 0;
        std::uintptr_t entity = 0, next = 0;
        std::uint8_t enabled = 0;
        if (!Read(emitter + 0x460, ownerSlot) || !Read(emitter + 0x478, next)) break;
        auto& c = out[ownerSlot];
        ++c.first;
        if (Read(emitter + 0x458, entity) && entity && Read(entity + 0x64, enabled) && enabled) ++c.second;
        emitter = next;
    }
}

float Distance(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}

void Describe(const State& s, char* out, std::size_t size) {
    std::snprintf(out, size, "draw flags %02X, entities %u (%u hidden), lights %u (%u on), emitters %u (%u on), instance flags %08X",
                  s.drawFlags, s.entities, s.entitiesHidden, s.lights, s.lightsOn, s.emitters, s.emittersOn, s.instanceFlags);
}

void LogChange(std::uint32_t slot, std::uintptr_t instance, const char* what, const State* before, const State& now) {
    if (g_lines >= kMaxLines || g_linesOf[slot] >= kMaxPerInstance) return;
    ++g_lines;
    ++g_linesOf[slot];
    char name[64] = {}, a[160] = {}, b[160] = {};
    const auto known = g_names.find((std::uint64_t(slot) << 32) | now.generation);
    if (known != g_names.end()) std::snprintf(name, sizeof(name), "%s", known->second.c_str());
    else if (instance) Draw::ObjectNameOf(instance, name, sizeof(name));
    if (!name[0]) std::snprintf(name, sizeof(name), "(unknown)");
    Describe(now, b, sizeof(b));
    if (before) {
        Describe(*before, a, sizeof(a));
        Log::Writef("Far probe: %s (slot %u) %s at %.1f m from her, %.1f m from the camera: %s -> %s", name, slot, what,
                    now.player / 100.0f, now.camera / 100.0f, a, b);
    } else {
        Log::Writef("Far probe: %s (slot %u) %s at %.1f m from her, %.1f m from the camera: %s", name, slot, what,
                    now.player / 100.0f, now.camera / 100.0f, b);
    }
}

void Tick(bool paused) {
    if (paused || !g_on || !Render::ExtendedDrawDistance() || g_lines >= kMaxLines) return;
    const ULONGLONG now = GetTickCount64();
    if (now - g_last < 250) return;
    g_last = now;
    const std::uintptr_t player = Features::LocalPlayerInstance();
    float her[3]{};
    if (!player || !Read(player + 0x10, her[0]) || !Read(player + 0x14, her[1]) || !Read(player + 0x18, her[2])) return;
    Features::DrawCamera camera;
    const bool haveCamera = Features::GetDrawCamera(camera);
    std::unordered_map<std::uint32_t, std::pair<std::uint16_t, std::uint16_t>> emitters;
    ReadEmitters(emitters);
    {   // every emitter of the game (an effect may belong to no instance in range): a line when the totals change, 1 a second
        std::uint32_t all = 0, on = 0;
        for (const auto& [slot, c] : emitters) {
            all += c.first;
            on += c.second;
        }
        if ((all != g_lastAll || on != g_lastOn) && now - g_lastSummary >= 1000 && g_summaries < 60 && !emitters.empty()) {
            g_lastSummary = now;
            ++g_summaries;
            Log::Writef("Far probe: the game's particle emitters: %u, %u of them enabled (was %u, %u); Lara at (%.0f, %.0f, %.0f)",
                        all, on, g_lastAll, g_lastOn, her[0], her[1], her[2]);
            g_lastAll = all;
            g_lastOn = on;
        }
    }
    std::unordered_map<std::uint32_t, State> current;
    for (std::uint32_t slot = 0; slot < kInstanceSlots; ++slot) {
        const std::uintptr_t instance = g_instances + std::uintptr_t(slot) * kInstanceStride;
        std::uint32_t ownSlot = 0, generation = 0;
        if (!Read(instance + 0xD8, ownSlot) || ownSlot != slot || !Read(instance + 0xDC, generation) || !generation) continue;
        if (instance == player) continue;
        float at[3]{};
        if (!Read(instance + 0x10, at[0]) || !Read(instance + 0x14, at[1]) || !Read(instance + 0x18, at[2]) ||
            !std::isfinite(at[0]))
            continue;
        State s;
        s.generation = generation;
        s.player = Distance(at, her);
        if (s.player > kRange) continue;
        s.camera = haveCamera ? Distance(at, camera.position) : 0.0f;
        Read(instance + 0xB8, s.instanceFlags);
        if (const std::uintptr_t drawable = DrawableOf(instance)) {
            Read(drawable + 0x78, s.drawFlags);
            ReadEntities(drawable, s);
        }
        ReadLights(instance, s);
        const auto e = emitters.find(slot);
        if (e != emitters.end()) {
            s.emitters = e->second.first;
            s.emittersOn = e->second.second;
        }
        current[slot] = s;
        const auto before = g_seen.find(slot);
        if (before == g_seen.end()) {   // (new in range: walked into it, or born; not logged; its name kept)
            const std::uint64_t key = (std::uint64_t(slot) << 32) | generation;
            if (!g_names.count(key) && g_names.size() < 20000) {
                char name[64] = {};
                Draw::ObjectNameOf(instance, name, sizeof(name));
                g_names[key] = name;
            }
            continue;
        }
        if (before->second.generation != generation) LogChange(slot, instance, "born again (a new instance there)", nullptr, s);
        else if (before->second != s) LogChange(slot, instance, "changed", &before->second, s);
    }
    // what was in range a quarter second ago and is not now: gone (or out of range)
    for (const auto& [slot, s] : g_seen) {
        if (current.count(slot)) continue;
        const std::uintptr_t instance = g_instances + std::uintptr_t(slot) * kInstanceStride;
        std::uint32_t ownSlot = 0, generation = 0;
        const bool alive = Read(instance + 0xD8, ownSlot) && ownSlot == slot && Read(instance + 0xDC, generation) &&
                           generation == s.generation;
        if (!alive) LogChange(slot, 0, "removed", nullptr, s);   // (one walked out of range: not logged)
    }
    g_seen.swap(current);
}
}  // namespace

void Init() {
    g_on = Settings::GetBool(L"Debug", L"FarProbe", false);   // (0.1.50: off unless asked for)
    if (!g_on) return;
    if (!Gear::Available()) {   // (its addresses are the ones Lara's gear checks)
        Log::Write("Far probe: off (Lara's gear did not find its instance, light and emitter addresses)");
        g_on = false;
        return;
    }
    g_getDrawable = reinterpret_cast<GetDrawableFn>(Game::At(kGetDrawable));
    g_instances = Game::At(kInstanceArray);
    g_lightHandles = Game::At(kLightHandles);
    g_lightComponents = Game::At(kLightComponents);
    g_emitterList = Game::At(kEmitterList);
    g_emitterPool = Game::At(kEmitterPool);
    g_emitterBusy = Game::At(kEmitterBusy);
    if (!Features::AddGameThreadTick(&Tick)) return;
    Log::Write("Far probe: on while Extended draw distance is (LC2Hook.ini [Debug] FarProbe=1): what changes on "
               "the instances within 60 m of her, a quarter second apart");
}
}  // namespace FarProbe
