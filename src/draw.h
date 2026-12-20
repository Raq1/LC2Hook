#pragma once
// (0.1.3) The Draw menu's world drawing, ROTTRFramework's (Draw instances, Draw markup, Draw skeletons): what LC2.exe has
// is read on the game's thread once a frame (after the world's update: the animation, the markup) into a snapshot the
// render thread draws over the game (ui.cpp, from the draw camera: Features::GetDrawCamera).
//   Instances: the game's live instance list (head 0x4ACE480, next +0xD2), each one's name, object (zone) ID, stream
//     unit and position.
//   Markup: the MarkupManager's ([0x4F59CAC]) static and dynamic boxes, each one's points (MarkUpBox::GetSegmentPos,
//     0x705470), type, enabled or not.
//   Skeletons: every instance with a HealthComponent and a skeleton (the players, enemies, animals): its
//     TransformComponent's world matrices (one a bone), its skeleton's parents and global bone IDs.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Draw {
void Init();   // after Features::Init (the game's thread and the players)
bool Available();
const char* Status();

// ---- Draw instances
struct InstanceLabel {
    float position[3]{};
    char name[96]{};
    std::uint32_t slot{};         // its slot in the instance array
    std::uint32_t objectId{};     // its object's zone ID (0: unknown)
    std::uint16_t streamUnit{};   // the stream unit it was born in
};
bool Instances();
void SetInstances(bool value);
float InstancesDistance();               // game units from the player (0.1.4); 0 = no limit ([Draw] InstancesDistance)
void SetInstancesDistance(float value);
const char* InstancesStatus();

// ---- Draw markup
struct MarkupLine {
    float a[3]{};
    float b[3]{};
    std::uint8_t type{};          // the box's markup type (MarkupTypeName)
    std::uint8_t flags{};         // kMarkup* below
    std::uint16_t box{};          // the box's index in the markup pool
};
constexpr std::uint8_t kMarkupDisabled = 1;   // the box's flags' bit 31 (disabled)
constexpr std::uint8_t kMarkupDynamic = 2;    // a dynamic box (moves with its instance)
const char* MarkupTypeName(int type);         // the game's (0x7FAD70); "Unknown" outside 0..24
bool MarkupAvailable();
bool Markup();
void SetMarkup(bool value);
float MarkupDistance();                       // game units from the player (0.1.4); 0 = no limit ([Draw] MarkupDistance)
void SetMarkupDistance(float value);
const char* MarkupStatus();

// ---- Draw skeletons (ROTTRFramework's SkeletonDraw options, [Draw] Skeleton*)
struct SkeletonOptions {
    bool enabled = false;
    int colorMode = 0;             // 0 one color, 1 one a character, 2 by depth in the chain
    float color[4]{0.25f, 1.0f, 0.55f, 0.95f};
    float thickness = 2.0f;        // pixels
    bool joints = true;
    float jointSize = 3.0f;        // pixels
    int labels = 0;                // 0 none, 1 index, 2 global ID, 3 both
    float labelDistance = 6.0f;    // m
    bool axes = false;
    float axisLength = 6.0f;       // cm
    bool names = true;
    bool player = true;            // the players of this machine
    bool npcs = true;              // the other characters
    bool fade = true;
    float distance = 60.0f;        // m; 0 = no limit
};
SkeletonOptions GetSkeletonOptions();
void SetSkeletonOptions(const SkeletonOptions& options, bool save = true);
bool SkeletonsAvailable();
const char* SkeletonsStatus();
struct Bone {
    float pos[3];
    float axis[3][3];       // the matrix's first three rows (unit length)
    int parent;             // -1 none, -2 not drawn
    int depth;
    std::uint16_t global;   // 0xFFFF: not in the skeleton's map
};
struct Character {
    int first = 0, count = 0;
    float head[3]{};
    float distance = 0.0f;  // from the player (0.1.4; the camera when there is none), game units
    bool player = false;
    char name[64]{};
};

// (0.1.9) For other modules, on the game's thread (Features' ticks) and only when Available(): every live instance with
// its object's zone ID (0 when it has none); an instance's object's zone ID and its object's own name (not a placement's)
void VisitLiveInstances(void (*fn)(std::uintptr_t instance, std::uint32_t objectId, void* context), void* context);
std::uint32_t ObjectIdOf(std::uintptr_t instance);
bool ObjectNameOf(std::uintptr_t instance, char* out, std::size_t size);
// (0.1.15) A bone's world position as the instance's TransformComponent holds it (+0x70: the matrices the game draws it
// with; bone 0 is a character's root, at its feet): any thread (reads under SEH), only when SkeletonsAvailable(). False
// when it has none.
bool BonePosition(std::uintptr_t instance, int bone, float out[3]);
// (0.1.32) The trace's reads: a bone's whole matrix (16 floats, row 3 the position) from the TransformComponent's
// matrices at +0x70 (or the dword at `pointerAt`, e.g. +0x78, TR2013's previous matrices +0x38 moved as +0x30 -> +0x70),
// and the component's raw dwords from +0x70 (count of them `count`, at most 16). Any thread; false when unreadable.
bool BoneMatrix(std::uintptr_t instance, int bone, float out[16], std::uint32_t pointerAt = 0x70);
bool TransformWords(std::uintptr_t instance, std::uint32_t out[], int count);

// The render thread: the latest snapshots (copied again when the version changes)
std::uint64_t Version();
// (0.1.4) where the snapshot's distances were measured from: the local player (true), else the camera
bool Focus(float out[3]);
void CopyInstances(std::vector<InstanceLabel>& out);
void CopyMarkup(std::vector<MarkupLine>& out);
void CopySkeletons(std::vector<Character>& characters, std::vector<Bone>& bones);
}  // namespace Draw
