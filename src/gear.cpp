#include "gear.h"

#include "features.h"
#include "game.h"
#include "log.h"
#include "settings.h"

#include <windows.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <utility>
#include <vector>

// What LC2.exe (Steam 1.1.240.4) was found to keep (file addresses):
//   Her markers: Rise's collisionmarker scene items of her character's object data. An instance's record [+0xA0], its
//   tracker [record+4], the object data [tracker+0x38]: +0x28 the count of its item lists, +0x2C the lists (12 bytes:
//   the kind's hash, the count, the items); the collisionmarker kind's hash is made at start into 0x393BC34 (0xD11CC0).
//   An item is 0x60 bytes: +0x48 its name, +0x4C its debug name, +0x58 its properties' DTP (0x66E7A0(id, 1) +0xC: the
//   ZoneHMarker, +0x24 the marker's ID, +0x20 its bone). 0x5C3200 (thiscall on the record: the kind's hash) finds a list;
//   0x523BA0 (cdecl: instance, index) gives the ID of the item at an index; 0x523330 (instance, ID, ...) a marker's
//   place by its ID.
//   Links (TR2013's cdc::HierarchyComponent, TOO's layout): an instance's HierarchyComponent by its handle (+0x68 / +0x6C)
//   through 0x4D6AB0 (cdecl: the table 0x421B940, the components 0x4269BE0 + index * 0xF0). +4 its instance, +0xA0 /
//   +0xA4 its parent's handle, +0xA8 / +0xAC the first instance linked to it, +0xB0 / +0xB4 the next one linked to its
//   parent, +0xBA the parent link's index (a short), +0xBE its type (a byte: 1 a marker's ID, 2 an index into the
//   parent's collisionmarker items, else a bone). LinkToParent 0x6E1D10 (thiscall: parent, type, index, own type, own
//   index) writes them (0x6E1E42; the new child first, at 0x6E1DA9 / 0x6E1E13), and its update reads the type and the
//   index (0x6E2188: type 1 -> 0x523330, type 2 -> 0x523530). A handle names an instance of the array 0x4688870 (0xE0
//   bytes each, 20000; +0xD8 its index, +0xDC its generation).
//   Her weapons: an inventory item's InventoryMember data names its markers by ID (lc2_wp_pistol: in the hand 13
//   marker_rightHand_Pistol, put away 16 marker_pistolOneAway: the Modding Suite's ReadEquipment), and the item is
//   linked to her on the marker of its state.
//   Hidden as rings.cpp hides (0.1.9 / 0.1.12): the drawable (Instance::GetDrawableComponent 0x6E7A70) NoDraw, bit 2 of
//   +0x78, after InstanceDrawable::InvalidateFlags 0x6EC210 (as the game's own hide 0x5954F0), and every entity of the
//   drawable (its map at +0x20; meshref records are drawn whatever NoDraw says) with the game's own render show / hide
//   0x6E2A70 (thiscall: key low, key high, visible).
//   (0.1.30) Their lights: an object's lightinstance scene items (the kind's hash made at start into 0x393BC50, 0xD12940;
//   lc2_wp_osiris_crook's and lc2_wp_osiris_crook_horus' "universal_point" at the staff's top, by marker_light_attach)
//   are made at its birth (0x6E9E27) into a light component (handles 0x3034020: 16 bytes a slot, +0 the component's
//   index, +8 the generation; components 0x30822C0 + index * 0x30, at most 0x400, +0x28 / +0x2C its index / generation,
//   as the instance's teardown finds one at 0x6EF858). 0x5C80B0 fills it: +0x18 the instance, +0xC the count, +0x14 the
//   lights (16 bytes: the key's low and high, the light's record at +8), each handed to the light manager [0x4F69D00]
//   (0x6F9CB0 -> 0x6F9B60: the record at +4 of its map node's +0x10). The manager's light update 0x722FF0 (TR2013's
//   LightManager::UpdateLights) skips a record whose byte +0xD4 is set (0x72310C; TR2013's +0xA4, what NtLight::SetEnabled
//   and the action graph's AGUnitLightInstanceNode write) and turns its scene light off (0x723237: vtable +0x30, false).
//   (0.1.31) Their particles: the crook's glow is lc2_fx_pickup_skull_bling's effect (an objectref linked to the crook),
//   drawn whatever its drawable's NoDraw says (TR2013's FX draw group mask only hides model parts). Every particle emitter
//   (TR2013's FXEmitterInst) is in one list, [0x34A6494], the next at +0x478; +0x460 / +0x464 its instance's handle (the
//   instance array's slot and generation); +0x458 its scene entity (made by 0x65AEF0, released at 0x650C60). The game
//   walks that list itself (KillOrEndOrphans 0x65BDE0) and touches emitters directly only while [0x34A6470] and
//   [0x34A6474] are 0. A scene entity's SetEnabled is vtable +0x30 (0x692580, cdc::SceneEntity's: +0x64 the enabled
//   byte); the effect code never calls it on an emitter's entity.
namespace Gear {
namespace {
constexpr std::uint32_t kMarkerIdByIndex = 0x523BA0, kItemList = 0x5C3200, kHierarchyByHandle = 0x4D6AB0,
                        kMarkerPlaceById = 0x523330, kMarkerPlaceByIndex = 0x523530,
                        kCollisionMarkerHash = 0x393BC34, kHierarchyTable = 0x421B940, kHierarchies = 0x4269BE0,
                        kInstanceArray = 0x4688870, kGetDrawable = 0x6E7A70, kInvalidateFlags = 0x6EC210,
                        kSetEntityVisible = 0x6E2A70, kFindEntity = 0x6E7A10, kEngineNoDraw = 0x5954F0;
constexpr std::uint32_t kInstanceSlots = 20000, kInstanceStride = 0xE0;
constexpr std::uint32_t kLightHandles = 0x3034020, kLightComponents = 0x30822C0, kLightUpdate = 0x722FF0,
                        kLightManagerAdd = 0x6F9CB0, kLightComponentSetup = 0x5C80B0;
constexpr std::uint32_t kLightComponentMax = 0x400, kLightComponentStride = 0x30, kMaxLights = 64;
constexpr std::size_t kLightCount = 0xC, kLightList = 0x14, kLightInstance = 0x18, kLightEntry = 0x10, kLightRecord = 8,
                      kLightDisabled = 0xD4;
constexpr std::uint32_t kEmitterList = 0x34A6494, kEmitterPool = 0x34A6470, kEmitterBusy = 0x34A6474,
                        kKillOrphans = 0x65BDE0, kEmitterTeardown = 0x650C60, kSceneEntitySetEnabled = 0x692580,
                        kSceneEntitySlot = 0xD59EF8;
constexpr std::size_t kEmitterOwner = 0x460, kEmitterEntity = 0x458, kEmitterNext = 0x478, kSceneEntityEnabled = 0x64,
                      kSceneEntitySetEnabledSlot = 0x30;
constexpr int kMaxEmitters = 16384;
constexpr std::size_t kHierParent = 0xA0, kHierFirstChild = 0xA8, kHierNextSibling = 0xB0, kHierLinkIndex = 0xBA,
                      kHierLinkType = 0xBE;
constexpr std::uint8_t kLinkMarkerId = 1, kLinkMarkerIndex = 2;
constexpr std::uint8_t kNoDraw = 4, kEntityHidden = 1;
constexpr int kMaxChildren = 64, kMaxDepth = 3, kMaxMarkerItems = 4096, kLogLines = 40;
constexpr std::uint32_t kMaxBuckets = 4096, kMaxChain = 256;

struct Wanted {
    const char* name;
    bool upper;
    bool torch;   // (0.1.41) Hide Torch: this marker alone
};
constexpr Wanted kMarkers[] = {{"marker_SMGAway", true, false},
                               {"marker_rifleAway", true, false},
                               {"marker_pistolOneAway", false, false},
                               {"marker_pistolTwoAway", false, false},
                               {"marker_torch", false, true}};
constexpr int kMarkerCount = int(std::size(kMarkers));

using MarkerIdByIndexFn = std::uint32_t(__cdecl*)(std::uintptr_t instance, std::uint32_t index);
using HierarchyByHandleFn = std::uintptr_t(__cdecl*)(std::uint32_t index, std::uint32_t generation);
using GetDrawableFn = std::uintptr_t(__thiscall*)(std::uintptr_t instance);
using InvalidateFlagsFn = void(__thiscall*)(std::uintptr_t drawable);
using SetEntityVisibleFn = void(__thiscall*)(std::uintptr_t drawable, std::uint32_t keyLow, std::uint32_t keyHigh, bool visible);
using SceneEntitySetEnabledFn = void(__thiscall*)(std::uintptr_t entity, bool enabled);
MarkerIdByIndexFn g_markerIdByIndex = nullptr;
HierarchyByHandleFn g_hierarchyByHandle = nullptr;
GetDrawableFn g_getDrawable = nullptr;
InvalidateFlagsFn g_invalidateFlags = nullptr;
SetEntityVisibleFn g_setEntityVisible = nullptr;
std::uintptr_t g_instances = 0;
std::uintptr_t g_lightHandles = 0, g_lightComponents = 0;
std::uintptr_t g_emitterList = 0, g_emitterPool = 0, g_emitterBusy = 0, g_sceneEntitySetEnabled = 0;   // (0.1.31)
const std::uint32_t* g_markerHash = nullptr;

bool g_available = false;
std::string g_status = "not checked yet";   // (written by Init only)
std::atomic_bool g_upper{false}, g_lower{false}, g_torch{false};   // (0.1.41: g_torch)
std::atomic_int g_hiddenCount{0};

// the game's thread only
struct Entity {
    std::uint32_t keyLow, keyHigh;
    bool shown;   // what the game last wanted: put back when shown again
};
struct Light {
    std::uint32_t keyLow, keyHigh;
    bool on;     // what the game last wanted (its disabled byte clear): put back when shown again
};
struct Hidden {
    std::uintptr_t instance;
    std::uint32_t generation;
    int marker;          // index into kMarkers (the item's own marker; its children: the same)
    bool setNoDraw;      // LC2Hook set NoDraw (clear before): cleared again when shown
    std::vector<Entity> entities;
    bool seen;           // still on one of the markers this frame
    std::vector<Light> lights;   // (0.1.30) its own lights (its light component's), turned off
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> emitters;   // (0.1.31) its emitters' scene entities LC2Hook turned off
};
std::vector<Hidden> g_hidden;
struct Found {
    int index = -1;      // among her collisionmarker items
    int id = -1;         // the marker's ID
};
Found g_found[kMarkerCount];
std::uintptr_t g_markersOf = 0;      // the instance (and object data) the markers were read for
std::uintptr_t g_markersData = 0;
int g_logLines = 0;
bool g_applied = false;
bool g_emitterCensus = false;   // (0.1.31) the emitters counted once each time it is turned on (the log)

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

// "marker_SMGAway" matches "marker_SMGAway" and "marker_SMGAway-someone1" (a debug name), case ignored
bool NameMatches(const char* text, const char* wanted) {
    std::size_t i = 0;
    for (; wanted[i]; ++i)
        if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(wanted[i]))) return false;
    return text[i] == 0 || text[i] == '-';
}

std::uintptr_t ObjectDataOf(std::uintptr_t instance) {
    std::uintptr_t record = 0, tracker = 0, data = 0;
    if (!Read(instance + 0xA0, record) || !record || !Read(record + 4, tracker) || !tracker || !Read(tracker + 0x38, data)) return 0;
    return data;
}

void ObjectNameOf(std::uintptr_t instance, char* out, std::size_t size) {
    out[0] = 0;
    std::uintptr_t record = 0, tracker = 0, object = 0, name = 0;
    if (Read(instance + 0xA0, record) && record && Read(record + 4, tracker) && tracker && Read(tracker + 0x38, object) &&
        object && Read(object + 0xC, name))
        CopyString(name, out, size);
    if (!out[0]) std::snprintf(out, size, "(no object)");
}

std::uint32_t MarkerIdAt(std::uintptr_t instance, int index) {
    __try {
        return g_markerIdByIndex(instance, std::uint32_t(index)) & 0xFFFFu;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFFFFFu;
    }
}

// Her markers by name (once per character object: a costume change gives her another)
void FindMarkers(std::uintptr_t player) {
    const std::uintptr_t data = ObjectDataOf(player);
    if (player == g_markersOf && data == g_markersData) return;
    g_markersOf = player;
    g_markersData = data;
    for (auto& f : g_found) f = Found{};
    std::uint32_t lists = 0, hash = 0;
    std::uintptr_t list = 0;
    if (!data || !Read(data + 0x28, lists) || !Read(data + 0x2C, list) || !list || lists > 4096 || !Read(reinterpret_cast<std::uintptr_t>(g_markerHash), hash))
        return;
    for (std::uint32_t l = 0; l < lists; ++l) {
        std::uint32_t kind = 0, count = 0;
        std::uintptr_t items = 0;
        if (!Read(list + l * 12, kind) || kind != hash || !Read(list + l * 12 + 4, count) || !Read(list + l * 12 + 8, items) || !items)
            continue;
        for (std::uint32_t i = 0; i < count && i < std::uint32_t(kMaxMarkerItems); ++i) {
            std::uintptr_t namePtr = 0, debugPtr = 0;
            char name[96], debug[96];
            Read(items + i * 0x60 + 0x48, namePtr);
            Read(items + i * 0x60 + 0x4C, debugPtr);
            CopyString(namePtr, name, sizeof(name));
            CopyString(debugPtr, debug, sizeof(debug));
            for (int m = 0; m < kMarkerCount; ++m) {
                if (g_found[m].index >= 0 || !(NameMatches(name, kMarkers[m].name) || NameMatches(debug, kMarkers[m].name))) continue;
                g_found[m].index = int(i);
                const std::uint32_t id = MarkerIdAt(player, int(i));
                g_found[m].id = id == 0xFFFFFFFFu ? -1 : int(id);
            }
        }
        break;   // (one collisionmarker list, as 0x5C3200 finds the first)
    }
    char text[512];
    std::uint32_t slot = 0;
    Read(player + 0xD8, slot);
    int at = std::snprintf(text, sizeof(text), "Lara's gear: her markers (character slot %u):", slot);
    for (int m = 0; m < kMarkerCount && at > 0 && at < int(sizeof(text)); ++m)
        at += g_found[m].index >= 0
                  ? std::snprintf(text + at, sizeof(text) - at, " %s ID %d (item %d);", kMarkers[m].name, g_found[m].id, g_found[m].index)
                  : std::snprintf(text + at, sizeof(text) - at, " %s not found;", kMarkers[m].name);
    Log::Write(text);
}

std::uintptr_t HierarchyOf(std::uintptr_t instance) {
    std::uint32_t index = 0, generation = 0;
    if (!Read(instance + 0x68, index) || !Read(instance + 0x6C, generation) || !generation) return 0;
    __try {
        return g_hierarchyByHandle(index, generation);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// an instance of the array by its handle, as the game's code finds one (0x6E1DA9)
std::uintptr_t InstanceByHandle(std::uint32_t index, std::uint32_t generation) {
    if (!generation || index >= kInstanceSlots) return 0;
    const std::uintptr_t instance = g_instances + std::uintptr_t(index) * kInstanceStride;
    std::uint32_t i = 0, g = 0;
    if (!Read(instance + 0xD8, i) || !Read(instance + 0xDC, g) || i != index || g != generation) return 0;
    return instance;
}

// each instance linked to this one (first child, then the next sibling ...): fn(child, its hierarchy)
template <typename Fn> void ForEachChild(std::uintptr_t hierarchy, Fn fn) {
    std::uint32_t index = 0, generation = 0;
    if (!Read(hierarchy + kHierFirstChild, index) || !Read(hierarchy + kHierFirstChild + 4, generation)) return;
    for (int n = 0; n < kMaxChildren; ++n) {
        const std::uintptr_t child = InstanceByHandle(index, generation);
        if (!child) return;
        const std::uintptr_t childHierarchy = HierarchyOf(child);
        if (!childHierarchy) return;
        fn(child, childHierarchy);
        if (!Read(childHierarchy + kHierNextSibling, index) || !Read(childHierarchy + kHierNextSibling + 4, generation)) return;
    }
}

// which of the wanted markers a child of hers hangs on (-1: none); (0.1.41) torch: marker_torch alone
int MarkerOf(std::uintptr_t hierarchy, bool upper, bool lower, bool torch) {
    std::uint8_t type = 0;
    std::int16_t index = -1;
    if (!Read(hierarchy + kHierLinkType, type) || !Read(hierarchy + kHierLinkIndex, index) || index < 0) return -1;
    for (int m = 0; m < kMarkerCount; ++m) {
        if (!(kMarkers[m].upper ? upper : (lower || (torch && kMarkers[m].torch)))) continue;
        if ((type == kLinkMarkerId && g_found[m].id >= 0 && index == g_found[m].id) ||
            (type == kLinkMarkerIndex && g_found[m].index >= 0 && index == g_found[m].index))
            return m;
    }
    return -1;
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

// NoDraw (bit 2 of +0x78) set or cleared as the game's own hide changes it (InvalidateFlags first): true when it changed
bool SetNoDraw(std::uintptr_t drawable, bool on) {
    __try {
        auto* flags = reinterpret_cast<std::uint8_t*>(drawable + 0x78);
        if (((*flags & kNoDraw) != 0) == on) return false;
        g_invalidateFlags(drawable);
        *flags = std::uint8_t(on ? (*flags | kNoDraw) : (*flags & ~kNoDraw));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// each entity of a drawable (its map at +0x20, as 0x6E7A10 walks it): fn(entity, key low, key high)
template <typename Fn> void ForEachEntity(std::uintptr_t drawable, Fn fn) {
    std::uintptr_t buckets = 0;
    std::uint32_t count = 0;
    if (!Read(drawable + 0x20, buckets) || !Read(drawable + 0x2C, count) || !buckets || !count || count > kMaxBuckets) return;
    for (std::uint32_t b = 0; b < count; ++b) {
        std::uintptr_t node = 0;
        if (!Read(buckets + b * 4, node)) return;
        for (std::uint32_t chain = 0; node && chain < kMaxChain; ++chain) {
            std::uintptr_t entity = 0;
            std::uint32_t low = 0, high = 0;
            if (Read(node + 8, entity) && entity && Read(entity + 0x28, low) && Read(entity + 0x2C, high)) fn(entity, low, high);
            if (!Read(node, node)) break;
        }
    }
}

// (0.1.30) an instance's light component, as the game's own teardown finds it (0x6EF858): 0 none
std::uintptr_t LightComponentOf(std::uintptr_t instance) {
    std::uint32_t slot = 0, generation = 0, index = 0, handleGeneration = 0, ownIndex = 0, ownGeneration = 0;
    std::uintptr_t owner = 0;
    if (!Read(instance + 0x68, slot) || !Read(instance + 0x6C, generation) || !generation || slot >= kInstanceSlots) return 0;
    const std::uintptr_t handle = g_lightHandles + std::uintptr_t(slot) * 16;
    if (!Read(handle + 8, handleGeneration) || handleGeneration != generation || !Read(handle, index) || index >= kLightComponentMax)
        return 0;
    const std::uintptr_t component = g_lightComponents + std::uintptr_t(index) * kLightComponentStride;
    if (!Read(component + 0x28, ownIndex) || ownIndex != index || !Read(component + 0x2C, ownGeneration) ||
        ownGeneration != generation || !Read(component + kLightInstance, owner) || owner != instance)
        return 0;
    return component;
}

// each light of an instance (its light component's list, as 0x5C80B0 made it): fn(record, key low, key high)
template <typename Fn> int ForEachLight(std::uintptr_t instance, Fn fn) {
    if (!g_lightHandles || !g_lightComponents) return 0;   // (LC2.exe differs there: lights left as they are)
    const std::uintptr_t component = LightComponentOf(instance);
    std::int32_t count = 0;
    std::uintptr_t list = 0;
    if (!component || !Read(component + kLightCount, count) || count <= 0 || count > std::int32_t(kMaxLights) ||
        !Read(component + kLightList, list) || !list)
        return 0;
    int n = 0;
    for (std::int32_t i = 0; i < count; ++i) {
        const std::uintptr_t entry = list + std::uintptr_t(i) * kLightEntry;
        std::uintptr_t record = 0;
        std::uint32_t low = 0, high = 0;
        if (!Read(entry, low) || !Read(entry + 4, high) || !Read(entry + kLightRecord, record) || !record) continue;
        ++n;
        fn(record, low, high);
    }
    return n;
}

// a light record's disabled byte (TR2013's NtLight::SetEnabled: the light update turns its scene light off while set)
bool SetLightDisabled(std::uintptr_t record, bool disabled) {
    __try {
        *reinterpret_cast<std::uint8_t*>(record + kLightDisabled) = disabled ? 1 : 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// (0.1.31) the emitter list may be walked and its emitters touched (as KillOrEndOrphans 0x65BDE0 decides)
bool EmittersFree() {
    std::uint32_t pool = 1, busy = 1;
    return g_emitterList && Read(g_emitterPool, pool) && Read(g_emitterBusy, busy) && pool == 0 && busy == 0;
}

// each emitter of an instance (the list's, by its owner's handle: the instance array's slot and generation):
// fn(emitter, its scene entity or 0)
template <typename Fn> int ForEachEmitter(std::uintptr_t instance, Fn fn) {
    std::uint32_t slot = 0, generation = 0;
    std::uintptr_t emitter = 0;
    if (!Read(instance + 0xD8, slot) || !Read(instance + 0xDC, generation) || !generation || !Read(g_emitterList, emitter))
        return 0;
    int n = 0;
    for (int walked = 0; emitter && walked < kMaxEmitters; ++walked) {
        std::uint32_t ownerSlot = 0, ownerGeneration = 0;
        std::uintptr_t entity = 0, next = 0;
        if (!Read(emitter + kEmitterOwner, ownerSlot) || !Read(emitter + kEmitterOwner + 4, ownerGeneration) ||
            !Read(emitter + kEmitterNext, next))
            break;
        if (ownerSlot == slot && ownerGeneration == generation) {
            ++n;
            Read(emitter + kEmitterEntity, entity);
            fn(emitter, entity);
        }
        emitter = next;
    }
    return n;
}

// a scene entity's SetEnabled (vtable +0x30), only if it is cdc::SceneEntity's (0x692580): false when not called
bool SetSceneEntityEnabled(std::uintptr_t entity, bool enabled) {
    __try {
        const auto vtable = *reinterpret_cast<const std::uintptr_t*>(entity);
        if (!vtable || *reinterpret_cast<const std::uintptr_t*>(vtable + kSceneEntitySetEnabledSlot) != g_sceneEntitySetEnabled)
            return false;
        reinterpret_cast<SceneEntitySetEnabledFn>(g_sceneEntitySetEnabled)(entity, enabled);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// its emitters' scene entities turned off (one the game turned on again: off again); -1: the list is busy
int HideEmitters(Hidden& h) {
    if (!g_emitterList) return 0;   // (LC2.exe differs there: effects left drawn)
    if (!EmittersFree()) return -1;
    int off = 0;
    ForEachEmitter(h.instance, [&](std::uintptr_t emitter, std::uintptr_t entity) {
        std::uint8_t enabled = 0;
        if (!entity || !Read(entity + kSceneEntityEnabled, enabled)) return;
        bool known = false;
        for (const auto& e : h.emitters)
            if (e.first == emitter && e.second == entity) known = true;
        if (enabled && SetSceneEntityEnabled(entity, false)) {
            ++off;
            if (!known) h.emitters.emplace_back(emitter, entity);
        } else if (!enabled && known) {
            ++off;
        }
    });
    return off;
}

// the scene entities it turned off turned on again (those still its emitters'); false: the list is busy (next frame)
bool ShowEmitters(const Hidden& h, int& on) {
    on = 0;
    if (h.emitters.empty()) return true;
    if (g_emitterList && !EmittersFree()) return false;
    ForEachEmitter(h.instance, [&](std::uintptr_t emitter, std::uintptr_t entity) {
        for (const auto& e : h.emitters)
            if (e.first == emitter && e.second == entity && entity && SetSceneEntityEnabled(entity, true)) ++on;
    });
    return true;
}

bool Alive(const Hidden& h) {
    std::uint32_t generation = 0;
    return Read(h.instance + 0xDC, generation) && generation == h.generation;
}

// (0.1.30) its lights turned off (the game turned one on again: noted, to put back)
int HideLights(Hidden& h) {
    return ForEachLight(h.instance, [&](std::uintptr_t record, std::uint32_t low, std::uint32_t high) {
        std::uint8_t disabled = 1;
        if (!Read(record + kLightDisabled, disabled)) return;
        Light* known = nullptr;
        for (auto& l : h.lights)
            if (l.keyLow == low && l.keyHigh == high) known = &l;
        if (!known) {
            h.lights.push_back({low, high, disabled == 0});
        } else if (disabled == 0) {
            known->on = true;
        }
        if (disabled == 0) SetLightDisabled(record, true);
    });
}

// hidden (the first time) or kept hidden (the game showed it again: what it wanted is noted)
void Hide(Hidden& h, bool first, int depth) {
    const int lights = HideLights(h);
    const std::size_t emittersBefore = h.emitters.size();
    const int emitters = HideEmitters(h);   // (0.1.31)
    char emitterText[48];
    if (emitters < 0) std::snprintf(emitterText, sizeof(emitterText), "its emitters next frame");
    else std::snprintf(emitterText, sizeof(emitterText), "%d emitters off", emitters);
    if (!first && emittersBefore == 0 && !h.emitters.empty() && g_logLines < kLogLines) {   // (emitters made after it was hidden)
        ++g_logLines;
        char name[64];
        ObjectNameOf(h.instance, name, sizeof(name));
        Log::Writef("Lara's gear: hidden: %s: %s (on %s)", name, emitterText, kMarkers[h.marker].name);
    }
    const std::uintptr_t drawable = DrawableOf(h.instance);
    if (!drawable) {
        if (first && (lights || emitters) && g_logLines < kLogLines) {
            ++g_logLines;
            char name[64];
            ObjectNameOf(h.instance, name, sizeof(name));
            Log::Writef("Lara's gear: hidden: %s%s (on %s: %d lights off, %s, no drawable)", depth ? "  linked to it: " : "", name,
                        kMarkers[h.marker].name, lights, emitterText);
        }
        return;
    }
    if (SetNoDraw(drawable, true)) h.setNoDraw = true;
    int entities = 0;
    ForEachEntity(drawable, [&](std::uintptr_t entity, std::uint32_t low, std::uint32_t high) {
        ++entities;
        std::uint8_t flags = 0;
        Read(entity + 0x120, flags);
        const bool hidden = (flags & kEntityHidden) != 0;
        Entity* known = nullptr;
        for (auto& e : h.entities)
            if (e.keyLow == low && e.keyHigh == high) known = &e;
        if (!known) {
            h.entities.push_back({low, high, !hidden});
            known = &h.entities.back();
        } else if (!hidden) {
            known->shown = true;
        }
        if (!hidden) SetEntityVisible(drawable, low, high, false);
    });
    if (first && g_logLines < kLogLines) {
        ++g_logLines;
        char name[64];
        ObjectNameOf(h.instance, name, sizeof(name));
        std::uint32_t slot = 0;
        Read(h.instance + 0xD8, slot);
        Log::Writef("Lara's gear: hidden: %s%s (slot %u) on %s (%s; NoDraw %s, %d entities, %d lights off, %s)",
                    depth ? "  linked to it: " : "", name, slot, kMarkers[h.marker].name,
                    kMarkers[h.marker].upper ? "upper gear"
                    : (kMarkers[h.marker].torch && !g_lower.load(std::memory_order_relaxed)) ? "the torch" : "lower gear",
                    h.setNoDraw ? "set" : "already set", entities, lights, emitterText);
    }
}

// false: its emitters cannot be touched this frame (the list busy): tried again the next one
bool Show(const Hidden& h) {
    if (!Alive(h)) return true;
    int emitters = 0;
    if (!ShowEmitters(h, emitters)) return false;   // (0.1.31)
    // (0.1.30) its lights as the game last wanted them (found again by their keys: the records may have moved)
    int lights = 0;
    ForEachLight(h.instance, [&](std::uintptr_t record, std::uint32_t low, std::uint32_t high) {
        for (const auto& l : h.lights)
            if (l.keyLow == low && l.keyHigh == high && l.on && SetLightDisabled(record, false)) ++lights;
    });
    if (const std::uintptr_t drawable = DrawableOf(h.instance)) {
        if (h.setNoDraw) SetNoDraw(drawable, false);
        for (const auto& e : h.entities)
            if (e.shown) SetEntityVisible(drawable, e.keyLow, e.keyHigh, true);
    }
    if (g_logLines < kLogLines) {
        ++g_logLines;
        char name[64];
        ObjectNameOf(h.instance, name, sizeof(name));
        Log::Writef("Lara's gear: shown again: %s (off %s%s%s)", name, kMarkers[h.marker].name, lights ? "; its lights on again" : "",
                    emitters ? "; its emitters on again" : "");
    }
    return true;
}

Hidden* Known(std::uintptr_t instance, std::uint32_t generation) {
    for (auto& h : g_hidden)
        if (h.instance == instance && h.generation == generation) return &h;
    return nullptr;
}

// an instance on one of the markers, and what is linked to it (kMaxDepth levels)
void Mark(std::uintptr_t instance, std::uintptr_t hierarchy, int marker, int depth) {
    std::uint32_t generation = 0;
    if (!Read(instance + 0xDC, generation)) return;
    if (Hidden* h = Known(instance, generation)) {
        h->seen = true;
        Hide(*h, false, depth);
    } else {
        g_hidden.push_back({instance, generation, marker, false, {}, true, {}, {}});
        Hide(g_hidden.back(), true, depth);   // (0.1.30: what is linked to it logged too)
    }
    if (depth + 1 < kMaxDepth)
        ForEachChild(hierarchy, [&](std::uintptr_t child, std::uintptr_t childHierarchy) { Mark(child, childHierarchy, marker, depth + 1); });
}

// The game's thread (Features' ticks: after the world's update, and from the paused loop)
void Tick(bool) {
    const bool upper = g_upper.load(std::memory_order_relaxed), lower = g_lower.load(std::memory_order_relaxed),
               torch = g_torch.load(std::memory_order_relaxed);
    for (auto& h : g_hidden) h.seen = false;
    const std::uintptr_t player = (upper || lower || torch) ? Features::LocalPlayerInstance() : 0;
    if (player) {
        if (!g_applied) {
            g_logLines = 0;   // (turned on: its log lines again)
            g_emitterCensus = true;
        }
        g_applied = true;
        const bool fresh = player != g_markersOf;
        FindMarkers(player);
        const std::uintptr_t hierarchy = HierarchyOf(player);
        if (fresh && hierarchy) {   // (the log, once a character: what is linked to her, and how)
            int n = 0;
            ForEachChild(hierarchy, [&](std::uintptr_t child, std::uintptr_t childHierarchy) {
                std::uint8_t type = 0;
                std::int16_t index = -1;
                Read(childHierarchy + kHierLinkType, type);
                Read(childHierarchy + kHierLinkIndex, index);
                char name[64];
                ObjectNameOf(child, name, sizeof(name));
                if (n++ < 24)
                    Log::Writef("Lara's gear:   linked to her: %s, link type %u (%s), index %d", name, type,
                                type == kLinkMarkerId ? "marker ID" : type == kLinkMarkerIndex ? "marker index" : "bone", index);
            });
            Log::Writef("Lara's gear:   %d instances linked to her", n);
        }
        if (hierarchy)
            ForEachChild(hierarchy, [&](std::uintptr_t child, std::uintptr_t childHierarchy) {
                const int marker = MarkerOf(childHierarchy, upper, lower, torch);
                if (marker >= 0) Mark(child, childHierarchy, marker, 0);
            });
        if (g_emitterCensus && EmittersFree()) {   // (0.1.31: the log, once: how many emitters, how many hers)
            g_emitterCensus = false;
            std::uintptr_t emitter = 0;
            std::uint32_t slot = 0, generation = 0;
            Read(player + 0xD8, slot);
            Read(player + 0xDC, generation);
            Read(g_emitterList, emitter);
            int all = 0, hers = 0, ours = 0;
            for (; emitter && all < kMaxEmitters; ++all) {
                std::uint32_t ownerSlot = 0, ownerGeneration = 0;
                if (!Read(emitter + kEmitterOwner, ownerSlot) || !Read(emitter + kEmitterOwner + 4, ownerGeneration)) break;
                if (ownerSlot == slot && ownerGeneration == generation) ++hers;
                for (const auto& h : g_hidden) {
                    std::uint32_t hs = 0;
                    if (Read(h.instance + 0xD8, hs) && hs == ownerSlot && h.generation == ownerGeneration) {
                        ++ours;
                        break;
                    }
                }
                if (!Read(emitter + kEmitterNext, emitter)) break;
            }
            Log::Writef("Lara's gear: particle emitters: %d in the game, %d hers, %d of what is hidden", all, hers, ours);
        }
    }
    // what is no longer on those markers (in her hands, the option off, another character): shown as the game had it
    for (std::size_t i = 0; i < g_hidden.size();) {
        if (g_hidden[i].seen) {
            ++i;
            continue;
        }
        if (!Show(g_hidden[i])) {   // (0.1.31: its emitters the next frame)
            ++i;
            continue;
        }
        g_hidden.erase(g_hidden.begin() + std::ptrdiff_t(i));
    }
    if (!upper && !lower && !torch) {
        g_applied = false;
        g_markersOf = 0;   // (read again when turned on)
    }
    g_hiddenCount = int(g_hidden.size());
}
}  // namespace

void Init() {
    // 0x523BA0: her collisionmarker items (0x5C3200 by the kind's hash 0x393BC34), the item's properties (0x66E7A0), +0x24
    static const std::uint16_t kIdByIndex[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xFF, 0x35, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                               0x8B, 0x88, 0xA0, 0x00, 0x00, 0x00, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x85,
                                               0xC0, 0x74, 0x27, 0x8B, 0x4D, 0x0C, 0x3B, 0x48, 0x04, 0x73, 0x1F, 0x8D, 0x0C, 0x49,
                                               0xC1, 0xE1, 0x05, 0x03, 0x48, 0x08, 0x6A, 0x01, 0xFF, 0x71, 0x58, 0xE8, 0xFFFF,
                                               0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x40, 0x0C, 0x83, 0xC4, 0x08, 0x0F, 0xB7, 0x40, 0x24,
                                               0x5D, 0xC3};
    // 0x5C3200: the record's tracker +4, its object data +0x38, the lists +0x28 / +0x2C, 12 bytes each, the hash first
    static const std::uint16_t kList[] = {0x55, 0x8B, 0xEC, 0x8B, 0x41, 0x04, 0x8B, 0x40, 0x38, 0x85, 0xC0, 0x74, 0x05, 0x8B, 0x50,
                                          0x28, 0xEB, 0x02, 0x33, 0xD2, 0x33, 0xC9, 0x56, 0x85, 0xD2, 0x7E, 0x12, 0x8B, 0x40, 0x2C,
                                          0x8B, 0x75, 0x08, 0x39, 0x30, 0x74, 0x0A, 0x41, 0x83, 0xC0, 0x0C, 0x3B, 0xCA, 0x7C, 0xF4};
    // 0x4D6AB0: a HierarchyComponent by an instance's handle
    static const std::uint16_t kHierarchy[] = {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x0C, 0x8B, 0xC2, 0x83, 0xC8, 0x00, 0x74, 0x4A, 0x8B,
                                               0x45, 0x08, 0x3D, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x40, 0xC1, 0xE0, 0x04, 0x05, 0xFFFF,
                                               0xFFFF, 0xFFFF, 0xFFFF, 0x33, 0xC9, 0x39, 0x50, 0x08, 0x75, 0x31, 0x85, 0xC9, 0x75,
                                               0x2D, 0x0B, 0x08, 0x8B, 0xC1, 0x0B, 0xC2, 0x74, 0x25, 0x81, 0xF9, 0x50, 0x46, 0x00,
                                               0x00, 0x73, 0x1D, 0x8B, 0xC1, 0x69, 0xC0, 0xF0, 0x00, 0x00, 0x00, 0x05};
    // LinkToParent 0x6E1D10: the parent's first child read (0x6E1DA9), the old one made the new child's next (0x6E1DE7),
    // the new child made the parent's first (0x6E1E13), the parent's handle and the link's type / index (0x6E1E42)
    static const std::uint16_t kFirstChild[] = {0x8B, 0x97, 0xA8, 0x00, 0x00, 0x00, 0x8B, 0xC2, 0x0B, 0x87, 0xAC, 0x00, 0x00, 0x00,
                                                0x74, 0x2C, 0x81, 0xFA, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x24, 0x8B, 0xCA, 0x69, 0xC9,
                                                0xE0, 0x00, 0x00, 0x00, 0x81, 0xC1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x39, 0x91, 0xD8,
                                                0x00, 0x00, 0x00, 0x75, 0x0E, 0x8B, 0x87, 0xAC, 0x00, 0x00, 0x00, 0x39, 0x81, 0xDC};
    static const std::uint16_t kSibling[] = {0x85, 0xC9, 0x74, 0x14, 0x8B, 0x41, 0x68, 0x89, 0x86, 0xB0, 0x00, 0x00, 0x00, 0x8B, 0x41,
                                             0x6C, 0x89, 0x86, 0xB4, 0x00, 0x00, 0x00};
    static const std::uint16_t kNewFirst[] = {0x8B, 0x4E, 0x04, 0x85, 0xC9, 0x74, 0x14, 0x8B, 0x41, 0x68, 0x89, 0x87, 0xA8, 0x00, 0x00,
                                              0x00, 0x8B, 0x41, 0x6C, 0x89, 0x87, 0xAC, 0x00, 0x00, 0x00};
    static const std::uint16_t kParentLink[] = {0x8B, 0x4B, 0x08, 0x8B, 0x41, 0x68, 0x89, 0x86, 0xA0, 0x00, 0x00, 0x00, 0x8B, 0x41,
                                                0x6C, 0x89, 0x86, 0xA4, 0x00, 0x00, 0x00, 0x8A, 0x43, 0x0C, 0x88, 0x86, 0xBE, 0x00,
                                                0x00, 0x00, 0x66, 0x8B, 0x43, 0x10, 0x66, 0x89, 0x86, 0xBA, 0x00, 0x00, 0x00};
    // its update: type 1 a marker's ID (0x523330), type 2 an index (0x523530)
    static const std::uint16_t kLinkType[] = {0x8A, 0x8E, 0xBE, 0x00, 0x00, 0x00, 0x80, 0xF9, 0x01, 0x75, 0x18, 0x6A, 0x00, 0x8D,
                                              0x8D, 0x40, 0xFF, 0xFF, 0xFF, 0x98, 0x51, 0x50, 0xFF, 0x73, 0x08, 0xE8};
    // the drawable, its flags' update and its entities (as rings.cpp)
    static const std::uint16_t kDrawable[] = {0x8B, 0x51, 0x6C, 0x8B, 0xC2, 0x83, 0xC8, 0x00, 0x56, 0x8B, 0x71, 0x68, 0x74, 0x49,
                                              0x81, 0xFE, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x41, 0xC1, 0xE6, 0x04, 0x81, 0xC6};
    static const std::uint16_t kInvalidate[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x56, 0x8D, 0x45, 0xF8, 0x50, 0x83, 0xC1, 0x20,
                                                0xE8};
    static const std::uint16_t kNoDrawSet[] = {0x8B, 0xCE, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xF8, 0xF6, 0x47, 0x78, 0x04,
                                               0x75, 0x07, 0x8B, 0xCF, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x80, 0x4F, 0x78, 0x04};
    static const std::uint16_t kSetEntity[] = {0x55, 0x8B, 0xEC, 0x56, 0x57, 0xFF, 0x75, 0x0C, 0x8B, 0xF9, 0xFF, 0x75, 0x08, 0xE8,
                                               0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xF0, 0x85, 0xF6, 0x74, 0x7C, 0x80, 0x7D, 0x10,
                                               0x00, 0x74, 0x3D, 0xF6, 0x86, 0x20, 0x01, 0x00, 0x00, 0x01};
    static const std::uint16_t kFind[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x53, 0x56, 0x57, 0x8D, 0x45, 0xF4, 0x50, 0x83, 0xC1,
                                          0x20, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x55, 0xF4, 0x85, 0xD2, 0x74, 0x39, 0x8B,
                                          0x5D, 0x0C, 0x8B, 0x7D, 0xF8, 0x8B, 0x4D, 0xFC, 0x8B, 0x75, 0x08, 0x8B, 0x42, 0x08, 0x39,
                                          0x70, 0x28, 0x75, 0x05, 0x39, 0x58, 0x2C, 0x74};
    // (0.1.30) their lights: made at birth (0x6E9E27: the lightinstance list, 0x5C80B0), the component's list handed to
    // the light manager (0x5C8133), the component found by an instance (0x6EF858), the manager's record (0x6F9CB0), and
    // the light update's walk (0x7230A0), its disabled byte (0x72310C) and the scene light turned off (0x723237)
    static const std::uint16_t kLightBirth[] = {0xFF, 0x35, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x8B, 0xA0, 0x00, 0x00, 0x00, 0xE8,
                                                0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x85, 0xC0, 0x74, 0x1E, 0x83, 0x78, 0x04, 0x00, 0x76,
                                                0x18, 0xFF, 0x73, 0x6C, 0xB9, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFF, 0x73, 0x68, 0xE8,
                                                0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x53, 0x8B, 0xC8, 0xE8};
    static const std::uint16_t kLightSetup[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0xEC, 0x14, 0x53, 0x56, 0x57, 0x8B, 0xF9,
                                                0x89, 0x47, 0x18};
    static const std::uint16_t kLightHandOver[] = {0x8B, 0x47, 0x14, 0xFF, 0x77, 0x18, 0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                                   0xFF, 0x74, 0x18, 0x04, 0xFF, 0x34, 0x18, 0xFF, 0x74, 0x18, 0x08, 0xE8, 0xFFFF,
                                                   0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0xFC, 0x40, 0x83, 0xC1, 0x60,
                                                   0x83, 0xC3, 0x10, 0x89, 0x45, 0x08, 0x89, 0x4D, 0xFC, 0x3B, 0x47, 0x0C, 0x7C};
    static const std::uint16_t kLightLookup[] = {0x8B, 0x77, 0x6C, 0x8B, 0x57, 0x68, 0x8B, 0xC6, 0x83, 0xC8, 0x00, 0x74, 0x65, 0x81,
                                                 0xFA, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x5D, 0xC1, 0xE2, 0x04, 0x81, 0xC2, 0xFFFF, 0xFFFF,
                                                 0xFFFF, 0xFFFF, 0x33, 0xC0, 0x39, 0x72, 0x08, 0x75, 0x4D, 0x85, 0xC0, 0x75, 0x49, 0x33,
                                                 0xC9, 0x0B, 0x0A, 0x8B, 0xC1, 0x0B, 0xC6, 0x74, 0x3F, 0x81, 0xF9, 0x00, 0x04, 0x00,
                                                 0x00, 0x73, 0x37, 0x8D, 0x04, 0x49, 0xC1, 0xE0, 0x04, 0x05, 0xFFFF, 0xFFFF, 0xFFFF,
                                                 0xFFFF, 0x39, 0x48, 0x28, 0x75, 0x27, 0x39, 0x70, 0x2C, 0x75, 0x22};
    static const std::uint16_t kLightAdd[] = {0x55, 0x8B, 0xEC, 0x56, 0x57, 0xFF, 0x75, 0x10, 0x8B, 0x7D, 0x08, 0xFF, 0x75, 0x0C,
                                              0x57, 0xE8};
    static const std::uint16_t kLightWalk[] = {0x8B, 0x47, 0x10, 0x89, 0x45, 0xCC, 0x8B, 0x70, 0x04, 0x85, 0xF6, 0x0F, 0x84, 0xFFFF,
                                               0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x86, 0x9C, 0x00, 0x00, 0x00};
    static const std::uint16_t kLightSkip[] = {0x80, 0xBE, 0xD4, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x85};
    static const std::uint16_t kLightOff[] = {0x83, 0xBE, 0xF4, 0x00, 0x00, 0x00, 0x05, 0x74, 0x27, 0x84, 0xC0, 0x74, 0x18, 0x80,
                                              0xBE, 0xF4, 0x02, 0x00, 0x00, 0x00, 0x74, 0x0F, 0x8B, 0x4D, 0xF4, 0x8D, 0x55, 0x90,
                                              0x8B, 0x01, 0x52, 0xFF, 0x90, 0x88, 0x00, 0x00, 0x00, 0x8B, 0x4D, 0xF4, 0xFF, 0x75,
                                              0xF0, 0x8B, 0x01, 0xFF, 0x50, 0x30};
    const bool lights = Game::Matches(0x6E9E27, kLightBirth, std::size(kLightBirth)) && Game::Points(0x6E9E29, 0x393BC50) &&
                        CallsTo(0x6E9E33, kItemList) && Game::Points(0x6E9E46, kLightHandles) &&
                        CallsTo(0x6E9E55, kLightComponentSetup) &&
                        Game::Matches(kLightComponentSetup, kLightSetup, std::size(kLightSetup)) &&
                        Game::Matches(0x5C8133, kLightHandOver, std::size(kLightHandOver)) && Game::Points(0x5C813B, 0x4F69D00) &&
                        CallsTo(0x5C814A, kLightManagerAdd) && Game::Matches(kLightManagerAdd, kLightAdd, std::size(kLightAdd)) &&
                        CallsTo(0x6F9CBF, 0x6F9B60) && Game::Matches(0x6EF858, kLightLookup, std::size(kLightLookup)) &&
                        Game::Points(0x6EF872, kLightHandles) && Game::Points(0x6EF89A, kLightComponents) &&
                        Game::Matches(0x7230A0, kLightWalk, std::size(kLightWalk)) &&
                        Game::Matches(0x72310C, kLightSkip, std::size(kLightSkip)) &&
                        Game::Matches(0x723237, kLightOff, std::size(kLightOff));
    // (0.1.31) their particles: KillOrEndOrphans 0x65BDE0 (its busy test, the list, the owner's handle +0x460, the next
    // +0x478), the emitter's scene entity +0x458 (0x650C60), cdc::SceneEntity::SetEnabled (0x692580; vtable +0x30)
    static const std::uint16_t kOrphans[] = {0x55, 0x8B, 0xEC, 0x51, 0x83, 0x3D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x00, 0x53, 0x56,
                                             0x75, 0x0E, 0x83, 0x3D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x00, 0x75, 0x05, 0x8B, 0x5D,
                                             0x0C, 0xEB, 0x08, 0x33, 0xDB, 0x39, 0x5D, 0x0C, 0x0F, 0x94, 0xC3, 0x8B, 0x35, 0xFFFF,
                                             0xFFFF, 0xFFFF, 0xFFFF, 0x85, 0xF6, 0x0F, 0x84};
    static const std::uint16_t kOrphanWalk[] = {0x8B, 0x8E, 0x60, 0x04, 0x00, 0x00, 0x8B, 0x96, 0x64, 0x04, 0x00, 0x00, 0x8B, 0xC1,
                                                0x0B, 0xC2, 0x74, 0x25, 0x81, 0xF9, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x1D, 0x8B, 0xC1,
                                                0x69, 0xC0, 0xE0, 0x00, 0x00, 0x00, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x39, 0x88,
                                                0xD8, 0x00, 0x00, 0x00, 0x75, 0x08, 0x39, 0x90, 0xDC, 0x00, 0x00, 0x00, 0x74, 0x02,
                                                0x33, 0xC0, 0x8B, 0x8E, 0x78, 0x04, 0x00, 0x00};
    static const std::uint16_t kEmitterEntityRelease[] = {0x56, 0x8B, 0xF1, 0x8B, 0x8E, 0x58, 0x04, 0x00, 0x00, 0x85, 0xC9, 0x74,
                                                          0x05, 0x8B, 0x01, 0xFF, 0x50, 0x60, 0x8B, 0x8E, 0x44, 0x04, 0x00, 0x00,
                                                          0xC7, 0x86, 0x58, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const std::uint16_t kSetEnabled[] = {0x55, 0x8B, 0xEC, 0x51, 0x56, 0x8B, 0xF1, 0x8A, 0x4D, 0x08, 0x8A, 0x46, 0x64, 0x88,
                                                0x4E, 0x64, 0x84, 0xC0, 0x75, 0xFFFF, 0x84, 0xC9, 0x0F, 0x84};
    const bool emitters = Game::Matches(kKillOrphans, kOrphans, std::size(kOrphans)) &&
                          Game::Points(0x65BDE6, kEmitterPool) && Game::Points(0x65BDF1, kEmitterBusy) &&
                          Game::Points(0x65BE07, kEmitterList) && Game::Matches(0x65BE20, kOrphanWalk, std::size(kOrphanWalk)) &&
                          Game::Points(0x65BE43, kInstanceArray) &&
                          Game::Matches(kEmitterTeardown, kEmitterEntityRelease, std::size(kEmitterEntityRelease)) &&
                          Game::Matches(kSceneEntitySetEnabled, kSetEnabled, std::size(kSetEnabled)) &&
                          Game::Points(kSceneEntitySlot, kSceneEntitySetEnabled);
    const bool markers = Game::Matches(kMarkerIdByIndex, kIdByIndex, std::size(kIdByIndex)) &&
                         Game::Points(0x523BA8, kCollisionMarkerHash) && CallsTo(0x523BB2, kItemList) &&
                         CallsTo(0x523BD1, 0x66E7A0) && Game::Matches(kItemList, kList, std::size(kList));
    const bool links = Game::Matches(kHierarchyByHandle, kHierarchy, std::size(kHierarchy)) &&
                       Game::Points(0x4D6ACB, kHierarchyTable) && Game::Points(0x4D6AF3, kHierarchies) &&
                       Game::Matches(0x6E1DA9, kFirstChild, std::size(kFirstChild)) && Game::Points(0x6E1DCB, kInstanceArray) &&
                       Game::Matches(0x6E1DE7, kSibling, std::size(kSibling)) && Game::Matches(0x6E1E13, kNewFirst, std::size(kNewFirst)) &&
                       Game::Matches(0x6E1E42, kParentLink, std::size(kParentLink)) &&
                       Game::Matches(0x6E2188, kLinkType, std::size(kLinkType)) && CallsTo(0x6E21A1, kMarkerPlaceById) &&
                       CallsTo(0x6E21BE, kMarkerPlaceByIndex);
    const bool drawing = Game::Matches(kGetDrawable, kDrawable, std::size(kDrawable)) &&
                         Game::Matches(kInvalidateFlags, kInvalidate, std::size(kInvalidate)) &&
                         Game::Matches(kEngineNoDraw, kNoDrawSet, std::size(kNoDrawSet)) && CallsTo(0x5954F2, kGetDrawable) &&
                         CallsTo(0x595501, kInvalidateFlags) && Game::Matches(kSetEntityVisible, kSetEntity, std::size(kSetEntity)) &&
                         CallsTo(0x6E2A7D, kFindEntity) && Game::Matches(kFindEntity, kFind, std::size(kFind));
    if (!markers || !links || !drawing) {
        g_status = !markers ? "LC2.exe differs at her marker list (0x523BA0, 0x5C3200; another build?)"
                   : !links ? "LC2.exe differs at the instances' links (0x4D6AB0, 0x6E1D10; another build?)"
                            : "LC2.exe differs at the instance drawables (0x6E7A70, 0x6EC210, 0x6E2A70; another build?)";
        Log::Write("Lara's gear: unavailable: " + g_status);
        return;
    }
    if (!Features::GameThreadAvailable()) {
        g_status = "the game's thread is not found";
        Log::Write("Lara's gear: unavailable: " + g_status);
        return;
    }
    g_markerIdByIndex = reinterpret_cast<MarkerIdByIndexFn>(Game::At(kMarkerIdByIndex));
    g_hierarchyByHandle = reinterpret_cast<HierarchyByHandleFn>(Game::At(kHierarchyByHandle));
    g_getDrawable = reinterpret_cast<GetDrawableFn>(Game::At(kGetDrawable));
    g_invalidateFlags = reinterpret_cast<InvalidateFlagsFn>(Game::At(kInvalidateFlags));
    g_setEntityVisible = reinterpret_cast<SetEntityVisibleFn>(Game::At(kSetEntityVisible));
    g_instances = Game::At(kInstanceArray);
    if (lights) {
        g_lightHandles = Game::At(kLightHandles);
        g_lightComponents = Game::At(kLightComponents);
    } else {
        Log::Write("Lara's gear: LC2.exe differs at the instances' lights (0x5C80B0, 0x6EF858, 0x722FF0; another build?): "
                   "their lights are left on");
    }
    if (emitters) {
        g_emitterList = Game::At(kEmitterList);
        g_emitterPool = Game::At(kEmitterPool);
        g_emitterBusy = Game::At(kEmitterBusy);
        g_sceneEntitySetEnabled = Game::At(kSceneEntitySetEnabled);
    } else {
        Log::Write("Lara's gear: LC2.exe differs at the particle emitters (0x65BDE0, 0x650C60, 0x692580; another build?): "
                   "their effects are left drawn");
    }
    g_markerHash = reinterpret_cast<const std::uint32_t*>(Game::At(kCollisionMarkerHash));
    g_available = true;
    g_status.clear();
    g_upper = Settings::GetBool(L"Player", L"HideUpperGear", false);
    g_lower = Settings::GetBool(L"Player", L"HideLowerGear", false);
    g_torch = Settings::GetBool(L"Player", L"HideTorch", false);   // (0.1.41)
    Features::AddGameThreadTick(&Tick);
    Log::Writef("Lara's gear: ready (what is linked to her on marker_SMGAway / marker_rifleAway: upper, marker_pistolOneAway / "
                "marker_pistolTwoAway / marker_torch: lower, marker_torch alone: the torch; hidden by the game's own NoDraw and "
                "render hide%s)%s%s%s",
                lights ? (emitters ? ", their lights off by the light manager's disabled byte (+0xD4), their particle emitters' "
                                     "scene entities off by SceneEntity::SetEnabled"
                                   : ", their lights off by the light manager's disabled byte (+0xD4)")
                       : (emitters ? ", their particle emitters' scene entities off by SceneEntity::SetEnabled" : ""),
                g_upper.load() ? "; upper hidden" : "", g_lower.load() ? "; lower hidden" : "",
                g_torch.load() ? "; the torch hidden" : "");
}

bool Available() { return g_available; }

std::string Status() {
    if (!g_available) return g_status;
    const bool upper = g_upper.load(std::memory_order_relaxed), lower = g_lower.load(std::memory_order_relaxed),
               torch = g_torch.load(std::memory_order_relaxed);
    if (!upper && !lower && !torch) return "drawn";
    std::string what = upper && lower ? "upper and lower" : upper ? "upper" : lower ? "lower" : "";
    if (torch && !lower) what += what.empty() ? "the torch" : " and the torch";
    char text[128];
    std::snprintf(text, sizeof(text), "%s hidden (%d instances now)", what.c_str(), g_hiddenCount.load(std::memory_order_relaxed));
    return text;
}

bool UpperHidden() { return g_upper.load(std::memory_order_relaxed); }
void SetUpperHidden(bool hidden) {
    if (!g_available) return;
    g_upper = hidden;
    Settings::SetBool(L"Player", L"HideUpperGear", hidden);
    Log::Write(hidden ? "Lara's gear: hide upper gear" : "Lara's gear: draw upper gear");
}

bool LowerHidden() { return g_lower.load(std::memory_order_relaxed); }
void SetLowerHidden(bool hidden) {
    if (!g_available) return;
    g_lower = hidden;
    Settings::SetBool(L"Player", L"HideLowerGear", hidden);
    Log::Write(hidden ? "Lara's gear: hide lower gear" : "Lara's gear: draw lower gear");
}

// (0.1.41) the torch alone (what hangs on marker_torch): her holstered torch, its fire and light
bool TorchHidden() { return g_torch.load(std::memory_order_relaxed); }
void SetTorchHidden(bool hidden) {
    if (!g_available) return;
    g_torch = hidden;
    Settings::SetBool(L"Player", L"HideTorch", hidden);
    Log::Write(hidden ? "Lara's gear: hide the torch" : "Lara's gear: draw the torch");
}
}  // namespace Gear
