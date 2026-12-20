#include "behind_camera.h"

#include "draw.h"
#include "features.h"
#include "game.h"
#include "log.h"
#include "overlay.h"
#include "settings.h"

#include <MinHook.h>
#include <windows.h>
#include <xinput.h>   // (its types; the game's own xinput1_3.dll is loaded at run time)

#include <malloc.h>   // (0.1.23) _aligned_malloc: the sphere

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>

// ---- what was found (LC2.exe Steam 1.1.240.4 file addresses; Rise of the Tomb Raider: TR2_x64_final's PDB names) ----
//
// The movement follows the camera: LC2.exe has TR2013's Player::UpdateInputToWorldspaceTransforms at 0xA3D930 (thiscall
// on the player controller, called at 0xA2C359). Unless its lock byte +0x7C4 holds the last one (after a camera cut,
// until she has moved away / the time is up), it copies the active camera's matrix (CameraManager::GetActiveCamera,
// 0x4F9C30, on the camera system [0x19757E8] for the controller's camera +0x2118) to the controller's +0x7D0 - +0x80F
// and its +0xAC to +0x810: the frame the movement keys and the left stick are turned into the world with.
// GetActiveCamera copies a camera manager's node +0x30 (0x4F9C72): the node holds the manager at +0x20 (0x4F9CF0 copies
// +0x370 = the manager's +0x350, 0x4F9DA0 +0x1D0 = its +0x1B0, the view builder's other two copies), so +0x30 is the
// manager's +0x10, where the main view builder (0x4F26D0) copies the record it made (0x4F2BB3, after 0x57FF30), the
// record the free camera and this camera write into. So the game moves her along this camera's view.
//
// Rise's exploration camera (ExplorationCameraController, its data pointer at +0x200 = dtp::ExplorationCamController):
// Reset3ptComponents (TR2 0x14081D390) and InitialPosition read three point sets of 0x28 bytes at +0x10 / +0x38 / +0x60
// (high, mid, low): +0 the pitch they stand for (degrees), +4 the dolly (distance), +8 the truck (x sideways, y forward,
// z up), +0x14 tilt, +0x18 pan, +0x1C roll, +0x20 the zoom (degrees; +0x358 0 = degrees, 1 = from the focal length +0x24
// and the film gate +0x360), blended by the camera's pitch (Do3PointInterpolations). Found in Rise's archives (Suite
// reader scratch bench: 445 such DTPs of 1100 bytes, the struct at +0x20): DTP 897 is the default (in the global .drm;
// 77512 - 77520 and the 2669xx - 2673xx ones are variants and level cameras). Its sets, in Rise's units (cm, as LC2.exe's):
//   high  pitch 80   dolly 120  truck (18, 15, 115)  tilt -5  zoom 60
//   mid   pitch 0    dolly 160  truck (18, 0, 120)   tilt 0   zoom 55
//   low   pitch -60  dolly 160  truck (18, 20, 214)  tilt 15  zoom 60
// The pitch is the camera's height round her (80 above, looking down; -60 below, looking up: the low set lifts the point
// it turns round so it stays above the ground). The zoom is the record's vertical field of view (cdc's camera +0xA0).
//
// (0.1.15) What it follows. In the world's update (0x75CD30) the game makes what it draws of each instance before the
// player moves: the instance pass 0x6EDF80 (0x75CE75: for every instance its drawable 0x3F4F970 and TransformComponent
// 0x131C990, the bone matrices the renderer uses) comes before the player controllers' update (0x75D8F0 at 0x75CEE5 and
// 0x75D072, AddMove 0xA0BEB0 under it) and the camera system's tick (0x75D1D7) after both; the render view (0x75C930 at
// 0x75D22C, the manager's +0x1B0) and the renderer (0x722070 at 0x75D352) after that. So her object's place (+0x10) at
// the camera's tick is a move ahead of the body drawn that frame, by a different amount each frame (her speed x the
// frame's time): 0.1.14 followed +0x10 and she shook on screen (the user: "Lara looks quite jittery during movement";
// from 2400 units away the game's own camera hides it). Rise's ExplorationCameraController::DoFocusPosition follows
// GetInstanceSegmentPosition(instance, segment +0x210: 0 by default, set in Construct) through damping filters. Here the
// point followed is the drawn root: bone 0 of her TransformComponent's world matrices (Draw::BonePosition); her skeleton
// (lc2_laracroft's DTP 54060, 238 bones, read with the Suite's reader) has bone 0 at her feet (0, 0, 0) and the hips
// (bone 1) at 88 cm, so it does not bob. +0x10 only when there is no skeleton, or bone 0 is farther than 3 m from it.
// A follow check (the log, while she moves, 15 lines): how far +0x10 and bone 0 moved between the camera's tick and the
// world update's end, and the gap between them at the tick.
//
// (0.1.16) Its clock. The 0.1.15 follow check: nothing moved after the camera (0.00), root and object the same place,
// but at a steady 60 frames a second (16.7 ms average) the longest gap between world updates was ~31 ms every second and
// the followed speed (step / real time between updates) spread +-85-92 % of its mean at every speed: the game's thread
// runs its frames in pairs (about 2.5 ms, then 31 ms apart; the renderer on its own thread shows them evenly). The game
// moves its world by its own frame time, the mean of its last 6 (0x7319A0: QueryPerformanceCounter microseconds in a ring
// of 6 at 0x52CCC7C, the mean x 3e-5 into 0x52CD348 / 0x52CD34C, in 30 Hz frames; TR2013's timer), so she moves the same
// each frame. 0.1.14 / 0.1.15 turned by the mouse's counts since the last frame and timed the stick and the height lag
// by real time: the turn per shown frame alternated small and large, and the view shook. Now every time step is the
// game's frame time (0x52CD348 / 30 s), and the mouse's turn is its rate over the same last 6 frames x that time (over
// time the same total turn).
//
// (0.1.17) The see-through silhouette (the user: "Whenever the player is obstructed by level geometry or collision,
// they're drawn as this red overlay. This should be disabled when the behind-Lara camera is enabled."): TOO's
// SeeThroughComponent (array 0x5E989E0, 0x220 bytes each, 0x1400 of them; handle table 0x5E4A740, 16 bytes a slot; found
// by the instance's handle +0x68 / +0x6C with 0x6F43E0, cdecl, as the instance pass does at 0x6EFA50). +0x1D0 its state
// (+0x14 enabled, +0x18 the fade's end). SetEnabled 0x8320B0 (thiscall: enabled, fade seconds; offline or the owner
// only): sets the state and, turned off, 0x83BF80 clears its timers and takes the effect off the drawable's entities.
// The game's own callers: its RPC handler 0x88E2B0 and the action-graph node 0x98D670 through 0x89B170 (which sends the
// RPC online). The instance pass calls 0x892030 for it each frame. While this camera is on, the followed player's is
// turned off with 0x8320B0 (and again if the game turns it on); turned back on when the camera is off or she changes,
// if it is still the one LC2Hook turned off.
// (0.1.17) Aiming (the user: "make it so the player always aims forward to where the camera is pointing - and just turn
// together with the camera"). The game reads the Windows cursor itself each frame (0x40B9D0: GetPhysicalCursorPos into
// 0xFA79DC / 0xFA79E0, ScreenToClient into 0xFA79D4 / 0xFA79D8, its window's 0xFA7A08), so its aim reticle is wherever
// the cursor is. While this camera has the mouse the cursor is put (SetPhysicalCursorPos, as the game's own 0x40A603) at
// the screen's middle when the middle's ray meets her ground (her feet's height) 1.5 - 40 m ahead of her, else at the
// screen point of her ground 15 m ahead along the camera; the camera's turn still comes from the raw input. The pad:
// the game's xinput1_3 XInputGetState hooked (its own calls; LC2Hook reads the real stick through the original): while
// this camera has the input, the game's right stick is held straight forward (camera-relative, as its movement) while
// the right trigger is down, and centred otherwise, so turning the camera does not swing her aim.
// (0.1.18) The user's video (0.1.17): looking steeply down she fired forward, at level views (the reticle at or a little
// below the screen's middle, the log's "her ground 15 m ahead") she turned to the camera and fired back at it. The game
// does not aim at the world point under the cursor (that would have been ahead in both); it aims along the cursor's
// direction from her on screen (as its right stick, screen up = away from the camera), measured from a point about her
// waist: the middle was above that point looking down and below it at level views. So the cursor is now put straight
// above her on screen (her waist's screen x, 12 % from the screen's top): always away from the camera, at any pitch.
// (0.1.18) The reticle (the user: "there is a cursor icon for a target, which constantly shows up in the middle"): the
// player HUD's reticle update 0xAD1C90 (thiscall, 3 arguments; called at 0xABBC09 and 0xABBF7C) ends in 0xAC5EC0, which
// first sets its clip (the GFx value at the HUD's +0x160: object interface, +0x164 type, +0x168 data) _visible = true
// through Scaleform's ObjectInterface::SetMember 0xBD1CC0 (thiscall: data, name, value, is a display object), every
// call. Hooked: after it, for the followed player's HUD (+0xE0 its player controller, +0x20B8 the instance) while this
// camera is on, the same clip's _visible is set false the same way; the game's next update shows it again once the
// camera is off.
// (0.1.19) Cutscenes (the user: "the cutscenes also use the behind-Lara camera, which makes all of them look broken and
// buggy. We should disable the camera for cutscenes and let it use the vanilla one."). The game's state variable
// player_camera_iscinecam (its getter at 0x924C02 in 0x924BA0) is the player's camera manager's byte +0xCF6
// (0x50FC10 on the camera system [0x19757E8] by her handle, then [manager +0xCF6]). The manager's update 0x502210 sets it
// (0x50246D) right after its second view (0x4F2BD0 at 0x50241A) and before its main view (0x4F26D0 at 0x5027E8): on
// while the current camera is one of its cinematic entries (the list it walks: 0x1D0 bytes an entry, +0x1C0 the id).
// The camera system's tick reads it too (0x503307). Now Apply leaves the record alone while the manager making the view
// has it on (the main view: this frame's; the second: the last frame's), and takes no input then (the mouse, the pad
// and the cursor are the game's); her camera resumes where it was when the cutscene ends.
// (0.1.20) That flag was not it (the user: "The cutscenes are still not using the vanilla camera"; the 0.1.19 log: no
// cutscene line, but at the cutscene two new camera managers began making views: F9D04300, F9D050C0, beside the level's
// F9CFFE40). A cutscene has camera managers of its own (managers are kept per owning instance: 0x50FC10 by an instance's
// handle), and Apply wrote every manager's view. Now Apply writes only the view of her gameplay camera manager: the one
// GetActiveCamera (0x4F9C30) gives for her controller's camera (+0x2118, as 0xA3D930 asks it for her movement): the
// camera system's [0x19757E8] hash (buckets [+0x2063FC], count +0x206408; a node: +0 next, +0x10 the camera, +0x20 the
// manager: its +0x10 is the node's +0x30 GetActiveCamera copies). Other managers' views are the game's. And while
// another manager's view is the one drawn (Features::DrawManager: the newest still making views, the Draw menu's rule),
// a cutscene is on screen: her camera takes no input (the mouse, the pad, the cursor are the game's). The cinematic flag
// (+0xCF6) is still honoured.
// (0.1.21) That broke the camera in play (the user: "the behind-Lara camera doesn't seem to work during gameplay either
// now"; the log: "her gameplay camera manager 50D4B250", every view-making manager (FA0AFE40 ...) left to the game). The
// GetActiveCamera node is no manager: it is a view of its own (the camera system's tick 0x502B80 updates every node first,
// 0x501ED0 on node +0x518, then every manager, 0x502210). A node blends a list of entries ([node+0x518] count, [+0x520]
// array, 0x1D0 bytes each: +0 / +4 the weight from / to, +0xC the time, +0x18 / +0x1C an owner instance's handle) and
// takes each entry's camera from that instance's manager (0x50FC10, which the view builders write); the renderer's view
// is node 0's (0x75C930 through 0x4F9DA0). In play node 0 has the level camera's manager; a cutscene adds its own
// managers' entries and blends to them. A manager in turn runs cameras: its entries (+0xA60, and the lists [+0xC38] x
// [+0xC30] and [+0xC48] x [+0xC40], 0x1D0 bytes each: +0x1C the camera, +0x1C4 active), cameras of the factory's types
// (0x501940; type 2, the one that follows the players, has the vtable 0xD44AF0 (its constructor 0x4ED900); type 7 a
// second factory 0x9D4F90 for LC2's own types 8 - 12). Now: Apply writes a manager's view only when the manager runs an
// active follow-players camera (type 2), and takes input only while that manager is node 0's top entry (the last entry
// weighing half or more): otherwise a cutscene (or another camera) is on screen and the view, the mouse, the pad and the
// cursor are the game's. (0.1.20's Features::DrawManager and PlayerControllerOf removed.)
//
// (0.1.23) Walls (the user: "make it so the camera collides with the level collision (or however Rise does it), so it
// doesn't clip while playing"). TR2013's cameras (SimpleCameraCollision / ExplorationCameraCollision::DoCollision; Rise's
// exploration camera works the same way) sweep a sphere with ProbeAndResolve (cdecl: out, from, to, radius, Geom*, the
// instance to ignore, filter flags): from + the direction x radius x 1.01 swept to `to` by CollisionSceneClient::Probe
// (gMultibodySystem +0x10), and on a hit `out` = from + the direction x (the hit's distance - radius - 0.01); true on a
// hit. Their chain: the focus point kept out of walls by probes from her body's segments, then the camera from it.
// LC2.exe has it at 0x9D51B0 (the same code: 1.01 at 0xD85B40, 0.01, the collision system [0x52CCC9C] +0x10, its Probe
// 0x55ADB0 with one more argument, 1); 42 calls, every camera's with the filter 0x2B524461 (TOO's cameras' own;
// TR2013's was 0xF52459A1). SimpleCameraCollision::Init's sphere (0x4FFB06: new 0x50 bytes, Geom's constructor 0x540A10
// (thiscall: the function table, the centre; it only fills in fields), GeomSphere's table 0xE4166C and vtable 0xD4661C,
// the radius at +0x40) is made the same way once here. Each view: the point it turns round probed from her hips (her root
// + 90 cm; pulled in under a ceiling or out of a wall beside her), then the camera along its view from that point; a hit
// brings it in at once, and it goes back out over 0.25 s (as a fraction of its distance, so looking up and down is not
// slowed). Radius 20 cm (LC2Hook.ini [Camera] BehindCollisionRadius), on by default ([Camera] BehindCollision, the
// General tab's checkbox).
namespace BehindCamera {
namespace {
constexpr std::uint32_t kInputTransform = 0xA3D930, kInputTransformRead = 0xA3DA87, kGetActiveCamera = 0x4F9C30,
                        kCameraCopy = 0x4ECA60, kViewCopy = 0x4F2BAC, kCameraAssign = 0x4EF440;
constexpr std::size_t kRecordPosition = 0x80, kRecordRotation = 0x90, kRecordFov = 0xA0, kInstancePosition = 0x10;
constexpr float kPi = 3.14159265358979f, kDegree = kPi / 180.0f;

struct PointSet {
    float pitch, dolly, truck[3], tilt, pan, roll, zoom;   // degrees, cm
};
// Rise's DTP 897 (above)
constexpr PointSet kHigh{80.0f, 120.0f, {18.0f, 15.0f, 115.0f}, -5.0f, 0.0f, 0.0f, 60.0f};
constexpr PointSet kMid{0.0f, 160.0f, {18.0f, 0.0f, 120.0f}, 0.0f, 0.0f, 0.0f, 55.0f};
constexpr PointSet kLow{-60.0f, 160.0f, {18.0f, 20.0f, 214.0f}, 15.0f, 0.0f, 0.0f, 60.0f};
constexpr float kStartPitch = 10.0f;                         // degrees above her when it starts
// (0.1.16) the user's defaults: Rise's mid set but 300 cm away and centred (no side offset)
constexpr float kDefaultDistance = 300.0f, kDefaultSide = 0.0f;
constexpr std::uint32_t kGameFrameTime = 0x52CD348;          // the game's frame time (its last 6 frames' mean), 30 Hz frames
// (0.1.36) The keyboard's stick (the user: "Lara's run still appears jittery"; the run traces 0.1.32 - 0.1.35: her facing
// lands on the PlayerSteering's target every frame, and that target, the input channel's world direction, swings
// +-1.8 degrees at random while only W is held and the camera's frame stays bit-identical: the player input object's
// axis 0 (the movement stick's x) is +-0.0314, axis 1 -1). The keyboard device turns the movement keys into a stick at
// 0x54BC00: one of 8 directions from the table 0xE41E18 (in turns), plus a random offset drawn each frame from its own
// generator (0xE42048, 64-bit multiplier 0x27BB2EE687B0B0FD through 0xD037A0): r x 0.01 - 0.005 turns (+-1.8 degrees),
// added at 0x54BF69 (addss xmm1, [ebp+8]: the offset + the direction), then sin / cos x 2 pi into the stick (0x54BF85 -).
// TR2013's steering turns her onto it within the frame, so from 3 m she sways; from the game's own camera it cannot be
// seen. (0.1.37) The offset must never be 0: Turn_DesiredDir (0x923B90) turns her only when the stick's value (the
// channel's +0x60, here the stick's angle) is not exactly 0, so 0.1.36's offset-free W gave 0 and she kept her old
// facing while running ("using W to move forward sometimes makes her slide"); the game itself swaps an exact 0 draw
// (the mantissa 0x800000) for 0.005 (0x54BF3B). While this camera is on, the draw's use is replaced by the game's own
// epsilon 1e-5 turns (0xD38C2C, 0.0036 degrees, never 0): at 0x54BF35, after the 1.0 the wrap needs is in xmm2,
// `movss xmm1, [0xD38C2C]; jmp 0x54BF69` (10 bytes), so the game's addss adds the direction; the generator still
// advances; the 10 bytes are the game's again when the camera is off. Switched on the game's thread.
constexpr std::uint32_t kKeyStickOffsetAdd = 0x54BF69, kKeyStickOffsetDraw = 0x54BF35, kGameEpsilon = 0xD38C2C;
constexpr int kMouseWindow = 6;                              // the game's own (0x7319A0's ring of 6)
constexpr float kSameFrameSeconds = 0.0005f;                 // two Applies closer than this: one frame's two views
constexpr float kStickYawSpeed = 3.0f, kStickPitchSpeed = 2.0f;   // radians a second, the stick all the way over
constexpr float kHeightLag = 0.12f;                          // seconds: her height followed a little late (jumps)
constexpr float kSnapDistance = 500.0f;                      // farther in one frame (a respawn): no lag
constexpr ULONGLONG kCaptureWindowMs = 250, kRawMouseRecentMs = 2000;
constexpr int kFollowBone = 0;                               // the root (Rise: segment 0)
constexpr float kMaxBoneGap = 300.0f;                        // bone 0 farther than this from +0x10: not hers this frame
constexpr int kFollowCheckLines = 10;
// (0.1.17) the see-through silhouette
constexpr std::uint32_t kSeeThroughLookup = 0x6F43E0, kSeeThroughTable = 0x5E4A740, kSeeThroughArray = 0x5E989E0,
                        kSeeThroughSetEnabled = 0x8320B0;
constexpr std::size_t kSeeThroughState = 0x1D0, kStateEnabled = 0x14;
// (0.1.18) the aim: the cursor straight above her waist on screen
constexpr float kAimReference = 100.0f;   // cm above her feet (her screen x is taken there)
constexpr float kAimTop = 0.12f;          // the cursor's height: this much of the screen from its top
// (0.1.18) the reticle
constexpr std::uint32_t kReticleUpdate = 0xAD1C90, kReticleShow = 0xAC5EC0, kSetMember = 0xBD1CC0, kVisibleName = 0xD98930;
constexpr std::size_t kHudController = 0xE0, kHudReticle = 0x160, kControllerInstance = 0x20B8;
// (0.1.19) the camera manager's cinematic camera flag (player_camera_iscinecam)
constexpr std::size_t kManagerCinematic = 0xCF6;
// (0.1.20) GetActiveCamera's hash on the camera system; (0.1.21) its nodes' entries, the managers' entries and cameras
constexpr std::uint32_t kCameraSystem = 0x19757E8, kFollowCameraVtable = 0xD44AF0;
constexpr std::size_t kCameraBuckets = 0x2063FC, kCameraBucketCount = 0x206408, kNodeCamera = 0x10, kNodeEntries = 0x518;
constexpr std::size_t kEntrySize = 0x1D0, kEntryFrom = 0x0, kEntryTo = 0x4, kEntryTime = 0xC, kEntryOwnerSlot = 0x18,
                      kEntryOwnerGeneration = 0x1C, kEntryCamera = 0x1C, kEntryActive = 0x1C4;
constexpr std::size_t kManagerEntry = 0xA60, kManagerList1 = 0xC38, kManagerList1Count = 0xC30, kManagerList2 = 0xC48,
                      kManagerList2Count = 0xC40;
constexpr std::size_t kSystemManagerTable = 0x10, kSystemManagers = 0x10 + 0x4E2A0, kManagerSize = 0xDC0, kManagerOwnIndex = 0xDB8,
                      kManagerOwnGeneration = 0xDBC;
constexpr std::uint32_t kInstanceSlots = 20000, kManagerCount = 0x200;
// (0.1.23) walls: the game's camera probe (TR2013's ProbeAndResolve) with its cameras' filter, and a sphere as theirs
constexpr std::uint32_t kProbeAndResolve = 0x9D51B0, kCollisionSystem = 0x52CCC9C, kGeomConstructor = 0x540A10,
                        kSphereFunctions = 0xE4166C, kSphereVtable = 0xD4661C, kCameraProbeFlags = 0x2B524461;
constexpr std::size_t kCollisionScene = 0x10, kSphereRadius = 0x40, kGeomSize = 0x50;
constexpr float kDefaultCollisionRadius = 20.0f;   // cm
constexpr float kBodyHeight = 90.0f;               // the probes start at her hips (bone 1 at 88 cm)
constexpr float kCollideOutTime = 0.25f;           // seconds: back out after a wall (in at once)
constexpr int kCollideLogLines = 10;
// (0.1.24) the shoulder view, and the game's mouse aim point set where the camera looks
constexpr float kShoulderSide = 50.0f;     // cm to her right
constexpr float kShoulderTime = 0.35f;     // seconds to move over (eased)
constexpr float kAimRange = 6000.0f;       // cm: how far the camera's look is probed
constexpr float kAimSphereRadius = 2.0f;   // cm
constexpr float kAimLead = 300.0f;         // cm: the point ahead of her the cursor's direction is taken to
constexpr std::uint32_t kMouseAimUpdate = 0x553160, kMouseAimPoint = 0x2089D40, kMouseAimGet = 0x54DEE0;
// (0.1.28) the shoulder view only while she shoots: the game's fire key held (ShootOrUseTool, action 8: 0x553160 asks
// 0x408750(8, any slot) each frame and keeps bit 2, held, in 0x1F548CE) or the pad's right trigger past XInput's threshold
constexpr std::uint32_t kFireHeld = 0x1F548CE, kActionState = 0x408750;
constexpr float kShoulderHold = 0.5f;      // seconds it stays over her shoulder after the last shot (bursts of taps)
constexpr int kShoulderLogLines = 6;

// (0.1.15) the placement (any thread: the menu sets it, the game's thread reads it)
std::atomic<float> g_distance{kDefaultDistance}, g_height{kMid.truck[2]}, g_side{kDefaultSide}, g_forward{kMid.truck[1]},
    g_fov{kMid.zoom}, g_tilt{kMid.tilt};

bool g_available = false;
std::string g_status = "not checked yet";
std::atomic_bool g_enabled{false};

// (0.1.23) walls
struct alignas(16) Vector4 {
    float v[4];
};
using ProbeAndResolveFn = bool(__cdecl*)(float* out, const float* from, const float* to, float radius, void* geom, void* ignore,
                                         std::uint32_t flags);
using GeomConstructorFn = void*(__thiscall*)(void* geom, const void* functions, const float* centre);
ProbeAndResolveFn g_probeAndResolve = nullptr;
std::uintptr_t g_collisionSystemRef = 0;
std::uint8_t* g_sphere = nullptr;
float g_collisionRadius = kDefaultCollisionRadius;
std::atomic_bool g_collide{true};
bool g_collideValid = false;       // (the game's thread from here)
float g_collideFraction = 1.0f;    // of the camera's distance it stands at after walls (eased back out)
bool g_probeFaulted = false;
bool g_wallLast = false, g_pivotWallLast = false;
int g_collideLogs = 0;

// (0.1.24) the shoulder view (any thread sets it; the game's thread eases it)
std::atomic_bool g_shoulder{false};
float g_shoulderBlend = 0.0f;   // 0 centred .. 1 over her shoulder
// (0.1.28) ... while she shoots
const volatile std::uint8_t* g_fireHeld = nullptr;   // the game's fire key held (0x1F548CE)
std::atomic_bool g_padFiring[XUSER_MAX_COUNT]{};     // each pad's right trigger as the game last read it
float g_sinceShot = kShoulderHold + 1.0f;            // seconds since the fire key or the trigger was last down
bool g_shootingLast = false;
int g_shoulderLogs = 0;
// (0.1.24) the aim: the game's mouse aim point (0x2089D40) set to where the camera looks
using MouseAimUpdateFn = void(__cdecl*)();
MouseAimUpdateFn g_mouseAimUpdate = nullptr;
float* g_mouseAimPoint = nullptr;
std::uint8_t* g_aimSphere = nullptr;
std::atomic_bool g_aimPointValid{false};
float g_aimPoint[3]{};
bool g_aimPointLogged = false;
// (0.1.29) her turn while firing: the stick (camera-relative: x right, y away from the camera) toward the aim point
constexpr std::uint32_t kMouseTurn = 0x2089D30;
constexpr float kAimTurnNear = 100.0f;   // cm: an aim point less far ahead of her than this turns her straight ahead
float* g_mouseTurn = nullptr;
std::atomic<float> g_aimStickX{0.0f}, g_aimStickY{1.0f};
std::atomic_bool g_aimStickValid{false};
bool g_aimTurnLogged = false;

// the camera (the game's thread)
bool g_seeded = false;
float g_yaw = 0.0f;          // radians, the free camera's convention (0 = +Y, turning toward +X)
float g_pitch = kStartPitch; // degrees: its height round her (the point sets' pitch)
float g_pivotZ = 0.0f;
float g_lastPlayer[3]{};
LARGE_INTEGER g_lastCounter{};
bool g_timerPrimed = false;
bool g_cursorPrimed = false;
POINT g_cursorCenter{};
bool g_mouseKindLogged = false;
bool g_followLogged = false;
bool g_followFromBone = false;
// (0.1.16) the game's clock and the mouse's last frames
std::uintptr_t g_gameFrameTime = 0;
struct MouseFrame {
    float x = 0.0f, y = 0.0f, seconds = 0.0f;
};
MouseFrame g_mouseFrames[kMouseWindow];
int g_mouseFrameNext = 0, g_mouseFrameCount = 0;
bool g_mouseRawLast = false;
bool g_rawEverSeen = false;   // (0.1.17) once the game's raw mouse input has been seen, the camera keeps to it

// (0.1.17) the see-through silhouette turned off by LC2Hook (the game's thread)
using SeeThroughLookupFn = void*(__cdecl*)(std::uint32_t slot, std::uint32_t generation);
using SeeThroughSetEnabledFn = void(__thiscall*)(void* component, bool enabled, float fade);
SeeThroughLookupFn g_seeThroughLookup = nullptr;
SeeThroughSetEnabledFn g_seeThroughSetEnabled = nullptr;
bool g_seeThroughOff = false;
std::uint32_t g_seeThroughSlot = 0, g_seeThroughGeneration = 0;
int g_seeThroughLogs = 0;

// (0.1.17) the aim's reticle (the game's thread)
bool g_aimLogged = false;
// (0.1.18) the reticle hidden: the HUD's reticle update hooked, Scaleform's SetMember
using ReticleUpdateFn = void(__thiscall*)(void* hud, std::uint32_t a, std::uint32_t b, std::uint32_t c);
using SetMemberFn = bool(__thiscall*)(void* objectInterface, void* data, const char* name, const void* value, bool displayObject);
ReticleUpdateFn g_reticleUpdate = nullptr;
SetMemberFn g_setMember = nullptr;
const char* g_visibleName = nullptr;
bool g_reticleHooked = false;
bool g_reticleLogged = false;
// (0.1.19) cutscenes
bool g_cinematicKnown = false;   // the flag's code checked
bool g_inCinematic = false;
int g_cinematicLogs = 0;
// (0.1.20) the camera system; (0.1.21) the follow-players camera's vtable, managers' views left alone, the screen's
std::uintptr_t g_cameraSystemRef = 0, g_followVtable = 0;
bool g_managersKnown = false;
bool g_otherOnScreen = false;
std::uintptr_t g_leftAlone[8]{};
float g_lastYaw = 0.0f, g_lastPitch = 0.0f;

// (0.1.15) the follow check (the game's thread): what the camera saw at its last Apply this frame, and per second
struct FollowSample {
    bool taken = false;
    bool bone = false;
    float object[3]{}, root[3]{}, followed[3]{};
    int views = 0;
    float turn = 0.0f;          // (0.1.16) degrees turned this frame
    float frameTime = 0.0f;     // the game's frame time used (s)
    float camera[3]{};          // (0.1.32) where the camera was put, and its view's yaw (radians)
    float viewYaw = 0.0f;
};
FollowSample g_sample;
struct FollowStats {
    int frames = 0, maxViews = 0, turning = 0;
    double objectAfter = 0.0, boneAfter = 0.0, gap = 0.0, step = 0.0, stepSq = 0.0, frameTime = 0.0, gameTime = 0.0, turn = 0.0,
           turnSq = 0.0;
    float objectAfterMax = 0.0f, boneAfterMax = 0.0f, gapMax = 0.0f, frameTimeMax = 0.0f, frameTimeMin = 1.0f;
    ULONGLONG startedAt = 0;
};
FollowStats g_stats;
int g_followLines = 0;
float g_lastFollowed[3]{};
bool g_lastFollowedValid = false;
LARGE_INTEGER g_checkCounter{};

// the mouse: the game's own raw input reads (GetRawInputData), its moves taken for this camera while it has them
using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
GetRawInputDataFn g_getRawInputData = nullptr;
std::atomic<long> g_mouseX{0}, g_mouseY{0};
std::atomic<ULONGLONG> g_captureUntil{0};      // the camera takes the mouse's moves until then (renewed each frame)
std::atomic<ULONGLONG> g_rawMouseSeen{0};
std::atomic_bool g_focusLost{false};

// the pad's right stick (the game's own XInput DLL)
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
XInputGetStateFn g_xinputGetState = nullptr;   // the original (LC2Hook's own reads)
bool g_padAimHooked = false;
std::atomic_bool g_padAimLogged{false};

// (0.1.17) the game's reads of the pad: while the camera has the input, its right stick is forward while the right
// trigger is down, centred otherwise (the real stick turns the camera)
std::atomic<std::uint32_t> g_traceLeftStick{0};   // (0.1.34) the trace: the left stick the game last read (x low, y high)

DWORD WINAPI HookXInputGetState(DWORD user, XINPUT_STATE* state) {
    const DWORD result = g_xinputGetState(user, state);
    if (result == ERROR_SUCCESS && state)
        g_traceLeftStick.store(std::uint32_t(std::uint16_t(state->Gamepad.sThumbLX)) |
                                   (std::uint32_t(std::uint16_t(state->Gamepad.sThumbLY)) << 16),
                               std::memory_order_relaxed);
    const bool firing = result == ERROR_SUCCESS && state && state->Gamepad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
    if (user < XUSER_MAX_COUNT) g_padFiring[user].store(firing, std::memory_order_relaxed);   // (0.1.28) the shoulder view
    if (result != ERROR_SUCCESS || !state || !g_enabled.load(std::memory_order_relaxed) ||
        GetTickCount64() > g_captureUntil.load(std::memory_order_relaxed))
        return result;
    // (0.1.29) toward where the camera looks (the mouse's turn's same stick), straight ahead when that is not known
    const bool toAim = g_aimStickValid.load(std::memory_order_acquire);
    const float sx = toAim ? g_aimStickX.load(std::memory_order_relaxed) : 0.0f;
    const float sy = toAim ? g_aimStickY.load(std::memory_order_relaxed) : 1.0f;
    state->Gamepad.sThumbRX = firing ? SHORT(std::lround(std::clamp(sx, -1.0f, 1.0f) * 32767.0f)) : 0;
    state->Gamepad.sThumbRY = firing ? SHORT(std::lround(std::clamp(sy, -1.0f, 1.0f) * 32767.0f)) : 0;
    if (firing && !g_padAimLogged.exchange(true)) Log::Write("3rd person camera: the pad aims her forward (right trigger down)");
    return result;
}
int g_padIndex = -1;
ULONGLONG g_padSearchAt = 0;

// (0.1.28) the shoulder view for the log
const char* ShoulderWhen() {
    if (!g_shoulder.load(std::memory_order_relaxed)) return "off";
    if (g_fireHeld && g_padAimHooked)
        return "on, 50 cm to her right while she shoots (the game's fire key 0x1F548CE or the pad's right trigger)";
    if (g_fireHeld) return "on, 50 cm to her right while she shoots (the game's fire key 0x1F548CE; the pad's trigger not hooked)";
    if (g_padAimHooked) return "on, 50 cm to her right while she shoots (the pad's right trigger only; the game's fire key not found)";
    return "on, but never used (neither the game's fire key nor the pad's trigger found)";
}

// (0.1.28) she shoots: the game's fire key or a pad's right trigger down now (the game's thread, once a frame)
bool FireDown(const char** what) {
    if (g_fireHeld && *g_fireHeld) {
        *what = "the fire key";
        return true;
    }
    for (const auto& pad : g_padFiring)
        if (pad.load(std::memory_order_relaxed)) {
            *what = "the pad's right trigger";
            return true;
        }
    return false;
}

UINT WINAPI HookGetRawInputData(HRAWINPUT input, UINT command, LPVOID data, PUINT size, UINT headerSize) {
    const UINT result = g_getRawInputData(input, command, data, size, headerSize);
    if (command != RID_INPUT || !data || result == UINT(-1) || result < sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) return result;
    auto* raw = static_cast<RAWINPUT*>(data);
    if (raw->header.dwType != RIM_TYPEMOUSE || (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return result;
    const ULONGLONG now = GetTickCount64();
    g_rawMouseSeen.store(now, std::memory_order_relaxed);
    if (now <= g_captureUntil.load(std::memory_order_relaxed) && (raw->data.mouse.lLastX || raw->data.mouse.lLastY)) {
        g_mouseX.fetch_add(raw->data.mouse.lLastX, std::memory_order_relaxed);
        g_mouseY.fetch_add(raw->data.mouse.lLastY, std::memory_order_relaxed);
        raw->data.mouse.lLastX = 0;   // (the game's cursor stays where it is; its buttons still reach it)
        raw->data.mouse.lLastY = 0;
    }
    return result;
}

bool ReadVector(std::uintptr_t address, float out[3]) {
    __try {
        const float* v = reinterpret_cast<const float*>(address);
        out[0] = v[0];
        out[1] = v[1];
        out[2] = v[2];
        return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float DeltaSeconds() {
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (!g_timerPrimed) {
        g_lastCounter = now;
        g_timerPrimed = true;
        return 0.0f;
    }
    const double seconds = double(now.QuadPart - g_lastCounter.QuadPart) / double(freq.QuadPart);
    g_lastCounter = now;
    return float(std::clamp(seconds, 0.0, 0.05));
}

// (0.1.16) the game's own frame time (s): the mean of its last 6 frames (0x52CD348, in 30 Hz frames); 0 when unknown
float GameFrameSeconds() {
    if (!g_gameFrameTime) return 0.0f;
    float frames = 0.0f;
    __try {
        frames = *reinterpret_cast<const float*>(g_gameFrameTime);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0.0f;
    }
    return std::isfinite(frames) && frames > 0.0f ? std::min(frames / 30.0f, 0.1f) : 0.0f;
}

float Lerp(float a, float b, float t) { return a + (b - a) * t; }

// Rise's Do3PointInterpolations: the mid set at pitch 0, the high one above, the low one below; (0.1.15) the menu's
// placement on top: the distance as a scale of Rise's dollies, the rest added to all three sets
PointSet Blend(float pitch) {
    const PointSet& end = pitch >= 0.0f ? kHigh : kLow;
    const float t = std::clamp(pitch / end.pitch, 0.0f, 1.0f);
    PointSet s{};
    s.pitch = pitch;
    s.dolly = Lerp(kMid.dolly, end.dolly, t);
    for (int i = 0; i < 3; ++i) s.truck[i] = Lerp(kMid.truck[i], end.truck[i], t);
    s.tilt = Lerp(kMid.tilt, end.tilt, t);
    s.pan = Lerp(kMid.pan, end.pan, t);
    s.roll = Lerp(kMid.roll, end.roll, t);
    s.zoom = Lerp(kMid.zoom, end.zoom, t);
    s.dolly *= std::max(g_distance.load(std::memory_order_relaxed), 0.0f) / kMid.dolly;
    s.truck[0] += g_side.load(std::memory_order_relaxed) - kMid.truck[0];
    s.truck[1] += g_forward.load(std::memory_order_relaxed) - kMid.truck[1];
    s.truck[2] += g_height.load(std::memory_order_relaxed) - kMid.truck[2];
    s.zoom = std::clamp(s.zoom + g_fov.load(std::memory_order_relaxed) - kMid.zoom, 5.0f, 150.0f);
    s.tilt += g_tilt.load(std::memory_order_relaxed) - kMid.tilt;
    return s;
}

float Distance(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}

// The point it follows: the drawn root (bone 0 of the TransformComponent's matrices), else her object's place
bool FollowPoint(std::uintptr_t instance, const float object[3], float out[3], float root[3], bool& fromBone) {
    fromBone = Draw::BonePosition(instance, kFollowBone, root) && Distance(root, object) <= kMaxBoneGap;
    std::memcpy(out, fromBone ? root : object, sizeof(float) * 3);
    return true;
}

// (0.1.32) The run trace (the user: "Lara's run still appears jittery"; the 0.1.31 video: the camera and the ground move
// evenly, her body steps sideways on every other frame, in bursts while the camera turns). Once a run of the game, the
// first time she runs while the camera turns, 360 of the game's frames are written to LC2Hook_trace.csv (the game's
// folder): on the game's thread after the world's update ("G"): the times, the camera's place and yaw, her root's place
// and yaw, how far bones 1 - 16 stand to the camera's right of her root (her body's twist and sway), the aim point, the
// TransformComponent's matrix pointers (+0x70 current, +0x78 previous) and words; and at each Present on the render
// thread ("P"): the same root and bones read live at that moment, from the current and the previous matrices.
constexpr int kTraceFrames = 360, kTraceBones = 16, kTraceRows = 1400;
struct TraceRow {
    char kind = 0;                    // 'G' the game's thread, 'P' Present
    double ms = 0.0;                  // since the trace began
    std::uint32_t frame = 0;          // the game's frame count (P: the last one done)
    float wallMs = 0.0f, gameMs = 0.0f, turn = 0.0f;
    float camera[3]{}, viewYaw = 0.0f;
    float root[3]{}, rootYaw = 0.0f, hipYaw = 0.0f;
    float side[kTraceBones]{};        // bones 1..16: to the camera's right of the root (cm)
    float previousRoot[3]{}, previousSide3 = 0.0f;
    float aim[3]{};
    std::uint32_t words[9]{};
    float object[3]{}, rotation[3]{};
    // (0.1.33) the steering's side (G rows): the game's two frame times, her instance's +0x30 - +0x4C, her controller's
    // PlayerSteering (+0x22D0: +4 / +8 its modes, +0x30 / +0x40 its target matrix's rows 0 and 1, +0xE0 the turn rate,
    // +0xD1 clamped, +0x120 / +0x160), the input's world vector (channel 0xEB: +0x40 its xyz, +0x60 its size) and the
    // movement frame's rows 0 and 1 (controller +0x7D0 / +0x7E0)
    float dt334 = 0.0f, ft348 = 0.0f;
    float instance30[8]{};
    std::uint32_t steerMode = 0, steerType = 0, clamped = 0;
    float target0[2]{}, target1[2]{}, rate = 0.0f, t120 = 0.0f, t160 = 0.0f;
    float input[3]{}, inputSize = 0.0f;
    float frame0[2]{}, frame1[2]{};
    // (0.1.34) what feeds the input channel: its record (base + 0xEB * 0x40 + 0x20 .. + 0x9F, 32 floats), the left stick
    // the game last read from XInput (any pad), the movement keys held (W A S D: bits 0 - 3), the Windows cursor and
    // where LC2Hook last put it
    float channel[32]{};
    std::int16_t leftX = 0, leftY = 0;
    std::uint32_t keys = 0;
    std::int32_t cursor[2]{}, placed[2]{};
    // (0.1.35) the player input object itself ([0x200F740 + its index * 4]; the index at the +0x238 record's +0x20): its
    // counts (+0 keys, +4 axes), the axes (+0x14: 0x30 bytes each, the first three floats of the first 24), the keys
    // (+0x10: 0x18 bytes each, the first two floats of the first 48), +0x60 - +0x8F and the +0x90 flag; and the game's
    // aim globals 0x2089D30 - 0x2089D4C
    std::uint32_t inputIndex = 0xFFFFFFFF, keyCount = 0, axisCount = 0, flag90 = 0;
    float axes[24][3]{};
    float keyValues[48][2]{};
    float vectors[12]{};
    float aimGlobals[8]{};
};
TraceRow g_trace[kTraceRows];
std::atomic<int> g_traceCount{0};
std::atomic<int> g_traceState{0};         // 0 waiting, 1 recording, 2 written (or given up)
std::atomic<std::uint32_t> g_traceFrame{0};
std::atomic<float> g_traceYaw{0.0f};      // the camera's view yaw at the last game frame (P rows' right)
std::atomic<std::uintptr_t> g_traceInstance{0};
bool g_traceWanted = false;   // (0.1.36) only when LC2Hook.ini [Debug] RunTrace=1 (the jitter found)
LARGE_INTEGER g_traceStart{}, g_traceLast{};
int g_traceGameRows = 0;
float g_traceLastRoot[3]{};

template <typename T> bool TraceRead(std::uintptr_t address, T& out) {
    __try {
        out = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// (0.1.33) the steering's side of a G row: her controller (0x79C8A90 + slot * 16 -> 0x7A16F00 + index * 0x310, as
// 0x923BC5 finds it), its PlayerSteering (+0x22D0) and movement frame (+0x7D0); her camera manager's input (0x50FD90's
// table 0x27EEAB0 -> 0x283CD50 + index * 0x260, +0x238; channel 0xEB, as CalcDesiredDir 0x904CC0 reads it)
void TraceSteering(std::uintptr_t instance, TraceRow& row) {
    // (the tables as the game's own code names them: 0x50FD90's two, 0x7319A0's store, 0x923BC5's controller lookup)
    static const bool known = Game::Points(0x50FDAB, 0x27EEAB0) && Game::Points(0x50FDD3, 0x283CD50) &&
                              Game::Points(0x731BB7, 0x52CD334) && Game::Points(0x731B30, 0x52CD348) &&
                              Game::Points(0x923BD3, 0x79C8A90) && Game::Points(0x923BDF, 0x7A16F00);
    if (!known) return;
    TraceRead(Game::At(0x52CD334), row.dt334);
    TraceRead(Game::At(0x52CD348), row.ft348);
    for (int i = 0; i < 8; ++i) TraceRead(instance + 0x30 + std::uintptr_t(i) * 4, row.instance30[i]);
    std::uint32_t slot = 0, generation = 0, index = 0;
    std::uintptr_t controller = 0;
    if (!TraceRead(instance + 0x68, slot) || !TraceRead(instance + 0x6C, generation) || slot >= 20000) return;
    if (TraceRead(Game::At(0x79C8A90) + std::uintptr_t(slot) * 16, index) && index < 4 &&
        TraceRead(Game::At(0x7A16F00) + std::uintptr_t(index) * 0x310, controller) && controller) {
        const std::uintptr_t steer = controller + 0x22D0;
        std::uint8_t clamped = 0;
        TraceRead(steer + 4, row.steerMode);
        TraceRead(steer + 8, row.steerType);
        TraceRead(steer + 0x30, row.target0[0]);
        TraceRead(steer + 0x34, row.target0[1]);
        TraceRead(steer + 0x40, row.target1[0]);
        TraceRead(steer + 0x44, row.target1[1]);
        TraceRead(steer + 0xE0, row.rate);
        TraceRead(steer + 0xD1, clamped);
        row.clamped = clamped;
        TraceRead(steer + 0x120, row.t120);
        TraceRead(steer + 0x160, row.t160);
        TraceRead(controller + 0x7D0, row.frame0[0]);
        TraceRead(controller + 0x7D4, row.frame0[1]);
        TraceRead(controller + 0x7E0, row.frame1[0]);
        TraceRead(controller + 0x7E4, row.frame1[1]);
    }
    std::uint32_t managerIndex = 0, managerGeneration = 0, ownIndex = 0, ownGeneration = 0;
    std::uintptr_t input = 0;
    const std::uintptr_t handle = Game::At(0x27EEAB0) + std::uintptr_t(slot) * 16;
    if (TraceRead(handle + 8, managerGeneration) && managerGeneration == generation && TraceRead(handle, managerIndex) &&
        managerIndex < 0x100) {
        const std::uintptr_t manager = Game::At(0x283CD50) + std::uintptr_t(managerIndex) * 0x260;
        if (TraceRead(manager + 0x250, ownIndex) && ownIndex == managerIndex && TraceRead(manager + 0x254, ownGeneration) &&
            ownGeneration == generation && TraceRead(manager + 0x238, input) && input) {
            const std::uintptr_t channel = input + 0xEB * 0x40;
            TraceRead(channel + 0x40, row.input[0]);
            TraceRead(channel + 0x44, row.input[1]);
            TraceRead(channel + 0x48, row.input[2]);
            TraceRead(channel + 0x60, row.inputSize);
            for (int i = 0; i < 32; ++i) TraceRead(channel + 0x20 + std::uintptr_t(i) * 4, row.channel[i]);   // (0.1.34)
            // (0.1.35) the player input object behind it
            static const bool inputTable = Game::Points(0x54EA55, 0x200F740) && Game::Points(0x5534FB, 0x2089D30);
            std::uint32_t index = 0;
            std::uintptr_t object = 0, axes = 0, keyArray = 0;
            if (inputTable && TraceRead(input + 0x20, index) && index < 4 &&
                TraceRead(Game::At(0x200F740) + std::uintptr_t(index) * 4, object) && object) {
                row.inputIndex = index;
                TraceRead(object, row.keyCount);
                TraceRead(object + 4, row.axisCount);
                TraceRead(object + 0x10, keyArray);
                TraceRead(object + 0x14, axes);
                for (std::uint32_t a = 0; axes && a < 24 && a < row.axisCount; ++a)
                    for (int k = 0; k < 3; ++k) TraceRead(axes + std::uintptr_t(a) * 0x30 + std::uintptr_t(k) * 4, row.axes[a][k]);
                for (std::uint32_t a = 0; keyArray && a < 48 && a < row.keyCount; ++a)
                    for (int k = 0; k < 2; ++k)
                        TraceRead(keyArray + std::uintptr_t(a) * 0x18 + std::uintptr_t(k) * 4, row.keyValues[a][k]);
                for (int k = 0; k < 12; ++k) TraceRead(object + 0x60 + std::uintptr_t(k) * 4, row.vectors[k]);
                std::uint8_t flag = 0;
                TraceRead(object + 0x90, flag);
                row.flag90 = flag;
            }
            if (inputTable)
                for (int k = 0; k < 8; ++k) TraceRead(Game::At(0x2089D30) + std::uintptr_t(k) * 4, row.aimGlobals[k]);
        }
    }
}

double TraceMs(const LARGE_INTEGER& now) {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    return double(now.QuadPart - g_traceStart.QuadPart) * 1000.0 / double(freq.QuadPart);
}

// a row's body: root and bones from the matrices at `pointerAt`, to the right of the view yaw
void TraceBody(std::uintptr_t instance, float viewYaw, TraceRow& row) {
    float m[16]{}, b[16]{};
    const float right[2] = {std::cos(viewYaw), -std::sin(viewYaw)};
    if (Draw::BoneMatrix(instance, 0, m)) {
        row.root[0] = m[12], row.root[1] = m[13], row.root[2] = m[14];
        row.rootYaw = std::atan2(m[1], m[0]) / kDegree;
        for (int i = 0; i < kTraceBones; ++i)
            if (Draw::BoneMatrix(instance, i + 1, b))
                row.side[i] = (b[12] - m[12]) * right[0] + (b[13] - m[13]) * right[1];
    }
    if (Draw::BoneMatrix(instance, 1, b)) row.hipYaw = std::atan2(b[1], b[0]) / kDegree;
    if (Draw::BoneMatrix(instance, 0, m, 0x78)) {
        row.previousRoot[0] = m[12], row.previousRoot[1] = m[13], row.previousRoot[2] = m[14];
        if (Draw::BoneMatrix(instance, 3, b, 0x78))
            row.previousSide3 = (b[12] - m[12]) * right[0] + (b[13] - m[13]) * right[1];
    }
    Draw::TransformWords(instance, row.words, 9);
}

std::mutex g_traceLock;

void TraceWrite() {
    const int count = std::min(g_traceCount.load(), kTraceRows);
    FILE* file = _wfopen((Game::Folder() + L"\\LC2Hook_trace.csv").c_str(), L"w");
    if (!file) {
        Log::Write("3rd person camera: the run trace could not be written (LC2Hook_trace.csv)");
        return;
    }
    std::fprintf(file, "kind,ms,frame,wall_ms,game_ms,turn,cam_x,cam_y,cam_z,view_yaw,root_x,root_y,root_z,root_yaw,hip_yaw");
    for (int i = 0; i < kTraceBones; ++i) std::fprintf(file, ",side%d", i + 1);
    std::fprintf(file, ",prev_root_x,prev_root_y,prev_root_z,prev_side3,aim_x,aim_y,aim_z");
    for (int i = 0; i < 9; ++i) std::fprintf(file, ",w%02X", 0x70 + i * 4);
    std::fprintf(file, ",obj_x,obj_y,obj_z,rot_0,rot_1,rot_2,dt334,ft348");
    for (int i = 0; i < 8; ++i) std::fprintf(file, ",i%02X", 0x30 + i * 4);
    std::fprintf(file, ",steer_mode,steer_type,t0x,t0y,t1x,t1y,rate,clamped,t120,t160,in_x,in_y,in_z,in_size,f0x,f0y,f1x,f1y");
    for (int i = 0; i < 32; ++i) std::fprintf(file, ",ch%02X", 0x20 + i * 4);
    std::fprintf(file, ",left_x,left_y,keys,cursor_x,cursor_y,placed_x,placed_y,in_index,key_count,axis_count,flag90");
    for (int a = 0; a < 24; ++a) std::fprintf(file, ",ax%d_0,ax%d_1,ax%d_2", a, a, a);
    for (int a = 0; a < 48; ++a) std::fprintf(file, ",key%d_0,key%d_1", a, a);
    for (int k = 0; k < 12; ++k) std::fprintf(file, ",v%02X", 0x60 + k * 4);
    for (int k = 0; k < 8; ++k) std::fprintf(file, ",g%02X", 0x30 + k * 4);
    std::fprintf(file, "\n");
    for (int r = 0; r < count; ++r) {
        const TraceRow& t = g_trace[r];
        std::fprintf(file, "%c,%.3f,%u,%.3f,%.3f,%.3f,%.2f,%.2f,%.2f,%.3f,%.2f,%.2f,%.2f,%.3f,%.3f", t.kind, t.ms, t.frame, t.wallMs,
                     t.gameMs, t.turn, t.camera[0], t.camera[1], t.camera[2], t.viewYaw / kDegree, t.root[0], t.root[1], t.root[2],
                     t.rootYaw, t.hipYaw);
        for (int i = 0; i < kTraceBones; ++i) std::fprintf(file, ",%.2f", t.side[i]);
        std::fprintf(file, ",%.2f,%.2f,%.2f,%.2f,%.1f,%.1f,%.1f", t.previousRoot[0], t.previousRoot[1], t.previousRoot[2],
                     t.previousSide3, t.aim[0], t.aim[1], t.aim[2]);
        for (int i = 0; i < 9; ++i) std::fprintf(file, ",%08X", t.words[i]);
        std::fprintf(file, ",%.2f,%.2f,%.2f,%.4f,%.4f,%.4f,%.6f,%.6f", t.object[0], t.object[1], t.object[2], t.rotation[0],
                     t.rotation[1], t.rotation[2], t.dt334, t.ft348);
        for (int i = 0; i < 8; ++i) std::fprintf(file, ",%.6f", t.instance30[i]);
        std::fprintf(file, ",%u,%u,%.6f,%.6f,%.6f,%.6f,%.6f,%u,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f", t.steerMode,
                     t.steerType, t.target0[0], t.target0[1], t.target1[0], t.target1[1], t.rate, t.clamped, t.t120, t.t160,
                     t.input[0], t.input[1], t.input[2], t.inputSize, t.frame0[0], t.frame0[1], t.frame1[0], t.frame1[1]);
        for (int i = 0; i < 32; ++i) std::fprintf(file, ",%.6f", t.channel[i]);
        std::fprintf(file, ",%d,%d,%u,%d,%d,%d,%d", t.leftX, t.leftY, t.keys, t.cursor[0], t.cursor[1], t.placed[0], t.placed[1]);
        std::fprintf(file, ",%d,%u,%u,%u", int(t.inputIndex), t.keyCount, t.axisCount, t.flag90);   // (0.1.35)
        for (int a = 0; a < 24; ++a) std::fprintf(file, ",%.6f,%.6f,%.6f", t.axes[a][0], t.axes[a][1], t.axes[a][2]);
        for (int a = 0; a < 48; ++a) std::fprintf(file, ",%.6f,%.6f", t.keyValues[a][0], t.keyValues[a][1]);
        for (int k = 0; k < 12; ++k) std::fprintf(file, ",%.6f", t.vectors[k]);
        for (int k = 0; k < 8; ++k) std::fprintf(file, ",%.6f", t.aimGlobals[k]);
        std::fprintf(file, "\n");
    }
    std::fclose(file);
    Log::Writef("3rd person camera: the run trace written (LC2Hook_trace.csv, %d rows: %d game frames)", count, g_traceGameRows);
}

void TraceTick(bool paused) {
    const int state = g_traceState.load();
    if (!g_traceWanted || state == 2 || paused || !g_sample.taken) return;
    const std::uintptr_t instance = Features::LocalPlayerInstance();
    if (!instance || !Draw::SkeletonsAvailable()) return;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (state == 0) {   // (it begins on a frame she runs and the camera turns)
        const float moved = std::sqrt((g_sample.root[0] - g_traceLastRoot[0]) * (g_sample.root[0] - g_traceLastRoot[0]) +
                                      (g_sample.root[1] - g_traceLastRoot[1]) * (g_sample.root[1] - g_traceLastRoot[1]));
        std::memcpy(g_traceLastRoot, g_sample.root, sizeof(g_traceLastRoot));
        if (!(moved > 4.0f && moved < 100.0f && g_sample.turn > 0.3f)) return;
        std::lock_guard<std::mutex> lock(g_traceLock);
        g_traceStart = now;
        g_traceLast = now;
        g_traceCount = 0;
        g_traceGameRows = 0;
        g_traceInstance = instance;
        g_traceState = 1;
        Log::Write("3rd person camera: the run trace began (she runs, the camera turns)");
    }
    {
        std::lock_guard<std::mutex> lock(g_traceLock);
        const int at = g_traceCount.load();
        if (at < kTraceRows) {
            TraceRow& row = g_trace[at];
            row = TraceRow{};
            row.kind = 'G';
            row.ms = TraceMs(now);
            LARGE_INTEGER freq{};
            QueryPerformanceFrequency(&freq);
            row.wallMs = float(double(now.QuadPart - g_traceLast.QuadPart) * 1000.0 / double(freq.QuadPart));
            row.gameMs = g_sample.frameTime * 1000.0f;
            row.turn = g_sample.turn;
            row.frame = g_traceFrame.load() + 1;
            std::memcpy(row.camera, g_sample.camera, sizeof(row.camera));
            row.viewYaw = g_sample.viewYaw;
            TraceBody(instance, g_sample.viewYaw, row);
            std::memcpy(row.aim, g_aimPoint, sizeof(row.aim));
            ReadVector(instance + kInstancePosition, row.object);
            ReadVector(instance + kInstancePosition + 0x10, row.rotation);
            TraceSteering(instance, row);   // (0.1.33)
            {   // (0.1.34) the input's sources
                const std::uint32_t stick = g_traceLeftStick.load(std::memory_order_relaxed);
                row.leftX = std::int16_t(stick & 0xFFFF);
                row.leftY = std::int16_t(stick >> 16);
                const int keys[4] = {'W', 'A', 'S', 'D'};
                for (int k = 0; k < 4; ++k)
                    if (GetAsyncKeyState(keys[k]) & 0x8000) row.keys |= 1u << k;
                POINT cursor{};
                GetPhysicalCursorPos(&cursor);
                row.cursor[0] = cursor.x, row.cursor[1] = cursor.y;
                row.placed[0] = g_cursorCenter.x, row.placed[1] = g_cursorCenter.y;
            }
            g_traceCount = at + 1;
        }
        g_traceLast = now;
        g_traceFrame = g_traceFrame.load() + 1;
        g_traceYaw = g_sample.viewYaw;
        ++g_traceGameRows;
    }
    if (g_traceGameRows >= kTraceFrames || g_traceCount.load() >= kTraceRows) {
        g_traceState = 2;
        TraceWrite();
    }
}

// (0.1.15) the follow check: after the world's update (Features' game-thread tick), what moved since the camera's Apply
void FollowCheckTick(bool paused) {
    if (paused || !g_sample.taken) return;
    FollowSample sample = g_sample;
    g_sample.taken = false;
    g_sample.views = 0;
    if (g_followLines >= kFollowCheckLines) return;
    const std::uintptr_t instance = Features::LocalPlayerInstance();
    float object[3]{}, root[3]{};
    if (!instance || !ReadVector(instance + kInstancePosition, object)) return;
    const bool bone = Draw::BonePosition(instance, kFollowBone, root);
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const float dt = g_checkCounter.QuadPart ? float(double(now.QuadPart - g_checkCounter.QuadPart) / double(freq.QuadPart)) : 0.0f;
    g_checkCounter = now;
    const float step = g_lastFollowedValid ? Distance(sample.followed, g_lastFollowed) : 0.0f;
    std::memcpy(g_lastFollowed, sample.followed, sizeof(g_lastFollowed));
    g_lastFollowedValid = true;
    if (dt <= 0.0f || dt > 0.25f) return;
    const float gameTime = sample.frameTime > 0.0f ? sample.frameTime : dt;
    if (step / gameTime < 50.0f) {   // (only while she moves)
        g_stats = FollowStats{};
        return;
    }
    FollowStats& st = g_stats;
    if (!st.frames) st.startedAt = GetTickCount64();
    const float objectAfter = Distance(object, sample.object);
    const float boneAfter = bone && sample.bone ? Distance(root, sample.root) : 0.0f;
    const float gap = sample.bone ? std::sqrt((sample.root[0] - sample.object[0]) * (sample.root[0] - sample.object[0]) +
                                              (sample.root[1] - sample.object[1]) * (sample.root[1] - sample.object[1]))
                                  : 0.0f;
    ++st.frames;
    st.maxViews = std::max(st.maxViews, sample.views);
    st.objectAfter += objectAfter;
    st.boneAfter += boneAfter;
    st.gap += gap;
    st.step += step;
    st.stepSq += double(step) * step;
    st.frameTime += dt;
    st.gameTime += gameTime;
    if (sample.turn > 0.0f) {
        ++st.turning;
        st.turn += sample.turn;
        st.turnSq += double(sample.turn) * sample.turn;
    }
    st.frameTimeMin = std::min(st.frameTimeMin, dt);
    st.objectAfterMax = std::max(st.objectAfterMax, objectAfter);
    st.boneAfterMax = std::max(st.boneAfterMax, boneAfter);
    st.gapMax = std::max(st.gapMax, gap);
    st.frameTimeMax = std::max(st.frameTimeMax, dt);
    if (GetTickCount64() - st.startedAt < 1000) return;
    const double n = st.frames, mean = st.step / n, spread = std::sqrt(std::max(0.0, st.stepSq / n - mean * mean));
    const double turnMean = st.turning ? st.turn / st.turning : 0.0,
                 turnSpread = st.turning ? std::sqrt(std::max(0.0, st.turnSq / st.turning - turnMean * turnMean)) : 0.0;
    ++g_followLines;
    Log::Writef("3rd person camera: follow check %d/%d (%s): %d frames, the game's thread %.1f - %.1f ms apart (%.1f average), "
                "the game's frame time %.1f ms; her step %.2f +- %.2f units a frame; turning on %d frames, %.3f +- %.3f degrees a "
                "frame; after the camera her object moved %.2f, her drawn root %.2f; root to object %.2f; %d view(s) a frame",
                g_followLines, kFollowCheckLines, sample.bone ? "root bone" : "object place", st.frames, 1000.0 * st.frameTimeMin,
                1000.0 * st.frameTimeMax, 1000.0 * st.frameTime / n, 1000.0 * st.gameTime / n, mean, spread, st.turning, turnMean,
                turnSpread, st.objectAfterMax, st.boneAfterMax, st.gapMax, st.maxViews);
    st = FollowStats{};
}

// the free camera's quaternion (yaw about Z, pitch up positive, roll), whose matrix row 1 is where it looks
void QuaternionFrom(float yaw, float pitch, float roll, float q[4]) {
    const float hy = yaw * 0.5f, hp = pitch * 0.5f, hr = roll * 0.5f;
    const float sy = std::sin(hy), cy = std::cos(hy), sp = std::sin(hp), cp = std::cos(hp), sr = std::sin(hr), cr = std::cos(hr);
    const float bx = cy * sp, by = -sy * sp, bz = -sy * cp, bw = cy * cp;
    q[0] = bx * cr - bz * sr;
    q[1] = bw * sr + by * cr;
    q[2] = bz * cr + bx * sr;
    q[3] = bw * cr - by * sr;
}

bool GameInFront() {
    HWND window = GetForegroundWindow();
    DWORD process = 0;
    if (window) GetWindowThreadProcessId(window, &process);
    return window && process == GetCurrentProcessId();
}

void DropInput() {
    g_mouseX.store(0, std::memory_order_relaxed);
    g_mouseY.store(0, std::memory_order_relaxed);
    g_cursorPrimed = false;
    g_mouseFrameCount = 0;
    g_mouseFrameNext = 0;
}

// (0.1.16) the mouse's turn this frame: its counts over the last 6 frames per second of them (the game's window) x the
// game's frame time, so each shown frame turns evenly though the game's thread runs its frames unevenly
void SmoothMouse(float countsX, float countsY, float seconds, float frameTime, float& outX, float& outY) {
    g_mouseFrames[g_mouseFrameNext] = MouseFrame{countsX, countsY, seconds};
    g_mouseFrameNext = (g_mouseFrameNext + 1) % kMouseWindow;
    g_mouseFrameCount = std::min(g_mouseFrameCount + 1, kMouseWindow);
    float x = 0.0f, y = 0.0f, time = 0.0f;
    for (int i = 0; i < g_mouseFrameCount; ++i) {
        x += g_mouseFrames[i].x;
        y += g_mouseFrames[i].y;
        time += g_mouseFrames[i].seconds;
    }
    if (time <= 1.0e-4f) {
        outX = countsX;
        outY = countsY;
        return;
    }
    outX = x / time * frameTime;
    outY = y / time * frameTime;
}

// the mouse's move since the last frame (raw input when the game reads it so, else the cursor kept in the middle)
void MouseMove(float& dx, float& dy) {
    // (0.1.17) once the game's raw mouse has been seen, kept to it (0.1.16 went back to the cursor whenever the mouse rested)
    g_rawEverSeen = g_rawEverSeen || GetTickCount64() - g_rawMouseSeen.load(std::memory_order_relaxed) < kRawMouseRecentMs;
    const bool raw = g_rawEverSeen;
    if (!g_mouseKindLogged || raw != g_mouseRawLast) {   // (0.1.16: also when it changes)
        g_mouseKindLogged = true;
        g_mouseRawLast = raw;
        Log::Writef("3rd person camera: the mouse turns it from %s", raw ? "the game's raw input (its own cursor held still)"
                                                                         : "the cursor (kept in the window's middle)");
    }
    if (raw) {
        dx = float(g_mouseX.exchange(0, std::memory_order_relaxed));
        dy = float(g_mouseY.exchange(0, std::memory_order_relaxed));
        g_cursorPrimed = false;
        return;
    }
    // (0.1.17) the cursor's move from where the aim put it last frame (PlaceReticle sets g_cursorCenter)
    POINT cursor{};
    GetPhysicalCursorPos(&cursor);
    if (g_cursorPrimed) {
        dx = float(cursor.x - g_cursorCenter.x);
        dy = float(cursor.y - g_cursorCenter.y);
    }
}

// (0.1.18) the aim: the game's cursor (the Windows cursor, which the game reads itself) straight above her on screen, so
// its direction from her on screen is always away from the camera (the game aims along that direction, as its right
// stick). f, r, u: the view's forward, right, up; c: the camera; feet: her root.
void PlaceReticle(const float c[3], const float f[3], const float r[3], const float u[3], float fov, const float feet[3],
                  const float* aim) {
    HWND window = GetForegroundWindow();
    RECT client{};
    if (!window || !GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) return;
    const float width = float(client.right), height = float(client.bottom), aspect = width / height;
    const float tanHalf = std::tan(fov * 0.5f);
    // a world point's place on screen (pixels; false behind the camera)
    auto project = [&](const float w[3], float& sx, float& sy) {
        const float p[3] = {w[0] - c[0], w[1] - c[1], w[2] - c[2]};
        const float z = p[0] * f[0] + p[1] * f[1] + p[2] * f[2];
        if (z < 1.0f || tanHalf < 1.0e-4f) return false;
        sx = ((p[0] * r[0] + p[1] * r[1] + p[2] * r[2]) / (z * tanHalf * aspect) + 1.0f) * 0.5f * width;
        sy = (1.0f - (p[0] * u[0] + p[1] * u[1] + p[2] * u[2]) / (z * tanHalf)) * 0.5f * height;
        return true;
    };
    // her screen x (at her waist); the middle when she is behind the camera
    const float waist[3] = {feet[0], feet[1], feet[2] + kAimReference};
    float wx = 0.5f * width, wy = 0.5f * height;
    if (!project(waist, wx, wy)) wx = 0.5f * width;
    float x = std::clamp(wx, 0.03f * width, 0.97f * width);
    const float top = kAimTop * height;
    // (0.1.24) toward where the camera looks (over her shoulder that is not straight up from her on screen): the cursor on
    // the screen line from her waist through a point 3 m ahead of her toward the aim point, at the same height as before
    if (aim) {
        float dx = aim[0] - waist[0], dy = aim[1] - waist[1];
        const float length = std::sqrt(dx * dx + dy * dy);
        float px = 0.0f, py = 0.0f;
        if (length > 1.0f) {
            const float ahead[3] = {waist[0] + dx / length * kAimLead, waist[1] + dy / length * kAimLead, waist[2]};
            if (project(waist, wx, wy) && project(ahead, px, py) && py < wy - 1.0f && wy > top)
                x = std::clamp(wx + (px - wx) * (top - wy) / (py - wy), 0.03f * width, 0.97f * width);
        }
    }
    POINT at{LONG(x), LONG(top)};
    ClientToScreen(window, &at);
    SetPhysicalCursorPos(at.x, at.y);   // (the game reads GetPhysicalCursorPos, then ScreenToClient)
    g_cursorCenter = at;
    g_cursorPrimed = true;
    if (!g_aimLogged)
        Log::Writef("3rd person camera: aims straight ahead (the game's cursor put above her on screen, at %ld, %ld; its "
                    "window %.0f x %.0f)", at.x, at.y, width, height);
    g_aimLogged = true;
}

// (0.1.24) after the game's mouse aim update (0x553160: the cursor's ray met with the flat plane at her waist into
// 0x2089D40; its on-screen direction from her into 0x2089D30, which turns her), the point set to where the camera
// looks while this camera has the mouse: the target picker (0xA3BA90, through 0x54DEE0) then looks along her aim from
// there in 3D, so targets above or below her (enemies on pillars) are found, and the game pitches her aim at them
// (0x924160 into the aim record's +0x4E4 / +0x4DC, player_aim_pitch).
void WriteAimPoint() {
    __try {
        g_mouseAimPoint[0] = g_aimPoint[0];
        g_mouseAimPoint[1] = g_aimPoint[1];
        g_mouseAimPoint[2] = g_aimPoint[2];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
// (0.1.29) her turn while she shoots: 0x553160 puts the cursor's on-screen direction from her waist (normalised, up
// positive) into 0x2089D30 while the fire key is held (else 0), and 0x5509A0 gives it to the game as the right stick's
// axes 0x10 / 0x11, which turn her camera-relative (x right, y away from the camera). The on-screen direction is not
// that: in perspective a line straight ahead of her leans toward the screen's middle once she is off it (the shoulder
// view), so she turned and fired to the right as the camera slid over. Now the stick toward the aim point in the world
// (Apply's g_aimStick), so her shots go where the screen's middle looks wherever the camera stands.
void WriteAimTurn() {
    if (!g_mouseTurn || !g_aimStickValid.load(std::memory_order_acquire)) return;
    __try {
        if (g_mouseTurn[0] == 0.0f && g_mouseTurn[1] == 0.0f) return;   // (not firing: the game turns her by nothing)
        g_mouseTurn[0] = g_aimStickX.load(std::memory_order_relaxed);
        g_mouseTurn[1] = g_aimStickY.load(std::memory_order_relaxed);
        g_mouseTurn[2] = 0.0f;
        g_mouseTurn[3] = 0.0f;
        if (!g_aimTurnLogged) {
            g_aimTurnLogged = true;
            Log::Writef("3rd person camera: her turn while firing set toward where the camera looks (0x2089D30: %.2f, %.2f)",
                        g_mouseTurn[0], g_mouseTurn[1]);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
void __cdecl HookMouseAimUpdate() {
    g_mouseAimUpdate();
    if (!g_enabled.load(std::memory_order_relaxed) || !g_aimPointValid.load(std::memory_order_acquire) ||
        g_captureUntil.load(std::memory_order_relaxed) < GetTickCount64())
        return;
    WriteAimPoint();
    WriteAimTurn();
}

// (0.1.18) the reticle: after the game's update of a player HUD's reticle, the followed player's hidden while the camera
// is on (its clip's _visible false, as the game itself sets it)
bool HideReticle(std::uintptr_t hud) {
    __try {
        const std::uintptr_t controller = *reinterpret_cast<const std::uintptr_t*>(hud + kHudController);
        if (!controller) return false;
        const std::uintptr_t instance = *reinterpret_cast<const std::uintptr_t*>(controller + kControllerInstance);
        if (!instance || instance != Features::LocalPlayerInstance()) return false;
        void* objectInterface = *reinterpret_cast<void* const*>(hud + kHudReticle);
        const std::uint32_t type = *reinterpret_cast<const std::uint32_t*>(hud + kHudReticle + 4);
        void* data = *reinterpret_cast<void* const*>(hud + kHudReticle + 8);
        if (!objectInterface || !data) return false;
        struct {
            void* objectInterface;
            std::uint32_t type;
            std::uint32_t value[2];   // (a bool's at +8; the union is 8 bytes)
            std::uint32_t aux;
        } hidden{nullptr, 2, {0, 0}, 0};   // GFx Value: a Boolean (type 2), false
        return g_setMember(objectInterface, data, g_visibleName, &hidden, (type & 0x8F) == 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall HookReticleUpdate(void* hud, void*, std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    g_reticleUpdate(hud, a, b, c);
    if (!g_enabled.load(std::memory_order_relaxed) || !g_setMember) return;
    if (HideReticle(reinterpret_cast<std::uintptr_t>(hud)) && !g_reticleLogged) {
        g_reticleLogged = true;
        Log::Write("3rd person camera: the aim's reticle hidden (its clip's _visible false after the game's update)");
    }
}

// (0.1.17) the see-through silhouette: the followed player's off while the camera is on, back on after (the game's thread)
void* SeeThroughOf(std::uint32_t slot, std::uint32_t generation) {
    if (!g_seeThroughLookup || !generation) return nullptr;
    __try {
        return g_seeThroughLookup(slot, generation);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
bool SeeThroughEnabled(void* component, bool& enabled) {
    __try {
        const std::uintptr_t state = *reinterpret_cast<const std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(component) + kSeeThroughState);
        if (!state) return false;
        enabled = *reinterpret_cast<const std::uint8_t*>(state + kStateEnabled) != 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool SetSeeThrough(void* component, bool enabled) {
    __try {
        g_seeThroughSetEnabled(component, enabled, 0.0f);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void RestoreSeeThrough() {
    if (!g_seeThroughOff) return;
    g_seeThroughOff = false;
    void* component = SeeThroughOf(g_seeThroughSlot, g_seeThroughGeneration);
    bool enabled = true;
    if (component && SeeThroughEnabled(component, enabled) && !enabled && SetSeeThrough(component, true) && g_seeThroughLogs < 20) {
        ++g_seeThroughLogs;
        Log::Writef("3rd person camera: her see-through silhouette back on (slot %u)", unsigned(g_seeThroughSlot));
    }
}
void SeeThroughTick(bool paused) {
    if (paused || !g_seeThroughSetEnabled) return;
    const std::uintptr_t instance = g_enabled.load(std::memory_order_relaxed) ? Features::LocalPlayerInstance() : 0;
    std::uint32_t slot = 0, generation = 0;
    if (instance) {
        __try {
            slot = *reinterpret_cast<const std::uint32_t*>(instance + 0x68);
            generation = *reinterpret_cast<const std::uint32_t*>(instance + 0x6C);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            slot = generation = 0;
        }
    }
    if (g_seeThroughOff && (slot != g_seeThroughSlot || generation != g_seeThroughGeneration)) RestoreSeeThrough();
    if (!generation) return;
    void* component = SeeThroughOf(slot, generation);
    bool enabled = false;
    if (!component || !SeeThroughEnabled(component, enabled) || !enabled) return;
    if (!SetSeeThrough(component, false)) return;
    bool still = true;
    if (!SeeThroughEnabled(component, still) || still) return;   // (online, not hers to change: left alone)
    if (!g_seeThroughOff && g_seeThroughLogs < 20) {
        ++g_seeThroughLogs;
        Log::Writef("3rd person camera: her see-through silhouette off (slot %u)", unsigned(slot));
    }
    g_seeThroughOff = true;
    g_seeThroughSlot = slot;
    g_seeThroughGeneration = generation;
}

// (0.1.36, 0.1.37) the keyboard stick's random offset: the game's epsilon in its place while this camera is on (the
// game's thread)
constexpr std::size_t kKeyOffsetPatchSize = 10;
std::uint8_t* g_keyOffsetSite = nullptr;                       // 0x54BF35
std::uint8_t g_keyOffsetOriginal[kKeyOffsetPatchSize]{};      // the game's bytes there
std::uint8_t g_keyOffsetSteady[kKeyOffsetPatchSize]{};        // movss xmm1, [epsilon]; jmp 0x54BF69
bool g_keyOffsetSteadyOn = false;
int g_keyOffsetLogs = 0;

bool SetCode(std::uint8_t* at, const std::uint8_t* bytes, std::size_t size) {
    DWORD old = 0;
    if (!VirtualProtect(at, size, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(at, bytes, size);
    VirtualProtect(at, size, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, size);
    return true;
}

void KeyOffsetTick() {
    if (!g_keyOffsetSite) return;
    const bool steady = g_available && g_enabled.load(std::memory_order_relaxed);
    if (steady == g_keyOffsetSteadyOn) return;
    if (!SetCode(g_keyOffsetSite, steady ? g_keyOffsetSteady : g_keyOffsetOriginal, kKeyOffsetPatchSize)) return;
    g_keyOffsetSteadyOn = steady;
    if (g_keyOffsetLogs < 6) {
        ++g_keyOffsetLogs;
        Log::Write(steady ? "3rd person camera: the keyboard's movement direction with the game's epsilon (1e-5 turns) in place of "
                            "its random +-1.8 degree offset (0x54BF35)"
                          : "3rd person camera: the keyboard's random offset back as the game has it (0x54BF35)");
    }
}

void GameThreadTick(bool paused) {
    KeyOffsetTick();     // (0.1.36)
    TraceTick(paused);   // (0.1.32: before the follow check takes the sample)
    FollowCheckTick(paused);
    SeeThroughTick(paused);
}

// the right stick, -1 .. 1 past the dead zone (the first pad connected)
void StickMove(float& x, float& y) {
    x = y = 0.0f;
    if (!g_xinputGetState) return;
    const ULONGLONG now = GetTickCount64();
    XINPUT_STATE state{};
    if (g_padIndex < 0) {
        if (now < g_padSearchAt) return;
        g_padSearchAt = now + 2000;
        for (DWORD i = 0; i < 4 && g_padIndex < 0; ++i)
            if (g_xinputGetState(i, &state) == ERROR_SUCCESS) g_padIndex = int(i);
        if (g_padIndex < 0) return;
    }
    if (g_xinputGetState(DWORD(g_padIndex), &state) != ERROR_SUCCESS) {
        g_padIndex = -1;
        return;
    }
    auto axis = [](SHORT value) {
        const float v = float(value), dead = float(XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
        if (std::fabs(v) <= dead) return 0.0f;
        return std::clamp((std::fabs(v) - dead) / (32767.0f - dead), 0.0f, 1.0f) * (v < 0.0f ? -1.0f : 1.0f);
    };
    x = axis(state.Gamepad.sThumbRX);
    y = axis(state.Gamepad.sThumbRY);
}

void Seed(const std::uint8_t* record, const float player[3]) {
    const auto* q = reinterpret_cast<const float*>(record + kRecordRotation);
    const auto* at = reinterpret_cast<const float*>(record + kRecordPosition);
    // the direction the game's camera looks (its matrix's row 1): this camera starts facing the same way
    const float fx = 2.0f * (q[0] * q[1] - q[2] * q[3]), fy = 1.0f - 2.0f * (q[0] * q[0] + q[2] * q[2]);
    g_yaw = (std::fabs(fx) + std::fabs(fy) > 1.0e-4f) ? std::atan2(fx, fy) : 0.0f;
    g_pitch = kStartPitch;
    g_lastYaw = g_yaw;
    g_lastPitch = g_pitch;
    g_pivotZ = player[2];
    std::memcpy(g_lastPlayer, player, sizeof(g_lastPlayer));
    g_timerPrimed = false;
    DropInput();
    g_seeded = true;
    const float dx = at[0] - player[0], dy = at[1] - player[1], dz = at[2] - player[2];
    const float* lens = reinterpret_cast<const float*>(record + kRecordFov);
    Log::Writef("3rd person camera: behind the player at (%.1f, %.1f, %.1f), facing as the game's camera (yaw %.1f degrees, "
                "%.0f units from her; its field of view %.1f degrees, record +0xA4 %.3f, +0xA8 %.3f, +0xAC %.3f)",
                player[0], player[1], player[2], g_yaw / kDegree, std::sqrt(dx * dx + dy * dy + dz * dz), lens[0] / kDegree,
                lens[1], lens[2], lens[3]);
}

// one of LC2.exe's calls: the call at fileAddress goes to target
bool CallsTo(std::uint32_t fileAddress, std::uint32_t target) {
    const std::uint16_t call[] = {0xE8};
    if (!Game::Matches(fileAddress, call, 1)) return false;
    std::int32_t distance = 0;
    std::memcpy(&distance, reinterpret_cast<const void*>(Game::At(fileAddress + 1)), sizeof(distance));
    return Game::At(fileAddress) + 5 + distance == Game::At(target);
}

// (0.1.23) the game's camera probe: a sphere swept from `from` to `to` against what its cameras collide with; on a hit
// `out` is where the sphere stops short of it. Not while its collision scene is missing (loading); a fault turns walls off.
bool ProbeGuarded(float* out, const float* from, const float* to, std::uintptr_t ignore, float radius, void* sphere) {
    __try {
        const std::uintptr_t system = *reinterpret_cast<const std::uintptr_t*>(g_collisionSystemRef);
        if (!system || !*reinterpret_cast<const std::uintptr_t*>(system + kCollisionScene)) return false;
        return g_probeAndResolve(out, from, to, radius, sphere, reinterpret_cast<void*>(ignore), kCameraProbeFlags);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_probeFaulted = true;
        return false;
    }
}

// (0.1.24: the sphere a parameter: the camera's 20 cm one, or the aim's 2 cm one)
bool Probe(float* out, const float* from, const float* to, std::uintptr_t ignore, float radius = 0.0f, void* sphere = nullptr) {
    if (g_probeFaulted) return false;
    if (!sphere) {
        sphere = g_sphere;
        radius = g_collisionRadius;
    }
    const bool hit = ProbeGuarded(out, from, to, ignore, radius, sphere);
    if (g_probeFaulted) Log::Write("3rd person camera: the game's camera probe (0x9D51B0) faulted: walls off until LC2 restarts");
    return hit && std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

// (0.1.23) the camera kept out of walls, as Rise's and TR2013's cameras do: the point it turns round probed from her hips
// (kept under a ceiling, out of a wall beside her), then the camera from that point back along its view to the first
// wall; in at once, back out over kCollideOutTime (as a fraction of its distance: looking up or down is not slowed)
void Collide(std::uintptr_t instance, const float player[3], const float pivot[3], const float forward[3], float distance,
             float dt, float camera[3]) {
    Vector4 body{{player[0], player[1], player[2] + kBodyHeight, 0.0f}}, point{{pivot[0], pivot[1], pivot[2], 0.0f}}, hit{};
    const bool pivotWall = Probe(hit.v, body.v, point.v, instance);
    if (pivotWall) std::memcpy(point.v, hit.v, sizeof(float) * 3);
    float fraction = 1.0f;
    bool wall = false;
    if (distance > 1.0f) {
        const Vector4 want{{point.v[0] - forward[0] * distance, point.v[1] - forward[1] * distance, point.v[2] - forward[2] * distance, 0.0f}};
        if (Probe(hit.v, point.v, want.v, instance)) {
            const float reach = -((hit.v[0] - point.v[0]) * forward[0] + (hit.v[1] - point.v[1]) * forward[1] +
                                  (hit.v[2] - point.v[2]) * forward[2]);
            fraction = std::clamp(reach / distance, 0.0f, 1.0f);
            wall = true;
        }
    }
    if (!g_collideValid || fraction < g_collideFraction) g_collideFraction = fraction;
    else if (dt > 0.0f) g_collideFraction += (fraction - g_collideFraction) * (1.0f - std::exp(-dt / kCollideOutTime));
    g_collideValid = true;
    const float d = distance * std::min(g_collideFraction, fraction);
    for (int i = 0; i < 3; ++i) camera[i] = point.v[i] - forward[i] * d;
    if ((wall != g_wallLast || pivotWall != g_pivotWallLast) && g_collideLogs < kCollideLogLines) {
        ++g_collideLogs;
        const float moved = Distance(point.v, pivot);
        if (wall && pivotWall)
            Log::Writef("3rd person camera: a wall: in to %.0f cm of %.0f (the point it turns round moved %.0f cm out of one)",
                        distance * fraction, distance, moved);
        else if (wall)
            Log::Writef("3rd person camera: a wall: in to %.0f cm of %.0f", distance * fraction, distance);
        else if (pivotWall)
            Log::Writef("3rd person camera: the point it turns round moved %.0f cm out of a wall or ceiling", moved);
        else
            Log::Write("3rd person camera: clear of walls: back out");
    }
    g_wallLast = wall;
    g_pivotWallLast = pivotWall;
}
}  // namespace

void Init() {
    // the movement's camera frame (0xA3D930's read of the active camera), GetActiveCamera's copy of the manager's +0x10,
    // the main view builder's copy of its record there
    static const std::uint16_t kTransformStart[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55,
                                                    0x8B, 0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x81, 0xEC, 0xAC, 0x01,
                                                    0x00, 0x00, 0x56, 0x8B, 0xF1, 0x80, 0xBE, 0xC4, 0x07, 0x00, 0x00, 0x00};
    static const std::uint16_t kTransformRead[] = {0xFF, 0xB6, 0x18, 0x21, 0x00, 0x00, 0x8D, 0x85, 0x60, 0xFE, 0xFF, 0xFF, 0x50, 0xE8,
                                                   0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x7E, 0x00, 0x66, 0x0F, 0xD6, 0x86,
                                                   0xD0, 0x07, 0x00, 0x00};
    static const std::uint16_t kActiveCamera[] = {0x55, 0x8B, 0xEC, 0x56, 0x8B, 0x75, 0x0C, 0x33, 0xD2, 0x8B, 0xC6, 0xF7, 0xB1,
                                                  0x08, 0x64, 0x20, 0x00, 0x8B, 0x81, 0xFC, 0x63, 0x20, 0x00};
    static const std::uint16_t kActiveCameraCopy[] = {0x8B, 0x4D, 0x08, 0x83, 0xC0, 0x30, 0x50, 0xE8};
    static const std::uint16_t kViewCopyToManager[] = {0x8D, 0x85, 0x20, 0xFE, 0xFF, 0xFF, 0x50, 0x8D, 0x4E, 0x10, 0xE8};
    const bool code = Game::Matches(kInputTransform, kTransformStart, std::size(kTransformStart)) &&
                      Game::Matches(kInputTransformRead, kTransformRead, std::size(kTransformRead)) &&
                      CallsTo(0xA3DA94, kGetActiveCamera) &&
                      Game::Matches(kGetActiveCamera, kActiveCamera, std::size(kActiveCamera)) &&
                      Game::Matches(0x4F9C6F, kActiveCameraCopy, std::size(kActiveCameraCopy)) && CallsTo(0x4F9C76, kCameraCopy) &&
                      Game::Matches(kViewCopy, kViewCopyToManager, std::size(kViewCopyToManager)) && CallsTo(0x4F2BB6, kCameraAssign);
    if (!code) {
        g_status = "LC2.exe differs at the movement's camera (0xA3D930, 0x4F9C30, 0x4F2BAC; another build?)";
        Log::Write("3rd person camera: unavailable: " + g_status);
        return;
    }
    if (!Features::FreeCameraAvailable()) {
        g_status = "needs the free camera's hook of the camera views (" + Features::FreeCameraStatus() + ")";
        Log::Write("3rd person camera: unavailable: " + g_status);
        return;
    }
    // (0.1.16) the game's frame time: 0x7319A0 stores the mean of its last 6 frames x 3e-5 (0xD64748) at 0x52CD348
    static const std::uint16_t kFrameTimeStore[] = {0xF3, 0x0F, 0x10, 0x45, 0xF0, 0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                                    0xF3, 0x0F, 0x11, 0x05};
    static const std::uint16_t kFrameTimeScale[] = {0xF3, 0x0F, 0x59, 0x05};
    if (Game::Matches(0x731B21, kFrameTimeStore, std::size(kFrameTimeStore)) && Game::Points(0x731B30, kGameFrameTime) &&
        Game::Matches(0x731B02, kFrameTimeScale, std::size(kFrameTimeScale)) && Game::Points(0x731B06, 0xD64748))
        g_gameFrameTime = Game::At(kGameFrameTime);
    // the mouse: the game's raw input reads (user32's GetRawInputData)
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        void* target = reinterpret_cast<void*>(GetProcAddress(user32, "GetRawInputData"));
        if (target && MH_CreateHook(target, reinterpret_cast<void*>(&HookGetRawInputData), reinterpret_cast<void**>(&g_getRawInputData)) == MH_OK &&
            MH_EnableHook(target) != MH_OK)
            g_getRawInputData = nullptr;
    }
    // the pad: the game's own XInput (it loads xinput1_3.dll); (0.1.17) its XInputGetState hooked for the aim, LC2Hook's
    // own reads through the original
    HMODULE xinput = LoadLibraryW(L"xinput1_3.dll");
    if (!xinput) xinput = LoadLibraryW(L"xinput1_4.dll");
    if (xinput) {
        void* target = reinterpret_cast<void*>(GetProcAddress(xinput, "XInputGetState"));
        if (target && MH_CreateHook(target, reinterpret_cast<void*>(&HookXInputGetState), reinterpret_cast<void**>(&g_xinputGetState)) == MH_OK &&
            MH_EnableHook(target) == MH_OK)
            g_padAimHooked = true;
        else
            g_xinputGetState = reinterpret_cast<XInputGetStateFn>(target);
    }
    // (0.1.19) the cinematic camera flag: the manager's update stores it (0x50246D: mov [esi+0xCF6], al after setne) and
    // player_camera_iscinecam's getter reads it (0x924C44: mov al, [eax+0xCF6] after 0x50FC10)
    static const std::uint16_t kCinematicStore[] = {0x0F, 0x95, 0xC0, 0x88, 0x86, 0xF6, 0x0C, 0x00, 0x00};
    static const std::uint16_t kCinematicRead[] = {0x85, 0xC0, 0x74, 0x0D, 0x8A, 0x80, 0xF6, 0x0C, 0x00, 0x00};
    g_cinematicKnown = Game::Matches(0x50246A, kCinematicStore, std::size(kCinematicStore)) &&
                       Game::Matches(0x924C40, kCinematicRead, std::size(kCinematicRead)) && CallsTo(0x924C3B, 0x50FC10);
    // (0.1.20) the camera system's global, as 0xA3D930 reads it before GetActiveCamera (0xA3DA72: mov ecx, [0x19757E8])
    static const std::uint16_t kSystemLoad[] = {0x8B, 0x0D};
    if (Game::Matches(0xA3DA72, kSystemLoad, std::size(kSystemLoad)) && Game::Points(0xA3DA74, kCameraSystem))
        g_cameraSystemRef = Game::At(kCameraSystem);
    // (0.1.21) the follow-players camera's vtable (0x4ED900 sets it at 0x4ED90B after its base 0x4ED6C0), the managers'
    // entries as the main view builder reads them (+0xA60 at 0x4F2725, [+0xC38] at 0x4F2750 x +0xC30 at 0x4F276D, [+0xC48]
    // at 0x4F2790 x +0xC40 at 0x4F27A8; active +0x1C4 and the camera +0x1C at 0x4F2849), the nodes' entries (0x501ED0:
    // [+0] count, [+8] array, 0x1D0; node +0x518 at 0x502C66; the owner's handle +0x18 / +0x1C into 0x50FC10 at 0x501FC9),
    // the managers by handle (0x50FC10: the table at the system's +0x10, the managers at +0x4E2A0 from it, 0xDC0 each,
    // their own index / generation at +0xDB8 / +0xDBC)
    static const std::uint16_t kFollowCtor[] = {0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xC7, 0x06};
    static const std::uint16_t kEntryBase[] = {0x8D, 0x86, 0x60, 0x0A, 0x00, 0x00};
    static const std::uint16_t kList1[] = {0x8B, 0x86, 0x38, 0x0C, 0x00, 0x00, 0x03, 0xC2};
    static const std::uint16_t kList1Count[] = {0x3B, 0x86, 0x30, 0x0C, 0x00, 0x00};
    static const std::uint16_t kList2[] = {0x8B, 0x86, 0x48, 0x0C, 0x00, 0x00};
    static const std::uint16_t kList2Count[] = {0x3B, 0x96, 0x40, 0x0C, 0x00, 0x00};
    static const std::uint16_t kEntryCameraRead[] = {0x80, 0xBA, 0xC4, 0x01, 0x00, 0x00, 0x00, 0x89, 0x82, 0xC8, 0x00, 0x00, 0x00,
                                                     0x74, 0x0B, 0x8B, 0x4A, 0x1C, 0x8B, 0x11, 0xFF, 0x52, 0x2C};
    static const std::uint16_t kNodeEntriesRead[] = {0x8B, 0xF9, 0x8B, 0x07, 0x8B, 0x57, 0x08, 0x69, 0xC0, 0xD0, 0x01, 0x00, 0x00};
    static const std::uint16_t kNodeUpdate[] = {0x8D, 0x8E, 0x18, 0x05, 0x00, 0x00};
    static const std::uint16_t kNodeOwner[] = {0x6A, 0x01, 0xFF, 0x76, 0x1C, 0x8B, 0xC8, 0xFF, 0x76, 0x18};
    static const std::uint16_t kManagerByHandle[] = {0x8B, 0xC1, 0x69, 0xC0, 0xC0, 0x0D, 0x00, 0x00, 0x8D, 0xBE, 0xA0, 0xE2, 0x04, 0x00,
                                                     0x03, 0xF8, 0x39, 0x8F, 0xB8, 0x0D, 0x00, 0x00, 0x75, 0x08, 0x39, 0x97, 0xBC, 0x0D};
    static const std::uint16_t kManagerTable[] = {0x8D, 0x71, 0x10};
    g_managersKnown = g_cameraSystemRef && Game::Matches(0x4ED906, kFollowCtor, std::size(kFollowCtor)) &&
                      CallsTo(0x4ED906, 0x4ED6C0) && Game::Points(0x4ED90D, kFollowCameraVtable) &&
                      Game::Matches(0x4F2725, kEntryBase, std::size(kEntryBase)) && Game::Matches(0x4F2750, kList1, std::size(kList1)) &&
                      Game::Matches(0x4F276D, kList1Count, std::size(kList1Count)) && Game::Matches(0x4F2790, kList2, std::size(kList2)) &&
                      Game::Matches(0x4F27A8, kList2Count, std::size(kList2Count)) &&
                      Game::Matches(0x4F2849, kEntryCameraRead, std::size(kEntryCameraRead)) &&
                      Game::Matches(0x501EDE, kNodeEntriesRead, std::size(kNodeEntriesRead)) &&
                      Game::Matches(0x502C66, kNodeUpdate, std::size(kNodeUpdate)) && CallsTo(0x502C71, 0x501ED0) &&
                      Game::Matches(0x501FC9, kNodeOwner, std::size(kNodeOwner)) && CallsTo(0x501FD3, 0x50FC10) &&
                      Game::Matches(0x50FC67, kManagerByHandle, std::size(kManagerByHandle)) &&
                      Game::Matches(0x50FC27, kManagerTable, std::size(kManagerTable));
    if (g_managersKnown) g_followVtable = Game::At(kFollowCameraVtable);
    // (0.1.18) the reticle: the HUD's reticle update 0xAD1C90 (its call of 0xAC5EC0 at 0xAD219C), 0xAC5EC0's first
    // SetMember (0xBD1CC0 at 0xAC5F14, "_visible" 0xD98930 at 0xAC5EF1, the clip at +0x160)
    static const std::uint16_t kReticleStart[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B,
                                                  0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x83, 0xEC, 0x48};
    static const std::uint16_t kReticleShowStart[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00, 0x53, 0x56, 0x57, 0x8B, 0xF9,
                                                      0xC7, 0x45, 0x88, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x87, 0x64, 0x01, 0x00, 0x00,
                                                      0x8B, 0x8F, 0x60, 0x01, 0x00, 0x00};
    static const std::uint16_t kSetMemberStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x80, 0x7D, 0x14, 0x00, 0x53, 0x57, 0x8B, 0x7D,
                                                    0x08, 0x8B, 0xD9};
    if (Game::Matches(kReticleUpdate, kReticleStart, std::size(kReticleStart)) && CallsTo(0xAD219C, kReticleShow) &&
        Game::Matches(kReticleShow, kReticleShowStart, std::size(kReticleShowStart)) && Game::Points(0xAC5EF1, kVisibleName) &&
        CallsTo(0xAC5F14, kSetMember) && Game::Matches(kSetMember, kSetMemberStart, std::size(kSetMemberStart))) {
        g_setMember = reinterpret_cast<SetMemberFn>(Game::At(kSetMember));
        g_visibleName = reinterpret_cast<const char*>(Game::At(kVisibleName));
        void* target = reinterpret_cast<void*>(Game::At(kReticleUpdate));
        g_reticleHooked = MH_CreateHook(target, reinterpret_cast<void*>(&HookReticleUpdate), reinterpret_cast<void**>(&g_reticleUpdate)) == MH_OK &&
                          MH_EnableHook(target) == MH_OK;
        if (!g_reticleHooked) g_setMember = nullptr;
    }
    // (0.1.17) the see-through silhouette: its lookup 0x6F43E0 (the handle table and the component array) and SetEnabled
    // 0x8320B0 (its state +0x1D0, enabled +0x14)
    static const std::uint16_t kLookup[] = {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x0C, 0x8B, 0xC2, 0x83, 0xC8, 0x00, 0x74, 0x4A, 0x8B, 0x45,
                                            0x08, 0x3D, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x40, 0xC1, 0xE0, 0x04, 0x05};
    static const std::uint16_t kSetEnabled[] = {0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x57, 0xE8};
    static const std::uint16_t kSetEnabledStore[] = {0x8B, 0x86, 0xD0, 0x01, 0x00, 0x00, 0x88, 0x58, 0x14, 0x8B, 0x8E, 0xD0, 0x01, 0x00, 0x00, 0xE8};
    if (Game::Matches(kSeeThroughLookup, kLookup, std::size(kLookup)) && Game::Points(0x6F43FB, kSeeThroughTable) &&
        Game::Points(0x6F4423, kSeeThroughArray) && Game::Matches(kSeeThroughSetEnabled, kSetEnabled, std::size(kSetEnabled)) &&
        Game::Matches(0x83215E, kSetEnabledStore, std::size(kSetEnabledStore)) && CallsTo(0x6EFA50, kSeeThroughLookup)) {
        g_seeThroughLookup = reinterpret_cast<SeeThroughLookupFn>(Game::At(kSeeThroughLookup));
        g_seeThroughSetEnabled = reinterpret_cast<SeeThroughSetEnabledFn>(Game::At(kSeeThroughSetEnabled));
    }
    // (0.1.23) walls: ProbeAndResolve 0x9D51B0 (its start, the collision system's read 0x9D52B2, the 1.01 at 0x9D52E8,
    // its Probe 0x55ADB0 on +0x10 at 0x9D52F6), the cameras' filter (0x4F516F, a SimpleCameraCollision::DoCollision probe),
    // SimpleCameraCollision::Init's sphere (0x4FFB06 new 0x50; 0x4FFB26 the table, Geom's constructor; 0x4FFB3C the
    // vtable and the radius at +0x40), Geom's constructor 0x540A10
    static const std::uint16_t kProbeStart[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B,
                                                0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00,
                                                0x56, 0x8B, 0x73, 0x10, 0x57, 0x8B, 0x7B, 0x0C};
    static const std::uint16_t kProbeSystem[] = {0xA1};
    static const std::uint16_t kProbeScale[] = {0x0F, 0x59, 0x05};
    static const std::uint16_t kProbeCall[] = {0x8B, 0x48, 0x10, 0xE8};
    static const std::uint16_t kCameraFlags[] = {0x68, 0x61, 0x44, 0x52, 0x2B};
    static const std::uint16_t kSphereNew[] = {0x6A, 0x50, 0xE8};
    static const std::uint16_t kSphereTable[] = {0x68, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xCF};
    static const std::uint16_t kSphereSet[] = {0xC7, 0x07, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x11, 0x47, 0x40, 0x89, 0x7E, 0x10};
    static const std::uint16_t kGeomStart[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89, 0x41, 0x10, 0x8B, 0x45, 0x0C, 0xC7, 0x01,
                                               0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xC7, 0x41, 0x14, 0x00, 0x00, 0x00, 0x00};
    g_collisionRadius = std::clamp(Settings::GetFloat(L"Camera", L"BehindCollisionRadius", kDefaultCollisionRadius), 5.0f, 60.0f);
    if (!std::isfinite(g_collisionRadius)) g_collisionRadius = kDefaultCollisionRadius;
    g_collide = Settings::GetBool(L"Camera", L"BehindCollision", true);
    if (Game::Matches(kProbeAndResolve, kProbeStart, std::size(kProbeStart)) && Game::Matches(0x9D52B2, kProbeSystem, std::size(kProbeSystem)) &&
        Game::Points(0x9D52B3, kCollisionSystem) && Game::Matches(0x9D52E8, kProbeScale, std::size(kProbeScale)) &&
        Game::Points(0x9D52EB, 0xD85B40) && Game::Matches(0x9D52F6, kProbeCall, std::size(kProbeCall)) && CallsTo(0x9D52F9, 0x55ADB0) &&
        Game::Matches(0x4F516F, kCameraFlags, std::size(kCameraFlags)) && CallsTo(0x4F5194, kProbeAndResolve) &&
        Game::Matches(0x4FFB06, kSphereNew, std::size(kSphereNew)) && Game::Matches(0x4FFB26, kSphereTable, std::size(kSphereTable)) &&
        Game::Points(0x4FFB27, kSphereFunctions) && CallsTo(0x4FFB32, kGeomConstructor) &&
        Game::Matches(0x4FFB3C, kSphereSet, std::size(kSphereSet)) && Game::Points(0x4FFB3E, kSphereVtable) &&
        Game::Matches(kGeomConstructor, kGeomStart, std::size(kGeomStart))) {
        // a GeomSphere as SimpleCameraCollision::Init makes its own (0.1.24: two, the camera's and the aim's)
        auto makeSphere = [](float radius) -> std::uint8_t* {
            void* memory = _aligned_malloc(kGeomSize, 16);
            if (!memory) return nullptr;
            std::memset(memory, 0, kGeomSize);
            alignas(16) static const float kCentre[4]{};
            reinterpret_cast<GeomConstructorFn>(Game::At(kGeomConstructor))(memory, reinterpret_cast<const void*>(Game::At(kSphereFunctions)),
                                                                             kCentre);
            auto* sphere = static_cast<std::uint8_t*>(memory);
            *reinterpret_cast<std::uintptr_t*>(sphere) = Game::At(kSphereVtable);
            *reinterpret_cast<float*>(sphere + kSphereRadius) = radius;
            return sphere;
        };
        g_sphere = makeSphere(g_collisionRadius);
        g_aimSphere = makeSphere(kAimSphereRadius);
        if (g_sphere) {
            g_collisionSystemRef = Game::At(kCollisionSystem);
            g_probeAndResolve = reinterpret_cast<ProbeAndResolveFn>(Game::At(kProbeAndResolve));
        }
    }
    // (0.1.24) the game's mouse aim update 0x553160 (called each frame at 0x54EAFC; the cursor's normalised place
    // 0x2089D20 / 0x2089D24 at its start; its store of the aim point at 0x5534B0) and the aim point's getter 0x54DEE0
    // (the target picker's call at 0xA3BD61): hooked, the point set where the camera looks after it
    static const std::uint16_t kAimUpdateStart[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B,
                                                    0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00,
                                                    0x56, 0x57, 0x68, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x68};
    static const std::uint16_t kAimStore[] = {0x0F, 0x59, 0x45, 0xE0, 0x0F, 0x58, 0x45, 0xD0, 0x0F, 0x29, 0x05};
    static const std::uint16_t kAimGet[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xF3, 0x0F, 0x7E, 0x05};
    if (g_probeAndResolve && g_aimSphere && Game::Matches(kMouseAimUpdate, kAimUpdateStart, std::size(kAimUpdateStart)) &&
        Game::Points(0x55317F, 0x2089D24) && Game::Points(0x553184, 0x2089D20) && Game::Matches(0x5534A8, kAimStore, std::size(kAimStore)) &&
        Game::Points(0x5534B3, kMouseAimPoint) && Game::Matches(kMouseAimGet, kAimGet, std::size(kAimGet)) &&
        Game::Points(0x54DEEA, kMouseAimPoint) && CallsTo(0xA3BD61, kMouseAimGet) && CallsTo(0x54EAFC, kMouseAimUpdate)) {
        g_mouseAimPoint = reinterpret_cast<float*>(Game::At(kMouseAimPoint));
        void* target = reinterpret_cast<void*>(Game::At(kMouseAimUpdate));
        if (MH_CreateHook(target, reinterpret_cast<void*>(&HookMouseAimUpdate), reinterpret_cast<void**>(&g_mouseAimUpdate)) != MH_OK ||
            MH_EnableHook(target) != MH_OK)
            g_mouseAimUpdate = nullptr;
    }
    // (0.1.29) her turn while firing: 0x553160 stores the normalised on-screen direction into 0x2089D30 at 0x5534FF (its
    // normalise 0x5500C0 after, then y negated at 0x55350B), and 0x5509A0 gives x / y to the game as the axes 0x10 / 0x11
    static const std::uint16_t kTurnStore[] = {0x0F, 0x28, 0x45, 0xA0, 0x0F, 0x5C, 0x45, 0xD0, 0x83, 0xC4, 0x10, 0xB9, 0xFFFF,
                                               0xFFFF, 0xFFFF, 0xFFFF, 0x0F, 0x29, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xE8};
    static const std::uint16_t kTurnRead[] = {0x66, 0x0F, 0x6F, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x11, 0x46, 0x0C,
                                              0x0F, 0xC6, 0xC0, 0x55, 0xC7, 0x06, 0x02, 0x00, 0x00, 0x00, 0xC7, 0x46, 0x04, 0x10,
                                              0x00, 0x00, 0x00};
    if (g_mouseAimUpdate && Game::Matches(0x5534EF, kTurnStore, std::size(kTurnStore)) && Game::Points(0x5534FB, kMouseTurn) &&
        Game::Points(0x553502, kMouseTurn) && CallsTo(0x553506, 0x5500C0) && Game::Points(0x55350F, kMouseTurn + 4) &&
        Game::Matches(0x5509EA, kTurnRead, std::size(kTurnRead)) && Game::Points(0x5509EE, kMouseTurn))
        g_mouseTurn = reinterpret_cast<float*>(Game::At(kMouseTurn));
    // (0.1.28) the game's fire key held: 0x553160 asks the action state 0x408750 for action 8 (ShootOrUseTool, any slot) at
    // 0x5532A1 and stores its bit 2 (held) at 0x5532C2 (its bit 1, pressed, at 0x5532BC)
    static const std::uint16_t kActionStateStart[] = {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x83, 0xF9, 0x29};
    static const std::uint16_t kFireRead[] = {0x6A, 0xFF, 0x6A, 0x08, 0xA2, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xE8, 0xFFFF, 0xFFFF,
                                              0xFFFF, 0xFFFF, 0x8B, 0xC8, 0xD1, 0xE9, 0xC1, 0xE8, 0x02, 0x80, 0xE1, 0x01, 0x24, 0x01,
                                              0x83, 0xC4, 0x14, 0x80, 0x3D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x00, 0x88, 0x0D, 0xFFFF,
                                              0xFFFF, 0xFFFF, 0xFFFF, 0xA2};
    if (Game::Matches(kActionState, kActionStateStart, std::size(kActionStateStart)) &&
        Game::Matches(0x553298, kFireRead, std::size(kFireRead)) && CallsTo(0x5532A1, kActionState) &&
        Game::Points(0x5532C3, kFireHeld) && CallsTo(0x54EAFC, kMouseAimUpdate))
        g_fireHeld = reinterpret_cast<const volatile std::uint8_t*>(Game::At(kFireHeld));
    g_shoulder = Settings::GetBool(L"Camera", L"BehindShoulder", false);
    g_shoulderBlend = 0.0f;   // (0.1.28: over her shoulder only while she shoots)
    g_traceWanted = Settings::GetBool(L"Debug", L"RunTrace", false);   // (0.1.36)
    {   // (0.1.36) the keyboard stick's random offset (0x54BC00): its generator, the direction table, the offset's sum
        static const std::uint16_t kRandom[] = {0x68, 0xE6, 0x2E, 0xBB, 0x27, 0x68, 0xFD, 0xB0, 0xB0, 0x87, 0xFF, 0x35, 0xFFFF,
                                                0xFFFF, 0xFFFF, 0xFFFF, 0xFF, 0x35, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xE8, 0xFFFF,
                                                0xFFFF, 0xFFFF, 0xFFFF, 0xA3, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x89, 0x15, 0xFFFF,
                                                0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xC2, 0x33, 0xD2, 0xB9, 0x01, 0x00, 0x80, 0x00, 0xF7,
                                                0xF1};
        static const std::uint16_t kOffset[] = {0xF3, 0x0F, 0x10, 0x15, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x81, 0xFA, 0x00, 0x00, 0x80,
                                                0x00, 0x75, 0x0A, 0xF3, 0x0F, 0x10, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xEB, 0x22,
                                                0x81, 0xCA, 0x00, 0x00, 0x80, 0x3F, 0x89, 0x55, 0xEC, 0xF3, 0x0F, 0x10, 0x4D, 0xEC,
                                                0xF3, 0x0F, 0x5C, 0xCA, 0xF3, 0x0F, 0x59, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3,
                                                0x0F, 0x5C, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x58, 0x4D, 0x08};
        static const std::uint16_t kTable[] = {0x83, 0x3D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x00, 0xF3, 0x0F, 0x10, 0x04, 0x95};
        static const std::uint16_t kSinCos[] = {0xF3, 0x0F, 0x10, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x59, 0xC1, 0xF3,
                                                0x0F, 0x11, 0x4E, 0x28, 0xE8};
        if (Game::Matches(0x54BEFC, kRandom, std::size(kRandom)) && Game::Points(0x54BF08, 0xE4204C) &&
            Game::Points(0x54BF0E, 0xE42048) && CallsTo(0x54BF12, 0xD037A0) &&
            Game::Matches(0x54BF2D, kOffset, std::size(kOffset)) && Game::Points(0x54BF41, 0xD48AEC) &&
            Game::Points(0x54BF5D, 0xD410C8) && Game::Points(0x54BF65, 0xD48AEC) &&
            Game::Matches(0x54BEA9, kTable, std::size(kTable)) && Game::Points(0x54BEB5, 0xE41E18) &&
            Game::Matches(0x54BF85, kSinCos, std::size(kSinCos)) && CallsTo(0x54BF96, 0xD03962))
        {
            // (0.1.37) the game's epsilon, and the patch: F3 0F 10 0D <epsilon> (movss xmm1, [epsilon]), EB 2A (jmp 0x54BF69)
            float epsilon = 0.0f;
            std::memcpy(&epsilon, reinterpret_cast<const void*>(Game::At(kGameEpsilon)), sizeof(epsilon));
            if (epsilon == 1.0e-5f) {
                g_keyOffsetSite = reinterpret_cast<std::uint8_t*>(Game::At(kKeyStickOffsetDraw));
                std::memcpy(g_keyOffsetOriginal, g_keyOffsetSite, kKeyOffsetPatchSize);
                const std::uint32_t at = std::uint32_t(Game::At(kGameEpsilon));
                const std::uint8_t steady[kKeyOffsetPatchSize] = {0xF3, 0x0F, 0x10, 0x0D, std::uint8_t(at), std::uint8_t(at >> 8),
                                                                  std::uint8_t(at >> 16), std::uint8_t(at >> 24), 0xEB,
                                                                  std::uint8_t(kKeyStickOffsetAdd - (kKeyStickOffsetDraw + 10))};
                std::memcpy(g_keyOffsetSteady, steady, sizeof(steady));
                Log::Write("3rd person camera: the keyboard's movement direction steady while it is on (the game's epsilon, "
                           "1e-5 turns, in place of its random +-1.8 degree offset at 0x54BF35; never 0, so she still turns)");
            } else {
                Log::Write("3rd person camera: the game's epsilon (0xD38C2C) is not 1e-5: the keyboard's offset is left as it is");
            }
        } else
            Log::Write("3rd person camera: LC2.exe differs at the keyboard's stick (0x54BC00; another build?): its random "
                       "offset is left as it is");
    }
    g_available = true;
    g_status = "ready";
    g_enabled = Settings::GetBool(L"Camera", L"BehindLara", false);
    // (0.1.15) the menu's placement, Rise's when not set
    const Placement d = DefaultPlacement();
    Placement p{};
    p.distance = Settings::GetFloat(L"Camera", L"BehindDistance", d.distance);
    p.height = Settings::GetFloat(L"Camera", L"BehindHeight", d.height);
    p.side = Settings::GetFloat(L"Camera", L"BehindSide", d.side);
    p.forward = Settings::GetFloat(L"Camera", L"BehindForward", d.forward);
    p.fov = Settings::GetFloat(L"Camera", L"BehindFov", d.fov);
    p.tilt = Settings::GetFloat(L"Camera", L"BehindTilt", d.tilt);
    SetPlacement(p, false);
    // (0.1.17: the follow check and the see-through silhouette; 0.1.36: the keyboard direction) (0.1.47: said when it fails)
    if (!Features::AddGameThreadTick(&GameThreadTick))
        Log::Write("3rd person camera: its per-frame work (the keyboard's steady direction, the see-through silhouette off) "
                   "could not be registered");
    const Placement now = GetPlacement();
    char walls[160];
    if (!g_probeAndResolve)
        std::snprintf(walls, sizeof(walls), "walls not found (the game's camera probe, 0x9D51B0)");
    else
        std::snprintf(walls, sizeof(walls), "walls by the game's camera probe (0x9D51B0, filter 0x2B524461), a %.0f cm sphere%s",
                      g_collisionRadius, g_collide ? "" : ", off (LC2Hook.ini)");
    Log::Writef("3rd person camera: ready (Rise's exploration camera, DTP 897; movement through the active camera, 0xA3D930; "
                "mouse %s, right stick %s; %s; %s; %s; %s; follows %s; %s; %s; shoulder view %s; distance %.0f, height %.0f, "
                "side %.0f, forward %.0f, field of view %.0f, tilt %.0f)%s",
                g_getRawInputData ? "from the game's raw input" : "from the cursor", g_xinputGetState ? "by XInput" : "unavailable",
                g_gameFrameTime ? "timed by the game's frame time (0x52CD348)" : "timed by the clock (the game's frame time not found)",
                g_seeThroughSetEnabled ? (g_padAimHooked ? "see-through silhouette off, the pad aims forward on the right trigger"
                                                         : "see-through silhouette off, the pad's aim not hooked")
                                       : "the see-through silhouette not found",
                g_reticleHooked ? "the reticle hidden" : "the reticle not found",
                g_managersKnown ? "only the follow-players camera's views (cutscenes keep the game's)"
                                : (g_cinematicKnown ? "cutscenes by the cinematic flag only" : "cutscenes not recognised"),
                Draw::SkeletonsAvailable() ? "her drawn root bone" : "her object's place (no skeletons found)",
                walls,
                !g_mouseAimUpdate ? "the mouse aim point not found (aims level only)"
                : g_mouseTurn     ? "the mouse aims where it looks (the game's aim point 0x2089D40 and her turn 0x2089D30, after 0x553160)"
                                  : "the mouse aims where it looks (the game's aim point 0x2089D40, after 0x553160; her turn 0x2089D30 not found)",
                ShoulderWhen(), now.distance, now.height, now.side, now.forward, now.fov, now.tilt, g_enabled ? ", on" : "");
}

Placement DefaultPlacement() { return Placement{kDefaultDistance, kMid.truck[2], kDefaultSide, kMid.truck[1], kMid.zoom, kMid.tilt}; }
Placement RisePlacement() { return Placement{kMid.dolly, kMid.truck[2], kMid.truck[0], kMid.truck[1], kMid.zoom, kMid.tilt}; }

Placement GetPlacement() {
    return Placement{g_distance.load(std::memory_order_relaxed), g_height.load(std::memory_order_relaxed),
                     g_side.load(std::memory_order_relaxed),     g_forward.load(std::memory_order_relaxed),
                     g_fov.load(std::memory_order_relaxed),      g_tilt.load(std::memory_order_relaxed)};
}

void SetPlacement(const Placement& p, bool save) {
    auto finite = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
    const Placement d = DefaultPlacement();
    const Placement c{std::clamp(finite(p.distance, d.distance), 0.0f, 1000.0f), std::clamp(finite(p.height, d.height), -100.0f, 500.0f),
                      std::clamp(finite(p.side, d.side), -300.0f, 300.0f),       std::clamp(finite(p.forward, d.forward), -300.0f, 300.0f),
                      std::clamp(finite(p.fov, d.fov), 10.0f, 120.0f),           std::clamp(finite(p.tilt, d.tilt), -45.0f, 45.0f)};
    g_distance.store(c.distance, std::memory_order_relaxed);
    g_height.store(c.height, std::memory_order_relaxed);
    g_side.store(c.side, std::memory_order_relaxed);
    g_forward.store(c.forward, std::memory_order_relaxed);
    g_fov.store(c.fov, std::memory_order_relaxed);
    g_tilt.store(c.tilt, std::memory_order_relaxed);
    if (!save) return;
    Settings::SetFloat(L"Camera", L"BehindDistance", c.distance);
    Settings::SetFloat(L"Camera", L"BehindHeight", c.height);
    Settings::SetFloat(L"Camera", L"BehindSide", c.side);
    Settings::SetFloat(L"Camera", L"BehindForward", c.forward);
    Settings::SetFloat(L"Camera", L"BehindFov", c.fov);
    Settings::SetFloat(L"Camera", L"BehindTilt", c.tilt);
}

bool Available() { return g_available; }
const std::string& Status() { return g_status; }

// (0.1.32) the run trace's Present rows (the render thread): her root and bone 3 read live at this moment
void TracePresent() {
    if (g_traceState.load(std::memory_order_relaxed) != 1) return;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    std::lock_guard<std::mutex> lock(g_traceLock);
    if (g_traceState.load() != 1) return;
    const int at = g_traceCount.load();
    if (at >= kTraceRows) return;
    TraceRow& row = g_trace[at];
    row = TraceRow{};
    row.kind = 'P';
    row.ms = TraceMs(now);
    row.frame = g_traceFrame.load();
    row.viewYaw = g_traceYaw.load();
    TraceBody(g_traceInstance.load(), row.viewYaw, row);
    g_traceCount = at + 1;
}
bool Enabled() { return g_enabled.load(std::memory_order_relaxed); }

void SetEnabled(bool on) {
    if (!g_available) return;
    g_enabled = on;
    Settings::SetBool(L"Camera", L"BehindLara", on);
    if (!on) g_captureUntil.store(0, std::memory_order_relaxed);
    Log::Writef("3rd person camera: %s", on ? "on" : "off");
}

void NotifyFocusLost() { g_focusLost.store(true, std::memory_order_relaxed); }

bool ShoulderView() { return g_shoulder.load(std::memory_order_relaxed); }
void SetShoulderView(bool on) {
    if (!g_available) return;
    g_shoulder = on;
    Settings::SetBool(L"Camera", L"BehindShoulder", on);
    Log::Writef("3rd person camera: shoulder view %s", on ? ShoulderWhen() : "off (behind her)");
}
bool ShootingKnown() { return g_fireHeld || g_padAimHooked; }
bool AimsWhereItLooks() { return g_mouseAimUpdate != nullptr; }

// (0.1.27) The user: "While being in fly mode, camera doesn't seem to be able to be rotated". The camera takes the mouse
// from the game's own GetRawInputData calls (hooked); while the player's input is locked (Fly mode, the free camera)
// the overlay's window hook keeps WM_INPUT from the game (DefWindowProc), so the game reads none and the camera got no
// move. Now that message's input is read here (through the same hook) when the camera has the mouse.
bool TakesMouse() {
    return g_enabled.load(std::memory_order_relaxed) && GetTickCount64() <= g_captureUntil.load(std::memory_order_relaxed);
}
void TakeRawInput(std::uintptr_t rawInput) {
    if (!rawInput || !TakesMouse() || !g_getRawInputData) return;
    alignas(8) std::uint8_t buffer[sizeof(RAWINPUT) + 64]{};
    UINT size = sizeof(buffer);
    HookGetRawInputData(reinterpret_cast<HRAWINPUT>(rawInput), RID_INPUT, buffer, &size, sizeof(RAWINPUTHEADER));
}

bool CollisionAvailable() { return g_probeAndResolve != nullptr; }
bool CollisionEnabled() { return g_collide.load(std::memory_order_relaxed); }

void SetCollisionEnabled(bool on) {
    if (!g_probeAndResolve) return;
    g_collide = on;
    Settings::SetBool(L"Camera", L"BehindCollision", on);
    Log::Writef("3rd person camera: walls %s", on ? "on" : "off");
}

namespace {
// (0.1.21) a manager runs an active follow-players camera (type 2: its vtable 0xD44AF0) in one of its entries
bool RunsFollowCamera(std::uintptr_t manager) {
    if (!g_managersKnown || !manager) return false;
    __try {
        auto follows = [](std::uintptr_t entry) {
            if (!*reinterpret_cast<const std::uint8_t*>(entry + kEntryActive)) return false;
            const std::uintptr_t camera = *reinterpret_cast<const std::uintptr_t*>(entry + kEntryCamera);
            return camera && *reinterpret_cast<const std::uintptr_t*>(camera) == g_followVtable;
        };
        if (follows(manager + kManagerEntry)) return true;
        const std::size_t lists[2][2] = {{kManagerList1, kManagerList1Count}, {kManagerList2, kManagerList2Count}};
        for (const auto& list : lists) {
            const std::uintptr_t array = *reinterpret_cast<const std::uintptr_t*>(manager + list[0]);
            const std::uint32_t count = *reinterpret_cast<const std::uint32_t*>(manager + list[1]);
            if (!array || count > 64) continue;
            for (std::uint32_t i = 0; i < count; ++i)
                if (follows(array + std::uintptr_t(i) * kEntrySize)) return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// (0.1.21) the manager of an owner instance's handle (as 0x50FC10 finds it, without making one)
std::uintptr_t ManagerOfOwner(std::uintptr_t system, std::uint32_t slot, std::uint32_t generation) {
    if (!generation || slot >= kInstanceSlots) return 0;
    const std::uintptr_t row = system + kSystemManagerTable + std::uintptr_t(slot) * 16;
    if (*reinterpret_cast<const std::uint32_t*>(row + 8) != generation) return 0;
    const std::uint32_t index = *reinterpret_cast<const std::uint32_t*>(row);
    if (index >= kManagerCount) return 0;
    const std::uintptr_t manager = system + kSystemManagers + std::uintptr_t(index) * kManagerSize;
    if (*reinterpret_cast<const std::uint32_t*>(manager + kManagerOwnIndex) != index ||
        *reinterpret_cast<const std::uint32_t*>(manager + kManagerOwnGeneration) != generation)
        return 0;
    return manager;
}

// (0.1.21) the manager on screen: node 0's (the renderer's view) top entry (the last weighing half or more), 0 unknown
std::uintptr_t ManagerOnScreen() {
    if (!g_managersKnown || !g_cameraSystemRef) return 0;
    __try {
        const std::uintptr_t system = *reinterpret_cast<const std::uintptr_t*>(g_cameraSystemRef);
        if (!system) return 0;
        const std::uint32_t buckets = *reinterpret_cast<const std::uint32_t*>(system + kCameraBucketCount);
        const std::uintptr_t table = *reinterpret_cast<const std::uintptr_t*>(system + kCameraBuckets);
        if (!buckets || !table || buckets > 0x100000) return 0;
        std::uintptr_t node = *reinterpret_cast<const std::uintptr_t*>(table);   // (camera 0: bucket 0)
        for (int guard = 0; node && guard < 256; ++guard) {
            if (*reinterpret_cast<const std::uint32_t*>(node + kNodeCamera) == 0) break;
            node = *reinterpret_cast<const std::uintptr_t*>(node);
        }
        if (!node) return 0;
        const std::uint32_t count = *reinterpret_cast<const std::uint32_t*>(node + kNodeEntries);
        const std::uintptr_t array = *reinterpret_cast<const std::uintptr_t*>(node + kNodeEntries + 8);
        if (!array || !count || count > 64) return 0;
        for (std::uint32_t i = count; i-- > 0;) {
            const std::uintptr_t entry = array + std::uintptr_t(i) * kEntrySize;
            const float t = std::clamp(*reinterpret_cast<const float*>(entry + kEntryTime), 0.0f, 1.0f);
            const float weight = *reinterpret_cast<const float*>(entry + kEntryFrom) * (1.0f - t) +
                                 *reinterpret_cast<const float*>(entry + kEntryTo) * t;
            if (weight >= 0.5f)
                return ManagerOfOwner(system, *reinterpret_cast<const std::uint32_t*>(entry + kEntryOwnerSlot),
                                      *reinterpret_cast<const std::uint32_t*>(entry + kEntryOwnerGeneration));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// (0.1.20) the first time a manager's view is left to the game (8 of them), in the log
void NoteManager(std::uintptr_t (&seenList)[8], std::uintptr_t manager, const char* what) {
    for (std::uintptr_t& seen : seenList) {
        if (seen == manager) return;
        if (!seen) {
            seen = manager;
            Log::Writef("3rd person camera: camera manager %08X %s", unsigned(manager), what);
            return;
        }
    }
}
std::uintptr_t g_followSeen[8]{};

// (0.1.19) the manager's cinematic camera flag (player_camera_iscinecam)
bool CinematicCamera(std::uintptr_t manager) {
    if (!g_cinematicKnown || !manager) return false;
    __try {
        return *reinterpret_cast<const std::uint8_t*>(manager + kManagerCinematic) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}  // namespace

bool Apply(std::uint8_t* record, bool inputAllowed, std::uintptr_t manager) {
    if (!g_available || !g_enabled.load(std::memory_order_relaxed)) {
        g_seeded = false;
        return false;
    }
    // (0.1.19) a cutscene: the game's own camera, and its input
    const bool cinematic = CinematicCamera(manager);
    if (cinematic != g_inCinematic) {
        g_inCinematic = cinematic;
        if (g_cinematicLogs < 20) {
            ++g_cinematicLogs;
            Log::Writef("3rd person camera: %s", cinematic ? "a cutscene's camera (the game's own until it ends)"
                                                            : "the cutscene's camera ended: behind her again");
        }
        g_timerPrimed = false;   // (its clock starts again after the cutscene)
    }
    if (cinematic) {
        g_captureUntil.store(0, std::memory_order_relaxed);
        DropInput();
        return false;
    }
    // (0.1.21) only a manager running the follow-players camera (type 2); input only while it is on screen (node 0's top)
    if (g_managersKnown && manager) {
        if (!RunsFollowCamera(manager)) {
            NoteManager(g_leftAlone, manager, "left to the game (it runs no follow-players camera)");
            return false;
        }
        NoteManager(g_followSeen, manager, "runs the follow-players camera: behind her");
        const std::uintptr_t onScreen = ManagerOnScreen();
        const bool otherOnScreen = onScreen && onScreen != manager;
        if (otherOnScreen != g_otherOnScreen) {
            g_otherOnScreen = otherOnScreen;
            if (g_cinematicLogs < 20) {
                ++g_cinematicLogs;
                if (otherOnScreen)
                    Log::Writef("3rd person camera: camera manager %08X is on screen (a cutscene or another camera): the game "
                                "keeps the view and the input", unsigned(onScreen));
                else
                    Log::Write("3rd person camera: the follow-players camera is on screen again: behind her");
            }
            g_timerPrimed = false;
        }
        if (otherOnScreen) inputAllowed = false;
    }
    const std::uintptr_t instance = Features::LocalPlayerInstance();
    float object[3]{}, player[3]{}, root[3]{};
    if (!instance || !ReadVector(instance + kInstancePosition, object)) {
        g_seeded = false;
        g_captureUntil.store(0, std::memory_order_relaxed);
        return false;
    }
    // (0.1.15) the drawn root, as Rise's camera follows segment 0
    bool fromBone = false;
    FollowPoint(instance, object, player, root, fromBone);
    if (!g_followLogged || fromBone != g_followFromBone) {
        g_followLogged = true;
        g_followFromBone = fromBone;
        Log::Writef("3rd person camera: follows %s", fromBone ? "her drawn root (bone 0 of her skeleton's matrices)"
                                                               : "her object's place (+0x10: no skeleton matrices for her)");
    }
    g_sample.taken = true;
    g_sample.bone = fromBone;
    std::memcpy(g_sample.object, object, sizeof(object));
    std::memcpy(g_sample.root, root, sizeof(root));
    std::memcpy(g_sample.followed, player, sizeof(player));
    ++g_sample.views;
    if (!g_seeded) {
        Seed(record, player);
        g_collideValid = false;   // (0.1.23)
    }
    // (0.1.16) the game's clock: its frame time for every step; a frame's second view (microseconds later) changes nothing
    const float wall = DeltaSeconds();
    const bool newFrame = wall > kSameFrameSeconds;
    const float gameTime = GameFrameSeconds();
    const float dt = newFrame ? (gameTime > 0.0f ? gameTime : wall) : 0.0f;
    g_sample.frameTime = dt > 0.0f ? dt : g_sample.frameTime;

    // turning it: the mouse and the right stick, only with the game in front and the menu closed
    if (g_focusLost.exchange(false, std::memory_order_relaxed)) DropInput();
    const bool takeInput = inputAllowed && !Overlay::OwnsInput() && GameInFront();
    g_captureUntil.store(takeInput ? GetTickCount64() + kCaptureWindowMs : 0, std::memory_order_relaxed);
    if (takeInput && newFrame) {
        float mx = 0.0f, my = 0.0f, sx = 0.0f, sy = 0.0f;
        MouseMove(mx, my);
        SmoothMouse(mx, my, wall, dt, mx, my);
        StickMove(sx, sy);
        const float sensitivity = std::clamp(Features::FreeCameraMouseSensitivity(), 0.0001f, 0.02f);
        g_yaw += mx * sensitivity + sx * kStickYawSpeed * dt;
        // mouse down / stick down: looking down, the camera higher round her
        g_pitch += (my * sensitivity - sy * kStickPitchSpeed * dt) / kDegree;
        while (g_yaw > kPi) g_yaw -= 2.0f * kPi;
        while (g_yaw < -kPi) g_yaw += 2.0f * kPi;
        g_pitch = std::clamp(g_pitch, kLow.pitch, kHigh.pitch);
    } else if (!takeInput) {
        DropInput();
    }
    if (newFrame) {
        float turned = std::fabs(g_yaw - g_lastYaw);
        if (turned > kPi) turned = 2.0f * kPi - turned;
        g_sample.turn = turned / kDegree + std::fabs(g_pitch - g_lastPitch);
        g_lastYaw = g_yaw;
        g_lastPitch = g_pitch;
    }

    // the point it turns round: her place, her height followed a little late
    const float jump = std::sqrt((player[0] - g_lastPlayer[0]) * (player[0] - g_lastPlayer[0]) +
                                 (player[1] - g_lastPlayer[1]) * (player[1] - g_lastPlayer[1]) +
                                 (player[2] - g_lastPlayer[2]) * (player[2] - g_lastPlayer[2]));
    std::memcpy(g_lastPlayer, player, sizeof(g_lastPlayer));
    if (jump > kSnapDistance || !std::isfinite(g_pivotZ)) g_pivotZ = player[2];
    else if (dt > 0.0f) g_pivotZ += (player[2] - g_pivotZ) * (1.0f - std::exp(-dt / kHeightLag));

    PointSet s = Blend(g_pitch);
    // (0.1.24) the shoulder view: 50 cm more to her right, eased over 0.35 s; (0.1.28) only while she shoots (the fire key
    // or the trigger down, and 0.5 s after the last of it), back behind her after
    if (dt > 0.0f) {
        const char* what = "";
        const bool down = takeInput && FireDown(&what);
        g_sinceShot = down ? 0.0f : std::min(g_sinceShot + dt, kShoulderHold + 1.0f);
        const bool shooting = g_shoulder.load(std::memory_order_relaxed) && g_sinceShot <= kShoulderHold;
        if (shooting != g_shootingLast && g_shoulderLogs < kShoulderLogLines) {
            ++g_shoulderLogs;
            if (shooting) Log::Writef("3rd person camera: over her shoulder (she shoots: %s)", what);
            else Log::Write("3rd person camera: back behind her (no shot for 0.5 s)");
        }
        g_shootingLast = shooting;
        const float goal = shooting ? 1.0f : 0.0f, step = dt / kShoulderTime;
        g_shoulderBlend = g_shoulderBlend < goal ? std::min(goal, g_shoulderBlend + step) : std::max(goal, g_shoulderBlend - step);
    }
    s.truck[0] += kShoulderSide * g_shoulderBlend * g_shoulderBlend * (3.0f - 2.0f * g_shoulderBlend);
    const float cy = std::cos(g_yaw), sy = std::sin(g_yaw);
    const float right[2] = {cy, -sy}, ahead[2] = {sy, cy};
    const float pivot[3] = {player[0] + right[0] * s.truck[0] + ahead[0] * s.truck[1],
                            player[1] + right[1] * s.truck[0] + ahead[1] * s.truck[1], g_pivotZ + s.truck[2]};
    // from the point, back along the orbit's view (looking down by its pitch) by the dolly
    const float look = -g_pitch * kDegree, cl = std::cos(look), sl = std::sin(look);
    const float forward[3] = {sy * cl, cy * cl, sl};
    auto* position = reinterpret_cast<float*>(record + kRecordPosition);
    float camera[3] = {pivot[0] - forward[0] * s.dolly, pivot[1] - forward[1] * s.dolly, pivot[2] - forward[2] * s.dolly};
    // (0.1.23) walls: in front of them, as Rise's
    if (g_probeAndResolve && g_collide.load(std::memory_order_relaxed))
        Collide(instance, player, pivot, forward, s.dolly, dt, camera);
    else
        g_collideValid = false;
    std::memcpy(position, camera, sizeof(camera));
    std::memcpy(g_sample.camera, camera, sizeof(camera));   // (0.1.32) the trace
    g_sample.viewYaw = g_yaw + s.pan * kDegree;
    QuaternionFrom(g_yaw + s.pan * kDegree, look + s.tilt * kDegree, s.roll * kDegree, reinterpret_cast<float*>(record + kRecordRotation));
    *reinterpret_cast<float*>(record + kRecordFov) = s.zoom * kDegree;
    // (0.1.17) the aim: the game's reticle where the camera points (only while the camera has the mouse; once a frame)
    if (takeInput && newFrame) {
        const float viewYaw = g_yaw + s.pan * kDegree, viewPitch = look + s.tilt * kDegree;
        const float vy = std::sin(viewYaw), vx = std::cos(viewYaw), cp = std::cos(viewPitch), sp = std::sin(viewPitch);
        const float f[3] = {vy * cp, vx * cp, sp}, r[3] = {vx, -vy, 0.0f}, u[3] = {-vy * sp, -vx * sp, cp};
        // (0.1.24) where the camera looks: its middle probed from level with her (never short of her) to 60 m, the
        // game's camera filter, a 2 cm sphere, her ignored; nothing met: 60 m away
        bool aimed = false;
        if (g_mouseAimUpdate && g_probeAndResolve && g_aimSphere) {
            const float toHer = std::max(0.0f, (player[0] - camera[0]) * f[0] + (player[1] - camera[1]) * f[1] +
                                                   (player[2] + kAimReference - camera[2]) * f[2]);
            const Vector4 from{{camera[0] + f[0] * toHer, camera[1] + f[1] * toHer, camera[2] + f[2] * toHer, 0.0f}};
            const Vector4 to{{camera[0] + f[0] * kAimRange, camera[1] + f[1] * kAimRange, camera[2] + f[2] * kAimRange, 0.0f}};
            Vector4 hit{};
            const bool met = Probe(hit.v, from.v, to.v, instance, kAimSphereRadius, g_aimSphere);
            std::memcpy(g_aimPoint, met ? hit.v : to.v, sizeof(g_aimPoint));
            g_aimPointValid.store(true, std::memory_order_release);
            aimed = true;
            // (0.1.29) the stick that turns her toward it: her flat direction to it in the view's yaw frame (x along
            // the view's right, y along its flat forward); straight ahead when it is less than 1 m ahead of her
            {
                const float dx = g_aimPoint[0] - player[0], dy = g_aimPoint[1] - player[1];
                float stickX = dx * r[0] + dy * r[1];
                float stickY = dx * vy + dy * vx;   // (the view's flat forward: sin, cos of its yaw)
                const float length = std::sqrt(stickX * stickX + stickY * stickY);
                if (stickY < kAimTurnNear || length < 1.0f) {
                    stickX = 0.0f;
                    stickY = 1.0f;
                } else {
                    stickX /= length;
                    stickY /= length;
                }
                g_aimStickX.store(stickX, std::memory_order_relaxed);
                g_aimStickY.store(stickY, std::memory_order_relaxed);
                g_aimStickValid.store(true, std::memory_order_release);
            }
            if (!g_aimPointLogged) {
                g_aimPointLogged = true;
                Log::Writef("3rd person camera: the game's mouse aim point (0x2089D40) set where the camera looks: %s (%.0f cm away)",
                            met ? "the level it meets" : "nothing met", Distance(camera, g_aimPoint));
            }
        }
        if (!aimed) {
            g_aimPointValid.store(false, std::memory_order_release);
            g_aimStickValid.store(false, std::memory_order_release);
        }
        PlaceReticle(position, f, r, u, s.zoom * kDegree, player, aimed ? g_aimPoint : nullptr);
    } else if (!takeInput) {
        g_aimPointValid.store(false, std::memory_order_release);
        g_aimStickValid.store(false, std::memory_order_release);
    }
    return true;
}
}  // namespace BehindCamera
