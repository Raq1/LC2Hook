#include "draw.h"

#include "features.h"
#include "game.h"
#include "log.h"
#include "settings.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>

// (0.1.3) What LC2.exe (Steam 1.1.240.4) was found to keep (file addresses):
//   Instances: 0x4688870, 20000 slots of 0xE0; the live ones a list (its head the word at 0x4ACE480, 0xFFFF none; the
//   next one's slot the word at +0xD2), walked so at 0x71AE18. An instance: +0x10 its position, +0x68 / +0x6C its own
//   handle (every component table is indexed by it), +0xA0 its record (+4 its object's zone data: +0x38 the object's
//   data, +8 its zone ID, +0xC its name; +8 its placement: +0x20 the placed instance's own name), +0xA4 the stream unit
//   it was born in (a word), +0xD8 / +0xDC its slot and generation. The name as 0x5C2F00 (the record's name getter)
//   makes it: the placement's own name, else the object's.
//   Markup: the MarkupManager [0x4F59CAC] (made at 0x7583E3, vtable 0xD61D60): +0x230 its dynamic boxes, +0x238 its static
//   ones (lists: the next box at +4), +0x23C the most boxes, +0x240 / +0x244 the static and dynamic counts, +0x248 the box
//   pool (0xA0 a box). A box: +0x1C its instance, +0x30 its data (+0x33 its type when it has no level record), +0x34 its
//   level record (+0x55 its type), +0x38 flags (bit 31: disabled), +0x3C dynamic, +0x48 its segments (points - 1); its
//   points from MarkUpBox::GetSegmentPos (0x705470: thiscall, a 16-aligned vec4 out, the point; world space).
//   Skeletons: the TransformComponent (by the instance's handle in the table 0x12CE6F0: +0 its index (under 18000), +8 the
//   generation; the component 0x131C990 + index * 0xC0, +0xB8 / +0xBC its own index and generation; as 0x6E89E0 finds it):
//   +0x70 its world matrices (0x40 a bone, rows, the position in the last). The skeleton: the object's data +0x40 (as
//   0x5CB680 / 0x5C4170 read it): +4 the animated bone count (a word), +0 -> +4 the bones (0x40 each, +0x38 the parent),
//   +0x14 a byte (1: no global IDs), +0x18 each bone's global ID (4 bytes a bone, as 0x5C2B90 reads them).
// They are read on the game's thread (Features' frame there: after the animation, the markup and the camera system's
// tick), not while paused (the world is not updated then: the last snapshot stays).
namespace Draw {
namespace {
constexpr std::uint32_t kInstanceArray = 0x4688870, kLiveHead = 0x4ACE480, kMarkupManager = 0x4F59CAC,
                        kMarkupVtable = 0xD61D60, kGetSegmentPos = 0x705470, kMarkupTypeName = 0x7FAD70,
                        kTransformTable = 0x12CE6F0, kTransformArray = 0x131C990;
constexpr std::uint32_t kInstanceSlots = 20000, kInstanceStride = 0xE0, kTransformStride = 0xC0, kTransformMax = 18000;
constexpr std::uint32_t kMarkupBoxStride = 0xA0;
constexpr int kMaxMarkupLines = 40000, kMaxBones = 512;
constexpr float kUnitsPerMetre = 100.0f;

using GetSegmentPosFn = float*(__thiscall*)(const void* box, float* out, int point);
using MarkupTypeNameFn = const char*(__cdecl*)(int type);
GetSegmentPosFn g_getSegmentPos = nullptr;

std::uintptr_t g_instances = 0, g_liveHead = 0, g_markupManagerRef = 0, g_markupVtable = 0, g_transformTable = 0,
               g_transformArray = 0;
bool g_available = false, g_markupAvailable = false, g_skeletonsAvailable = false;
std::string g_status = "not checked yet";
char g_markupTypeNames[26][32]{};

std::atomic_bool g_instancesOn{false}, g_markupOn{false};
std::atomic<float> g_instancesDistance{1500.0f}, g_markupDistance{1500.0f};
std::mutex g_optionsLock;
SkeletonOptions g_skeleton;
char g_instancesStatus[96] = "", g_markupStatus[96] = "", g_skeletonsStatus[96] = "";

std::mutex g_snapshotLock;
std::atomic<std::uint64_t> g_version{0};
// (0.1.4) where the distances are measured from: the local player (TOO's camera is some 2400 units above the ground, so
// ROTTRFramework's distances from the camera left everything out), the camera when there is no player
float g_focus[3]{};
bool g_focusIsPlayer = false;
std::vector<InstanceLabel> g_instanceSnapshot, g_instanceBuild;
std::vector<MarkupLine> g_markupSnapshot, g_markupBuild;
std::vector<Character> g_characterSnapshot, g_characterBuild;
std::vector<Bone> g_boneSnapshot, g_boneBuild;

template <typename T> bool Read(std::uintptr_t address, T& out) {
    __try {
        out = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool Finite3(const float* p) { return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]); }

void CopyString(std::uintptr_t text, char* out, std::size_t size) {
    out[0] = 0;
    __try {
        const char* s = reinterpret_cast<const char*>(text);
        std::size_t i = 0;
        for (; i + 1 < size && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

// The instance's name (the record's name getter's way), object (zone) ID
bool InstanceName(std::uintptr_t instance, char* name, std::size_t size, std::uint32_t* objectId) {
    std::uintptr_t record = 0, placement = 0, own = 0, zone = 0, object = 0, objectName = 0;
    name[0] = 0;
    if (!Read(instance + 0xA0, record) || !record) return false;
    if (Read(record + 8, placement) && placement && Read(placement + 0x20, own) && own) CopyString(own, name, size);
    if (Read(record + 4, zone) && zone && Read(zone + 0x38, object) && object) {
        if (objectId) Read(object + 8, *objectId);
        if (!name[0] && Read(object + 0xC, objectName) && objectName) CopyString(objectName, name, size);
    }
    return name[0] != 0;
}

std::uintptr_t TransformOf(std::uintptr_t instance) {
    std::uint32_t slot = 0, generation = 0, index = 0, entryGeneration = 0, ownIndex = 0, ownGeneration = 0;
    if (!Read(instance + 0x68, slot) || !Read(instance + 0x6C, generation) || !generation || slot >= kInstanceSlots) return 0;
    const std::uintptr_t entry = g_transformTable + std::uintptr_t(slot) * 16;
    if (!Read(entry, index) || !Read(entry + 8, entryGeneration) || entryGeneration != generation || index >= kTransformMax) return 0;
    const std::uintptr_t xf = g_transformArray + std::uintptr_t(index) * kTransformStride;
    if (!Read(xf + 0xB8, ownIndex) || !Read(xf + 0xBC, ownGeneration) || ownIndex != index || ownGeneration != generation) return 0;
    return xf;
}

// ---- the snapshot (the game's thread)
template <typename Fn> void ForEachLiveInstance(Fn fn) {
    std::uint16_t slot = 0xFFFF;
    if (!Read(g_liveHead, slot)) return;
    for (std::uint32_t visits = 0; slot != 0xFFFF && slot < kInstanceSlots && visits < kInstanceSlots; ++visits) {
        const std::uintptr_t instance = g_instances + std::uintptr_t(slot) * kInstanceStride;
        std::uint32_t ownSlot = 0, generation = 0;
        if (Read(instance + 0xD8, ownSlot) && Read(instance + 0xDC, generation) && ownSlot == slot && generation) fn(instance, slot);
        if (!Read(instance + 0xD2, slot)) break;
    }
}

float DistanceSq(const float* a, const float* b) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

void SnapshotInstances(const float* camera) {
    g_instanceBuild.clear();
    const float limit = g_instancesDistance.load(std::memory_order_relaxed);
    ForEachLiveInstance([&](std::uintptr_t instance, std::uint16_t slot) {
        InstanceLabel label;
        if (!Read(instance + 0x10, label.position[0]) || !Read(instance + 0x14, label.position[1]) ||
            !Read(instance + 0x18, label.position[2]) || !Finite3(label.position))
            return;
        if (limit > 0.0f && DistanceSq(label.position, camera) > limit * limit) return;
        if (!InstanceName(instance, label.name, sizeof(label.name), &label.objectId)) std::snprintf(label.name, sizeof(label.name), "?");
        label.slot = slot;
        Read(instance + 0xA4, label.streamUnit);
        g_instanceBuild.push_back(label);
    });
    std::snprintf(g_instancesStatus, sizeof(g_instancesStatus), "%d instances within the distance of the player",
                  static_cast<int>(g_instanceBuild.size()));
}

bool SegmentPoint(std::uintptr_t box, int point, float out[3]) {
    alignas(16) float p[4]{};
    __try {
        g_getSegmentPos(reinterpret_cast<const void*>(box), p, point);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    out[0] = p[0], out[1] = p[1], out[2] = p[2];
    return Finite3(out);
}

void SnapshotMarkup(const float* camera) {
    g_markupBuild.clear();
    std::uintptr_t manager = 0, vtable = 0, pool = 0;
    std::uint32_t maxBoxes = 0, statics = 0, dynamics = 0;
    if (!Read(g_markupManagerRef, manager) || !manager || !Read(manager, vtable) || vtable != g_markupVtable ||
        !Read(manager + 0x23C, maxBoxes) || !Read(manager + 0x240, statics) || !Read(manager + 0x244, dynamics) ||
        !Read(manager + 0x248, pool) || !pool || maxBoxes == 0 || maxBoxes > 100000) {
        std::snprintf(g_markupStatus, sizeof(g_markupStatus), "No markup manager in the game now");
        return;
    }
    const float limit = g_markupDistance.load(std::memory_order_relaxed);
    const std::uintptr_t poolEnd = pool + std::uintptr_t(maxBoxes) * kMarkupBoxStride;
    int boxes = 0;
    for (const std::size_t list : {std::size_t(0x230), std::size_t(0x238)}) {
        std::uintptr_t box = 0;
        if (!Read(manager + list, box)) continue;
        for (std::uint32_t visits = 0; box && visits < statics + dynamics + 8; ++visits) {
            if (box < pool || box >= poolEnd || (box - pool) % kMarkupBoxStride) break;
            std::uintptr_t data = 0, record = 0, next = 0;
            std::uint32_t flags = 0;
            std::int32_t segments = 0;
            std::uint8_t dynamic = 0;
            std::int8_t type = 0;
            Read(box + 4, next);
            if (Read(box + 0x30, data) && Read(box + 0x34, record) && Read(box + 0x38, flags) && Read(box + 0x3C, dynamic) &&
                Read(box + 0x48, segments) && segments > 0 && segments < 512 &&
                (record ? Read(record + 0x55, type) : (data && Read(data + 0x33, type)))) {
                float first[3]{};
                if (SegmentPoint(box, 0, first) && (limit <= 0.0f || DistanceSq(first, camera) <= limit * limit)) {
                    MarkupLine line;
                    line.type = static_cast<std::uint8_t>(type < 0 || type > 25 ? 0 : type);
                    line.flags = static_cast<std::uint8_t>(((flags & 0x80000000u) ? kMarkupDisabled : 0) | (dynamic ? kMarkupDynamic : 0));
                    line.box = static_cast<std::uint16_t>((box - pool) / kMarkupBoxStride);
                    std::memcpy(line.a, first, sizeof(first));
                    for (int i = 1; i <= segments && static_cast<int>(g_markupBuild.size()) < kMaxMarkupLines; ++i) {
                        if (!SegmentPoint(box, i, line.b)) break;
                        g_markupBuild.push_back(line);
                        std::memcpy(line.a, line.b, sizeof(line.a));
                    }
                    ++boxes;
                }
            }
            box = next;
        }
    }
    std::snprintf(g_markupStatus, sizeof(g_markupStatus), "%d boxes within the distance (%u static, %u dynamic in the level)", boxes,
                  statics, dynamics);
}

bool AddCharacter(std::uintptr_t instance, bool player, const float* camera, const SkeletonOptions& o) {
    const std::uintptr_t xf = TransformOf(instance);
    std::uintptr_t matricesAt = 0, record = 0, zone = 0, object = 0, header = 0, list = 0, bonesAt = 0, globalsAt = 0;
    std::uint16_t count = 0;
    std::uint8_t noGlobals = 1;
    if (!xf || !Read(xf + 0x70, matricesAt) || !matricesAt || !Read(instance + 0xA0, record) || !record || !Read(record + 4, zone) ||
        !zone || !Read(zone + 0x38, object) || !object || !Read(object + 0x40, header) || !header || !Read(header + 4, count) ||
        count < 8 || !Read(header, list) || !list || !Read(list + 4, bonesAt) || !bonesAt)
        return false;
    if (Read(header + 0x14, noGlobals) && noGlobals != 1) Read(header + 0x18, globalsAt);
    const int bones = std::min<int>(count, kMaxBones);
    Character c;
    c.player = player;
    c.first = static_cast<int>(g_boneBuild.size());
    bool ok = true;
    __try {
        const float* matrices = reinterpret_cast<const float*>(matricesAt);
        const float* root = matrices + 12;
        if (!Finite3(root)) return false;
        c.distance = std::sqrt(DistanceSq(root, camera));
        if (o.distance > 0.0f && c.distance > o.distance * kUnitsPerMetre) return false;
        float top = -1e30f;
        for (int i = 0; i < bones; ++i) {
            const float* m = matrices + std::size_t(i) * 16;
            Bone bone{};
            bone.pos[0] = m[12], bone.pos[1] = m[13], bone.pos[2] = m[14];
            int parent = *reinterpret_cast<const int*>(bonesAt + std::size_t(i) * 0x40 + 0x38);
            if (parent < 0 || parent >= i) parent = -1;
            const float ox = bone.pos[0] - root[0], oy = bone.pos[1] - root[1], oz = bone.pos[2] - root[2];
            if (!Finite3(bone.pos) || ox * ox + oy * oy + oz * oz > 2000.0f * 2000.0f) {   // (not built this frame)
                bone.pos[0] = root[0], bone.pos[1] = root[1], bone.pos[2] = root[2];
                parent = -2;
            }
            for (int r = 0; r < 3; ++r) {
                const float* row = m + r * 4;
                const float len = std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
                for (int k = 0; k < 3; ++k) bone.axis[r][k] = (len > 1e-6f && std::isfinite(len)) ? row[k] / len : 0.0f;
            }
            bone.parent = parent;
            bone.depth = parent >= 0 ? g_boneBuild[static_cast<std::size_t>(c.first + parent)].depth + 1 : 0;
            bone.global = globalsAt ? *reinterpret_cast<const std::uint16_t*>(globalsAt + std::size_t(i) * 4) : 0xFFFF;
            if (parent != -2 && bone.pos[2] > top) {
                top = bone.pos[2];
                c.head[0] = bone.pos[0], c.head[1] = bone.pos[1], c.head[2] = bone.pos[2];
            }
            g_boneBuild.push_back(bone);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (!ok) {
        g_boneBuild.resize(static_cast<std::size_t>(c.first));
        return false;
    }
    c.count = static_cast<int>(g_boneBuild.size()) - c.first;
    if (!InstanceName(instance, c.name, sizeof(c.name), nullptr)) std::snprintf(c.name, sizeof(c.name), player ? "Lara" : "character");
    g_characterBuild.push_back(c);
    return true;
}

// a character: an instance with health (the HealthComponent table, as Infinite Health finds it) and a skeleton
void SnapshotSkeletons(const float* camera) {
    g_characterBuild.clear();
    g_boneBuild.clear();
    SkeletonOptions o;
    {
        std::lock_guard<std::mutex> guard(g_optionsLock);
        o = g_skeleton;
    }
    const std::uintptr_t player = Features::LocalPlayerInstance();
    int added = 0;
    ForEachLiveInstance([&](std::uintptr_t instance, std::uint16_t) {
        const bool isPlayer = instance == player;
        if (isPlayer ? !o.player : !o.npcs) return;
        if (!isPlayer && !Features::InstanceHasHealth(instance)) return;
        if (AddCharacter(instance, isPlayer, camera, o)) ++added;
    });
    std::snprintf(g_skeletonsStatus, sizeof(g_skeletonsStatus), "%d characters drawn", added);
}

void GameThreadTick(bool paused) {
    if (paused) return;
    const bool instances = g_instancesOn.load(std::memory_order_relaxed);
    const bool markup = g_markupAvailable && g_markupOn.load(std::memory_order_relaxed);
    bool skeletons = false;
    {
        std::lock_guard<std::mutex> guard(g_optionsLock);
        skeletons = g_skeletonsAvailable && g_skeleton.enabled;
    }
    if (!instances && !markup && !skeletons) return;
    Features::DrawCamera camera;
    if (!Features::GetDrawCamera(camera)) return;
    float focus[3]{camera.position[0], camera.position[1], camera.position[2]};
    bool focusIsPlayer = false;
    if (const std::uintptr_t player = Features::LocalPlayerInstance()) {
        float p[3]{};
        if (Read(player + 0x10, p[0]) && Read(player + 0x14, p[1]) && Read(player + 0x18, p[2]) && Finite3(p)) {
            std::memcpy(focus, p, sizeof(focus));
            focusIsPlayer = true;
        }
    }
    if (instances) SnapshotInstances(focus);
    if (markup) SnapshotMarkup(focus);
    if (skeletons) SnapshotSkeletons(focus);
    std::lock_guard<std::mutex> guard(g_snapshotLock);
    std::memcpy(g_focus, focus, sizeof(g_focus));
    g_focusIsPlayer = focusIsPlayer;
    if (instances) g_instanceSnapshot.swap(g_instanceBuild);
    if (markup) g_markupSnapshot.swap(g_markupBuild);
    if (skeletons) {
        g_characterSnapshot.swap(g_characterBuild);
        g_boneSnapshot.swap(g_boneBuild);
    }
    g_version.fetch_add(1, std::memory_order_release);
}

void LoadOptions() {
    g_instancesDistance = std::clamp(Settings::GetFloat(L"Draw", L"InstancesDistance", 1500.0f), 0.0f, 10000.0f);
    g_markupDistance = std::clamp(Settings::GetFloat(L"Draw", L"MarkupDistance", 1500.0f), 0.0f, 10000.0f);
    SkeletonOptions o;
    o.colorMode = std::clamp(Settings::GetInt(L"Draw", L"SkeletonColorMode", 0), 0, 2);
    static const wchar_t* const kColor[4] = {L"SkeletonColorR", L"SkeletonColorG", L"SkeletonColorB", L"SkeletonColorA"};
    for (int i = 0; i < 4; ++i) o.color[i] = std::clamp(Settings::GetFloat(L"Draw", kColor[i], o.color[i]), 0.0f, 1.0f);
    o.thickness = std::clamp(Settings::GetFloat(L"Draw", L"SkeletonThickness", o.thickness), 0.5f, 8.0f);
    o.joints = Settings::GetBool(L"Draw", L"SkeletonJoints", o.joints);
    o.jointSize = std::clamp(Settings::GetFloat(L"Draw", L"SkeletonJointSize", o.jointSize), 1.0f, 10.0f);
    o.labels = std::clamp(Settings::GetInt(L"Draw", L"SkeletonLabels", 0), 0, 3);
    o.labelDistance = std::clamp(Settings::GetFloat(L"Draw", L"SkeletonLabelDistance", o.labelDistance), 0.5f, 100.0f);
    o.axes = Settings::GetBool(L"Draw", L"SkeletonAxes", o.axes);
    o.axisLength = std::clamp(Settings::GetFloat(L"Draw", L"SkeletonAxisLength", o.axisLength), 1.0f, 50.0f);
    o.names = Settings::GetBool(L"Draw", L"SkeletonNames", o.names);
    o.player = Settings::GetBool(L"Draw", L"SkeletonPlayer", o.player);
    o.npcs = Settings::GetBool(L"Draw", L"SkeletonNpcs", o.npcs);
    o.fade = Settings::GetBool(L"Draw", L"SkeletonFade", o.fade);
    o.distance = std::clamp(Settings::GetFloat(L"Draw", L"SkeletonDistance", o.distance), 0.0f, 1000.0f);
    o.enabled = Settings::GetBool(L"Draw", L"Skeleton", false);
    g_skeleton = o;
}

const char* TypeName(MarkupTypeNameFn fn, int type) {
    __try {
        return fn(type);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void SaveSkeletonOptions(const SkeletonOptions& o) {
    Settings::SetBool(L"Draw", L"Skeleton", o.enabled);
    Settings::SetInt(L"Draw", L"SkeletonColorMode", o.colorMode);
    static const wchar_t* const kColor[4] = {L"SkeletonColorR", L"SkeletonColorG", L"SkeletonColorB", L"SkeletonColorA"};
    for (int i = 0; i < 4; ++i) Settings::SetFloat(L"Draw", kColor[i], o.color[i]);
    Settings::SetFloat(L"Draw", L"SkeletonThickness", o.thickness);
    Settings::SetBool(L"Draw", L"SkeletonJoints", o.joints);
    Settings::SetFloat(L"Draw", L"SkeletonJointSize", o.jointSize);
    Settings::SetInt(L"Draw", L"SkeletonLabels", o.labels);
    Settings::SetFloat(L"Draw", L"SkeletonLabelDistance", o.labelDistance);
    Settings::SetBool(L"Draw", L"SkeletonAxes", o.axes);
    Settings::SetFloat(L"Draw", L"SkeletonAxisLength", o.axisLength);
    Settings::SetBool(L"Draw", L"SkeletonNames", o.names);
    Settings::SetBool(L"Draw", L"SkeletonPlayer", o.player);
    Settings::SetBool(L"Draw", L"SkeletonNpcs", o.npcs);
    Settings::SetBool(L"Draw", L"SkeletonFade", o.fade);
    Settings::SetFloat(L"Draw", L"SkeletonDistance", o.distance);
}
}  // namespace

void Init() {
    // the live list as 0x71AE18 walks it
    static const std::uint16_t kWalk[] = {0x66, 0xA1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x66, 0x3B, 0xC2, 0x74, 0x66, 0x0F, 0xB7, 0xF0,
                                          0x69, 0xF6, 0xE0, 0x00, 0x00, 0x00, 0x81, 0xC6};
    // the TransformComponent's lookup (0x6E89E0)
    static const std::uint16_t kTransform[] = {0x8B, 0x51, 0x6C, 0x8B, 0xC2, 0x83, 0xC8, 0x00, 0x56, 0x8B, 0x71, 0x68, 0x74, 0x49,
                                               0x81, 0xFE, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x41, 0xC1, 0xE6, 0x04, 0x81, 0xC6};
    static const std::uint16_t kTransformIndex[] = {0x81, 0xF9, 0x50, 0x46, 0x00, 0x00, 0x73, 0x1B, 0x8D, 0x04, 0x49, 0xC1, 0xE0,
                                                    0x06, 0x05};
    // the skeleton's count and bones (0x5CB680, 0x5C4170) and global IDs (0x5C2B90)
    static const std::uint16_t kCount[] = {0x8B, 0x41, 0x04, 0x8B, 0x40, 0x38, 0x8B, 0x40, 0x40, 0x85, 0xC0, 0x75, 0x06, 0xB8, 0x01,
                                           0x00, 0x00, 0x00, 0xC3, 0x66, 0x8B, 0x40, 0x04, 0xC3};
    static const std::uint16_t kBones[] = {0x8B, 0x41, 0x04, 0x8B, 0x40, 0x38, 0x8B, 0x40, 0x40, 0x85, 0xC0, 0x75, 0x06, 0xB8, 0xFFFF,
                                           0xFFFF, 0xFFFF, 0xFFFF, 0xC3, 0x8B, 0x00, 0x8B, 0x40, 0x04, 0xC3};
    static const std::uint16_t kGlobals[] = {0x55, 0x8B, 0xEC, 0x8B, 0x41, 0x04, 0x8B, 0x40, 0x38, 0x8B, 0x40, 0x40, 0x80, 0x78, 0x14,
                                             0x01, 0x75, 0x06, 0x33, 0xC0, 0x5D, 0xC2, 0x04, 0x00, 0x0F, 0xB7, 0x4D, 0x08, 0x8B, 0x40,
                                             0x18, 0x66, 0x8B, 0x04, 0x88};
    // the record's name getter (0x5C2F00)
    static const std::uint16_t kName[] = {0x55, 0x8B, 0xEC, 0x51, 0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x08, 0x85, 0xC0, 0x74, 0x1E, 0x8B,
                                          0x40, 0x20};
    static const std::uint16_t kNameObject[] = {0x8B, 0x46, 0x04, 0x8B, 0x40, 0x38, 0x8B, 0x40, 0x0C};   // 0x5C2F2C
    // the markup manager (0x7583E3), its vtable (0x72A078), its dynamic list (0x722B14), the box's points (0x705470) and
    // its segment check (0x705494: cmp edi, [esi+0x48]), the types' names (0x7FAD70)
    static const std::uint16_t kMarkupMade[] = {0x85, 0xC0, 0x74, 0x09, 0x8B, 0xC8, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xEB, 0x02,
                                                0x33, 0xC0, 0xA3, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xA3};
    static const std::uint16_t kMarkupVtableSet[] = {0xC7, 0x06};
    static const std::uint16_t kMarkupWalk[] = {0x56, 0x57, 0x8B, 0xF9, 0x8B, 0xB7, 0x30, 0x02, 0x00, 0x00, 0x85, 0xF6, 0x74, 0x4D};
    static const std::uint16_t kMarkupNext[] = {0x8B, 0x76, 0x04, 0x85, 0xF6};   // 0x722B64
    static const std::uint16_t kSegment[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B,
                                             0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x83, 0xEC, 0x78};
    static const std::uint16_t kSegmentCheck[] = {0x3B, 0x7E, 0x48};
    static const std::uint16_t kTypeName[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0xF8, 0x19, 0x0F, 0x87};
    LoadOptions();
    const bool instances = Game::Matches(0x71AE18, kWalk, std::size(kWalk)) && Game::Points(0x71AE1A, kLiveHead) &&
                           Game::Points(0x71AE2E, kInstanceArray) && Game::Matches(0x5C2F00, kName, std::size(kName)) &&
                           Game::Matches(0x5C2F2C, kNameObject, std::size(kNameObject));
    if (!instances) {
        g_status = "LC2.exe differs at the instance list (0x71AE18, 0x5C2F00; another build?)";
        Log::Write("Draw: unavailable: " + g_status);
        return;
    }
    if (!Features::GameThreadAvailable()) {
        g_status = "the game's thread is not reached";
        Log::Write("Draw: unavailable: " + g_status);
        return;
    }
    g_instances = Game::At(kInstanceArray);
    g_liveHead = Game::At(kLiveHead);
    g_available = true;
    g_status.clear();
    g_skeletonsAvailable = Game::Matches(0x6E89E0, kTransform, std::size(kTransform)) && Game::Points(0x6E89FB, kTransformTable) &&
                           Game::Matches(0x6E8A14, kTransformIndex, std::size(kTransformIndex)) &&
                           Game::Points(0x6E8A23, kTransformArray) && Game::Matches(0x5CB680, kCount, std::size(kCount)) &&
                           Game::Matches(0x5C4170, kBones, std::size(kBones)) && Game::Matches(0x5C2B90, kGlobals, std::size(kGlobals)) &&
                           Features::InstanceHasHealthAvailable();
    if (g_skeletonsAvailable) {
        g_transformTable = Game::At(kTransformTable);
        g_transformArray = Game::At(kTransformArray);
    } else {
        std::snprintf(g_skeletonsStatus, sizeof(g_skeletonsStatus), "LC2.exe differs at the TransformComponent / skeleton reads");
    }
    g_markupAvailable = Game::Matches(0x7583E3, kMarkupMade, std::size(kMarkupMade)) && Game::Points(0x7583F8, kMarkupManager) &&
                        Game::Matches(0x72A078, kMarkupVtableSet, std::size(kMarkupVtableSet)) && Game::Points(0x72A07A, kMarkupVtable) &&
                        Game::Matches(0x722B10, kMarkupWalk, std::size(kMarkupWalk)) &&
                        Game::Matches(0x722B64, kMarkupNext, std::size(kMarkupNext)) &&
                        Game::Matches(kGetSegmentPos, kSegment, std::size(kSegment)) &&
                        Game::Matches(0x705494, kSegmentCheck, std::size(kSegmentCheck)) &&
                        Game::Matches(kMarkupTypeName, kTypeName, std::size(kTypeName));
    if (g_markupAvailable) {
        g_markupManagerRef = Game::At(kMarkupManager);
        g_markupVtable = Game::At(kMarkupVtable);
        g_getSegmentPos = reinterpret_cast<GetSegmentPosFn>(Game::At(kGetSegmentPos));
        const auto typeName = reinterpret_cast<MarkupTypeNameFn>(Game::At(kMarkupTypeName));
        for (int type = 0; type < 26; ++type) {
            const char* name = TypeName(typeName, type);
            CopyString(reinterpret_cast<std::uintptr_t>(name ? name : "Unknown"), g_markupTypeNames[type], sizeof(g_markupTypeNames[type]));
        }
    } else {
        std::snprintf(g_markupStatus, sizeof(g_markupStatus), "LC2.exe differs at the markup manager (0x7583E3, 0x705470)");
    }
    Features::AddGameThreadTick(&GameThreadTick);
    Log::Writef("Draw: ready (instances; markup %s; skeletons %s)%s", g_markupAvailable ? "found" : "NOT found",
                g_skeletonsAvailable ? "found" : "NOT found", g_skeleton.enabled ? "; skeletons on" : "");
}

bool Available() { return g_available; }

// (0.1.9) Rings' walk (the game's thread)
std::uintptr_t ObjectOf(std::uintptr_t instance) {
    std::uintptr_t record = 0, zone = 0, object = 0;
    if (!Read(instance + 0xA0, record) || !record || !Read(record + 4, zone) || !zone || !Read(zone + 0x38, object)) return 0;
    return object;
}
void VisitLiveInstances(void (*fn)(std::uintptr_t instance, std::uint32_t objectId, void* context), void* context) {
    if (!g_available) return;
    ForEachLiveInstance([&](std::uintptr_t instance, std::uint16_t) {
        std::uint32_t id = 0;
        if (const std::uintptr_t object = ObjectOf(instance)) Read(object + 8, id);
        fn(instance, id, context);
    });
}
bool BonePosition(std::uintptr_t instance, int bone, float out[3]) {
    if (!g_skeletonsAvailable || bone < 0 || bone >= kMaxBones) return false;
    const std::uintptr_t xf = TransformOf(instance);
    std::uintptr_t matrices = 0;
    if (!xf || !Read(xf + 0x70, matrices) || !matrices) return false;
    const std::uintptr_t at = matrices + std::uintptr_t(bone) * 0x40 + 0x30;   // (row 3: the position)
    float p[3]{};
    if (!Read(at, p[0]) || !Read(at + 4, p[1]) || !Read(at + 8, p[2]) || !Finite3(p)) return false;
    out[0] = p[0], out[1] = p[1], out[2] = p[2];
    return true;
}
bool BoneMatrix(std::uintptr_t instance, int bone, float out[16], std::uint32_t pointerAt) {
    if (!g_skeletonsAvailable || bone < 0 || bone >= kMaxBones) return false;
    const std::uintptr_t xf = TransformOf(instance);
    std::uintptr_t matrices = 0;
    if (!xf || !Read(xf + pointerAt, matrices) || !matrices) return false;
    for (int i = 0; i < 16; ++i)
        if (!Read(matrices + std::uintptr_t(bone) * 0x40 + std::uintptr_t(i) * 4, out[i])) return false;
    return std::isfinite(out[12]) && std::isfinite(out[13]) && std::isfinite(out[14]);
}
bool TransformWords(std::uintptr_t instance, std::uint32_t out[], int count) {
    const std::uintptr_t xf = TransformOf(instance);
    if (!xf) return false;
    for (int i = 0; i < count && i < 16; ++i)
        if (!Read(xf + 0x70 + std::uintptr_t(i) * 4, out[i])) return false;
    return true;
}
std::uint32_t ObjectIdOf(std::uintptr_t instance) {
    std::uint32_t id = 0;
    if (const std::uintptr_t object = ObjectOf(instance)) Read(object + 8, id);
    return id;
}
bool ObjectNameOf(std::uintptr_t instance, char* out, std::size_t size) {
    std::uintptr_t name = 0;
    out[0] = 0;
    const std::uintptr_t object = ObjectOf(instance);
    if (!object || !Read(object + 0xC, name) || !name) return false;
    CopyString(name, out, size);
    return out[0] != 0;
}
const char* Status() { return g_status.c_str(); }

bool Instances() { return g_instancesOn.load(std::memory_order_relaxed); }
void SetInstances(bool value) { g_instancesOn = value && g_available; }
float InstancesDistance() { return g_instancesDistance.load(std::memory_order_relaxed); }
void SetInstancesDistance(float value) {
    g_instancesDistance = std::clamp(value, 0.0f, 10000.0f);
    Settings::SetFloat(L"Draw", L"InstancesDistance", g_instancesDistance.load());
}
const char* InstancesStatus() { return g_instancesStatus; }

const char* MarkupTypeName(int type) { return type >= 0 && type < 26 && g_markupTypeNames[type][0] ? g_markupTypeNames[type] : "Unknown"; }
bool MarkupAvailable() { return g_markupAvailable; }
bool Markup() { return g_markupOn.load(std::memory_order_relaxed); }
void SetMarkup(bool value) { g_markupOn = value && g_markupAvailable; }
float MarkupDistance() { return g_markupDistance.load(std::memory_order_relaxed); }
void SetMarkupDistance(float value) {
    g_markupDistance = std::clamp(value, 0.0f, 10000.0f);
    Settings::SetFloat(L"Draw", L"MarkupDistance", g_markupDistance.load());
}
const char* MarkupStatus() { return g_markupStatus; }

SkeletonOptions GetSkeletonOptions() {
    std::lock_guard<std::mutex> guard(g_optionsLock);
    return g_skeleton;
}
void SetSkeletonOptions(const SkeletonOptions& options, bool save) {
    SkeletonOptions o = options;
    o.colorMode = std::clamp(o.colorMode, 0, 2);
    o.labels = std::clamp(o.labels, 0, 3);
    o.thickness = std::clamp(o.thickness, 0.5f, 8.0f);
    o.jointSize = std::clamp(o.jointSize, 1.0f, 10.0f);
    o.labelDistance = std::clamp(o.labelDistance, 0.5f, 100.0f);
    o.axisLength = std::clamp(o.axisLength, 1.0f, 50.0f);
    o.distance = std::clamp(o.distance, 0.0f, 1000.0f);
    if (!g_skeletonsAvailable) o.enabled = false;
    {
        std::lock_guard<std::mutex> guard(g_optionsLock);
        g_skeleton = o;
    }
    if (save) SaveSkeletonOptions(o);
}
bool SkeletonsAvailable() { return g_skeletonsAvailable; }
const char* SkeletonsStatus() { return g_skeletonsStatus; }

std::uint64_t Version() { return g_version.load(std::memory_order_acquire); }
bool Focus(float out[3]) {
    std::lock_guard<std::mutex> guard(g_snapshotLock);
    std::memcpy(out, g_focus, sizeof(g_focus));
    return g_focusIsPlayer;
}
void CopyInstances(std::vector<InstanceLabel>& out) {
    std::lock_guard<std::mutex> guard(g_snapshotLock);
    out = g_instanceSnapshot;
}
void CopyMarkup(std::vector<MarkupLine>& out) {
    std::lock_guard<std::mutex> guard(g_snapshotLock);
    out = g_markupSnapshot;
}
void CopySkeletons(std::vector<Character>& characters, std::vector<Bone>& bones) {
    std::lock_guard<std::mutex> guard(g_snapshotLock);
    characters = g_characterSnapshot;
    bones = g_boneSnapshot;
}
}  // namespace Draw
