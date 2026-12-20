// (0.1.38) LAU Ragdoll for Temple of Osiris (see ragdoll.h): ROTTRFramework's ragdoll_tweaks.cpp (1.1.26, with 1.1.25's
// coming to rest; not 1.1.47's water) ported to LC2.exe; (0.1.40) its LauEnemies too.
#include "ragdoll.h"

#include "draw.h"
#include "features.h"
#include "game.h"
#include "log.h"
#include "settings.h"

#include <windows.h>

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>

// What LC2.exe (Steam 1.1.240.4) was found to keep (file addresses; Tomb Raider 2013's PDB build names the same code,
// its types read with the DIA SDK; Temple of Osiris adds a field here and there):
//   cdc::Ragdoll::ActivateRagdoll(Instance*, const dtp::RagdollTune*, bool) 0x55F130 (cdecl): the instance's
//   RagdollComponent (0x55FC00), its Ragdoll (+0x1C0); a RagdollParams filled from the tune (0x55F266..: +0x00 linear /
//   +0x04 angular sleep threshold = tune +0x1C / +0x18, +0x0C autoSleep = +0x14, +0x14 inertia scale = +0x44, +0x18
//   restitution = +0x20, +0x1C / +0x20 linear / angular damping = +0x28 / +0x24, +0x24 contact rank = +0x0C, +0x28
//   gravity scale = +0x08, +0x2C passes = +0x40, +0x30 category 4); Ragdoll::Init 0x56FFE0 copies it to the Ragdoll's
//   +0x1C84 and clears the bone count +0x1CBC; the tune kept at +0x1CC0; then AddRagdollBone 0x560140 for each bone.
//   dtp::RagdollTune (0x60, TR2013's 0x5C with gravity at +0x08): +0x00 name, +0x04 total mass, +0x08 gravity scale,
//   +0x0C contact rank, +0x10 radius scale, +0x14 autoSleep (a bool), +0x18 / +0x1C angular / linear sleep thresholds,
//   +0x20 restitution, +0x24 / +0x28 angular / linear damping, +0x2C / +0x30 linear / angular joint softness, +0x34
//   relaxation, +0x38 / +0x3C the joint friction / mu multipliers, +0x40 passes, +0x44 inertia scale, +0x58 the bones,
//   +0x5C their count. A bone tune is 0xDC bytes (0x560185): +0x00 name, +0x28 radius, +0x2C parent, +0x30 mass (a
//   percentage of the total, x 0.01 at 0x56D8CA), +0x38 mu, +0x3C joint type, +0x64..+0x70 limits, +0x74 cone, +0x78
//   joint friction (GetRagdollBoneInfoFromTuneData 0x56D730).
//   Ragdoll::AddBone 0x55F420 (thiscall, one RagdollBone): at most 0x18 bones of 0x130 bytes from the Ragdoll's start;
//   the bone's inertia (a capsule's) x the Ragdoll's inertia scale (+0x1C98) x its mass / the capsule's (0x55F528):
//   0 makes it 0, and PhysicsBody::SetMassProperties 0x5EB990 then logs "bad mass properties" and gives the body 666 kg
//   and inertia 66666 (0x5EBA37) - every bone of every tune with inertia scale 0, which Temple of Osiris's are (Lara's,
//   the heroes', most enemies'). The body's sleep thresholds +0x100 / +0x104, delay +0x108, autoSleep +0x10C from the
//   Ragdoll's +0x1C84.. (0x55F5B7); the bone's body +0x11C, its Ragdoll +0x118 (0x55F76E, 0x55F7A6); returns the bone's
//   index. A RagdollBone: +0x00 / +0x10 its capsule's ends (bind pose), +0x70 radius, +0x7C parent, +0x80 mass, +0xB0
//   its geometry's client data (whose +8 is the bone: 0x56027C).
//   A body: +0x80 its centre, +0x90 its rotation from the bind pose (x y z w; the quaternion 0x57FF30 turns into a matrix
//   at 0x5EDEE3), +0x13C its first geometry (the next at the geometry's +0x44, its body +0x40: 0x5D89A7), a geometry's
//   client data +0x48 (0x5EB3B0).
//   The sleep test (TimeStepIsland's, 0x5EFAE1): a body with autoSleep counts as still below its thresholds; an island
//   sleeps when all its bodies are: Temple of Osiris's ragdoll tunes have autoSleep off (never at rest).
//   The ragdolls' own pair test (the near callback TR9MultibodyClient::InstallCallbacks gives the categories (4, 4),
//   0x7402B4: TR2013's RagdollVsRagdollNearCallback) 0x750B30 (cdecl: context, geometry a, geometry b): no for two bones
//   of one Ragdoll with the same parent (the two thighs, the arms and the head), yes otherwise.
//   But it is never asked about a ragdoll's own bones: AddBone gives every bone's primitive its instance's collision
//   filter (0x55F72D: the instance's collision component +0x74 .. +0x7C into the primitive's +0x60: +0 the categories it
//   collides with, +2 those it never does, +4 its own, +8 its group), and (0.1.42) the multibody step's broadphase pairs
//   (0x528950, TR2013's CollideGeometries; from the step 0x5EE6A2 / 0x5EE861) drop two primitives of one nonzero group
//   at once (0x528C04 .. 0x528C0E, its own test), before the masks (0x528C10), the joint test (0x528C30:
//   DoesJointTrumpCollision 0x531DE0, bodies joined by a joint that does not collide) and the categories' near callback
//   (0x528C43: the system's table +0x24 / +0x28 by the two geometries' categories +0x54) that the pair test is: a
//   ragdoll's parts never touch each other in Temple of Osiris. (TR2013's CollideGeometries lets a pair of one positive
//   group through, past the masks; Rise did the same as TOO in its pair test.) In that test the broadphase pair's
//   primitives are edx / ecx (their geometries +0x74: [ebp-0x10] and esi), the second geometry's body in eax.
//   (0.1.39 hooked the collision filter 0x52F4B0, which says the same for a shared group, for its call from 0x528FC0:
//   that is the multibody's queries' pair test (0x5E7860), not the step's; the user's logs never showed it asked.)
// Units: as Rise's (the same tune, radius scale 0.4 and 115 kg; the multibody client's gravity (0, 0, -0.9492) per
// step^2 at 0x56FD9A, Rise's and TR2013's MultibodyClient::Init's: Anniversary's -3.0 in its units of 0.32 cm).

namespace Ragdoll {
namespace {

constexpr std::uint32_t kActivate = 0x55F130, kAddBone = 0x55F420, kPairTest = 0x750B30, kRagdollInit = 0x56FFE0,
                        kComponentRagdoll = 0x55FC00, kSetClientData = 0x5EB3B0, kAddGeometry = 0x5D8990,
                        kQuatToMatrix = 0x57FF30, kInstallPairTest = 0x7402B4;
// (0.1.42) the step's broadphase: its same-group test (patched to a stub), where it goes on (the masks), the joint test,
// the pair dropped; DoesJointTrumpCollision; the pair queued (TR2013's JobCollideManager::AddToJob)
constexpr std::uint32_t kCollideGeometries = 0x528950, kBroadGroupTest = 0x528C04, kBroadMasks = 0x528C10,
                        kBroadJointTest = 0x528C30, kBroadSkip = 0x528C8C, kJointTrumps = 0x531DE0, kAddToJob = 0x5227D0;

constexpr std::size_t kTuneName = 0x00, kTuneMass = 0x04, kTuneGravity = 0x08, kTuneContactRank = 0x0C,
                      kTuneAutoSleep = 0x14, kTuneAngularSleep = 0x18, kTuneLinearSleep = 0x1C, kTuneRestitution = 0x20,
                      kTuneAngularDamping = 0x24, kTuneLinearDamping = 0x28, kTuneLinearSoftness = 0x2C,
                      kTuneAngularSoftness = 0x30, kTuneIterations = 0x40, kTuneInertiaScale = 0x44, kTuneBones = 0x58,
                      kTuneBoneCount = 0x5C, kTuneSize = 0x60;
constexpr std::size_t kBoneTuneSize = 0xDC, kBoneTuneName = 0x00, kBoneTuneMass = 0x30, kBoneTuneMu = 0x38,
                      kBoneTuneJointType = 0x3C, kBoneTuneFriction = 0x78;
constexpr int kMaxTuneBones = 64;

constexpr std::size_t kBoneSize = 0x130, kRagdollBoneCount = 0x1CBC, kRagdollTune = 0x1CC0;
constexpr int kMaxBones = 0x18;
constexpr std::size_t kBoneStart = 0x00, kBoneEnd = 0x10, kBoneRadius = 0x70, kBoneParent = 0x7C, kBoneRagdoll = 0x118,
                      kBoneBody = 0x11C;
constexpr std::size_t kBodyPosition = 0x80, kBodyRotation = 0x90, kBodyLinearSleep = 0x100, kBodyAngularSleep = 0x104,
                      kBodyGeometries = 0x13C;
constexpr std::size_t kGeomBody = 0x40, kGeomClient = 0x48, kClientBone = 0x08;
// a geometry's collision category (+0x54: a ragdoll's 4, its RagdollParams' +0x30)
constexpr std::size_t kGeomCategory = 0x54;
constexpr std::uint8_t kRagdollCategory = 4;

// Anniversary's Lara ragdoll (tra.exe playerActivateRagdoll 0x5AD950: Ragdoll::Init's RagdollParams and its 15 bones;
// ROTTRFramework's kAnniversaryLara): the bones' names and joint types, as Temple of Osiris's tune has them.
struct AnniversaryBone {
    const char* name;
    int jointType;
};
constexpr AnniversaryBone kAnniversaryLara[] = {
    {"LowerTorso", 0}, {"UpperTorso", 3}, {"Head", 3},     {"LeftUpperArm", 3}, {"RightUpperArm", 3},
    {"LeftForearm", 1}, {"RightForearm", 1}, {"LeftHand", 2}, {"RightHand", 2}, {"LeftThigh", 3},
    {"RightThigh", 3},  {"LeftShin", 1},     {"RightShin", 1}, {"LeftFoot", 2},  {"RightFoot", 2},
};
constexpr int kAnniversaryBones = static_cast<int>(std::size(kAnniversaryLara));

// Anniversary's values by body part (ROTTRFramework 1.1.24's kAnniversaryRole): its joint friction, mu, and the mass of
// its bone (kg of Lara's 55), against which a bone's own mass converts the friction.
enum Role : int { kRoleNone = -1, kRoleRoot, kRoleSpine, kRoleHead, kRoleUpperArm, kRoleForearm, kRoleHand, kRoleThigh,
                  kRoleShin, kRoleFoot, kRoleCount };
struct RoleValues {
    float friction;   // 0: no joint (the root)
    float mu;
    float mass;
};
constexpr RoleValues kAnniversaryRole[kRoleCount] = {
    {0.0f, 0.7f, 7.7f},     // LowerTorso
    {150.0f, 0.7f, 9.9f},   // UpperTorso
    {30.0f, 0.35f, 3.3f},   // Head
    {80.0f, 0.35f, 3.3f},   // Left/RightUpperArm
    {40.0f, 0.35f, 1.65f},  // Left/RightForearm
    {10.0f, 0.05f, 1.1f},   // Left/RightHand
    {80.0f, 0.35f, 6.05f},  // Left/RightThigh
    {50.0f, 0.35f, 3.3f},   // Left/RightShin
    {20.0f, 0.35f, 1.65f},  // Left/RightFoot
};
// (0.1.40) Each bone's body part by its name (ROTTRFramework 1.1.24's kRoleNames): the heroes' 15 (Anniversary's
// names) and the humanoid enemies' 11 (Temple of Osiris's skeletons, mummies, crocodile warriors and the Osiris friend:
// hips, chest, neck, shoulders, elbows, thighs, knees; Rise's corpse puppets have the same), Rise's humans' others too.
struct RoleName {
    const char* name;
    Role role;
};
constexpr RoleName kRoleNames[] = {
    {"LowerTorso", kRoleRoot},        {"hips", kRoleRoot},              {"UpperTorso", kRoleSpine},
    {"gut", kRoleSpine},              {"chest", kRoleSpine},            {"Head", kRoleHead},
    {"neck", kRoleHead},              {"LeftUpperArm", kRoleUpperArm},  {"RightUpperArm", kRoleUpperArm},
    {"left_shoulder", kRoleUpperArm}, {"right_shoulder", kRoleUpperArm}, {"LeftForearm", kRoleForearm},
    {"RightForearm", kRoleForearm},   {"left_elbow", kRoleForearm},     {"right_elbow", kRoleForearm},
    {"LeftHand", kRoleHand},          {"RightHand", kRoleHand},         {"left_wrist", kRoleHand},
    {"right_wrist", kRoleHand},       {"LeftThigh", kRoleThigh},        {"RightThigh", kRoleThigh},
    {"left_thigh", kRoleThigh},       {"right_thigh", kRoleThigh},      {"LeftShin", kRoleShin},
    {"RightShin", kRoleShin},         {"left_knee", kRoleShin},         {"right_knee", kRoleShin},
    {"LeftFoot", kRoleFoot},          {"RightFoot", kRoleFoot},         {"left_ankle", kRoleFoot},
    {"right_ankle", kRoleFoot},
};

Role RoleOf(const char* name, int jointType) {
    for (const RoleName& r : kRoleNames)
        if (_stricmp(name, r.name) == 0) {
            if ((r.role == kRoleRoot) != (jointType == 0)) return kRoleNone;   // the root and only it without a joint
            return r.role;
        }
    return kRoleNone;
}
// Anniversary's RagdollParams (ROTTRFramework's), in Rise's (and Temple of Osiris's) units: an Anniversary unit 0.32 cm.
constexpr float kAnniversaryLinearDamping = 0.01f;
constexpr float kAnniversaryAngularDamping = 0.05f;
constexpr float kAnniversaryRestitution = 0.0f;
constexpr int kAnniversaryIterations = 10;
constexpr float kAnniversaryInertiaScale = 4.0f;   // (Rise's too; Temple of Osiris's tunes have 0)
constexpr float kAnniversaryUnitCm = 0.32f;
constexpr float kAnniversaryLinearSleep = 0.05f * kAnniversaryUnitCm;
constexpr float kAnniversaryAngularSleep = 0.005f;
constexpr int kAnniversaryContactRank = 2;

// A pair already in each other's way when first tested: left apart until this clear of each other (cm).
constexpr float kOverlapSlack = 0.5f;
constexpr float kClearance = 1.0f;

using ActivateFn = bool(__cdecl*)(void* instance, void* tune, int flag);
using AddBoneFn = int(__thiscall*)(void* ragdoll, const void* bone);
using PairTestFn = bool(__cdecl*)(void* context, void* a, void* b);
ActivateFn g_originalActivate = nullptr;
AddBoneFn g_originalAddBone = nullptr;
PairTestFn g_originalPairTest = nullptr;
std::uintptr_t g_toMasks = 0, g_toJointTest = 0, g_toSkip = 0;   // (0.1.42) the broadphase's places in memory

bool g_available = false;
std::string g_status = "not started";
std::atomic<bool> g_lau{true};
std::atomic<bool> g_lauEnemies{true};   // (0.1.40) [Ragdoll] LauEnemies: the humanoid enemies' death ragdolls too
float g_restAfter = 2.5f, g_restBy = 8.0f;   // [Ragdoll] RestAfter / RestBy (seconds of game time after it starts)

std::atomic<std::uint32_t> g_ragdollsTuned{0};      // ragdolls made from a tune LAU Ragdoll gave Anniversary's values
std::atomic<std::uint32_t> g_enemiesTuned{0};       // (0.1.40) of them, the enemies'
std::atomic<std::uint32_t> g_ragdollsOwn{0};        // (0.1.40) ragdolls left as the game's (another tune)
std::atomic<std::uint32_t> g_pairsColliding{0};
std::atomic<std::uint32_t> g_pairsLeftApart{0};
std::atomic<std::uint32_t> g_ragdollsSettled{0};
std::atomic<std::uint32_t> g_sameGroupPairs{0};   // (0.1.42) broadphase pairs of one group that were two LAU bones
std::atomic<int> g_logLines{0};
constexpr int kLogLines = 40;

bool LogRoom() { return g_logLines.fetch_add(1, std::memory_order_relaxed) < kLogLines; }

bool CallsTo(std::uint32_t fileAddress, std::uint32_t target) {
    const std::uint16_t call[] = {0xE8};
    if (!Game::Matches(fileAddress, call, 1)) return false;
    std::int32_t distance = 0;
    if (!Game::Readable(reinterpret_cast<const void*>(Game::At(fileAddress + 1)), 4)) return false;
    std::memcpy(&distance, reinterpret_cast<const void*>(Game::At(fileAddress + 1)), 4);
    return Game::At(fileAddress) + 5 + distance == Game::At(target);
}

// ---------- the capsules ----------
struct Vec {
    float x, y, z;
};
Vec Sub(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec Add(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec Mul(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec Cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

// q v q*
Vec Rotate(const float* q, Vec v) {
    const Vec u{q[0], q[1], q[2]};
    const float w = q[3];
    const Vec t = Mul(Cross(u, v), 2.0f);
    return Add(Add(v, Mul(t, w)), Cross(u, t));
}

float Clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// The distance between segments p1-q1 and p2-q2 (Ericson, Real-Time Collision Detection 5.1.9).
float SegmentDistance(Vec p1, Vec q1, Vec p2, Vec q2) {
    const Vec d1 = Sub(q1, p1), d2 = Sub(q2, p2), r = Sub(p1, p2);
    const float a = Dot(d1, d1), e = Dot(d2, d2), f = Dot(d2, r);
    constexpr float kEps = 1e-6f;
    float s = 0.0f, t = 0.0f;
    if (a <= kEps && e <= kEps) {
        s = t = 0.0f;
    } else if (a <= kEps) {
        t = Clamp01(f / e);
    } else {
        const float c = Dot(d1, r);
        if (e <= kEps) {
            s = Clamp01(-c / a);
        } else {
            const float b = Dot(d1, d2), denom = a * e - b * b;
            s = denom != 0.0f ? Clamp01((b * f - c * e) / denom) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f) {
                t = 0.0f;
                s = Clamp01(-c / a);
            } else if (t > 1.0f) {
                t = 1.0f;
                s = Clamp01((b - c) / a);
            }
        }
    }
    const Vec c1 = Add(p1, Mul(d1, s)), c2 = Add(p2, Mul(d2, t));
    const Vec d = Sub(c1, c2);
    return std::sqrt(Dot(d, d));
}

struct Pair {
    const void* ragdoll = nullptr;
    const void* tune = nullptr;
    int a = -1, b = -1;   // bone indices, a < b
    float distance = 0.0f, radii = 0.0f;
};

bool CapsuleOf(const std::uint8_t* bone, const std::uint8_t* body, Vec& p0, Vec& p1, float& radius) {
    const float* s = reinterpret_cast<const float*>(bone + kBoneStart);
    const float* e = reinterpret_cast<const float*>(bone + kBoneEnd);
    const float* c = reinterpret_cast<const float*>(body + kBodyPosition);
    const float* q = reinterpret_cast<const float*>(body + kBodyRotation);
    radius = *reinterpret_cast<const float*>(bone + kBoneRadius);
    const Vec dir{e[0] - s[0], e[1] - s[1], e[2] - s[2]};
    const float length = std::sqrt(Dot(dir, dir));
    const float qq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!std::isfinite(length) || !std::isfinite(radius) || radius < 0.0f || radius > 200.0f || length > 500.0f ||
        !(qq > 0.9f && qq < 1.1f) || !std::isfinite(c[0]) || !std::isfinite(c[1]) || !std::isfinite(c[2]))
        return false;
    const Vec centre{c[0], c[1], c[2]};
    const Vec half = length > 1e-4f ? Rotate(q, Mul(dir, 0.5f)) : Vec{0.0f, 0.0f, 0.0f};
    p0 = Sub(centre, half);
    p1 = Add(centre, half);
    return true;
}

// 1: two bones of one ragdoll no joint joins (the pair filled in); 0: not that.
int ReadPair(const std::uint8_t* geomA, const std::uint8_t* geomB, Pair& out) {
    __try {
        const auto* bodyA = *reinterpret_cast<const std::uint8_t* const*>(geomA + kGeomBody);
        const auto* bodyB = *reinterpret_cast<const std::uint8_t* const*>(geomB + kGeomBody);
        if (!bodyA || !bodyB || bodyA == bodyB) return 0;
        const auto* clientA = *reinterpret_cast<const std::uint8_t* const*>(geomA + kGeomClient);
        const auto* clientB = *reinterpret_cast<const std::uint8_t* const*>(geomB + kGeomClient);
        if (!clientA || !clientB) return 0;
        const auto* boneA = *reinterpret_cast<const std::uint8_t* const*>(clientA + kClientBone);
        const auto* boneB = *reinterpret_cast<const std::uint8_t* const*>(clientB + kClientBone);
        if (!boneA || !boneB || boneA == boneB) return 0;
        const auto* ragdoll = *reinterpret_cast<const std::uint8_t* const*>(boneA + kBoneRagdoll);
        if (!ragdoll || ragdoll != *reinterpret_cast<const std::uint8_t* const*>(boneB + kBoneRagdoll)) return 0;
        if (boneA < ragdoll || boneB < ragdoll) return 0;
        const std::size_t offA = static_cast<std::size_t>(boneA - ragdoll), offB = static_cast<std::size_t>(boneB - ragdoll);
        if (offA % kBoneSize || offB % kBoneSize) return 0;
        const int count = *reinterpret_cast<const int*>(ragdoll + kRagdollBoneCount);
        const int a = static_cast<int>(offA / kBoneSize), b = static_cast<int>(offB / kBoneSize);
        if (count < 2 || count > kMaxBones || a >= count || b >= count) return 0;
        // each bone's body is the geometry's: the records are what they seem
        if (*reinterpret_cast<const std::uint8_t* const*>(boneA + kBoneBody) != bodyA ||
            *reinterpret_cast<const std::uint8_t* const*>(boneB + kBoneBody) != bodyB)
            return 0;
        const int parentA = *reinterpret_cast<const int*>(boneA + kBoneParent);
        const int parentB = *reinterpret_cast<const int*>(boneB + kBoneParent);
        if (parentA == b || parentB == a) return 0;   // joined by a joint: the game's own rule decides
        Vec a0, a1, b0, b1;
        float ra = 0.0f, rb = 0.0f;
        if (!CapsuleOf(boneA, bodyA, a0, a1, ra) || !CapsuleOf(boneB, bodyB, b0, b1, rb)) return 0;
        out.ragdoll = ragdoll;
        out.tune = *reinterpret_cast<const void* const*>(ragdoll + kRagdollTune);
        out.a = a < b ? a : b;
        out.b = a < b ? b : a;
        out.distance = SegmentDistance(a0, a1, b0, b1);
        out.radii = ra + rb;
        return std::isfinite(out.distance) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Each ragdoll's pairs since it last started: 0 not tested yet, 1 colliding, 2 left apart (overlapping at first).
struct PairStates {
    std::uint8_t state[kMaxBones * kMaxBones]{};
};
std::mutex g_pairsLock;
std::unordered_map<const void*, PairStates> g_pairs;
constexpr std::size_t kMaxRagdollsKept = 512;

bool Decide(const Pair& p) {
    std::lock_guard<std::mutex> guard(g_pairsLock);
    if (g_pairs.size() >= kMaxRagdollsKept && !g_pairs.count(p.ragdoll)) g_pairs.clear();
    std::uint8_t& state = g_pairs[p.ragdoll].state[p.a * kMaxBones + p.b];
    if (state == 0) {
        if (p.distance < p.radii - kOverlapSlack) {
            state = 2;
            if (g_pairsLeftApart.fetch_add(1, std::memory_order_relaxed) < 8 && LogRoom())
                Log::Writef("Ragdoll: %p bones %d and %d overlap as it starts (%.1f cm apart, radii %.1f): left apart until clear",
                            p.ragdoll, p.a, p.b, p.distance, p.radii);
        } else {
            state = 1;
            if (g_pairsColliding.fetch_add(1, std::memory_order_relaxed) == 0)
                Log::Writef("Ragdoll: a ragdoll's own limbs collide with each other (first pair: bones %d and %d)", p.a, p.b);
        }
    }
    if (state == 2 && p.distance > p.radii + kClearance) state = 1;
    return state == 1;
}

// the tunes LAU Ragdoll gave Anniversary's values (only their ragdolls' limbs are made to collide)
std::mutex g_lauTunesLock;
std::unordered_map<const void*, bool> g_lauTunes;

bool IsLauTune(const void* tune) {
    std::lock_guard<std::mutex> guard(g_lauTunesLock);
    const auto it = g_lauTunes.find(tune);
    return it != g_lauTunes.end() && it->second;
}

bool __cdecl HookPairTest(void* context, void* a, void* b) {
    const bool game = g_originalPairTest(context, a, b);
    if (game || !g_lau.load(std::memory_order_relaxed) || !a || !b) return game;
    // the game said no (two bones with one parent); a LAU ragdoll's collide, as Anniversary's do
    Pair pair;
    if (!ReadPair(static_cast<const std::uint8_t*>(a), static_cast<const std::uint8_t*>(b), pair)) return false;
    if (!IsLauTune(pair.tune)) return false;
    return Decide(pair);
}

// (0.1.42) The broadphase's same-group test, for two primitives of one nonzero group (cdecl, from the stub): true lets
// the pair on to the game's joint test and near callback (past the masks, as TR2013's CollideGeometries does for a
// positive group), for two bones of one LAU ragdoll no joint joins that Decide lets collide; false drops it as the game.
bool CategoriesAreRagdolls(const std::uint8_t* geomA, const std::uint8_t* geomB) {
    __try {
        return geomA[kGeomCategory] == kRagdollCategory && geomB[kGeomCategory] == kRagdollCategory;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool __cdecl SameGroupPair(const void* geomA, const void* geomB) {
    if (!geomA || !geomB || !g_lau.load(std::memory_order_relaxed)) return false;
    const auto* a = static_cast<const std::uint8_t*>(geomA);
    const auto* b = static_cast<const std::uint8_t*>(geomB);
    if (!CategoriesAreRagdolls(a, b)) return false;
    Pair pair;
    if (!ReadPair(a, b, pair) || !IsLauTune(pair.tune)) return false;
    g_sameGroupPairs.fetch_add(1, std::memory_order_relaxed);
    return Decide(pair);
}

// The broadphase's group test (0x528C04's 12 bytes, a jump here): the game's test, and for a shared group SameGroupPair.
// eax (the second body), ecx / edx (the primitives) and esi (the second geometry) are the game's again after it.
__declspec(naked) void BroadphaseGroupStub() {
    __asm {
        mov edi, [edx + 0x68]
        test edi, edi
        je masks
        cmp edi, [ecx + 0x68]
        je same
    masks:
        jmp dword ptr [g_toMasks]
    same:
        push eax
        push ecx
        push edx
        push esi
        push dword ptr [ebp - 0x10]
        call SameGroupPair
        add esp, 8
        test al, al
        pop edx
        pop ecx
        pop eax
        jnz collide
        jmp dword ptr [g_toSkip]
    collide:
        jmp dword ptr [g_toJointTest]
    }
}

bool WriteJump(std::uintptr_t at, const void* to) {
    std::uint8_t code[5] = {0xE9};
    const std::int32_t distance = static_cast<std::int32_t>(reinterpret_cast<std::uintptr_t>(to) - (at + 5));
    std::memcpy(code + 1, &distance, 4);
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), sizeof(code), PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(reinterpret_cast<void*>(at), code, sizeof(code));
    VirtualProtect(reinterpret_cast<void*>(at), sizeof(code), old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), sizeof(code));
    return true;
}

// ---------- the tune edits ----------
// Each field the edits may change keeps what the data held (orig) and what was last written (wrote): a value that is
// neither is new data at that address (the object loaded again), taken as the data's own. Every field's wanted value
// comes from orig, so with the option off the data's value is written back at the next ragdoll.
struct Field {
    std::uint32_t orig = 0, wrote = 0;
    bool known = false;
};
struct TuneEdit {
    const void* bones = nullptr;
    std::uint32_t count = 0;
    std::unordered_map<std::uint32_t, Field> fields;   // key: tune offset, or 0x10000 + bone * 0x100 + bone offset
};
std::mutex g_tunesLock;
std::unordered_map<const void*, TuneEdit> g_tunes;

struct TuneView {   // read under SEH
    std::uint8_t* bones = nullptr;
    std::uint32_t count = 0;
    char name[24]{};
    std::uint32_t tuneValue[kTuneSize / 4]{};
    int jointType[kMaxTuneBones]{};
    char boneName[kMaxTuneBones][20]{};
    std::uint32_t boneValue[kMaxTuneBones][0x80 / 4]{};   // each bone's first 0x80 bytes
};

void CopyName(const char* from, char* to, std::size_t size) {
    std::size_t i = 0;
    if (from)
        for (; i + 1 < size && from[i]; ++i) to[i] = from[i];
    to[i] = 0;
}

bool ReadTune(const std::uint8_t* tune, TuneView& v) {
    __try {
        std::memcpy(v.tuneValue, tune, sizeof(v.tuneValue));
        CopyName(*reinterpret_cast<const char* const*>(tune + kTuneName), v.name, sizeof(v.name));
        v.bones = *reinterpret_cast<std::uint8_t* const*>(tune + kTuneBones);
        v.count = *reinterpret_cast<const std::uint32_t*>(tune + kTuneBoneCount);
        if (v.count > kMaxTuneBones || !v.bones) v.count = 0;
        for (std::uint32_t i = 0; i < v.count; ++i) {
            const std::uint8_t* bone = v.bones + i * kBoneTuneSize;
            std::memcpy(v.boneValue[i], bone, sizeof(v.boneValue[i]));
            v.jointType[i] = *reinterpret_cast<const int*>(bone + kBoneTuneJointType);
            CopyName(*reinterpret_cast<const char* const*>(bone + kBoneTuneName), v.boneName[i], sizeof(v.boneName[i]));
        }
        const int iterations = static_cast<int>(v.tuneValue[kTuneIterations / 4]);
        return iterations >= 0 && iterations < 1000;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Write32(std::uint8_t* at, std::uint32_t value) {
    __try {
        *reinterpret_cast<std::uint32_t*>(at) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uint32_t Bits(float f) {
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
float Float(std::uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

// A hero's death tune: named "default", its bones Anniversary's 15 in order with the same joint types (Lara's and the
// other three heroes' data).
bool IsLarasTune(const TuneView& v) {
    if (_stricmp(v.name, "default") != 0 || v.count != static_cast<std::uint32_t>(kAnniversaryBones)) return false;
    for (int i = 0; i < kAnniversaryBones; ++i)
        if (_stricmp(v.boneName[i], kAnniversaryLara[i].name) != 0 || v.jointType[i] != kAnniversaryLara[i].jointType)
            return false;
    return true;
}

// (0.1.40) the ragdolls each tune made (its first two logged: which tunes the game's deaths use)
std::unordered_map<const void*, std::uint32_t> g_tuneUses;
std::atomic<int> g_useLogLines{0};
constexpr int kUseLogLines = 80;

void ApplyTune(std::uint8_t* tune, std::uintptr_t instance) {
    static TuneView v;   // (large; written under g_tunesLock)
    std::lock_guard<std::mutex> guard(g_tunesLock);
    v = TuneView{};
    if (!ReadTune(tune, v)) return;
    const bool hero = IsLarasTune(v);
    // (0.1.40) each bone's body part (kRoleNone: not one of the death tunes' humanoid bones); a humanoid's death tune is
    // named "default" and all its bones are known parts (ROTTRFramework 1.1.24's rule)
    Role role[kMaxTuneBones];
    int roles = 0;
    for (std::uint32_t i = 0; i < v.count; ++i) {
        role[i] = RoleOf(v.boneName[i], v.jointType[i]);
        if (role[i] != kRoleNone) ++roles;
    }
    const bool humanoid = _stricmp(v.name, "default") == 0 && v.count > 1 && roles == static_cast<int>(v.count);
    const bool physics = g_lau.load() && (hero || (humanoid && g_lauEnemies.load()));
    {
        std::lock_guard<std::mutex> lauGuard(g_lauTunesLock);
        g_lauTunes[tune] = physics;
    }
    char object[64] = "?";
    if (instance && Draw::Available()) Draw::ObjectNameOf(instance, object, sizeof(object));
    const std::uint32_t uses = ++g_tuneUses[tune];
    const bool logThis = uses <= 2 && g_useLogLines.fetch_add(1, std::memory_order_relaxed) < kUseLogLines;
    if (!hero && !humanoid) {   // (not a humanoid's death tune: the game's own, never changed)
        g_ragdollsOwn.fetch_add(1, std::memory_order_relaxed);
        if (logThis)
            Log::Writef("Ragdoll: %s's ragdoll: tune '%s' (%u bones): the game's own (not a humanoid's death tune)", object, v.name,
                        v.count);
        return;
    }
    // Anniversary's frictions in these units: x (the bone's mass / Anniversary's bone's) x 0.32^2; a bone's mass is its
    // percentage of the tune's total (Lara: 115 x her percentages, Anniversary's masses of 55 kg: x0.214 each)
    const float mass = Float(v.tuneValue[kTuneMass / 4]);
    const bool massKnown = std::isfinite(mass) && mass > 0.0f && mass < 10000.0f;
    auto frictionScale = [&](std::uint32_t i) {
        const float percent = Float(v.boneValue[i][kBoneTuneMass / 4]);
        if (!massKnown || !std::isfinite(percent) || percent <= 0.0f || percent > 1000.0f) return 0.0f;
        return mass * percent * 0.01f / kAnniversaryRole[role[i]].mass * kAnniversaryUnitCm * kAnniversaryUnitCm;
    };
    TuneEdit& e = g_tunes[tune];
    if (e.bones != v.bones || e.count != v.count) {   // first seen, or other data there now
        e = TuneEdit{};
        e.bones = v.bones;
        e.count = v.count;
    }
    int changed = 0;
    float scaleMin = 0.0f, scaleMax = 0.0f;
    auto edit = [&](std::uint8_t* at, std::uint32_t key, std::uint32_t current, auto want) {
        Field& f = e.fields[key];
        if (!f.known || current != f.wrote) {
            f.orig = f.wrote = current;
            f.known = true;
        }
        const std::uint32_t value = want(f.orig);
        if (value != current && Write32(at, value)) {
            f.wrote = value;
            ++changed;
        }
    };
    auto tuneField = [&](std::size_t offset, auto want) {
        edit(tune + offset, static_cast<std::uint32_t>(offset), v.tuneValue[offset / 4], want);
    };
    auto boneField = [&](std::uint32_t i, std::size_t offset, auto want) {
        edit(v.bones + i * kBoneTuneSize + offset, 0x10000u + i * 0x100u + static_cast<std::uint32_t>(offset),
             v.boneValue[i][offset / 4], want);
    };
    tuneField(kTuneIterations, [&](std::uint32_t orig) { return physics ? static_cast<std::uint32_t>(kAnniversaryIterations) : orig; });
    tuneField(kTuneInertiaScale, [&](std::uint32_t orig) { return physics ? Bits(kAnniversaryInertiaScale) : orig; });
    // autoSleep (a bool: its 3 padding bytes kept)
    tuneField(kTuneAutoSleep, [&](std::uint32_t orig) { return physics ? ((orig & ~0xFFu) | 1u) : orig; });
    tuneField(kTuneLinearSleep, [&](std::uint32_t orig) { return physics ? Bits(kAnniversaryLinearSleep) : orig; });
    tuneField(kTuneAngularSleep, [&](std::uint32_t orig) { return physics ? Bits(kAnniversaryAngularSleep) : orig; });
    tuneField(kTuneLinearDamping, [&](std::uint32_t orig) { return physics ? Bits(kAnniversaryLinearDamping) : orig; });
    tuneField(kTuneAngularDamping, [&](std::uint32_t orig) { return physics ? Bits(kAnniversaryAngularDamping) : orig; });
    tuneField(kTuneRestitution, [&](std::uint32_t orig) { return physics ? Bits(kAnniversaryRestitution) : orig; });
    tuneField(kTuneGravity, [&](std::uint32_t orig) { return physics ? Bits(1.0f) : orig; });
    tuneField(kTuneLinearSoftness, [&](std::uint32_t orig) { return physics ? Bits(0.0f) : orig; });
    tuneField(kTuneAngularSoftness, [&](std::uint32_t orig) { return physics ? Bits(0.0f) : orig; });
    tuneField(kTuneContactRank, [&](std::uint32_t orig) { return physics ? static_cast<std::uint32_t>(kAnniversaryContactRank) : orig; });
    for (std::uint32_t i = 0; i < v.count; ++i) {
        const RoleValues& a = kAnniversaryRole[role[i]];
        boneField(i, kBoneTuneMu, [&](std::uint32_t orig) { return physics ? Bits(a.mu) : orig; });
        if (a.friction <= 0.0f) continue;   // the root: no joint
        const float scale = frictionScale(i);
        if (physics && scale > 0.0f) {
            scaleMin = scaleMin > 0.0f ? std::min(scaleMin, scale) : scale;
            scaleMax = std::max(scaleMax, scale);
        }
        boneField(i, kBoneTuneFriction, [&](std::uint32_t orig) { return physics && scale > 0.0f ? Bits(a.friction * scale) : orig; });
    }
    if (physics) {
        g_ragdollsTuned.fetch_add(1, std::memory_order_relaxed);
        if (!hero) g_enemiesTuned.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_ragdollsOwn.fetch_add(1, std::memory_order_relaxed);
    }
    if (logThis || (changed && g_useLogLines.fetch_add(1, std::memory_order_relaxed) < kUseLogLines)) {
        if (physics)
            Log::Writef("Ragdoll: %s's ragdoll (tune '%s', %u bones, %.0f kg, %s): LAU Ragdoll (Anniversary's physics: inertia x%.0f "
                        "(the data's %.2f), frictions x%.3f to x%.3f for these masses, rigid joints, %d passes, at rest like "
                        "Anniversary's); %d values changed",
                        object, v.name, v.count, mass, hero ? "a hero's" : "a humanoid enemy's", kAnniversaryInertiaScale,
                        Float(e.fields[kTuneInertiaScale].orig), scaleMin, scaleMax, kAnniversaryIterations, changed);
        else
            Log::Writef("Ragdoll: %s's ragdoll (tune '%s', %u bones, %s): the game's own (%s); %d values back to the data's", object,
                        v.name, v.count, hero ? "a hero's" : "a humanoid enemy's",
                        !g_lau.load() ? "LAU Ragdoll off" : "LauEnemies=0", changed);
    }
}

bool __cdecl HookActivate(void* instance, void* tune, int flag) {
    if (tune) ApplyTune(static_cast<std::uint8_t*>(tune), reinterpret_cast<std::uintptr_t>(instance));
    return g_originalActivate(instance, tune, flag);
}

// ---------- coming to rest (ROTTRFramework 1.1.25) ----------
// A LAU ragdoll keeps Anniversary's sleep thresholds (0.016 cm and 0.005 rad a step) while it falls and its joints
// straighten; an island sleeps only when all its bodies are under their thresholds, and contacts leave a little motion,
// so from RestAfter seconds (game time) after it starts its bodies' thresholds (+0x100 / +0x104, read every step) rise
// to the tune's own (Lara's data: 1.0 / 0.1) by RestBy, geometrically. A body is written only while it is still that
// ragdoll's bone's (its first geometry's client data -> the RagdollBone at that index of that Ragdoll, whose body it is).
struct Settling {
    double start = 0.0;   // game time (s)
    float fromLinear = 0.0f, fromAngular = 0.0f;
    float toLinear = 0.0f, toAngular = 0.0f;
    void* body[kMaxBones]{};
};
std::mutex g_settlingLock;
std::unordered_map<void*, Settling> g_settling;
double g_gameTime = 0.0;   // seconds the game ran unpaused (the game thread's)
ULONGLONG g_lastTick = 0;

bool ReadRagdollBody(const void* ragdoll, int index, void*& body, float& linear, float& angular, const void*& tune) {
    __try {
        const auto* bone = static_cast<const std::uint8_t*>(ragdoll) + static_cast<std::size_t>(index) * kBoneSize;
        body = *reinterpret_cast<void* const*>(bone + kBoneBody);
        tune = *reinterpret_cast<const void* const*>(static_cast<const std::uint8_t*>(ragdoll) + kRagdollTune);
        if (!body) return false;
        linear = *reinterpret_cast<const float*>(static_cast<const std::uint8_t*>(body) + kBodyLinearSleep);
        angular = *reinterpret_cast<const float*>(static_cast<const std::uint8_t*>(body) + kBodyAngularSleep);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int WriteBodySleep(const void* ragdoll, int index, void* body, float linear, float angular) {
    __try {
        auto* b = static_cast<std::uint8_t*>(body);
        const auto* geometry = *reinterpret_cast<const std::uint8_t* const*>(b + kBodyGeometries);
        if (!geometry || *reinterpret_cast<void* const*>(geometry + kGeomBody) != body) return 0;
        const auto* client = *reinterpret_cast<const std::uint8_t* const*>(geometry + kGeomClient);
        if (!client) return 0;
        const auto* bone = *reinterpret_cast<const std::uint8_t* const*>(client + kClientBone);
        if (bone != static_cast<const std::uint8_t*>(ragdoll) + static_cast<std::size_t>(index) * kBoneSize) return 0;
        if (*reinterpret_cast<const void* const*>(bone + kBoneRagdoll) != ragdoll ||
            *reinterpret_cast<void* const*>(bone + kBoneBody) != body)
            return 0;
        *reinterpret_cast<float*>(b + kBodyLinearSleep) = linear;
        *reinterpret_cast<float*>(b + kBodyAngularSleep) = angular;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool DataSleep(const void* tune, float& linear, float& angular) {
    std::lock_guard<std::mutex> guard(g_tunesLock);
    const auto it = g_tunes.find(tune);
    if (it == g_tunes.end()) return false;
    const auto l = it->second.fields.find(static_cast<std::uint32_t>(kTuneLinearSleep));
    const auto a = it->second.fields.find(static_cast<std::uint32_t>(kTuneAngularSleep));
    if (l == it->second.fields.end() || a == it->second.fields.end() || !l->second.known || !a->second.known) return false;
    linear = Float(l->second.orig);
    angular = Float(a->second.orig);
    return std::isfinite(linear) && std::isfinite(angular) && linear > 0.0f && angular > 0.0f;
}

void NoteRagdollBone(void* ragdoll, int index) {
    void* body = nullptr;
    float linear = 0.0f, angular = 0.0f;
    const void* tune = nullptr;
    if (!ReadRagdollBody(ragdoll, index, body, linear, angular, tune)) return;
    float toLinear = 0.0f, toAngular = 0.0f;
    const bool lau = index == 0 ? (IsLauTune(tune) && DataSleep(tune, toLinear, toAngular)) : false;
    std::lock_guard<std::mutex> guard(g_settlingLock);
    if (index == 0) {   // the ragdoll starts (again)
        if (g_settling.size() >= 512) g_settling.clear();
        if (!lau) {
            g_settling.erase(ragdoll);
            return;
        }
        Settling& s = g_settling[ragdoll];
        s = Settling{};
        s.start = g_gameTime;
        s.fromLinear = linear;
        s.fromAngular = angular;
        s.toLinear = std::max(toLinear, linear);
        s.toAngular = std::max(toAngular, angular);
    }
    const auto it = g_settling.find(ragdoll);
    if (it != g_settling.end()) it->second.body[index] = body;
}

int __fastcall HookAddBone(void* ragdoll, void* /*edx*/, const void* bone) {
    const int index = g_originalAddBone(ragdoll, bone);
    if (index == 0) {   // the ragdoll starts again: its pairs are tested anew
        std::lock_guard<std::mutex> guard(g_pairsLock);
        g_pairs.erase(ragdoll);
    }
    if (index >= 0 && index < kMaxBones) NoteRagdollBone(ragdoll, index);
    return index;
}

float Toward(float from, float to, float t) {   // geometric from -> to (both > 0)
    if (!(from > 0.0f) || !(to > 0.0f) || t >= 1.0f) return to;
    return from * std::pow(to / from, t);
}

void Tick(bool paused) {
    const ULONGLONG now = GetTickCount64();
    if (g_lastTick && !paused) g_gameTime += static_cast<double>(std::min<ULONGLONG>(now - g_lastTick, 250)) / 1000.0;
    g_lastTick = now;
    if (paused) return;
    const float after = g_restAfter, by = std::max(g_restBy, after + 0.5f);
    std::lock_guard<std::mutex> guard(g_settlingLock);
    for (auto it = g_settling.begin(); it != g_settling.end();) {
        Settling& s = it->second;
        const float age = static_cast<float>(g_gameTime - s.start);
        if (age < after) {
            ++it;
            continue;
        }
        float t = std::clamp((age - after) / (by - after), 0.0f, 1.0f);
        t = t * t * (3.0f - 2.0f * t);
        const float linear = Toward(s.fromLinear, s.toLinear, t), angular = Toward(s.fromAngular, s.toAngular, t);
        int written = 0;
        for (int i = 0; i < kMaxBones; ++i)
            if (s.body[i]) written += WriteBodySleep(it->first, i, s.body[i], linear, angular);
        if (t >= 1.0f || written == 0) {   // at the data's thresholds, or no longer that ragdoll's
            if (t >= 1.0f && g_ragdollsSettled.fetch_add(1, std::memory_order_relaxed) < 8 && LogRoom())
                Log::Writef("Ragdoll: %p at its own sleep thresholds (%.3f / %.3f) %.1f s after it started", it->first, linear,
                            angular, age);
            it = g_settling.erase(it);
            continue;
        }
        ++it;
    }
}

}  // namespace

void Init() {
    g_lau = Settings::GetBool(L"Ragdoll", L"LauRagdoll", true);
    g_lauEnemies = Settings::GetBool(L"Ragdoll", L"LauEnemies", true);   // (0.1.40; ini only, as ROTTRFramework's)
    g_restAfter = std::clamp(Settings::GetFloat(L"Ragdoll", L"RestAfter", 2.5f), 0.0f, 60.0f);
    g_restBy = std::clamp(Settings::GetFloat(L"Ragdoll", L"RestBy", 8.0f), g_restAfter + 0.5f, 120.0f);
    if (!std::isfinite(g_restAfter)) g_restAfter = 2.5f;
    if (!std::isfinite(g_restBy)) g_restBy = 8.0f;
    // ActivateRagdoll: its start; its RagdollComponent's Ragdoll; the tune's fields into the RagdollParams, Init, the tune
    // kept at +0x1CC0
    static const std::uint16_t kActivateHead[] = {0x55, 0x8B, 0xEC, 0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x83, 0xEC, 0x54,
                                                  0x53, 0x56, 0x57, 0xE8};
    static const std::uint16_t kActivateRagdollOf[] = {0x53, 0xFF, 0x76, 0x6C, 0xFF, 0x76, 0x68, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                                       0x83, 0xC4, 0x0C, 0x8B, 0xF8, 0x56, 0x53, 0x8B, 0xCF, 0x89, 0x7D, 0xF8};
    static const std::uint16_t kActivateParams[] = {
        0xF3, 0x0F, 0x10, 0x43, 0x18, 0xA1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8A, 0x4B, 0x14, 0xF3, 0x0F, 0x11, 0x45, 0xB0, 0xF3,
        0x0F, 0x10, 0x43, 0x1C, 0x88, 0x4D, 0xB8, 0xF3, 0x0F, 0x11, 0x45, 0xAC, 0x85, 0xC0, 0x74, 0x08, 0x83, 0xC0, 0x10, 0x89,
        0x45, 0xBC, 0xEB, 0x07, 0xC7, 0x45, 0xBC, 0x00, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x43, 0x20, 0x8B, 0x43, 0x40, 0xF3,
        0x0F, 0x11, 0x45, 0xC4, 0xF3, 0x0F, 0x10, 0x43, 0x24, 0xF3, 0x0F, 0x11, 0x45, 0xCC, 0xF3, 0x0F, 0x10, 0x43, 0x28, 0x89,
        0x45, 0xD8, 0x8B, 0x43, 0x0C, 0xF3, 0x0F, 0x11, 0x45, 0xC8, 0xF3, 0x0F, 0x10, 0x43, 0x44, 0x89, 0x45, 0xD0, 0x8D, 0x45,
        0xAC, 0xF3, 0x0F, 0x11, 0x45, 0xC0, 0xF3, 0x0F, 0x10, 0x43, 0x08, 0x50, 0x56, 0x8B, 0xCF, 0xC7, 0x45, 0xDC, 0x04, 0x00,
        0x00, 0x00, 0x89, 0x75, 0xE0, 0xF3, 0x0F, 0x11, 0x45, 0xD4, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x89, 0x9F, 0xC0, 0x1C,
        0x00, 0x00};
    // Ragdoll::Init: the params (0x38 bytes) to +0x1C84
    static const std::uint16_t kInitParams[] = {0x8B, 0x75, 0x0C, 0x68, 0x80, 0x1C, 0x00, 0x00, 0x6A, 0x00, 0x8D, 0xBB, 0x84, 0x1C,
                                                0x00, 0x00, 0xB9, 0x0E, 0x00, 0x00, 0x00, 0x53, 0xF3, 0xA5, 0xE8};
    // AddRagdollBone: the bone tunes 0xDC apart; the geometry's client data's +8 = the bone
    static const std::uint16_t kBoneTuneStride[] = {0x8B, 0x89, 0xC0, 0x01, 0x00, 0x00, 0x8B, 0xD7, 0x69, 0xD2, 0xDC, 0x00, 0x00,
                                                    0x00, 0x03, 0x50, 0x58, 0x89, 0x4D, 0xF8};
    static const std::uint16_t kClientBoneLink[] = {0x8B, 0x85, 0x50, 0xFF, 0xFF, 0xFF, 0x8B, 0x55, 0xFC, 0x89, 0x48, 0x08};
    // GetRagdollBoneInfoFromTuneData: mass +0x30, radius +0x28, mu +0x38, joint type +0x3C, cone +0x74, friction +0x78
    static const std::uint16_t kBoneTuneMassRadius[] = {0xF3, 0x0F, 0x59, 0x46, 0x30, 0xF3, 0x0F, 0x11, 0x87, 0x80, 0x00, 0x00,
                                                        0x00, 0xF3, 0x0F, 0x10, 0x46, 0x28, 0xF3, 0x0F, 0x59, 0x41, 0x10};
    static const std::uint16_t kBoneTuneMuJoint[] = {0x8B, 0x46, 0x34, 0x89, 0x47, 0x74, 0xF3, 0x0F, 0x10, 0x4E, 0x38, 0xF3, 0x0F,
                                                     0x11, 0x4F, 0x78, 0xF3, 0x0F, 0x10, 0x41, 0x3C, 0x0F, 0x2F, 0xC5, 0x72, 0x09,
                                                     0xF3, 0x0F, 0x59, 0xC1, 0xF3, 0x0F, 0x11, 0x47, 0x78, 0x8B, 0x46, 0x3C, 0x0F,
                                                     0x28, 0xD5, 0x89, 0x87, 0x84, 0x00, 0x00};
    static const std::uint16_t kBoneTuneFrictionRead[] = {0xF3, 0x0F, 0x10, 0x46, 0x74, 0xF3, 0x0F, 0x59, 0xC1, 0x0F, 0x57, 0xC9,
                                                          0xF3, 0x0F, 0x11, 0x87, 0x88, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x56,
                                                          0x78, 0xF3, 0x0F, 0x11};
    // AddBone: its start (the count +0x1CBC, at most 0x18, 0x130 apart); the inertia x +0x1C98; the sleep values to the
    // body; its end (the body +0x11C, the Ragdoll +0x118, the index returned)
    static const std::uint16_t kAddBoneHead[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55,
                                                 0x8B, 0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x81, 0xEC, 0x38, 0x01,
                                                 0x00, 0x00, 0x56, 0x57, 0x8B, 0xB9};
    static const std::uint16_t kAddBoneCount[] = {0x8B, 0xB9, 0xBC, 0x1C, 0x00, 0x00, 0x89, 0x4D, 0xF8, 0x83, 0xFF, 0x18, 0x0F, 0x8D,
                                                  0x61, 0x02, 0x00, 0x00, 0x8B, 0x73, 0x08, 0x69, 0xFF, 0x30, 0x01, 0x00, 0x00, 0x03,
                                                  0xF9, 0xB9, 0x4C, 0x00, 0x00, 0x00, 0xF3, 0xA5, 0x8B, 0x75, 0xF8, 0x8B, 0x86, 0xBC,
                                                  0x1C, 0x00, 0x00, 0x8B, 0xF8, 0x69, 0xFF, 0x30, 0x01, 0x00, 0x00, 0x03, 0xFE, 0x39,
                                                  0x47, 0x7C, 0x0F, 0x8D, 0x33, 0x02, 0x00, 0x00};
    static const std::uint16_t kAddBoneInertia[] = {0xF3, 0x0F, 0x10, 0x8E, 0x98, 0x1C, 0x00, 0x00, 0xF3, 0x0F, 0x59, 0x8F, 0x80,
                                                    0x00, 0x00, 0x00, 0x0F, 0x28, 0x45, 0x80, 0x8B, 0xCE, 0xF3, 0x0F, 0x5E, 0x8D,
                                                    0x60, 0xFF, 0xFF, 0xFF, 0x0F, 0xC6, 0xC9, 0x00, 0x0F, 0x59, 0xC1};
    static const std::uint16_t kAddBoneSleep[] = {0x8B, 0x86, 0xA4, 0x1C, 0x00, 0x00, 0x8B, 0x4D, 0xFC, 0x89, 0x81, 0x78, 0x01, 0x00,
                                                  0x00, 0x8B, 0x86, 0xA0, 0x1C, 0x00, 0x00, 0x89, 0x81, 0x74, 0x01, 0x00, 0x00, 0xF3,
                                                  0x0F, 0x7E, 0x86, 0x84, 0x1C, 0x00, 0x00, 0x66, 0x0F, 0xD6, 0x81, 0x00, 0x01, 0x00,
                                                  0x00};
    static const std::uint16_t kAddBoneTail[] = {0x8B, 0x4D, 0xFC, 0xFF, 0x75, 0xF8, 0x89, 0x8F, 0x1C, 0x01, 0x00, 0x00, 0xE8, 0xFFFF,
                                                 0xFFFF, 0xFFFF, 0xFFFF, 0x0F, 0x28, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8D, 0x45,
                                                 0xD0, 0x50, 0x8D, 0x47, 0x20, 0x50, 0x57, 0x8B, 0xCE, 0xC7, 0x87, 0x20, 0x01, 0x00,
                                                 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x29, 0x45, 0xD0, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF,
                                                 0xFFFF, 0x84, 0xC0, 0x0F, 0x84, 0x0B, 0xFF, 0xFF, 0xFF, 0x89, 0xB7, 0x18, 0x01, 0x00,
                                                 0x00, 0xFF, 0x86, 0xBC, 0x1C, 0x00, 0x00, 0x8B, 0x86, 0xBC, 0x1C, 0x00, 0x00, 0x5F,
                                                 0x48, 0x5E, 0x8B, 0xE5, 0x5D, 0x8B, 0xE3, 0x5B, 0xC2};
    // a body's geometries (+0x13C, the next +0x44, the body +0x40), a geometry's client data (+0x48), its centre (+0x80)
    // and its rotation (+0x90)
    static const std::uint16_t kGeometryLink[] = {0x8B, 0x87, 0x3C, 0x01, 0x00, 0x00, 0x89, 0x46, 0x44, 0x89, 0xB7, 0x3C, 0x01,
                                                  0x00, 0x00, 0x8B, 0x06, 0x89, 0x7E, 0x40};
    static const std::uint16_t kClientData[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x41, 0x48, 0x5D};
    static const std::uint16_t kBodyCentre[] = {0xF3, 0x0F, 0x7E, 0x02, 0x56, 0x8B, 0xB1, 0x3C, 0x01, 0x00, 0x00, 0x66, 0x0F, 0xD6,
                                                0x81, 0x80, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x7E, 0x42, 0x08};
    static const std::uint16_t kBodyRotation[] = {0x8D, 0x87, 0x90, 0x00, 0x00, 0x00, 0x50, 0x8D, 0x4D, 0x90};
    // the island's sleep test: autoSleep +0x10C, the speeds +0xA0 / +0xB0 against +0x100 / +0x104
    static const std::uint16_t kSleepTest[] = {0x8B, 0x86, 0x8C, 0x01, 0x00, 0x00, 0x8B, 0xC8, 0x83, 0xE0, 0xFD, 0xD1, 0xE9, 0x89,
                                               0x86, 0x8C, 0x01, 0x00, 0x00, 0x33, 0xC0, 0x80, 0xE1, 0x01, 0x0F, 0x94, 0xC0, 0x84,
                                               0x86, 0x0C, 0x01, 0x00, 0x00, 0x0F, 0x84, 0x95, 0x00, 0x00, 0x00, 0x0F, 0x28, 0x96,
                                               0xA0, 0x00, 0x00, 0x00, 0x0F, 0x28, 0xA6, 0xB0, 0x00, 0x00, 0x00, 0x0F, 0x59, 0xD2,
                                               0x0F, 0x59, 0xE4, 0xF3, 0x0F, 0x10, 0x9E, 0x04, 0x01, 0x00, 0x00};
    // the ragdolls' pair test, and its install for (4, 4)
    static const std::uint16_t kPairTestCode[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x8B, 0x50, 0x48, 0x8B, 0x45, 0x10, 0x8B, 0x48,
                                                  0x48, 0x85, 0xD2, 0x74, 0x2C, 0x85, 0xC9, 0x74, 0x28, 0x8B, 0x52, 0x08, 0x8B, 0x49,
                                                  0x08, 0x85, 0xD2, 0x74, 0x1E, 0x85, 0xC9, 0x74, 0x1A, 0x8B, 0x82, 0x18, 0x01, 0x00,
                                                  0x00, 0x3B, 0x81, 0x18, 0x01, 0x00, 0x00, 0x75, 0x0C, 0x8B, 0x42, 0x7C, 0x3B, 0x41,
                                                  0x7C, 0x75, 0x04, 0x32, 0xC0, 0x5D, 0xC3, 0xB0, 0x01, 0x5D, 0xC3};
    static const std::uint16_t kPairTestInstall[] = {0x68, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x6A, 0x04, 0x6A, 0x04, 0x8D, 0x4F, 0x10,
                                                     0xE8};
    // (0.1.42) the step's broadphase (0x528950): a pair's primitives (edx, ecx) and geometries ([ebp-0x10], esi), their
    // bodies; its group test, masks and joint test; the categories' near callback, then the pair queued
    static const std::uint16_t kBroadPrimitives[] = {
        0x8B, 0x42, 0x04, 0x8B, 0x50, 0x24, 0x8B, 0x41, 0x04, 0x8B, 0x48, 0x24, 0x8A, 0x81, 0x81, 0x00, 0x00, 0x00, 0xA8, 0x40, 0x0F,
        0x85, 0x2A, 0x01, 0x00, 0x00, 0xA8, 0x02, 0x0F, 0x84, 0x22, 0x01, 0x00, 0x00, 0x8B, 0x42, 0x74, 0x8B, 0x71, 0x74, 0x89, 0x45,
        0xF0, 0x85, 0xC0, 0x0F, 0x84, 0x0E, 0x01, 0x00, 0x00, 0x85, 0xF6, 0x0F, 0x84, 0x06, 0x01, 0x00, 0x00, 0x8B, 0x78, 0x40, 0x8B,
        0x46, 0x40, 0x89};
    static const std::uint16_t kBroadGroup[] = {
        0x8B, 0x7A, 0x68, 0x85, 0xFF, 0x74, 0x05, 0x3B, 0x79, 0x68, 0x74, 0x7C, 0x0F, 0xB7, 0x79, 0x64, 0x66, 0x85, 0x7A, 0x60, 0x74,
        0x72, 0x66, 0x85, 0x7A, 0x62, 0x75, 0x6C, 0x0F, 0xB7, 0x52, 0x64, 0x66, 0x85, 0x51, 0x60, 0x74, 0x62, 0x66, 0x85, 0x51, 0x62,
        0x75, 0x5C, 0x50, 0xFF, 0x75, 0xE4, 0xE8};
    static const std::uint16_t kBroadCallback[] = {
        0x8B, 0x55, 0xF0, 0x0F, 0xB6, 0x46, 0x54, 0x0F, 0xB6, 0x4A, 0x54, 0x8B, 0x7D, 0x08, 0xC1, 0xE1, 0x05, 0x03, 0xC8, 0x8B, 0x44,
        0xCF, 0x24, 0x89, 0x45, 0xE4, 0x8B, 0x44, 0xCF, 0x28, 0x89, 0x45, 0xEC, 0x8B, 0x45, 0xE4, 0x85, 0xC0, 0x74, 0x1A, 0x83, 0x7E,
        0x40, 0x00, 0x74, 0x04, 0x56, 0x52, 0xEB, 0x02, 0x52, 0x56, 0x6A, 0x00, 0xFF, 0xD0};
    // DoesJointTrumpCollision: the second body's joints (+0x140) to the first, one that does not collide (+0x18C bit 0)
    static const std::uint16_t kJointTrumpCode[] = {
        0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x0C, 0x85, 0xC9, 0x74, 0x28, 0x8B, 0x89, 0x40, 0x01, 0x00, 0x00, 0x85, 0xC9, 0x74, 0x1A, 0x8B,
        0x55, 0x08, 0x39, 0x51, 0x04, 0x75, 0x0B, 0x8B, 0x01, 0xF6, 0x80, 0x8C, 0x01, 0x00, 0x00, 0x01, 0x74, 0x38, 0x8B, 0x49, 0x08,
        0x85, 0xC9, 0x75, 0xE9, 0x32, 0xC0, 0x5D, 0xC3};
    // AddBone: the bone geometry's primitive ([geometry]) given its instance's filter (+0x60 .. +0x68)
    static const std::uint16_t kBoneFilter[] = {0x8B, 0x86, 0x80, 0x1C, 0x00, 0x00, 0x8B, 0x55, 0xF8, 0x8B, 0x40, 0x68, 0x8B, 0x0A,
                                                0xC1, 0xE0, 0x04, 0x6A, 0x0F, 0x8B, 0x80, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x69, 0xC0,
                                                0xB0, 0x00, 0x00, 0x00, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x7E, 0x40,
                                                0x74, 0x66, 0x0F, 0xD6, 0x41, 0x60, 0x8B, 0x40, 0x7C, 0x89, 0x41, 0x68};
    const bool ok = Game::Matches(kActivate, kActivateHead, std::size(kActivateHead)) &&
                    Game::Matches(0x55F238, kActivateRagdollOf, std::size(kActivateRagdollOf)) && CallsTo(0x55F23F, kComponentRagdoll) &&
                    Game::Matches(0x55F266, kActivateParams, std::size(kActivateParams)) && CallsTo(0x55F2E7, kRagdollInit) &&
                    Game::Matches(0x570031, kInitParams, std::size(kInitParams)) &&
                    Game::Matches(0x560185, kBoneTuneStride, std::size(kBoneTuneStride)) &&
                    Game::Matches(0x560273, kClientBoneLink, std::size(kClientBoneLink)) && CallsTo(0x560237, kAddBone) &&
                    Game::Matches(0x56D8D2, kBoneTuneMassRadius, std::size(kBoneTuneMassRadius)) &&
                    Game::Matches(0x56D8F3, kBoneTuneMuJoint, std::size(kBoneTuneMuJoint)) &&
                    Game::Matches(0x56D9FA, kBoneTuneFrictionRead, std::size(kBoneTuneFrictionRead)) &&
                    Game::Matches(kAddBone, kAddBoneHead, std::size(kAddBoneHead)) &&
                    Game::Matches(0x55F43E, kAddBoneCount, std::size(kAddBoneCount)) &&
                    Game::Matches(0x55F528, kAddBoneInertia, std::size(kAddBoneInertia)) &&
                    Game::Matches(0x55F59C, kAddBoneSleep, std::size(kAddBoneSleep)) &&
                    Game::Matches(0x55F768, kAddBoneTail, std::size(kAddBoneTail)) && CallsTo(0x55F728, kSetClientData) &&
                    CallsTo(0x55F774, kAddGeometry) && Game::Matches(0x5D89A7, kGeometryLink, std::size(kGeometryLink)) &&
                    Game::Matches(kSetClientData, kClientData, std::size(kClientData)) &&
                    Game::Matches(0x5EC2ED, kBodyCentre, std::size(kBodyCentre)) &&
                    Game::Matches(0x5EDEE3, kBodyRotation, std::size(kBodyRotation)) && CallsTo(0x5EDEF5, kQuatToMatrix) &&
                    Game::Matches(0x5EFAE1, kSleepTest, std::size(kSleepTest)) &&
                    Game::Matches(kPairTest, kPairTestCode, std::size(kPairTestCode)) &&
                    Game::Matches(kInstallPairTest, kPairTestInstall, std::size(kPairTestInstall)) &&
                    Game::Points(0x7402B5, kPairTest) &&
                    Game::Matches(0x55F72D, kBoneFilter, std::size(kBoneFilter)) &&
                    Game::Matches(0x528B4B, kBroadPrimitives, std::size(kBroadPrimitives)) &&
                    Game::Matches(kBroadGroupTest, kBroadGroup, std::size(kBroadGroup)) && CallsTo(0x528C34, kJointTrumps) &&
                    Game::Matches(0x528C40, kBroadCallback, std::size(kBroadCallback)) && CallsTo(0x528C84, kAddToJob) &&
                    Game::Matches(kJointTrumps, kJointTrumpCode, std::size(kJointTrumpCode)) &&
                    CallsTo(0x5EE6A2, kCollideGeometries) && CallsTo(0x5EE861, kCollideGeometries);
    if (!ok) {
        g_status = "LC2.exe's ragdoll code is not as expected";
        Log::Write("Ragdoll: LC2.exe's ragdoll code is not as expected: LAU Ragdoll unavailable, the ragdolls are the game's own");
        return;
    }
    struct Hook {
        std::uint32_t at;
        void* detour;
        void** original;
        const char* name;
    };
    const Hook hooks[] = {
        {kPairTest, reinterpret_cast<void*>(&HookPairTest), reinterpret_cast<void**>(&g_originalPairTest), "the ragdolls' pair test"},
        {kActivate, reinterpret_cast<void*>(&HookActivate), reinterpret_cast<void**>(&g_originalActivate), "ActivateRagdoll"},
        {kAddBone, reinterpret_cast<void*>(&HookAddBone), reinterpret_cast<void**>(&g_originalAddBone), "Ragdoll::AddBone"},
    };
    int made = 0;
    for (const Hook& h : hooks) {
        void* target = reinterpret_cast<void*>(Game::At(h.at));
        if (MH_CreateHook(target, h.detour, h.original) != MH_OK) {
            for (int k = 0; k < made; ++k) MH_RemoveHook(reinterpret_cast<void*>(Game::At(hooks[k].at)));
            g_status = std::string("the hook on ") + h.name + " was not made";
            Log::Writef("Ragdoll: the hook on %s was not made: LAU Ragdoll unavailable", h.name);
            return;
        }
        ++made;
    }
    for (const Hook& h : hooks)
        if (MH_EnableHook(reinterpret_cast<void*>(Game::At(h.at))) != MH_OK) {
            for (const Hook& k : hooks) MH_RemoveHook(reinterpret_cast<void*>(Game::At(k.at)));
            g_status = std::string("the hook on ") + h.name + " was not enabled";
            Log::Writef("Ragdoll: the hook on %s was not enabled: LAU Ragdoll unavailable", h.name);
            return;
        }
    // (0.1.42) the broadphase's group test: a jump to the stub (which does the game's test itself)
    g_toMasks = Game::At(kBroadMasks);
    g_toJointTest = Game::At(kBroadJointTest);
    g_toSkip = Game::At(kBroadSkip);
    const bool limbs = WriteJump(Game::At(kBroadGroupTest), reinterpret_cast<const void*>(&BroadphaseGroupStub));
    if (!limbs)
        Log::Write("Ragdoll: the broadphase's group test (0x528C04) could not be changed: a ragdoll's own limbs still pass "
                   "through each other");
    Features::AddGameThreadTick(&Tick);
    g_available = true;
    g_status = "ready";
    Log::Writef("Ragdoll: ready (LAU Ragdoll %s, for the humanoid enemies too %s; at rest %.1f to %.1f s after they start; "
                "their own limbs %s)",
                g_lau.load() ? "on" : "off", g_lauEnemies.load() ? "on" : "off", g_restAfter, g_restBy,
                limbs ? "past the broadphase's group test (0x528C04)" : "not colliding");
}

bool Available() { return g_available; }

std::string Status() {
    if (!g_available) return g_status;
    char text[288];
    std::snprintf(text, sizeof(text),
                  "%s; %u ragdolls given LAU's (%u enemies'), %u the game's own, %u pairs of limbs colliding (%u broadphase "
                  "pairs), %u came to rest",
                  g_lau.load() ? (g_lauEnemies.load() ? "LAU Ragdoll on" : "LAU Ragdoll on (heroes only)") : "the game's own",
                  g_ragdollsTuned.load(), g_enemiesTuned.load(), g_ragdollsOwn.load(), g_pairsColliding.load(),
                  g_sameGroupPairs.load(), g_ragdollsSettled.load());
    return text;
}

bool LauRagdoll() { return g_lau.load(); }

void SetLauRagdoll(bool on) {
    g_lau = on;
    Settings::SetBool(L"Ragdoll", L"LauRagdoll", on);
    Log::Write(on ? "Ragdoll: LAU Ragdoll on (from the next ragdoll)" : "Ragdoll: LAU Ragdoll off (the next ragdoll is the game's own)");
}

}  // namespace Ragdoll
