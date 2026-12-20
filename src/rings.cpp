#include "rings.h"

#include "draw.h"
#include "features.h"
#include "game.h"
#include "log.h"
#include "settings.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

// What LC2.exe (Steam 1.1.240.4) was found to keep (file addresses):
//   (0.1.9) The ring around each player's character: the object lc2_player_indicator_ring (zone ID 1066). (The game has
//   others of the kind, not these: lc2_hazard_indicator_ring, lc2_bomb_indicator_ring, lc2_ammo_pickup_indicator_ring,
//   lc2_health_pickup_indicator_ring, lc2_respawn_indicator_ring(_p2.._p4).)
//   (0.1.10) The character's own object places it: lc2_laracroft's unit data (DTP 53914, records of 0x60 bytes) has the
//   intro "lc2_laracroft.lc2_player_indicator_ring-athayer5" (its data DTP 54018: object 1066 at +0x24); lc2_companion,
//   _2 and _3 have their own. An instance's object: its record [+0xA0] (0 for about half the instances), the record's +4
//   the object's tracker (+0x30 the object ID as NsInstance::GetObjectID 0x591DF0 reads it, +0x38 the object data:
//   +8 its ID, +0xC its name), the record's +8 its placement (+0x20 its own name).
//   (0.1.11) The ring instance itself draws nothing: the user's 0.1.10 run found it (slot 39, object 1066, no placement)
//   with its drawable's flags 0x1C, NoDraw (bit 2) already set by the game, as TR2013 sets bits 2 and 3 on an instance
//   given no model. The ring that shows is a mesh the ring's own object places: its object data (DTP 77920) is a unit of
//   two records: type 1 "lc2_player_indicator_ring.agd-athayer37" (its action graph, DTP 77921: "Player Indicator
//   Ring: Hide!" / "Show!") and type 4 "lc2_player_indicator_ring.lc2_player_indicator_ring-athayer4" (DTP 77922:
//   model 12913 at +0x4C, scale 2). Type 4 records live in the instance's MeshInstance component (the component array
//   0x30DC6A0, 0x60 bytes each, 0x1400 of them, "MeshInstance" in the game's memory report at 0x5BE1AA; by the
//   instance's handle +0x68 / +0x6C through 0x6F3D30, cdecl). The component keeps its meshes in a hash table: buckets
//   [+0x30], bucket count [+0x3C], an entry: +0 the next, +8 / +0xC its 64-bit key, +0x10 its render objects' count,
//   +0x18 the render objects, +0x28 visible (a byte). The game shows and hides one with 0x5C18F0 (thiscall on the
//   component: key low, key high, visible): it stores the byte and adds each render object to the scene ([[0x52CCC9C]
//   +0x10] vtable +0xC) or takes it out (+0x10); the action graph's mesh show / hide node (0x9AC5A0) calls it so.
//   (0.1.12) That is the collision side (TR2013's MeshInstance is collision geometry; the ring's component held nothing,
//   the user's 0.1.11 run). The drawn side: "meshref" (the kind hash 0x5F8E3154 of the records' group, [0x393BC5C])
//   records become entities of the instance's own InstanceDrawable (0x6D8B50: the model of the record's data, its +0x4C
//   for the ring, added by 0x6DDB00), drawn whatever the drawable's NoDraw says. The drawable's entities: a hash map at
//   +0x20 (+0 its buckets, +8 its count, +0xC its bucket count; a node +0 the next, +8 the entity), an entity +0x28 /
//   +0x2C its key, +0x120 bit 0 hidden (the renderer's update 0x722B90 leaves it out of the scene), +0x124 bit 2 dirty.
//   The game shows or hides one with 0x6E2A70 (thiscall on the drawable: key low, key high, visible; found by 0x6E7A10,
//   marked dirty, bit 0 set or cleared): the same action graph node calls it for its render show / hide (0x9AC61D).
namespace Rings {
namespace {
constexpr std::uint32_t kGetDrawable = 0x6E7A70, kGetObjectId = 0x591DF0, kSetEntityVisible = 0x6E2A70,
                        kFindEntity = 0x6E7A10, kDrawableByHandle = 0x4D69F0, kNodeRenderShow = 0x9AC61D;
constexpr std::uint32_t kRingObject = 1066;
constexpr char kRingName[] = "lc2_player_indicator_ring";
constexpr int kNameScanFrames = 30;          // the walk with names, every this many frames
constexpr ULONGLONG kQuietReportMs = 5000;    // in a level this long with no ring: one report in the log
constexpr std::uint32_t kMaxBuckets = 4096, kMaxChain = 256;
constexpr std::uint8_t kEntityHidden = 1;

using GetDrawableFn = std::uintptr_t(__thiscall*)(std::uintptr_t instance);
using SetEntityVisibleFn = void(__thiscall*)(std::uintptr_t drawable, std::uint32_t keyLow, std::uint32_t keyHigh, bool visible);
GetDrawableFn g_getDrawable = nullptr;
SetEntityVisibleFn g_setEntityVisible = nullptr;

bool g_available = false;
std::string g_status = "not checked yet";   // (written by Init only)
std::atomic_bool g_wanted{false};
std::atomic_int g_hiddenCount{0};

// the game's thread only: the ring instances found, and their drawable's entities LC2Hook hid
struct Ring {
    std::uintptr_t instance;
    std::uint32_t generation;
};
struct Entity {
    std::uintptr_t instance;
    std::uint32_t generation;
    std::uint32_t keyLow, keyHigh;
    bool shown;   // what the game last wanted: put back when the option is off
};
std::vector<Ring> g_rings;
std::vector<Entity> g_entities;
bool g_applied = false;
bool g_loggedShownByGame = false;
int g_frame = 0;
ULONGLONG g_quietSince = 0;
bool g_reported = false;

// what LC2Hook reads of an instance (for the match and the log)
struct Facts {
    std::uintptr_t record = 0, tracker = 0, object = 0;
    std::uint32_t trackerId = 0;   // [tracker+0x30]: the engine's object ID
    std::uint32_t dataId = 0;      // [object data+8]
    char objectName[64]{};
    char placementName[96]{};
};

template <typename T> bool Read(std::uintptr_t address, T& out) {
    __try {
        out = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void CopyString(std::uintptr_t text, char* out, std::size_t size) {
    out[0] = 0;
    if (!text) return;
    __try {
        const char* s = reinterpret_cast<const char*>(text);
        std::size_t i = 0;
        for (; i + 1 < size && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

bool CallsTo(std::uint32_t fileAddress, std::uint32_t target) {
    const std::uint16_t call[] = {0xE8};
    if (!Game::Matches(fileAddress, call, 1)) return false;
    std::int32_t distance = 0;
    if (!Read(Game::At(fileAddress + 1), distance)) return false;
    return Game::At(fileAddress) + 5 + distance == Game::At(target);
}

void ReadFacts(std::uintptr_t instance, Facts& f, bool names) {
    f = Facts{};
    if (!Read(instance + 0xA0, f.record) || !f.record) return;
    if (Read(f.record + 4, f.tracker) && f.tracker) {
        Read(f.tracker + 0x30, f.trackerId);
        if (Read(f.tracker + 0x38, f.object) && f.object) {
            Read(f.object + 8, f.dataId);
            if (names) {
                std::uintptr_t name = 0;
                if (Read(f.object + 0xC, name)) CopyString(name, f.objectName, sizeof(f.objectName));
            }
        }
    }
    if (names) {
        std::uintptr_t placement = 0, name = 0;
        if (Read(f.record + 8, placement) && placement && Read(placement + 0x20, name))
            CopyString(name, f.placementName, sizeof(f.placementName));
    }
}

bool IsRing(const Facts& f) {
    return f.trackerId == kRingObject || f.dataId == kRingObject || std::strcmp(f.objectName, kRingName) == 0 ||
           std::strstr(f.placementName, kRingName) != nullptr;
}

std::uintptr_t DrawableOf(std::uintptr_t instance) {
    __try {
        return g_getDrawable(instance);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool SetEntityVisible(std::uintptr_t drawable, std::uint32_t keyLow, std::uint32_t keyHigh, bool visible) {
    __try {
        g_setEntityVisible(drawable, keyLow, keyHigh, visible);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Alive(std::uintptr_t instance, std::uint32_t generation) {
    std::uint32_t now = 0;
    return Read(instance + 0xDC, now) && now == generation;
}

// Each entity of a drawable (its map at +0x20, as 0x6E7A10 walks it): fn(entity, key low, key high)
template <typename Fn> int ForEachEntity(std::uintptr_t drawable, Fn fn) {
    std::uintptr_t buckets = 0;
    std::uint32_t count = 0;
    int entities = 0;
    if (!Read(drawable + 0x20, buckets) || !Read(drawable + 0x2C, count) || !buckets || !count || count > kMaxBuckets) return 0;
    for (std::uint32_t b = 0; b < count; ++b) {
        std::uintptr_t node = 0;
        if (!Read(buckets + b * 4, node)) return entities;
        for (std::uint32_t chain = 0; node && chain < kMaxChain; ++chain) {
            std::uintptr_t entity = 0;
            std::uint32_t low = 0, high = 0;
            if (Read(node + 8, entity) && entity && Read(entity + 0x28, low) && Read(entity + 0x2C, high)) {
                ++entities;
                fn(entity, low, high);
            }
            if (!Read(node, node)) break;
        }
    }
    return entities;
}

Entity* KnownEntity(std::uintptr_t instance, std::uint32_t generation, std::uint32_t low, std::uint32_t high) {
    for (auto& e : g_entities)
        if (e.instance == instance && e.generation == generation && e.keyLow == low && e.keyHigh == high) return &e;
    return nullptr;
}

std::uint8_t EntityFlags(std::uintptr_t entity) {
    std::uint8_t flags = 0;
    Read(entity + 0x120, flags);
    return flags;
}

// Every entity of a ring's drawable hidden with the game's own call; one the game shows again is hidden again (noted)
void HideEntities(const Ring& r, bool first) {
    std::uint32_t slot = 0;
    Read(r.instance + 0xD8, slot);
    const std::uintptr_t drawable = DrawableOf(r.instance);
    if (!drawable) {
        if (first) Log::Writef("Character rings:   slot %u has no drawable", slot);
        return;
    }
    const int entities = ForEachEntity(drawable, [&](std::uintptr_t entity, std::uint32_t low, std::uint32_t high) {
        const bool hidden = (EntityFlags(entity) & kEntityHidden) != 0;
        Entity* known = KnownEntity(r.instance, r.generation, low, high);
        if (!known) {
            g_entities.push_back({r.instance, r.generation, low, high, !hidden});
            if (!hidden) SetEntityVisible(drawable, low, high, false);
            const bool now = (EntityFlags(entity) & kEntityHidden) != 0;
            Log::Writef("Character rings:   slot %u: entity %08X key %08X%08X %s", slot, unsigned(entity), high, low,
                        hidden ? "already hidden by the game" : now ? "hidden" : "NOT hidden (the game's call left it drawn)");
        } else if (!hidden) {
            known->shown = true;
            SetEntityVisible(drawable, low, high, false);
            if (!g_loggedShownByGame) {
                g_loggedShownByGame = true;
                Log::Writef("Character rings: the game showed the ring again (slot %u, key %08X%08X); hidden again", slot, high, low);
            }
        }
    });
    if (first) {
        std::uint8_t flags = 0;
        Read(drawable + 0x78, flags);
        Log::Writef("Character rings:   slot %u: drawable %08X (flags %02X): %d entities", slot, unsigned(drawable), flags, entities);
    }
}

void Restore() {
    int shown = 0;
    for (const auto& e : g_entities) {
        if (!e.shown || !Alive(e.instance, e.generation)) continue;
        if (const std::uintptr_t drawable = DrawableOf(e.instance))
            if (SetEntityVisible(drawable, e.keyLow, e.keyHigh, true)) ++shown;
    }
    Log::Writef("Character rings: drawn again (%d of %u entities shown, as the game last had them)", shown, unsigned(g_entities.size()));
    g_entities.clear();
    g_rings.clear();
}

// (the log) once, after kQuietReportMs in a level with no ring: what LC2Hook reads of the player and what instances
// have "indicator" in a name or stand where she stands
struct Vec3 {
    float x, y, z;
};
struct Report {
    int live = 0, withRecord = 0, listed = 0, nearby = 0;
    Vec3 at{};
    bool hasPlayer = false;
};
void ReportOne(std::uintptr_t instance, std::uint32_t, void* context) {
    auto& report = *static_cast<Report*>(context);
    ++report.live;
    Facts f;
    ReadFacts(instance, f, true);
    if (f.record) ++report.withRecord;
    if (report.listed < 24 && (std::strstr(f.objectName, "indicator") || std::strstr(f.placementName, "indicator"))) {
        ++report.listed;
        std::uint32_t slot = 0;
        Read(instance + 0xD8, slot);
        Log::Writef("Character rings:   slot %u: object ID %u, data ID %u, object '%s', placement '%s'", slot, f.trackerId,
                    f.dataId, f.objectName, f.placementName);
    }
    Vec3 p{};
    if (report.hasPlayer && report.nearby < 24 && Read(instance + 0x10, p)) {
        const float dx = p.x - report.at.x, dy = p.y - report.at.y, dz = p.z - report.at.z;
        if (dx * dx + dy * dy + dz * dz < 100.0f * 100.0f) {
            ++report.nearby;
            std::uint32_t slot = 0;
            Read(instance + 0xD8, slot);
            std::uint8_t flags = 0;
            const std::uintptr_t drawable = DrawableOf(instance);
            if (drawable) Read(drawable + 0x78, flags);
            const int entities = drawable ? ForEachEntity(drawable, [](std::uintptr_t, std::uint32_t, std::uint32_t) {}) : 0;
            Log::Writef("Character rings:   near the player: slot %u: record %08X, object ID %u, data ID %u, object '%s', "
                        "placement '%s', drawable %08X flags %02X, %d entities",
                        slot, unsigned(f.record), f.trackerId, f.dataId, f.objectName, f.placementName, unsigned(drawable), flags,
                        entities);
        }
    }
}
void ReportQuiet() {
    Log::Write("Character rings: no ring found in 5 s; what LC2Hook reads:");
    Report report;
    if (const std::uintptr_t player = Features::LocalPlayerInstance()) {
        Facts f;
        ReadFacts(player, f, true);
        Log::Writef("Character rings:   the player: record %08X, tracker %08X, object ID %u, data ID %u, object '%s', placement '%s'",
                    unsigned(f.record), unsigned(f.tracker), f.trackerId, f.dataId, f.objectName, f.placementName);
        report.hasPlayer = Read(player + 0x10, report.at);
    }
    Draw::VisitLiveInstances(&ReportOne, &report);
    Log::Writef("Character rings:   %d live instances, %d with a record, %d named with \"indicator\", %d within 1 m of the player",
                report.live, report.withRecord, report.listed, report.nearby);
}

void FindOne(std::uintptr_t instance, std::uint32_t, void* context) {
    const bool names = *static_cast<bool*>(context);
    Facts f;
    ReadFacts(instance, f, names);
    if (!IsRing(f)) return;
    std::uint32_t generation = 0, slot = 0;
    if (!Read(instance + 0xDC, generation)) return;
    for (const auto& r : g_rings)
        if (r.instance == instance && r.generation == generation) return;
    if (!names) ReadFacts(instance, f, true);   // (the names for the log)
    Read(instance + 0xD8, slot);
    g_rings.push_back({instance, generation});
    Log::Writef("Character rings: ring found: instance slot %u (object ID %u, data ID %u, object '%s', placement '%s')", slot,
                f.trackerId, f.dataId, f.objectName, f.placementName);
    HideEntities(g_rings.back(), true);
}

// The game's thread (Features' ticks: after the world's update, and from the paused loop)
void Tick(bool) {
    if (g_wanted.load(std::memory_order_relaxed)) {
        if (!g_applied) {   // just turned on: the log's once-only lines again
            g_loggedShownByGame = false;
            g_reported = false;
            g_quietSince = GetTickCount64();
        }
        // forget what is gone (a level left): its slots may hold other instances now
        for (std::size_t i = 0; i < g_rings.size();) {
            if (Alive(g_rings[i].instance, g_rings[i].generation))
                ++i;
            else
                g_rings.erase(g_rings.begin() + std::ptrdiff_t(i));
        }
        for (std::size_t i = 0; i < g_entities.size();) {
            if (Alive(g_entities[i].instance, g_entities[i].generation))
                ++i;
            else
                g_entities.erase(g_entities.begin() + std::ptrdiff_t(i));
        }
        for (const auto& r : g_rings) HideEntities(r, false);   // (an entity added later, one shown again)
        bool names = (g_frame++ % kNameScanFrames) == 0;
        Draw::VisitLiveInstances(&FindOne, &names);
        g_applied = true;
        const ULONGLONG now = GetTickCount64();
        if (!g_rings.empty() || !Features::LocalPlayerInstance()) {
            g_quietSince = now;
        } else if (!g_reported && now - g_quietSince > kQuietReportMs) {
            g_reported = true;
            ReportQuiet();
        }
    } else if (g_applied) {
        Restore();
        g_applied = false;
    }
    g_hiddenCount = int(g_entities.size());
}
}  // namespace

void Init() {
    // Instance::GetDrawableComponent (its handle table at +0x1B)
    static const std::uint16_t kDrawable[] = {0x8B, 0x51, 0x6C, 0x8B, 0xC2, 0x83, 0xC8, 0x00, 0x56, 0x8B, 0x71, 0x68, 0x74, 0x49,
                                              0x81, 0xFE, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x41, 0xC1, 0xE6, 0x04, 0x81, 0xC6};
    // NsInstance::GetObjectID: [[[this+0x20]+0xA0]+4]+0x30
    static const std::uint16_t kObjectId[] = {0x8B, 0x41, 0x20, 0x8B, 0x80, 0xA0, 0x00, 0x00, 0x00, 0x8B, 0x40, 0x04, 0x8B, 0x40,
                                              0x30, 0xC3};
    // the drawable's entity show / hide: the entity by key (0x6E7A10), then bit 0 of +0x120
    static const std::uint16_t kSetEntity[] = {0x55, 0x8B, 0xEC, 0x56, 0x57, 0xFF, 0x75, 0x0C, 0x8B, 0xF9, 0xFF, 0x75, 0x08, 0xE8,
                                               0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xF0, 0x85, 0xF6, 0x74, 0x7C, 0x80, 0x7D, 0x10,
                                               0x00, 0x74, 0x3D, 0xF6, 0x86, 0x20, 0x01, 0x00, 0x00, 0x01};
    // the entity by key: the map at +0x20, a node's entity +8, its key +0x28 / +0x2C
    static const std::uint16_t kFind[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x53, 0x56, 0x57, 0x8D, 0x45, 0xF4, 0x50, 0x83, 0xC1,
                                          0x20, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x55, 0xF4, 0x85, 0xD2, 0x74, 0x39, 0x8B,
                                          0x5D, 0x0C, 0x8B, 0x7D, 0xF8, 0x8B, 0x4D, 0xFC, 0x8B, 0x75, 0x08, 0x8B, 0x42, 0x08, 0x39,
                                          0x70, 0x28, 0x75, 0x05, 0x39, 0x58, 0x2C, 0x74};
    // the map's first node (0x75E700): +8 its count, +0xC its bucket count, +0 its buckets
    static const std::uint16_t kMapBegin[] = {0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x57, 0x83, 0x7E, 0x08, 0x00, 0x74, 0x20, 0x8B,
                                              0x4E, 0x0C, 0x33, 0xD2, 0x85, 0xC9, 0x74, 0x17, 0x8B, 0x3E};
    // the action graph's render show (0x9AC61D): the drawable by handle, then (key, 1)
    static const std::uint16_t kNodeShow[] = {0x52, 0x50, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x83, 0xC4, 0x08, 0x85, 0xC0, 0x74,
                                              0x25, 0x6A, 0x01, 0xFF, 0x76, 0x2C, 0x8B, 0xC8, 0xFF, 0x76, 0x28, 0xE8};
    g_wanted = false;
    const bool ok = Game::Matches(kGetDrawable, kDrawable, std::size(kDrawable)) &&
                    Game::Matches(kGetObjectId, kObjectId, std::size(kObjectId)) &&
                    Game::Matches(kSetEntityVisible, kSetEntity, std::size(kSetEntity)) && CallsTo(0x6E2A7D, kFindEntity) &&
                    Game::Matches(kFindEntity, kFind, std::size(kFind)) && CallsTo(0x6E7A20, 0x75E700) &&
                    Game::Matches(0x75E700, kMapBegin, std::size(kMapBegin)) &&
                    Game::Matches(kNodeRenderShow, kNodeShow, std::size(kNodeShow)) && CallsTo(0x9AC61F, kDrawableByHandle) &&
                    CallsTo(0x9AC635, kSetEntityVisible);
    if (!ok) {
        g_status = "LC2.exe differs at the drawable's entities (0x6E2A70, 0x6E7A10; another build?)";
        Log::Write("Character rings: unavailable: " + g_status);
        return;
    }
    if (!Draw::Available() || !Features::GameThreadAvailable()) {
        g_status = "the live instance list or the game's thread is not found";
        Log::Write("Character rings: unavailable: " + g_status);
        return;
    }
    g_getDrawable = reinterpret_cast<GetDrawableFn>(Game::At(kGetDrawable));
    g_setEntityVisible = reinterpret_cast<SetEntityVisibleFn>(Game::At(kSetEntityVisible));
    g_available = true;
    g_status.clear();
    g_wanted = Settings::GetBool(L"World", L"HideCharacterRings", false);
    Features::AddGameThreadTick(&Tick);
    Log::Writef("Character rings: ready (%s, object %u; its drawable's entities hidden by the game's own 0x6E2A70)%s", kRingName,
                kRingObject, g_wanted.load() ? "; hidden (LC2Hook.ini)" : "");
}

bool Available() { return g_available; }

std::string Status() {
    if (!g_available) return g_status;
    if (!g_wanted.load(std::memory_order_relaxed)) return "drawn";
    char text[64];
    std::snprintf(text, sizeof(text), "hidden (%d entities now)", g_hiddenCount.load(std::memory_order_relaxed));
    return text;
}

bool Hidden() { return g_wanted.load(std::memory_order_relaxed); }

void SetHidden(bool hidden) {
    if (!g_available) return;
    g_wanted = hidden;
    Settings::SetBool(L"World", L"HideCharacterRings", hidden);
    Log::Write(hidden ? "Character rings: hide (World menu)" : "Character rings: draw (World menu)");
}
}  // namespace Rings
