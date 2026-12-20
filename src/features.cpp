#include "features.h"

#include "behind_camera.h"
#include "game.h"
#include "log.h"
#include "overlay.h"
#include "settings.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>
#include <mmsystem.h>   // (0.1.27) the sound mixer (winmm) types

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>

// ---- what LC2.exe (Steam, 1.1.240.4) was found to do (addresses: the file's, image base 0x400000) -----------------
//
// Players: a player manager at [0x54E1F58] (NumLocalPlayers' code, 0x744DBE): +0x224 the player count, +0x22C the
// players (pointers). A player: +0x22C its network object (+0x18 / +0x1C the ID of the machine it is played on), +0x260
// its instance's 64-bit ID (the player's spawn, 0x80C6F6, copies it from the new instance's +0x60). The machine the game
// runs on: the session object at [0x54E1F60], its virtual +0xC (a 64-bit ID). 0x810290 counts the local players so.
//
// An instance by its ID: 0x6E6130 (cdecl: ID low, ID high, 0), as HealthComponent::RPC_SetHitPoints (0x5CF940) does.
// Its health: the handle at instance +0x68 / +0x6C (slot, generation) in the table at 0x2983590 (16 bytes a slot: +0 the
// component's index, +8 the generation; 20000 slots), the component in HealthComponentArray at 0x29D1830 (0x530 bytes,
// 512 of them; +0x528 / +0x52C its own slot and generation), as 0x4D6A50 looks it up. A HealthComponent: +0x1D0 its hit
// points (an object: +0x14 int, +0x18 float), +0x1D8 the maximum (int) (0x5C3240, its health percentage; 0x5C7580 sets
// them from the tuning data).
//
// (0.1.2) The pause (found by LC2Hook's probe: each Escape press calls these, the sound system's pause under them):
// 0x745070 (cdecl: first 1 = leave the HUD alone, then the pause's kind: 4 the pause menu's, 2 another's) sets the game
// state byte at 0x52CD30D to 2, flag 0x10000000 at 0x52CD284, pauses the sound of that kind (0x6C4D10 -> 0x6C4D80, the
// "PauseController" mixer) and a subsystem ([0x3AB177C], 0x6A3020); 0x745140 (cdecl: the kind) undoes it (state 0). The
// pause menu itself is opened by their caller (the game's command dispatcher, 0x72BCAE), not by them.
//
// (0.1.2) The camera (found by the probe and in LC2.exe's code): the camera system ([0x19757E8], ticked by 0x502B80 from
// the game loop) updates its camera managers (0x502210); a manager blends its cameras into one record each frame (0x4F26D0
// its main view, 0x4F2BD0 its second; the record in their frame at ebp-0x1E0). A record is Rise's cdc camera: +0x00 a
// matrix (rows), +0x80 the position, +0x90 the rotation (a quaternion, x y z w; its matrix's second row is the direction
// the camera looks, as in Rise), +0xA0 the vertical field of view (radians: 0x5103F0 makes the view's frustum from its
// tangent and the aspect at +0xA8). Both then make the matrix from the quaternion (0x57FF30, thiscall, at 0x4F2AFF and
// 0x4F303E) and hand the record on (the manager's +0x10 and +0x1B0, +0x4F0 and +0x690; the frustum at +0x9F0). The
// cameras themselves (types 0 - 7 from the factory 0x501940; type 2 follows the players in a level, type 5 before one)
// only feed that blend. The free camera: 0x57FF30 hooked; called from those two places with the free camera on, the
// record gets the free camera's position, rotation and field of view before the matrix is made, so all the game makes
// from it (the view, its frustum) is the free camera's. While the game is paused its loop (0x75C400, state 2) skips the
// world's update and the camera system's tick with it (the probe: no calls), calling 0xACD870, 0x6792E0 and 0x71B1D0
// in place of 0x75CD30; in play 0x71B1D0 follows the camera system's tick (0x75C930). With the free camera on during the
// pause, LC2Hook ticks the camera system (0x502B80, thiscall on [0x19757E8], as 0x75D1D7 does) before that 0x71B1D0, so
// the managers make their views again, the free camera's.
namespace Features {
namespace {
constexpr std::uint32_t kPlayerManager = 0x54E1F58, kSession = 0x54E1F60;
constexpr std::uint32_t kHealthTable = 0x2983590, kHealthArray = 0x29D1830;
constexpr std::uint32_t kFindInstance = 0x6E6130, kCountLocalPlayers = 0x810290, kHealthPercent = 0x5C3240,
                        kHealthLookup = 0x4D6A50;
constexpr std::size_t kPlayerCount = 0x224, kPlayers = 0x22C, kPlayerNet = 0x22C, kNetMachine = 0x18, kPlayerInstanceId = 0x260;
constexpr std::size_t kInstanceHealthHandle = 0x68;
constexpr std::size_t kHealthHitPoints = 0x1D0, kHealthMax = 0x1D8, kHitPointsInt = 0x14, kHitPointsFloat = 0x18;
constexpr std::uint32_t kHealthSlots = 20000, kHealthComponents = 512, kHealthStride = 0x530;

using FindInstanceFn = void*(__cdecl*)(std::uint32_t idLow, std::uint32_t idHigh, int flag);
FindInstanceFn g_findInstance = nullptr;
std::uintptr_t g_playerManagerRef = 0, g_sessionRef = 0, g_healthTable = 0, g_healthArray = 0;

bool g_healthAvailable = false;
std::string g_healthStatus = "not checked yet";
std::atomic_bool g_infiniteHealth{false};
std::mutex g_playersLock;
std::vector<PlayerHealth> g_players;

const std::string kNotFound = "not found in LC2.exe yet (a later version)";

// the pause
constexpr std::uint32_t kPauseGame = 0x745070, kResumeGame = 0x745140, kGameState = 0x52CD30D;
constexpr int kPauseKind = 4;          // the pause menu's
constexpr std::uint8_t kStatePaused = 2;
using PauseGameFn = void(__cdecl*)(int leaveHud, int kind);
using ResumeGameFn = void(__cdecl*)(int kind);
PauseGameFn g_pauseGame = nullptr;
ResumeGameFn g_resumeGame = nullptr;
std::uintptr_t g_gameState = 0;
bool g_pauseAvailable = false;
std::string g_pauseStatus = kNotFound;

// the free camera
constexpr std::uint32_t kQuatToMatrix = 0x57FF30, kMainViewCall = 0x4F2AFF, kSecondViewCall = 0x4F303E;
constexpr std::size_t kRecordPosition = 0x80, kRecordRotation = 0x90, kRecordFov = 0xA0;
constexpr float kPi = 3.14159265358979f;
constexpr float kFreeCamRollSpeed = kPi * 0.5f;   // (ROTTRFramework's)
constexpr float kFreeCamFovScaleSpeed = 0.75f;
using QuatToMatrixFn = void(__thiscall*)(float* record, const float* rotation);
QuatToMatrixFn g_quatToMatrix = nullptr;
std::uintptr_t g_mainViewReturn = 0, g_secondViewReturn = 0;
bool g_freeCamAvailable = false;
std::string g_freeCamStatus = kNotFound;
std::atomic_bool g_freeCamera{false};
std::atomic_bool g_freeCamSeedPending{false};    // seeded on the game's thread, from the next record
std::atomic_bool g_freeCamInputResetRequested{false};
std::atomic_bool g_cameraSeen{false};
std::atomic<float> g_freeCamMoveSpeed{256.0f};
std::atomic<float> g_freeCamMouseSensitivity{0.0025f};
std::atomic<float> g_freeCamFovMultiplier{1.0f};
// the free camera itself (the game's thread only, where the camera manager runs)
bool g_freeCamSeeded = false;
float g_freeCamPos[3]{};
float g_freeCamQuat[4]{0.0f, 0.0f, 0.0f, 1.0f};
float g_freeCamYaw = 0.0f, g_freeCamPitch = 0.0f, g_freeCamRoll = 0.0f, g_freeCamBaseFov = 0.0f;
bool g_freeCamMousePrimed = false, g_freeCamTimerPrimed = false;
bool g_freeCamFovAddWasDown = false, g_freeCamFovSubtractWasDown = false;
POINT g_freeCamMouseCenter{};
LARGE_INTEGER g_freeCamLastCounter{};
std::uintptr_t g_managersSeen[4]{};
// the camera system ticked on paused frames
constexpr std::uint32_t kAfterCameraTick = 0x71B1D0, kPausedAfterCameraTickCall = 0x75C568, kCameraSystemTick = 0x502B80,
                        kCameraSystem = 0x19757E8;
using AfterCameraTickFn = void(__cdecl*)(int);
using CameraSystemTickFn = void(__thiscall*)(void* system);
AfterCameraTickFn g_afterCameraTick = nullptr;
CameraSystemTickFn g_cameraSystemTick = nullptr;
std::uintptr_t g_pausedAfterCameraTickReturn = 0, g_cameraSystemRef = 0;
bool g_pausedCameraLogged = false;
bool g_pausedCameraTickAvailable = false;

// (0.1.3) the game's thread: 0x71B1D0 from the paused loop (0x75C568); (0.1.4) in play the world's update (0x75CD30,
// called once a frame by the game loop at 0x75C5AF: animation, markup, inventories, the camera system's tick), LC2Hook's
// work after it. (0.1.3 took 0x71B1D0's other call, 0x75CD20, for play: the game never makes it in play.)
constexpr std::uint32_t kWorldUpdate = 0x75CD30, kWorldUpdateCall = 0x75C5AF;
using WorldUpdateFn = void(__cdecl*)();
WorldUpdateFn g_worldUpdate = nullptr;
bool g_gameThreadAvailable = false;
bool g_pausedTickAvailable = false;

// (0.1.4) F6: the game's UI hidden, ROTTRFramework's way (Rise's ScaleformManager layers' disable reasons). LC2.exe has
// TR2013's ScaleformManager (its static at 0x1F52D40, ScaleformManager::Get 0x53E920): +0x10 one disable mask a layer, 16
// layers (SetLayerDisabledExcept 0xAE4580 walks 16); SetLayerDisabled (0xAE4540, thiscall: the layer, disabled, the
// reason; reason 1 cleared sets the mask to 0) sets or clears a reason bit; a layer with any reason is not drawn. LC2Hook's
// reason is 0x80000000 (ROTTRFramework's), set on every layer each frame on the game's thread while hidden (the game's
// reason 1 clears the whole mask), taken off once when shown.
constexpr std::uint32_t kScaleformManagerGet = 0x53E920, kScaleformManager = 0x1F52D40, kSetLayerDisabled = 0xAE4540;
constexpr int kUiLayers = 16;
constexpr int kHudReason = static_cast<int>(0x80000000u);
using ScaleformManagerGetFn = void*(__cdecl*)();
using SetLayerDisabledFn = void(__thiscall*)(void* manager, int layer, bool disabled, int reason);
ScaleformManagerGetFn g_scaleformManagerGet = nullptr;
SetLayerDisabledFn g_setLayerDisabled = nullptr;
bool g_hudAvailable = false;
std::atomic_bool g_hudHidden{false};
bool g_hudApplied = false;   // (the game's thread)
std::mutex g_gameThreadLock;
std::vector<std::pair<void (*)(void*), void*>> g_gameThreadQueue;
// (registered at start while the hook may already run: a fixed list, its count published last)
// (0.1.47) 32, not 8: 0.1.41's two new modules (Render, Character) made the 3rd person camera's tick the ninth, silently
// left out - its keyboard direction fix (0.1.37) and the see-through silhouette's switch-off (0.1.17) never ran again
void (*g_gameThreadTicks[32])(bool) = {};
std::atomic<int> g_gameThreadTickCount{0};
bool g_playersAvailable = false;   // the player manager and the instance lookup (Infinite Health's checks)

// (0.1.3) F11: the game's damage. DamageInfo (0xA8 bytes, 16-aligned; its constructor 0x55E080): +0 the amount (float),
// +4 the damage type (-1), +8 its kind (1), +0xA6 flags (0x2: past invulnerability, as TakeDamage and ApplyDamage test it;
// 0x20: never below 1 hit point). HealthComponent::TakeDamage (0x5B8940, thiscall, the DamageInfo; true when it took
// it) checks the component can be hurt, then ApplyDamage (0x5D0550) takes the amount (after the difficulty's and the
// character's multipliers) from the hit points and, at 0, the death (0x5CB2D0: the death event 0x31F9CD4D, its RPC to
// the other machines, the death effects), as every blow in the game does.
constexpr std::uint32_t kDamageInfoCtor = 0x55E080, kTakeDamage = 0x5B8940;
constexpr std::size_t kDamageInfoBytes = 0xB0, kDamageFlags = 0xA6;
constexpr std::uint16_t kDamagePastInvulnerability = 0x2;
using DamageInfoCtorFn = void*(__thiscall*)(void* info);
using TakeDamageFn = bool(__thiscall*)(void* health, void* info);
DamageInfoCtorFn g_damageInfoCtor = nullptr;
TakeDamageFn g_takeDamage = nullptr;
bool g_killAvailable = false;
std::string g_killStatus = kNotFound;
std::atomic_bool g_killQueued{false};

// (0.1.3) F2: Fly mode. The player controller (0x7A16F00, 0x310 a slot, by the instance's slot +0x68 in the table
// 0x79C8A90; its +0x20B8 the instance), as NetInstance::RPC_MovePlayer (0x5A56F0) finds it to move a player: it adds the
// move to the controller's own (0xA0BEB0, thiscall: the move (16-aligned), its channel) and moves the instance by it
// (0xA2A970, the same arguments: the instance's +0x10 position, the controller's +0x4F0, the distance walked). Her motion:
// the controller's +0x21E0 (its +0 the instance) keeps six channels of forces at +0x20 (0x20 bytes each; channel 0 the
// gravity): 0xA13360 (thiscall: the channel, a note) clears one (the "No Gravity On" state property's way), 0xA32020
// (thiscall: the gravity, a note) clears them all, sets the gravity again and stops her (the instance's +0xC0 state, +0x10
// the speed). Fly mode clears her channels and speed each frame, moves her where it has her, and gives the gravity back
// (the game's default, 0xE483B4) when it is turned off.
constexpr std::uint32_t kControllerTable = 0x79C8A90, kControllerArray = 0x7A16F00;
constexpr std::size_t kControllerStride = 0x310, kControllerInstance = 0x20B8, kControllerMotion = 0x21E0;
constexpr std::uint32_t kAddMove = 0xA0BEB0, kMoveBy = 0xA2A970, kClearChannel = 0xA13360, kResetGravity = 0xA32020,
                        kDefaultGravity = 0xE483B4;
constexpr std::size_t kInstancePosition = 0x10, kInstanceMotionState = 0xC0, kMotionStateSpeed = 0x10;
constexpr int kFlyMoveChannel = 5, kMotionChannels = 6;
constexpr float kFlyMoveSpeed = 810.0f;   // (ROTTRFramework's)
using AddMoveFn = void(__thiscall*)(void* controller, const float* move, int channel);
using MoveByFn = void(__thiscall*)(void* controller, const float* move, int channel);
using ClearChannelFn = void(__thiscall*)(void* motion, int channel, const char* note);
using ResetGravityFn = void(__thiscall*)(void* motion, float gravity, const char* note);
AddMoveFn g_addMove = nullptr;
MoveByFn g_moveBy = nullptr;
ClearChannelFn g_clearChannel = nullptr;
ResetGravityFn g_resetGravity = nullptr;
std::uintptr_t g_controllerTable = 0, g_controllerArray = 0, g_defaultGravity = 0;
bool g_flyAvailable = false;
std::string g_flyStatus = kNotFound;
std::atomic_bool g_flyMode{false};
// (0.1.22) her time in the air and her fall's height, kept at 0 while she flies (the user: "Lara dies automatically after
// a few seconds of being in the air with it"). The game's state data reads them as player_time_inair (its getter
// 0x9271B0: the game's clock [0x52CD314] less the time she left the ground, +0x2A8 of the air state [player object
// +0xDB60]; landed (+0xF8) after it: the last flight's length) and player_fall_height_from_apex (0x927000: the player
// controller's apex +0xFB4 less her height, instance +0x18). The player object: 0x50FDF0 by her handle (table 0x6B1A940,
// 16 bytes a slot; objects 0x6B68BE0, 0xDBA0 each, 0x100; their own index / generation +0xDB90 / +0xDB94).
constexpr std::uint32_t kPlayerObjectTable = 0x6B1A940, kPlayerObjectArray = 0x6B68BE0, kGameClock = 0x52CD314;
constexpr std::size_t kPlayerObjectStride = 0xDBA0, kPlayerObjectAir = 0xDB60, kAirLeftGround = 0x2A8, kControllerApex = 0xFB4;
std::uintptr_t g_playerObjectTable = 0, g_playerObjectArray = 0, g_gameClock = 0;
bool g_flyAirKnown = false, g_flyAirLogged = false;
// (0.1.24) the deaths she still had while flying (the user: "the game still randomly kills her when she's in the air for
// a certain amount of time"; 0.1.23's log: the air time kept at 0, so not that clock). Every death of the game goes
// through HealthComponent's ApplyDamage (0x5D0550, thiscall: the DamageInfo; true when it took it): called from
// TakeDamage (0x5B8BDF, every blow, the levels' kill volumes and the state data's deaths) and the damage RPC (0x5CD5CA);
// its death (0x5CB2D0) only from it. Hooked: while she flies, damage to her own health component is refused (logged
// with what sent it: its amount, type +4, kind +8, flags +0xA6 and the callers).
constexpr std::uint32_t kApplyDamage = 0x5D0550;
using ApplyDamageFn = bool(__fastcall*)(void* health, void* edx, void* info);
ApplyDamageFn g_applyDamage = nullptr;
bool g_flyNoDamage = false;
int g_flyDamageLogs = 0;
// (0.1.25) The death itself (the user, 0.1.24: "F2 still killed Lara. Her health remained max, but she still ragdolled
// and couldn't be moved anymore"; the log: the damage refused came from 0x8C8E50, type 21 (0x15), her whole 1060 hit
// points, flags 0x212). The player's state machine (its object: +4 its data, [+4]+0x18 the states by index, +8 the
// instance, +0x16F0 the current state, +0x16F4 a pending transition; 0x44 bytes a state part from +0, each part's
// enter function at +0x1718 / +0x171C) changes state in 0x90C3F0 (thiscall: the transition; +0 the target state's
// index, +6 flags; `ret 4`, nothing returned; called by the transition check 0x92B8B9 when 0x908B60 finds one whose
// conditions hold): it leaves the old state (0x90B7B0, 0x90C8E0) and enters the new one (0x901D90 -> 0x90C7F0: the
// state's parent first, then each part's enter function, cdecl on the state machine). 0x8C8E50 is a part's enter
// function: it stops the controller (0xA37140, +0x74 |= 0x12), sets the state machine's +0x2DC, sends an event
// (0x9F2110, 0xB5615E4C), ragdolls her (0xA29530) and only then takes all her hit points. So a state change killed
// her, not damage. Hooked: while she flies, a transition of her state machine into a state that would run 0x8C8E50
// (the state or a parent) is refused; she stays in her state and the game asks again next frame.
constexpr std::uint32_t kStateTransition = 0x90C3F0, kStateKill = 0x8C8E50;
constexpr std::size_t kStatesData = 4, kStatesList = 0x18, kStatesInstance = 8, kStatesPending = 0x16F4, kStatePartSize = 0x44,
                      kStatePartEnterA = 0x1718, kStatePartEnterB = 0x171C, kStateParent = 0, kStateParts = 6, kStatePartList = 0x14;
using StateTransitionFn = void(__fastcall*)(void* states, void* edx, void* transition);
StateTransitionFn g_stateTransition = nullptr;
bool g_flyNoDeathState = false;
int g_flyStateLogs = 0;
// (0.1.26) The user (0.1.25): "She still dies when toggling fly mode off". The 0.1.25 log: the change to state 1059
// refused from 2.03 s after F2 on (every frame), then she died when F2 went off. Why: 0x908B60, the transition finder
// (the current state's transitions: state +8 count, +0x18 u16 ids into [[+4]+0x1C]; a transition +4 its conditions'
// count, +0xC their list, 0x14 bytes each: +0 kind (0x41 - 0x45 fixed checks 0x2E2 - 0x2E6), +4 the check's id; the
// check function at the part table's +0x1710, cdecl (state machine, part, condition), all must hold (0x907760)),
// parks a found transition with some flags as pending (+0x16F4), and a pending one is taken later without its
// conditions (0x908B85): 0.1.25 left the refused death parked, so it fired at F2 off. And the per-frame update
// 0x92A440 adds the frame time ([0x52CD334]) to +0x564, the time in the current state (0x901D9A sets it 0 on entry; +0x55C
// counts the frames): her falling state's clock ran on all flight (the death came 2 s into the fall). Now: the state
// machines are remembered by instance as their transitions pass; while she flies her time in state is kept 0 and a
// parked transition to a killing state dropped; at F2 off once more, so her fall starts fresh by the game's own rules
// (over a pit she still dies after it). The refused transition's conditions are logged once.
constexpr std::size_t kStatesTimeInState = 0x564, kTransitionConditionCount = 4, kTransitionConditions = 0xC, kConditionSize = 0x14,
                      kStatePartCheck = 0x1710;
struct StatesSeen {
    std::uintptr_t instance = 0, states = 0;
};
StatesSeen g_statesSeen[8]{};
int g_statesSeenNext = 0;
bool g_conditionsLogged = false;
// (0.1.26) the push after F2 off (the 0.1.24 log: 297, 257, 223, 189 cm sideways each 0.25 s after it: her flight's
// speed kept, not a wall): her sideways speed (the instance's motion state +0xC0, +0x10 the speed, as 0xA32020 stops
// her) kept 0 for 0.5 s after F2 off, so she drops where she is
std::uintptr_t g_flyOffInstance = 0;
ULONGLONG g_flyOffStopUntil = 0;

// (0.1.24) after F2 off: where she is for 2 s (the user: "it seems like the collision keeps pushing her away when
// toggling it off"), 8 lines a time, 3 times a run
int g_flyOffSamples = 0, g_flyOffWatches = 0;
float g_flyOffStart[3]{}, g_flyOffLast[3]{};
ULONGLONG g_flyOffNext = 0;
// (0.1.24) Do not pause on focus loss
std::atomic_bool g_noFocusPause{true};
// (the game's thread)
std::uintptr_t g_flyInstance = 0, g_flyController = 0;
float g_flyPos[3]{};
LARGE_INTEGER g_flyLastCounter{};
bool g_flyTimerPrimed = false;

// (0.1.3) the draw camera: each camera manager's main view as 0x57FF30 gets it (after the free camera), kept for the
// render thread. Several managers can make views (the menu's, the level's): the one that began last and still makes them.
struct ManagerView {
    std::uintptr_t manager = 0;
    ULONGLONG firstSeen = 0, lastSeen = 0;
    DrawCamera camera;
};
std::mutex g_drawCameraLock;
ManagerView g_managerViews[4];

// (game memory read on the render thread while the game's own thread runs: a fault there is caught, the frame skipped)
struct Read {
    template <typename T> static bool Value(std::uintptr_t address, T& out) {
        __try {
            out = *reinterpret_cast<const T*>(address);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
};

std::uintptr_t HealthByHandle(std::uint32_t slot, std::uint32_t generation) {
    if (!generation || slot >= kHealthSlots) return 0;
    const std::uintptr_t entry = g_healthTable + std::uintptr_t(slot) * 16;
    std::uint32_t index = 0, entryGeneration = 0;
    if (!Read::Value(entry, index) || !Read::Value(entry + 8, entryGeneration) || entryGeneration != generation) return 0;
    if (index >= kHealthComponents) return 0;
    const std::uintptr_t health = g_healthArray + std::uintptr_t(index) * kHealthStride;
    std::uint32_t ownSlot = 0, ownGeneration = 0;
    if (!Read::Value(health + 0x528, ownSlot) || !Read::Value(health + 0x52C, ownGeneration)) return 0;
    return ownSlot == index && ownGeneration == generation ? health : 0;
}

// The session's own machine ID (the session's virtual +0xC: thiscall, 64 bits in edx:eax).
bool LocalMachine(std::uint64_t& id) {
    std::uintptr_t session = 0;
    if (!Read::Value(g_sessionRef, session) || !session) return false;
    std::uintptr_t vtable = 0, function = 0;
    if (!Read::Value(session, vtable) || !Read::Value(vtable + 0xC, function) || !function) return false;
    using MachineFn = std::uint64_t(__thiscall*)(void*);
    __try {
        id = reinterpret_cast<MachineFn>(function)(reinterpret_cast<void*>(session));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* FindInstance(std::uint64_t id) {
    __try {
        return g_findInstance(static_cast<std::uint32_t>(id), static_cast<std::uint32_t>(id >> 32), 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool WriteHitPoints(std::uintptr_t hitPoints, int value) {
    __try {
        *reinterpret_cast<int*>(hitPoints + kHitPointsInt) = value;
        *reinterpret_cast<float*>(hitPoints + kHitPointsFloat) = static_cast<float>(value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void TickHealth() {
    std::vector<PlayerHealth> players;
    std::uintptr_t manager = 0;
    if (!Read::Value(g_playerManagerRef, manager) || !manager) {
        std::lock_guard<std::mutex> guard(g_playersLock);
        g_players.clear();
        return;
    }
    std::uint32_t count = 0;
    std::uintptr_t list = 0;
    std::uint64_t machine = 0;
    const bool knowMachine = LocalMachine(machine);
    if (Read::Value(manager + kPlayerCount, count) && Read::Value(manager + kPlayers, list) && list && count <= 16) {
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uintptr_t player = 0, net = 0;
            if (!Read::Value(list + i * 4, player) || !player) continue;
            PlayerHealth p;
            p.slot = int(i);
            std::uint64_t playerMachine = 0, instanceId = 0;
            if (Read::Value(player + kPlayerNet, net) && net && Read::Value(net + kNetMachine, playerMachine))
                p.local = knowMachine && playerMachine == machine;
            if (!Read::Value(player + kPlayerInstanceId, instanceId)) continue;
            const auto instance = reinterpret_cast<std::uintptr_t>(FindInstance(instanceId));
            if (!instance) continue;
            std::uint32_t slot = 0, generation = 0;
            if (!Read::Value(instance + kInstanceHealthHandle, slot) || !Read::Value(instance + kInstanceHealthHandle + 4, generation))
                continue;
            const std::uintptr_t health = HealthByHandle(slot, generation);
            std::uintptr_t hitPoints = 0;
            if (!health || !Read::Value(health + kHealthHitPoints, hitPoints) || !hitPoints) continue;
            if (!Read::Value(hitPoints + kHitPointsInt, p.hitPoints) || !Read::Value(health + kHealthMax, p.maxHitPoints)) continue;
            // (0.1.3: not once she is down, so a death (F11 among them) is not undone)
            if (g_infiniteHealth && p.local && p.maxHitPoints > 0 && p.hitPoints > 0 && p.hitPoints < p.maxHitPoints &&
                WriteHitPoints(hitPoints, p.maxHitPoints))
                p.hitPoints = p.maxHitPoints;
            players.push_back(p);
        }
    }
    std::lock_guard<std::mutex> guard(g_playersLock);
    g_players = std::move(players);
}

void InitHealth() {
    // the code the addresses come from, as the Steam build has it (relocated addresses: any bytes, checked by Points)
    static const std::uint16_t kCountLocal[] = {0x55, 0x8B, 0xEC, 0x8B, 0x91, 0x2C, 0x02, 0x00, 0x00, 0x56, 0x8B, 0xB1, 0x24, 0x02, 0x00, 0x00};
    static const std::uint16_t kPercent[] = {0x55, 0x8B, 0xEC, 0x51, 0x66, 0x0F, 0x6E, 0x89, 0xD8, 0x01, 0x00, 0x00, 0x0F, 0x5B, 0xC9,
                                             0x0F, 0x57, 0xD2, 0x0F, 0x2F, 0xCA, 0x76, 0x23, 0x8B, 0x81, 0xD0, 0x01, 0x00, 0x00};
    static const std::uint16_t kLookup[] = {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x0C, 0x8B, 0xC2, 0x83, 0xC8, 0x00, 0x74, 0x4A, 0x8B, 0x45, 0x08,
                                            0x3D, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x40, 0xC1, 0xE0, 0x04, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                            0x33, 0xC9, 0x39, 0x50, 0x08, 0x75, 0x31, 0x85, 0xC9, 0x75, 0x2D, 0x0B, 0x08, 0x8B, 0xC1, 0x0B,
                                            0xC2, 0x74, 0x25, 0x81, 0xF9, 0x00, 0x02, 0x00, 0x00, 0x73, 0x1D, 0x8B, 0xC1, 0x69, 0xC0, 0x30,
                                            0x05, 0x00, 0x00, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x39, 0x88, 0x28, 0x05, 0x00, 0x00};
    static const std::uint16_t kFind[] = {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x8B, 0x45, 0x0C, 0x3B, 0x0D};
    static const std::uint16_t kRefs[] = {0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x35};
    struct Check {
        const char* what;
        bool ok;
    } checks[] = {
        {"the local player count (0x810290)", Game::Matches(kCountLocalPlayers, kCountLocal, std::size(kCountLocal))},
        {"HealthComponent's health percentage (0x5C3240)", Game::Matches(kHealthPercent, kPercent, std::size(kPercent))},
        {"the health lookup (0x4D6A50)", Game::Matches(kHealthLookup, kLookup, std::size(kLookup)) &&
                                             Game::Points(kHealthLookup + 0x1B, kHealthTable) && Game::Points(kHealthLookup + 0x43, kHealthArray)},
        {"the instance lookup (0x6E6130)", Game::Matches(kFindInstance, kFind, std::size(kFind))},
        {"the player manager (0x744DB8)", Game::Matches(0x744DB8, kRefs, std::size(kRefs)) && Game::Points(0x744DBA, kSession) &&
                                              Game::Points(0x744DC0, kPlayerManager)},
    };
    for (const auto& c : checks)
        if (!c.ok) {
            g_healthStatus = std::string("LC2.exe differs at ") + c.what + " (another build?)";
            Log::Write("Infinite Health: unavailable: " + g_healthStatus);
            return;
        }
    g_playerManagerRef = Game::At(kPlayerManager);
    g_sessionRef = Game::At(kSession);
    g_healthTable = Game::At(kHealthTable);
    g_healthArray = Game::At(kHealthArray);
    g_findInstance = reinterpret_cast<FindInstanceFn>(Game::At(kFindInstance));
    g_healthAvailable = true;
    g_playersAvailable = true;   // (0.1.3: F2, F11, F9 and Birth find the player so)
    g_healthStatus.clear();
    g_infiniteHealth = Settings::GetBool(L"Player", L"InfiniteHealth", false);
    Log::Writef("Infinite Health: ready (player manager %p, health components %p)%s", reinterpret_cast<void*>(g_playerManagerRef),
                reinterpret_cast<void*>(g_healthArray), g_infiniteHealth ? ", on" : "");
}

void InitPause() {
    static const std::uint16_t kPause[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C, 0x81, 0x25, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                           0xFF, 0xEF, 0xFF, 0xFF, 0x6A, 0x01, 0xC6, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x02, 0xE8};
    static const std::uint16_t kResume[] = {0x55, 0x8B, 0xEC, 0xA0, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x3C, 0x02, 0x74, 0x04, 0x3C, 0x05};
    if (!Game::Matches(kPauseGame, kPause, std::size(kPause)) || !Game::Points(kPauseGame + 0x14, kGameState) ||
        !Game::Matches(kResumeGame, kResume, std::size(kResume)) || !Game::Points(kResumeGame + 4, kGameState)) {
        g_pauseStatus = "LC2.exe differs at the game's pause (0x745070, 0x745140; another build?)";
        Log::Write("Pause: unavailable: " + g_pauseStatus);
        return;
    }
    g_pauseGame = reinterpret_cast<PauseGameFn>(Game::At(kPauseGame));
    g_resumeGame = reinterpret_cast<ResumeGameFn>(Game::At(kResumeGame));
    g_gameState = Game::At(kGameState);
    g_pauseAvailable = true;
    g_pauseStatus.clear();
    Log::Write("Pause: ready (the game's own pause, 0x745070 / 0x745140)");
}

// ---- the free camera: ROTTRFramework's (its TickTrainerOwnedFreeCamera, yaw / pitch / roll, keys), on LC2.exe's record
void StoreFreeCamQuaternion(float x, float y, float z, float w) {
    const float lenSq = x * x + y * y + z * z + w * w;
    if (lenSq > 1.0e-12f) {
        const float invLen = 1.0f / std::sqrt(lenSq);
        x *= invLen; y *= invLen; z *= invLen; w *= invLen;
    } else {
        x = y = z = 0.0f; w = 1.0f;
    }
    g_freeCamQuat[0] = x; g_freeCamQuat[1] = y; g_freeCamQuat[2] = z; g_freeCamQuat[3] = w;
}

void BuildFreeCamQuaternionFromYawPitchRoll(float yaw, float pitch, float roll) {
    const float hy = yaw * 0.5f, hp = pitch * 0.5f, hr = roll * 0.5f;
    const float sy = std::sin(hy), cy = std::cos(hy);
    const float sp = std::sin(hp), cp = std::cos(hp);
    const float sr = std::sin(hr), cr = std::cos(hr);
    const float bx = cy * sp, by = -sy * sp, bz = -sy * cp, bw = cy * cp;
    StoreFreeCamQuaternion(bx * cr - bz * sr, bw * sr + by * cr, bz * cr + bx * sr, bw * cr - by * sr);
}

// From the record the game made this frame: where its camera is and looks, its field of view.
void SeedFreeCamera(const std::uint8_t* record) {
    const auto* coords = reinterpret_cast<const float*>(record + kRecordPosition);
    const auto* quat = reinterpret_cast<const float*>(record + kRecordRotation);
    const float fov = *reinterpret_cast<const float*>(record + kRecordFov);
    g_freeCamPos[0] = coords[0]; g_freeCamPos[1] = coords[1]; g_freeCamPos[2] = coords[2];
    g_freeCamBaseFov = std::isfinite(fov) && fov > 0.0f && fov < kPi ? fov : 0.0f;
    StoreFreeCamQuaternion(quat[0], quat[1], quat[2], quat[3]);
    const float qx = g_freeCamQuat[0], qy = g_freeCamQuat[1], qz = g_freeCamQuat[2], qw = g_freeCamQuat[3];
    // the direction it looks: its matrix's second row (0x57FF30's)
    const float fx = 2.0f * (qx * qy - qz * qw);
    const float fy = 1.0f - 2.0f * (qx * qx + qz * qz);
    const float fz = 2.0f * (qy * qz + qx * qw);
    g_freeCamYaw = std::atan2(fx, fy);
    g_freeCamPitch = std::asin(std::clamp(fz, -1.0f, 1.0f));
    // the roll: what is left of the rotation once yaw and pitch are taken out
    const float hy = g_freeCamYaw * 0.5f, hp = g_freeCamPitch * 0.5f;
    const float sy = std::sin(hy), cy = std::cos(hy);
    const float sp = std::sin(hp), cp = std::cos(hp);
    const float bx = cy * sp, by = -sy * sp, bz = -sy * cp, bw = cy * cp;
    const float residualY = bw * qy + bx * qz - by * qw - bz * qx;
    const float residualW = bw * qw + bx * qx + by * qy + bz * qz;
    float roll = 2.0f * std::atan2(residualY, residualW);
    while (roll > kPi) roll -= 2.0f * kPi;
    while (roll < -kPi) roll += 2.0f * kPi;
    g_freeCamRoll = roll;
    g_freeCamSeeded = true;
    Log::Writef("Camera: free camera from the game's camera at (%.1f, %.1f, %.1f), yaw %.1f, pitch %.1f, roll %.1f degrees, "
                "field of view %.1f degrees", coords[0], coords[1], coords[2], g_freeCamYaw * 180.0f / kPi,
                g_freeCamPitch * 180.0f / kPi, roll * 180.0f / kPi, g_freeCamBaseFov * 180.0f / kPi);
}

void ApplyFreeCamera(std::uint8_t* record) {
    auto* coords = reinterpret_cast<float*>(record + kRecordPosition);
    auto* quat = reinterpret_cast<float*>(record + kRecordRotation);
    coords[0] = g_freeCamPos[0];
    coords[1] = g_freeCamPos[1];
    coords[2] = g_freeCamPos[2];
    for (int i = 0; i < 4; ++i) quat[i] = g_freeCamQuat[i];
    if (g_freeCamBaseFov > 0.0f) {
        const float mul = std::clamp(g_freeCamFovMultiplier.load(std::memory_order_relaxed), 0.25f, 4.0f);
        // (radians here: kept short of a half turn, where the view's tangent has no end)
        *reinterpret_cast<float*>(record + kRecordFov) = std::clamp(g_freeCamBaseFov * mul, 0.02f, 3.0f);
    }
}

// (0.1.3) the camera the game draws with this frame (the game's thread; read on the render thread)
void KeepDrawCamera(std::uintptr_t manager, const std::uint8_t* record) {
    DrawCamera camera;
    std::memcpy(camera.position, record + kRecordPosition, sizeof(camera.position));
    std::memcpy(camera.quaternion, record + kRecordRotation, sizeof(camera.quaternion));
    camera.fov = *reinterpret_cast<const float*>(record + kRecordFov);
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> guard(g_drawCameraLock);
    ManagerView* slot = nullptr;
    for (ManagerView& view : g_managerViews)
        if (view.manager == manager) slot = &view;
    if (!slot) {   // a new one, or the one seen longest ago
        slot = &g_managerViews[0];
        for (ManagerView& view : g_managerViews)
            if (view.lastSeen < slot->lastSeen) slot = &view;
        slot->manager = manager;
        slot->firstSeen = now;
    }
    slot->lastSeen = now;
    slot->camera = camera;
}

float FreeCamDeltaSeconds() {
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (!g_freeCamTimerPrimed) {
        g_freeCamLastCounter = now;
        g_freeCamTimerPrimed = true;
        return 0.0f;
    }
    const double seconds = static_cast<double>(now.QuadPart - g_freeCamLastCounter.QuadPart) / static_cast<double>(freq.QuadPart);
    g_freeCamLastCounter = now;
    return static_cast<float>(std::clamp(seconds, 0.0, 0.05));
}

bool KeyHeld(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

void ResetFreeCamInputState() {
    g_freeCamMousePrimed = false;
    g_freeCamTimerPrimed = false;
    g_freeCamFovAddWasDown = false;
    g_freeCamFovSubtractWasDown = false;
}

// Mouse: look (Z / X roll); W A S D: fly, E / Q up and down, Shift 4 x faster, Ctrl 4 x slower; numpad + / -: the field
// of view. Nothing while the menu takes the keys and mouse, or while the game's window is not in front.
void TickFreeCamera() {
    if (g_freeCamInputResetRequested.exchange(false, std::memory_order_acq_rel)) ResetFreeCamInputState();
    const float dt = FreeCamDeltaSeconds();

    const bool menuOwnsInput = Overlay::OwnsInput();
    if (!menuOwnsInput) {
        const bool addDown = KeyHeld(VK_ADD), subtractDown = KeyHeld(VK_SUBTRACT);
        float fovDelta = 0.0f;
        if (addDown && !g_freeCamFovAddWasDown) fovDelta += 0.05f;
        if (subtractDown && !g_freeCamFovSubtractWasDown) fovDelta -= 0.05f;
        if (dt > 0.0f) {
            if (addDown) fovDelta += kFreeCamFovScaleSpeed * dt;
            if (subtractDown) fovDelta -= kFreeCamFovScaleSpeed * dt;
        }
        g_freeCamFovAddWasDown = addDown;
        g_freeCamFovSubtractWasDown = subtractDown;
        if (fovDelta != 0.0f)
            g_freeCamFovMultiplier.store(std::clamp(g_freeCamFovMultiplier.load(std::memory_order_relaxed) + fovDelta, 0.25f, 4.0f),
                                         std::memory_order_relaxed);
    } else {
        g_freeCamFovAddWasDown = false;
        g_freeCamFovSubtractWasDown = false;
        g_freeCamMousePrimed = false;
        return;
    }

    HWND hwnd = GetForegroundWindow();
    DWORD foregroundProcessId = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &foregroundProcessId);
    if (!hwnd || foregroundProcessId != GetCurrentProcessId()) {
        g_freeCamMousePrimed = false;
        ClipCursor(nullptr);
        return;
    }
    RECT client{};
    if (!GetClientRect(hwnd, &client)) return;
    POINT center{(client.left + client.right) / 2, (client.top + client.bottom) / 2};
    ClientToScreen(hwnd, &center);
    POINT cursor{};
    GetCursorPos(&cursor);
    if (!g_freeCamMousePrimed) {
        SetCursorPos(center.x, center.y);
        g_freeCamMouseCenter = center;
        g_freeCamMousePrimed = true;
        return;
    }
    const LONG dx = cursor.x - g_freeCamMouseCenter.x, dy = cursor.y - g_freeCamMouseCenter.y;
    SetCursorPos(center.x, center.y);
    g_freeCamMouseCenter = center;

    const float sensitivity = std::clamp(g_freeCamMouseSensitivity.load(std::memory_order_relaxed), 0.0001f, 0.02f);
    float yaw = g_freeCamYaw, pitch = g_freeCamPitch, roll = g_freeCamRoll;
    bool orientationChanged = false;
    if (dx != 0 || dy != 0) {
        yaw += static_cast<float>(dx) * sensitivity;
        while (yaw > kPi) yaw -= 2.0f * kPi;
        while (yaw < -kPi) yaw += 2.0f * kPi;
        pitch -= static_cast<float>(dy) * sensitivity;
        pitch = std::clamp(pitch, -kPi * 0.495f, kPi * 0.495f);
        orientationChanged = true;
    }
    float rollInput = 0.0f;
    if (KeyHeld('Z')) rollInput -= 1.0f;
    if (KeyHeld('X')) rollInput += 1.0f;
    if (rollInput != 0.0f && dt > 0.0f) {
        roll += rollInput * kFreeCamRollSpeed * dt;
        while (roll > kPi) roll -= 2.0f * kPi;
        while (roll < -kPi) roll += 2.0f * kPi;
        orientationChanged = true;
    }
    if (orientationChanged) {
        g_freeCamYaw = yaw;
        g_freeCamPitch = pitch;
        g_freeCamRoll = roll;
        BuildFreeCamQuaternionFromYawPitchRoll(yaw, pitch, roll);
    }

    float forwardInput = 0.0f, rightInput = 0.0f, upInput = 0.0f;
    if (KeyHeld('W')) forwardInput += 1.0f;
    if (KeyHeld('S')) forwardInput -= 1.0f;
    if (KeyHeld('D')) rightInput += 1.0f;
    if (KeyHeld('A')) rightInput -= 1.0f;
    if (KeyHeld('E')) upInput += 1.0f;
    if (KeyHeld('Q')) upInput -= 1.0f;
    const float inputLenSq = forwardInput * forwardInput + rightInput * rightInput + upInput * upInput;
    if (inputLenSq > 0.0f && dt > 0.0f) {
        const float invLen = 1.0f / std::sqrt(inputLenSq);
        forwardInput *= invLen;
        rightInput *= invLen;
        upInput *= invLen;
        const float cy = std::cos(yaw), sy = std::sin(yaw);
        const float cp = std::cos(pitch), sp = std::sin(pitch);
        const float fx = sy * cp, fy = cy * cp, fz = sp;
        const float rx = cy, ry = -sy;
        float speed = std::clamp(g_freeCamMoveSpeed.load(std::memory_order_relaxed), 0.1f, 1024.0f);
        if (KeyHeld(VK_SHIFT)) speed *= 4.0f;
        if (KeyHeld(VK_CONTROL)) speed *= 0.25f;
        const float step = speed * dt;
        g_freeCamPos[0] += (fx * forwardInput + rx * rightInput) * step;
        g_freeCamPos[1] += (fy * forwardInput + ry * rightInput) * step;
        g_freeCamPos[2] += (fz * forwardInput + upInput) * step;
    }
}

// 0x57FF30 (thiscall: the record's matrix from the quaternion at its +0x90), for every caller; the two view builders'
// calls get the free camera first.
void __fastcall HookQuatToMatrix(float* record, void*, const float* rotation) {
    const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    auto* bytes = reinterpret_cast<std::uint8_t*>(record);
    if ((from == g_mainViewReturn || from == g_secondViewReturn) && reinterpret_cast<const std::uint8_t*>(rotation) == bytes + kRecordRotation) {
        // (which managers make a view: the manager is in the view builder's frame, 0x4F26D0's [ebp-0x20], 0x4F2BD0's
        // [ebp-0x24], the record at ebp-0x1E0)
        const std::uintptr_t manager = *reinterpret_cast<const std::uintptr_t*>(bytes + (from == g_mainViewReturn ? 0x1C0 : 0x1BC));
        for (std::uintptr_t& seen : g_managersSeen) {
            if (seen == manager) break;
            if (!seen) {
                seen = manager;
                Log::Writef("Camera: a camera manager makes a view: %08X (its %s view)", unsigned(manager),
                            from == g_mainViewReturn ? "main" : "second");
                break;
            }
        }
        if (!g_cameraSeen.load(std::memory_order_relaxed)) g_cameraSeen.store(true, std::memory_order_release);
        // (0.1.14) the behind-Lara camera first (held still while the free camera is on, which starts from it and wins)
        const bool freeCameraOn = g_freeCamera.load(std::memory_order_acquire);
        BehindCamera::Apply(bytes, !freeCameraOn, manager);   // (0.1.19: the manager, for its cinematic camera flag)
        if (freeCameraOn) {
            if (g_freeCamSeedPending.exchange(false, std::memory_order_acq_rel)) {
                SeedFreeCamera(bytes);
                ResetFreeCamInputState();
            }
            if (g_freeCamSeeded) {
                TickFreeCamera();
                ApplyFreeCamera(bytes);
            }
        }
        if (from == g_mainViewReturn) KeepDrawCamera(manager, bytes);   // (0.1.3)
    }
    g_quatToMatrix(record, rotation);
}

// ---- (0.1.3) the players on this machine --------------------------------------------------------------------------
std::uintptr_t PlayerInstanceOf(std::uintptr_t player) {
    std::uint64_t instanceId = 0;
    if (!Read::Value(player + kPlayerInstanceId, instanceId) || !instanceId) return 0;
    return reinterpret_cast<std::uintptr_t>(FindInstance(instanceId));
}

std::uintptr_t FirstLocalPlayer(std::uintptr_t* playerOut) {
    if (!g_playersAvailable) return 0;
    std::uintptr_t manager = 0, list = 0;
    std::uint32_t count = 0;
    if (!Read::Value(g_playerManagerRef, manager) || !manager || !Read::Value(manager + kPlayerCount, count) ||
        !Read::Value(manager + kPlayers, list) || !list || count > 16)
        return 0;
    std::uint64_t machine = 0;
    const bool knowMachine = LocalMachine(machine);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uintptr_t player = 0, net = 0;
        std::uint64_t playerMachine = 0;
        if (!Read::Value(list + i * 4, player) || !player) continue;
        if (knowMachine && Read::Value(player + kPlayerNet, net) && net && Read::Value(net + kNetMachine, playerMachine) &&
            playerMachine != machine)
            continue;
        if (const std::uintptr_t instance = PlayerInstanceOf(player)) {
            if (playerOut) *playerOut = player;
            return instance;
        }
    }
    return 0;
}
std::uintptr_t FirstLocalPlayerInstance() { return FirstLocalPlayer(nullptr); }

std::uintptr_t HealthOfInstance(std::uintptr_t instance) {
    std::uint32_t slot = 0, generation = 0;
    if (!instance || !Read::Value(instance + kInstanceHealthHandle, slot) || !Read::Value(instance + kInstanceHealthHandle + 4, generation))
        return 0;
    return HealthByHandle(slot, generation);
}

// ---- (0.1.3) F11: the kill (the game's thread) ----------------------------------------------------------------------
bool TakeLethalDamage(std::uintptr_t health, float amount, bool& took) {
    alignas(16) std::uint8_t info[kDamageInfoBytes]{};
    __try {
        g_damageInfoCtor(info);
        *reinterpret_cast<float*>(info) = amount;
        *reinterpret_cast<std::uint16_t*>(info + kDamageFlags) |= kDamagePastInvulnerability;
        took = g_takeDamage(reinterpret_cast<void*>(health), info);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void KillOnGameThread() {
    const std::uintptr_t instance = FirstLocalPlayerInstance();
    const std::uintptr_t health = HealthOfInstance(instance);
    std::uintptr_t hitPoints = 0;
    int hp = 0, maxHp = 0;
    if (!health || !Read::Value(health + kHealthHitPoints, hitPoints) || !hitPoints || !Read::Value(hitPoints + kHitPointsInt, hp) ||
        !Read::Value(health + kHealthMax, maxHp)) {
        Log::Write("Player: F11 kill: no player of this machine with health in the game");
        return;
    }
    if (hp <= 0) {
        Log::Write("Player: F11 kill: she is already down");
        return;
    }
    // (far more than she has: the game's multipliers, e.g. the difficulty's, still leave it lethal)
    const float amount = std::max(1.0e6f, static_cast<float>(std::max(hp, maxHp)) * 1000.0f);
    bool took = false;
    if (!TakeLethalDamage(health, amount, took)) {
        Log::Write("Player: F11 kill: the game's damage faulted");
        return;
    }
    int after = 0;
    Read::Value(hitPoints + kHitPointsInt, after);
    Log::Writef("Player: F11 kill: lethal damage given (HealthComponent::TakeDamage %s; hit points %d -> %d)",
                took ? "took it" : "refused it", hp, after);
}

// ---- (0.1.3) F2: Fly mode (the game's thread) -----------------------------------------------------------------------
std::uintptr_t ControllerOf(std::uintptr_t instance) {
    std::uint32_t slot = 0;
    if (!instance || !Read::Value(instance + 0x68, slot) || slot >= kHealthSlots) return 0;
    std::uint32_t index = 0;
    if (!Read::Value(g_controllerTable + std::uintptr_t(slot) * 16, index) || index > 0xFFFF) return 0;
    std::uintptr_t controller = 0, owner = 0;
    if (!Read::Value(g_controllerArray + std::uintptr_t(index) * kControllerStride, controller) || !controller ||
        !Read::Value(controller + kControllerInstance, owner) || owner != instance)
        return 0;
    return controller;
}

float FlyDeltaSeconds() {
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (!g_flyTimerPrimed) {
        g_flyLastCounter = now;
        g_flyTimerPrimed = true;
        return 0.0f;
    }
    const double seconds = static_cast<double>(now.QuadPart - g_flyLastCounter.QuadPart) / static_cast<double>(freq.QuadPart);
    g_flyLastCounter = now;
    return static_cast<float>(std::clamp(seconds, 0.0, 0.05));
}

// The ground's forward and right along the game camera (ROTTRFramework's CameraRelativeFlyAxes)
void FlyAxes(float forward[2], float right[2]) {
    DrawCamera camera;
    if (!GetDrawCamera(camera)) return;
    const float qx = camera.quaternion[0], qy = camera.quaternion[1], qz = camera.quaternion[2], qw = camera.quaternion[3];
    float fx = 2.0f * (qx * qy - qz * qw), fy = 1.0f - 2.0f * (qx * qx + qz * qz);
    float len = std::sqrt(fx * fx + fy * fy);
    if (len < 0.05f) {   // looking straight down: its up instead
        fx = 2.0f * (qx * qz + qy * qw);
        fy = 2.0f * (qy * qz - qx * qw);
        len = std::sqrt(fx * fx + fy * fy);
        if (len < 0.05f) return;
    }
    forward[0] = fx / len;
    forward[1] = fy / len;
    right[0] = forward[1];
    right[1] = -forward[0];
}

bool FlyStep(std::uintptr_t instance, std::uintptr_t controller, const float* target) {
    __try {
        const auto motion = reinterpret_cast<void*>(controller + kControllerMotion);
        for (int channel = 0; channel < kMotionChannels; ++channel) g_clearChannel(motion, channel, "LC2Hook Fly mode");
        if (const auto state = *reinterpret_cast<std::uint8_t* const*>(instance + kInstanceMotionState))
            std::memset(const_cast<std::uint8_t*>(state) + kMotionStateSpeed, 0, 16);
        const auto* position = reinterpret_cast<const float*>(instance + kInstancePosition);
        alignas(16) float move[4]{target[0] - position[0], target[1] - position[1], target[2] - position[2], 0.0f};
        if (move[0] != 0.0f || move[1] != 0.0f || move[2] != 0.0f) {
            g_addMove(reinterpret_cast<void*>(controller), move, kFlyMoveChannel);
            g_moveBy(reinterpret_cast<void*>(controller), move, kFlyMoveChannel);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void FlyGiveGravityBack(std::uintptr_t controller) {
    __try {
        g_resetGravity(reinterpret_cast<void*>(controller + kControllerMotion), *reinterpret_cast<const float*>(g_defaultGravity),
                       "LC2Hook Fly mode off");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// (0.1.22) she just left the ground and has fallen nothing: the game's state data never sees a long fall while she flies
bool FlyKeepAirborneFreshGuarded(std::uintptr_t instance, std::uintptr_t controller) {
    __try {
        const std::uint32_t slot = *reinterpret_cast<const std::uint32_t*>(instance + 0x68);
        const std::uint32_t generation = *reinterpret_cast<const std::uint32_t*>(instance + 0x6C);
        if (generation && slot < kHealthSlots) {
            const std::uintptr_t row = g_playerObjectTable + std::uintptr_t(slot) * 16;
            const std::uint32_t index = *reinterpret_cast<const std::uint32_t*>(row);
            if (*reinterpret_cast<const std::uint32_t*>(row + 8) == generation && index < 0x100) {
                const std::uintptr_t object = g_playerObjectArray + std::uintptr_t(index) * kPlayerObjectStride;
                if (*reinterpret_cast<const std::uint32_t*>(object + 0xDB90) == index &&
                    *reinterpret_cast<const std::uint32_t*>(object + 0xDB94) == generation)
                    if (const std::uintptr_t air = *reinterpret_cast<const std::uintptr_t*>(object + kPlayerObjectAir))
                        *reinterpret_cast<std::uint32_t*>(air + kAirLeftGround) = *reinterpret_cast<const std::uint32_t*>(g_gameClock);
            }
        }
        // the apex at her height: no fall to measure
        *reinterpret_cast<float*>(controller + kControllerApex) = *reinterpret_cast<const float*>(instance + kInstancePosition + 8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void FlyKeepAirborneFresh(std::uintptr_t instance, std::uintptr_t controller) {
    if (!g_flyAirKnown || !FlyKeepAirborneFreshGuarded(instance, controller) || g_flyAirLogged) return;
    g_flyAirLogged = true;
    Log::Write("Player: Fly mode keeps her time in the air and her fall's height at 0 (the game's long-fall death)");
}

// (0.1.24) while she flies, no damage reaches her: whatever the game sends (a kill volume, the state data's fall death,
// an enemy) is refused at ApplyDamage, the one way to the death
bool __fastcall HookApplyDamage(void* health, void* edx, void* info) {
    if (g_flyInstance && health &&   // (0.1.26: until Fly mode's off step has run)
        reinterpret_cast<std::uintptr_t>(health) == HealthOfInstance(g_flyInstance)) {
        if (g_flyDamageLogs < 12) {
            ++g_flyDamageLogs;
            float amount = 0.0f;
            std::int32_t type = 0, kind = 0;
            std::uint16_t flags = 0;
            const auto at = reinterpret_cast<std::uintptr_t>(info);
            Read::Value(at, amount);
            Read::Value(at + 4, type);
            Read::Value(at + 8, kind);
            Read::Value(at + kDamageFlags, flags);
            void* frames[8]{};
            const USHORT count = CaptureStackBackTrace(1, 8, frames, nullptr);
            char callers[160]{};
            std::size_t used = 0;
            for (USHORT i = 0; i < count && used + 12 < sizeof(callers); ++i) {
                const auto address = reinterpret_cast<std::uintptr_t>(frames[i]);
                if (address < Game::Base() || address >= Game::Base() + 0x2000000) continue;   // (LC2.exe's own)
                used += std::snprintf(callers + used, sizeof(callers) - used, " %08X", unsigned(address - Game::Base() + Game::kImageBase));
            }
            Log::Writef("Player: Fly mode refused damage to her: %.1f (type %d, kind %d, flags %04X; from%s)", amount, type, kind,
                        unsigned(flags), used ? callers : " -");
        }
        return false;
    }
    return g_applyDamage(health, edx, info);
}

// true when entering the transition's state runs the kill (the state, or a parent: entered first)
bool StateKillsGuarded(std::uintptr_t states, std::uintptr_t transition, std::uintptr_t kill, int& index) {
    __try {
        std::uintptr_t t = transition;
        if (((*reinterpret_cast<const std::uint8_t*>(t + 6) >> 4) & 1) != 0)   // (as 0x90C400: a pending one instead)
            if (const std::uintptr_t pending = *reinterpret_cast<const std::uintptr_t*>(states + kStatesPending)) t = pending;
        std::int16_t id = *reinterpret_cast<const std::int16_t*>(t);
        index = id;
        const std::uintptr_t list = *reinterpret_cast<const std::uintptr_t*>(*reinterpret_cast<const std::uintptr_t*>(states + kStatesData) + kStatesList);
        for (int depth = 0; depth < 8 && id >= 0; ++depth) {
            const std::uintptr_t state = *reinterpret_cast<const std::uintptr_t*>(list + std::uintptr_t(id) * 4);
            if (!state) return false;
            const std::uint16_t parts = *reinterpret_cast<const std::uint16_t*>(state + kStateParts);
            const auto* ids = *reinterpret_cast<const std::int16_t* const*>(state + kStatePartList);
            for (std::uint16_t i = 0; i < parts && i < 256; ++i) {
                if (ids[i] < 0) continue;
                const std::uintptr_t part = states + std::uintptr_t(ids[i]) * kStatePartSize;
                if (*reinterpret_cast<const std::uintptr_t*>(part + kStatePartEnterA) == kill ||
                    *reinterpret_cast<const std::uintptr_t*>(part + kStatePartEnterB) == kill)
                    return true;
            }
            id = *reinterpret_cast<const std::int16_t*>(state + kStateParent);
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// (0.1.26) a transition's conditions, once in the log: each one's kind, check id, check function (as LC2.exe's file has
// it) and its 0x14 bytes
void LogConditions(std::uintptr_t states, std::uintptr_t transition) {
    std::uint16_t count = 0;
    std::uintptr_t list = 0;
    if (!Read::Value(transition + kTransitionConditionCount, count) || !Read::Value(transition + kTransitionConditions, list) || !list)
        return;
    Log::Writef("Player: the death's transition has %u condition(s):", unsigned(count));
    for (std::uint16_t i = 0; i < count && i < 8; ++i) {
        const std::uintptr_t c = list + std::uintptr_t(i) * kConditionSize;
        std::uint32_t kind = 0, words[5]{};
        std::int16_t id = -1;
        if (!Read::Value(c, kind) || !Read::Value(c + 4, id)) return;
        for (int w = 0; w < 5; ++w) Read::Value(c + std::uintptr_t(w) * 4, words[w]);
        const int check = kind >= 0x41 && kind <= 0x45 ? int(0x2E2 + (kind - 0x41)) : int(id);
        std::uintptr_t fn = 0;
        if (check >= 0) Read::Value(states + std::uintptr_t(check) * kStatePartSize + kStatePartCheck, fn);
        Log::Writef("Player:   condition %u: kind %u, check %d at %08X; %08X %08X %08X %08X %08X", unsigned(i), unsigned(kind), check,
                    fn ? unsigned(fn - Game::Base() + Game::kImageBase) : 0u, words[0], words[1], words[2], words[3], words[4]);
    }
}

void NoteStates(std::uintptr_t instance, std::uintptr_t states) {
    for (StatesSeen& seen : g_statesSeen)
        if (seen.instance == instance) {
            seen.states = states;
            return;
        }
    g_statesSeen[g_statesSeenNext] = StatesSeen{instance, states};
    g_statesSeenNext = (g_statesSeenNext + 1) % int(std::size(g_statesSeen));
}
std::uintptr_t StatesOf(std::uintptr_t instance) {
    for (const StatesSeen& seen : g_statesSeen)
        if (seen.instance == instance && instance) return seen.states;
    return 0;
}

// (0.1.26) her state machine's time in state 0 and a parked killing transition dropped; false when it is not hers
bool KeepStatesFreshGuarded(std::uintptr_t states, std::uintptr_t instance, std::uintptr_t kill, bool& dropped) {
    __try {
        if (*reinterpret_cast<const std::uintptr_t*>(states + kStatesInstance) != instance) return false;
        *reinterpret_cast<float*>(states + kStatesTimeInState) = 0.0f;
        if (const std::uintptr_t pending = *reinterpret_cast<const std::uintptr_t*>(states + kStatesPending)) {
            int index = -1;
            if (StateKillsGuarded(states, pending, kill, index)) {
                *reinterpret_cast<std::uintptr_t*>(states + kStatesPending) = 0;
                dropped = true;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void KeepStatesFresh(std::uintptr_t instance, const char* when) {
    const std::uintptr_t states = StatesOf(instance);
    if (!states || !g_flyNoDeathState) return;
    bool dropped = false;
    if (!KeepStatesFreshGuarded(states, instance, Game::At(kStateKill), dropped)) return;
    if (dropped && g_flyStateLogs < 12) {
        ++g_flyStateLogs;
        Log::Writef("Player: Fly mode dropped her state machine's parked death (%s)", when);
    }
}

void __fastcall HookStateTransition(void* states, void* edx, void* transition) {
    std::uintptr_t instance = 0;
    if (states && Read::Value(reinterpret_cast<std::uintptr_t>(states) + kStatesInstance, instance) && instance)
        NoteStates(instance, reinterpret_cast<std::uintptr_t>(states));   // (0.1.26)
    // (0.1.26: until Fly mode's off step on the game's thread has run, not only while F2's flag is on: the key turns it off
    // on the window's thread, and the game's next update came first and let the parked death through)
    if (g_flyInstance && states && transition && instance == g_flyInstance) {
        int index = -1;
        const auto s = reinterpret_cast<std::uintptr_t>(states), t = reinterpret_cast<std::uintptr_t>(transition);
        if (StateKillsGuarded(s, t, Game::At(kStateKill), index)) {
            if (g_flyStateLogs < 12) {
                ++g_flyStateLogs;
                Log::Writef("Player: Fly mode refused her state machine's change to state %d (it kills her: 0x8C8E50)", index);
            }
            if (!g_conditionsLogged) {
                g_conditionsLogged = true;
                std::uintptr_t pending = 0;
                std::uint8_t flags = 0;
                Read::Value(t + 6, flags);
                LogConditions(s, ((flags >> 4) & 1) && Read::Value(s + kStatesPending, pending) && pending ? pending : t);
            }
            KeepStatesFresh(instance, "refused");   // (0.1.26: not left parked)
            return;
        }
    }
    g_stateTransition(states, edx, transition);
}

// (0.1.26) her sideways speed 0 (the vertical kept: she falls as the game has her)
void StopSidewaysSpeed(std::uintptr_t instance) {
    __try {
        if (const auto state = *reinterpret_cast<std::uint8_t* const*>(instance + kInstanceMotionState)) {
            reinterpret_cast<float*>(state + kMotionStateSpeed)[0] = 0.0f;
            reinterpret_cast<float*>(state + kMotionStateSpeed)[1] = 0.0f;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// (0.1.24) where she is after F2 off, every 0.25 s for 2 s (what moves her then)
void WatchAfterFly() {
    if (g_flyOffSamples <= 0 || GetTickCount64() < g_flyOffNext) return;
    const std::uintptr_t instance = FirstLocalPlayerInstance();
    float p[3]{};
    if (!instance || !Read::Value(instance + kInstancePosition, p[0]) || !Read::Value(instance + kInstancePosition + 4, p[1]) ||
        !Read::Value(instance + kInstancePosition + 8, p[2])) {
        g_flyOffSamples = 0;
        return;
    }
    const float step = std::sqrt((p[0] - g_flyOffLast[0]) * (p[0] - g_flyOffLast[0]) + (p[1] - g_flyOffLast[1]) * (p[1] - g_flyOffLast[1]));
    Log::Writef("Player: after Fly mode %.2f s: at (%.0f, %.0f, %.0f), %.0f cm sideways and %.0f cm up since it was turned off "
                "(%.0f cm sideways in the last 0.25 s)",
                0.25f * float(9 - g_flyOffSamples), p[0], p[1], p[2],
                std::sqrt((p[0] - g_flyOffStart[0]) * (p[0] - g_flyOffStart[0]) + (p[1] - g_flyOffStart[1]) * (p[1] - g_flyOffStart[1])),
                p[2] - g_flyOffStart[2], step);
    float speed[3]{};   // (0.1.26) her motion state's speed
    std::uintptr_t state = 0;
    if (Read::Value(instance + kInstanceMotionState, state) && state)
        for (int i = 0; i < 3; ++i) Read::Value(state + kMotionStateSpeed + std::uintptr_t(i) * 4, speed[i]);
    Log::Writef("Player:   her speed (%.0f, %.0f, %.0f) cm/s", speed[0], speed[1], speed[2]);
    std::memcpy(g_flyOffLast, p, sizeof(p));
    --g_flyOffSamples;
    g_flyOffNext = GetTickCount64() + 250;
}

void TickFly(bool paused) {
    const bool on = g_flyMode.load(std::memory_order_acquire);
    if (!on) {
        if (g_flyInstance) {
            if (ControllerOf(g_flyInstance) == g_flyController) FlyGiveGravityBack(g_flyController);
            Log::Write("Player: Fly mode off (the game's gravity given back)");
            // (0.1.24) watch where she goes
            float p[3]{};
            if (g_flyOffWatches < 6 && Read::Value(g_flyInstance + kInstancePosition, p[0]) &&
                Read::Value(g_flyInstance + kInstancePosition + 4, p[1]) && Read::Value(g_flyInstance + kInstancePosition + 8, p[2])) {
                ++g_flyOffWatches;
                std::memcpy(g_flyOffStart, p, sizeof(p));
                std::memcpy(g_flyOffLast, p, sizeof(p));
                g_flyOffSamples = 8;
                g_flyOffNext = GetTickCount64() + 250;
                Log::Writef("Player: Fly mode turned off at (%.0f, %.0f, %.0f)", p[0], p[1], p[2]);
            }
            // (0.1.26) her fall starts fresh (no parked death, its clock at 0) and without her flight's speed
            KeepStatesFresh(g_flyInstance, "F2 off");
            g_flyOffInstance = g_flyInstance;
            g_flyOffStopUntil = GetTickCount64() + 500;
            g_flyInstance = g_flyController = 0;
        }
        if (!paused && g_flyOffInstance && GetTickCount64() < g_flyOffStopUntil) StopSidewaysSpeed(g_flyOffInstance);
        if (!paused) WatchAfterFly();
        return;
    }
    g_flyOffSamples = 0;
    g_flyOffStopUntil = 0;
    const std::uintptr_t instance = FirstLocalPlayerInstance();
    const std::uintptr_t controller = ControllerOf(instance);
    if (!controller) {
        g_flyTimerPrimed = false;
        return;
    }
    if (instance != g_flyInstance || controller != g_flyController) {
        if (!Read::Value(instance + kInstancePosition, g_flyPos[0]) || !Read::Value(instance + kInstancePosition + 4, g_flyPos[1]) ||
            !Read::Value(instance + kInstancePosition + 8, g_flyPos[2]))
            return;
        g_flyInstance = instance;
        g_flyController = controller;
        g_flyTimerPrimed = false;
        Log::Writef("Player: Fly mode on at (%.0f, %.0f, %.0f) (instance %p, controller %p)", g_flyPos[0], g_flyPos[1], g_flyPos[2],
                    reinterpret_cast<void*>(instance), reinterpret_cast<void*>(controller));
    }
    const float dt = FlyDeltaSeconds();
    // W A S D along the camera, Q up, Z down, Shift 3x; not while the menu has the keys, the free camera flies or the
    // game's window is not in front
    HWND foreground = GetForegroundWindow();
    DWORD foregroundProcess = 0;
    if (foreground) GetWindowThreadProcessId(foreground, &foregroundProcess);
    if (!paused && dt > 0.0f && !Overlay::OwnsInput() && !g_freeCamera.load(std::memory_order_relaxed) &&
        foregroundProcess == GetCurrentProcessId()) {
        float f = 0.0f, r = 0.0f, u = 0.0f;
        if (KeyHeld('W')) f += 1.0f;
        if (KeyHeld('S')) f -= 1.0f;
        if (KeyHeld('D')) r += 1.0f;
        if (KeyHeld('A')) r -= 1.0f;
        if (KeyHeld('Q')) u += 1.0f;
        if (KeyHeld('Z')) u -= 1.0f;
        if (f != 0.0f || r != 0.0f || u != 0.0f) {
            const float horizontal = std::sqrt(f * f + r * r);
            if (horizontal > 1.0f) {
                f /= horizontal;
                r /= horizontal;
            }
            float forward[2]{0.0f, 1.0f}, right[2]{1.0f, 0.0f};
            if (f != 0.0f || r != 0.0f) FlyAxes(forward, right);
            float speed = kFlyMoveSpeed;
            if (KeyHeld(VK_SHIFT)) speed *= 3.0f;
            g_flyPos[0] += (forward[0] * f + right[0] * r) * speed * dt;
            g_flyPos[1] += (forward[1] * f + right[1] * r) * speed * dt;
            g_flyPos[2] += u * speed * dt;
        }
    }
    if (!FlyStep(instance, controller, g_flyPos)) {
        Log::Write("Player: Fly mode: moving her faulted: Fly mode off");
        g_flyMode = false;
        g_flyInstance = g_flyController = 0;
        return;
    }
    FlyKeepAirborneFresh(instance, controller);   // (0.1.22)
    KeepStatesFresh(instance, "flying");          // (0.1.26)
}

// ---- (0.1.3) the game's thread's frame -------------------------------------------------------------------------------
bool RunGuarded(void (*fn)(void*), void* context) {
    __try {
        fn(context);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void RunQueued(void (*fn)(void*), void* context) {
    if (!RunGuarded(fn, context)) Log::Write("Game thread: a queued action faulted");
}

// (0.1.4) F6 on the game's thread: the reason set on every UI layer while hidden, taken off once when shown
bool SetUiLayers(bool hidden) {
    __try {
        void* manager = g_scaleformManagerGet();
        if (!manager) return false;
        for (int layer = 0; layer < kUiLayers; ++layer) g_setLayerDisabled(manager, layer, hidden, kHudReason);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void TickHud() {
    const bool hidden = g_hudHidden.load(std::memory_order_relaxed);
    if (!hidden && !g_hudApplied) return;
    if (!SetUiLayers(hidden)) return;
    g_hudApplied = hidden;
}

void GameThreadTick(bool paused) {
    std::vector<std::pair<void (*)(void*), void*>> queued;
    {
        std::lock_guard<std::mutex> guard(g_gameThreadLock);
        queued.swap(g_gameThreadQueue);
    }
    for (const auto& [fn, context] : queued) RunQueued(fn, context);
    if (g_killQueued.exchange(false, std::memory_order_acq_rel)) {
        if (paused) {
            Log::Write("Player: F11 kill: not while the game is paused");
        } else {
            if (g_flyMode.exchange(false)) Log::Write("Player: F11 kill: Fly mode off first");   // (gravity back below)
            KillOnGameThread();
        }
    }
    if (g_flyAvailable) TickFly(paused);
    if (g_hudAvailable) TickHud();
    const int ticks = g_gameThreadTickCount.load(std::memory_order_acquire);
    for (int i = 0; i < ticks; ++i) g_gameThreadTicks[i](paused);
}

// 0x71B1D0 (cdecl, its one argument not read), once a frame on the game's thread: from the paused loop with the free
// camera on, the camera system's tick first; then (0.1.3) LC2Hook's work on the game's thread.
void __cdecl HookAfterCameraTick(int arg) {
    const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const bool paused = from == g_pausedAfterCameraTickReturn;
    if (paused && g_pausedCameraTickAvailable && g_freeCamera.load(std::memory_order_acquire)) {
        std::uintptr_t system = 0;
        if (Read::Value(g_cameraSystemRef, system) && system) {
            if (!g_pausedCameraLogged) {
                g_pausedCameraLogged = true;
                Log::Write("Camera: the game is paused: LC2Hook ticks its camera system for the free camera");
            }
            g_cameraSystemTick(reinterpret_cast<void*>(system));
        }
    }
    if (paused && g_pausedTickAvailable) GameThreadTick(true);
    g_afterCameraTick(arg);
}

// (0.1.4) the world's update (0x75CD30), once a frame in play: LC2Hook's work on the game's thread after it
void __cdecl HookWorldUpdate() {
    g_worldUpdate();
    GameThreadTick(false);
}

// The call at fileAddress goes to target (E8 and its 32-bit distance).
bool CallsTo(std::uint32_t fileAddress, std::uint32_t target) {
    const std::uint16_t call[] = {0xE8};
    if (!Game::Matches(fileAddress, call, 1)) return false;
    std::int32_t distance = 0;
    if (!Read::Value(Game::At(fileAddress + 1), distance)) return false;
    return Game::At(fileAddress) + 5 + distance == Game::At(target);
}

void InitFreeCamera() {
    // the quaternion's matrix; the two calls in the view builders (the record at ebp-0x1E0, its rotation at ebp-0x150);
    // the blend's position (+0x80) and rotation (+0x90); the frustum's field of view (+0xA0)
    static const std::uint16_t kQuatToMatrixStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x8B, 0x45, 0x08, 0xF3, 0x0F, 0x10, 0x05};
    static const std::uint16_t kViewCall[] = {0x8D, 0x85, 0xB0, 0xFE, 0xFF, 0xFF, 0x50, 0x8D, 0x8D, 0x20, 0xFE, 0xFF, 0xFF, 0xE8};
    static const std::uint16_t kMainFrame[] = {0x89, 0x75, 0xE0};     // 0x4F26FD mov [ebp-0x20], esi
    static const std::uint16_t kSecondFrame[] = {0x89, 0x7D, 0xDC};   // 0x4F2BF0 mov [ebp-0x24], edi
    static const std::uint16_t kBlendPosition[] = {0x0F, 0x28, 0x8F, 0x80, 0x00, 0x00, 0x00};
    static const std::uint16_t kBlendRotation[] = {0x8D, 0x87, 0x90, 0x00, 0x00, 0x00};
    static const std::uint16_t kFrustumFov[] = {0xF3, 0x0F, 0x10, 0x86, 0xA0, 0x00, 0x00, 0x00};
    const bool ok = Game::Matches(kQuatToMatrix, kQuatToMatrixStart, std::size(kQuatToMatrixStart)) &&
                    Game::Matches(kMainViewCall - 13, kViewCall, std::size(kViewCall)) && CallsTo(kMainViewCall, kQuatToMatrix) &&
                    Game::Matches(kSecondViewCall - 13, kViewCall, std::size(kViewCall)) && CallsTo(kSecondViewCall, kQuatToMatrix) &&
                    Game::Matches(0x4F26FD, kMainFrame, std::size(kMainFrame)) && Game::Matches(0x4F2BF0, kSecondFrame, std::size(kSecondFrame)) &&
                    Game::Matches(0x4F0815, kBlendPosition, std::size(kBlendPosition)) &&
                    Game::Matches(0x4F0836, kBlendRotation, std::size(kBlendRotation)) &&
                    Game::Matches(0x5103FB, kFrustumFov, std::size(kFrustumFov));
    if (!ok) {
        g_freeCamStatus = "LC2.exe differs at the game's camera (0x57FF30, 0x4F26D0, 0x4F2BD0; another build?)";
        Log::Write("F4 (free camera): unavailable: " + g_freeCamStatus);
        return;
    }
    void* target = reinterpret_cast<void*>(Game::At(kQuatToMatrix));
    if (MH_CreateHook(target, reinterpret_cast<void*>(&HookQuatToMatrix), reinterpret_cast<void**>(&g_quatToMatrix)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        g_freeCamStatus = "the game's camera could not be hooked";
        Log::Write("F4 (free camera): unavailable: " + g_freeCamStatus);
        return;
    }
    g_mainViewReturn = Game::At(kMainViewCall + 5);
    g_secondViewReturn = Game::At(kSecondViewCall + 5);
    // while paused: the camera system ticked from the game's thread's hook (InitGameThread) when the paused loop and the
    // play loop's tick (0x75D1C2) are as expected
    static const std::uint16_t kPlayTick[] = {0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x85, 0xC9, 0x75, 0x0B, 0xE8};
    if (g_pausedAfterCameraTickReturn && Game::Matches(0x75D1C2, kPlayTick, std::size(kPlayTick)) && Game::Points(0x75D1C4, kCameraSystem) &&
        CallsTo(0x75D1D7, kCameraSystemTick)) {
        g_cameraSystemRef = Game::At(kCameraSystem);
        g_cameraSystemTick = reinterpret_cast<CameraSystemTickFn>(Game::At(kCameraSystemTick));
        g_pausedCameraTickAvailable = true;
    } else {
        Log::Write("F4 (free camera): LC2.exe differs at the paused loop (0x75C550, 0x75D1C2): the free camera stays still while paused");
    }
    g_freeCamMoveSpeed = std::clamp(Settings::GetFloat(L"Camera", L"FreecamSpeed", 256.0f), 0.5f, 1024.0f);
    // (0.1.3: the paused loop's camera tick and the game's thread's hook are InitGameThread's)
    g_freeCamMouseSensitivity = std::clamp(Settings::GetFloat(L"Camera", L"MouseSensitivity", 0.0025f), 0.0001f, 0.02f);
    g_freeCamAvailable = true;
    g_freeCamStatus.clear();
    Log::Write("F4 (free camera): ready (the camera managers' views, 0x4F26D0 / 0x4F2BD0, before 0x57FF30)");
}
// (0.1.3) 0x71B1D0 hooked: the game's thread once a frame, from the play loop (0x75CD20, after the camera system's
// tick at 0x75CD19) and from the paused loop (0x75C568, after its state check at 0x75C550)
void InitGameThread() {
    // in play: the world's update and the game loop's call of it (0x75C59C: cmp al, 4; jne; call 0x75CCA0; call 0x722070;
    // jmp; call 0x75CD30)
    static const std::uint16_t kWorldStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0xF3, 0x0F, 0x10, 0x05};
    static const std::uint16_t kWorldCall[] = {0x3C, 0x04, 0x75, 0x0F, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xE8, 0xFFFF, 0xFFFF,
                                               0xFFFF, 0xFFFF, 0xE9, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xE8};
    // while paused: 0x71B1D0 from the paused loop (after its state check, 0x75C550)
    static const std::uint16_t kAfterTickStart[] = {0x6A, 0x00, 0x6A, 0x01, 0xE8};
    static const std::uint16_t kPausedBranch[] = {0xA0, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x83, 0xC4, 0x04, 0x3C, 0x02, 0x75, 0xFFFF,
                                                  0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x6A, 0x01, 0xE8};
    const bool play = Game::Matches(kWorldUpdate, kWorldStart, std::size(kWorldStart)) &&
                      Game::Matches(0x75C59C, kWorldCall, std::size(kWorldCall)) && CallsTo(kWorldUpdateCall, kWorldUpdate) &&
                      CallsTo(0x75D1D7, kCameraSystemTick);
    const bool paused = Game::Matches(kAfterCameraTick, kAfterTickStart, std::size(kAfterTickStart)) &&
                        Game::Matches(0x75C550, kPausedBranch, std::size(kPausedBranch)) && Game::Points(0x75C551, kGameState) &&
                        CallsTo(kPausedAfterCameraTickCall, kAfterCameraTick);
    void* world = reinterpret_cast<void*>(Game::At(kWorldUpdate));
    const bool playHooked = play &&
                            MH_CreateHook(world, reinterpret_cast<void*>(&HookWorldUpdate), reinterpret_cast<void**>(&g_worldUpdate)) == MH_OK &&
                            MH_EnableHook(world) == MH_OK;
    void* afterTick = reinterpret_cast<void*>(Game::At(kAfterCameraTick));
    const bool pausedHooked =
        paused &&
        MH_CreateHook(afterTick, reinterpret_cast<void*>(&HookAfterCameraTick), reinterpret_cast<void**>(&g_afterCameraTick)) == MH_OK &&
        MH_EnableHook(afterTick) == MH_OK;
    if (pausedHooked) {
        g_pausedAfterCameraTickReturn = Game::At(kPausedAfterCameraTickCall + 5);
        g_pausedTickAvailable = true;
    }
    g_gameThreadAvailable = playHooked;
    if (!playHooked)
        Log::Write("Game thread: LC2.exe differs at the world's update (0x75CD30, its call 0x75C5AF) or it could not be hooked: "
                   "F2, F6, F9, F11, Birth and the Draw menu's world drawing stay off");
    Log::Writef("Game thread: %s (the world's update 0x75CD30 %s; the paused loop's 0x71B1D0 %s)", playHooked ? "ready" : "unavailable",
                playHooked ? "hooked" : "NOT hooked", pausedHooked ? "hooked" : "NOT hooked");
}

void InitKill() {
    static const std::uint16_t kCtor[] = {0xC7, 0x01, 0x00, 0x00, 0x00, 0x00, 0xC7, 0x41, 0x04, 0xFF, 0xFF, 0xFF, 0xFF, 0xC7, 0x41, 0x08,
                                          0x01, 0x00, 0x00, 0x00};
    static const std::uint16_t kTake[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B, 0x04,
                                          0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x81, 0xEC, 0xA8, 0x00, 0x00, 0x00, 0x56, 0x57, 0x8B, 0x7B,
                                          0x08, 0x8B, 0xF1};
    // ApplyDamage's flag tests (0x5D0588: test byte [edi+0xA6], 2) and its call from TakeDamage (0x5B8BDF)
    static const std::uint16_t kFlagTest[] = {0xF6, 0x87, 0xA6, 0x00, 0x00, 0x00, 0x02};
    if (!g_playersAvailable || !g_gameThreadAvailable) {
        g_killStatus = !g_playersAvailable ? "the players are not found (see Infinite Health)" : "the game's thread is not reached";
        Log::Write("F11 (kill): unavailable: " + g_killStatus);
        return;
    }
    if (!Game::Matches(kDamageInfoCtor, kCtor, std::size(kCtor)) || !Game::Matches(kTakeDamage, kTake, std::size(kTake)) ||
        !Game::Matches(0x5D0588, kFlagTest, std::size(kFlagTest)) || !CallsTo(0x5B8BDF, 0x5D0550)) {
        g_killStatus = "LC2.exe differs at the game's damage (0x55E080, 0x5B8940; another build?)";
        Log::Write("F11 (kill): unavailable: " + g_killStatus);
        return;
    }
    g_damageInfoCtor = reinterpret_cast<DamageInfoCtorFn>(Game::At(kDamageInfoCtor));
    g_takeDamage = reinterpret_cast<TakeDamageFn>(Game::At(kTakeDamage));
    g_killAvailable = true;
    g_killStatus.clear();
    Log::Write("F11 (kill): ready (HealthComponent::TakeDamage 0x5B8940, on the game's thread)");
}

void InitFly() {
    static const std::uint16_t kAdd[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x83, 0xC0, 0x5A, 0xC1, 0xE0, 0x04, 0x03, 0xC8, 0x8B, 0x45,
                                         0x08, 0x0F, 0x28, 0x01, 0x0F, 0x58, 0x00, 0x0F, 0x29, 0x01, 0x5D, 0xC2};
    static const std::uint16_t kMove[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B, 0x04,
                                          0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x83, 0xEC, 0x48, 0x8B, 0x43, 0x08, 0x56};
    static const std::uint16_t kMoveInstance[] = {0x8B, 0x8F, 0xB8, 0x20, 0x00, 0x00};   // 0xA2A99E mov ecx, [edi+0x20B8]
    static const std::uint16_t kClear[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC1, 0xE0, 0x05, 0x0F, 0x57, 0xC0, 0xC7, 0x44, 0x08, 0x30,
                                           0x00, 0x00, 0x00, 0x00, 0x0F, 0x29, 0x44, 0x08};
    static const std::uint16_t kReset[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B, 0x04,
                                           0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x83, 0xEC, 0x18, 0x0F, 0x57, 0xD2, 0x56, 0x8B, 0xF1, 0x57,
                                           0xC6, 0x46, 0x08, 0x01};
    // the motion state's speed as 0xA32020 stops it (0xA3206E: mov ecx, [esi]; ...; mov edx, [ecx+0xC0])
    static const std::uint16_t kState[] = {0x8B, 0x0E, 0x0F, 0x28, 0x1D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x91, 0xC0, 0x00, 0x00, 0x00};
    // RPC_MovePlayer's controller (0x5A589B: mov eax, [esi+0x68]; shl eax, 4; ...; mov ecx, [eax+table]; imul ecx, ecx,
    // 0x310; mov ecx, [ecx+array]; call 0xA0BEB0)
    static const std::uint16_t kLookup[] = {0x8B, 0x46, 0x68, 0xC1, 0xE0, 0x04, 0x0F, 0x29, 0x45, 0xB0, 0x8B, 0x88, 0xFFFF, 0xFFFF,
                                            0xFFFF, 0xFFFF, 0x69, 0xC9, 0x10, 0x03, 0x00, 0x00, 0x8B, 0x89};
    // the default gravity as the "No Gravity Off" property reads it (0x8E59A2: movss xmm0, [0xE483B4])
    static const std::uint16_t kGravity[] = {0xF3, 0x0F, 0x10, 0x05};
    if (!g_playersAvailable || !g_gameThreadAvailable) {
        g_flyStatus = !g_playersAvailable ? "the players are not found (see Infinite Health)" : "the game's thread is not reached";
        Log::Write("F2 (fly): unavailable: " + g_flyStatus);
        return;
    }
    if (!Game::Matches(kAddMove, kAdd, std::size(kAdd)) || !Game::Matches(kMoveBy, kMove, std::size(kMove)) ||
        !Game::Matches(0xA2A99E, kMoveInstance, std::size(kMoveInstance)) || !Game::Matches(kClearChannel, kClear, std::size(kClear)) ||
        !Game::Matches(kResetGravity, kReset, std::size(kReset)) || !Game::Matches(0xA3206E, kState, std::size(kState)) ||
        !Game::Matches(0x5A589B, kLookup, std::size(kLookup)) || !Game::Points(0x5A58A7, kControllerTable) ||
        !Game::Points(0x5A58B3, kControllerArray) || !CallsTo(0x5A58B7, kAddMove) || !CallsTo(0x5A58E6, kMoveBy) ||
        !Game::Matches(0x8E59A2, kGravity, std::size(kGravity)) || !Game::Points(0x8E59A6, kDefaultGravity)) {
        g_flyStatus = "LC2.exe differs at the player controller (0x5A56F0, 0xA2A970, 0xA32020; another build?)";
        Log::Write("F2 (fly): unavailable: " + g_flyStatus);
        return;
    }
    g_addMove = reinterpret_cast<AddMoveFn>(Game::At(kAddMove));
    g_moveBy = reinterpret_cast<MoveByFn>(Game::At(kMoveBy));
    g_clearChannel = reinterpret_cast<ClearChannelFn>(Game::At(kClearChannel));
    g_resetGravity = reinterpret_cast<ResetGravityFn>(Game::At(kResetGravity));
    g_controllerTable = Game::At(kControllerTable);
    g_controllerArray = Game::At(kControllerArray);
    g_defaultGravity = Game::At(kDefaultGravity);
    g_flyAvailable = true;
    g_flyStatus.clear();
    // (0.1.22) the player object's lookup 0x50FDF0 and the two getters' reads (0x9271CE: [object+0xDB60], 0x9271D4: the
    // clock, 0x9271DA: +0x2A8; 0x92701A: the controller, 0x927020: its +0xFB4 less the instance's +0x18)
    static const std::uint16_t kObjectLookup[] = {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x0C, 0x8B, 0xC2, 0x83, 0xC8, 0x00, 0x74, 0x4A, 0x8B,
                                                  0x45, 0x08, 0x3D, 0x20, 0x4E, 0x00, 0x00, 0x73, 0x40, 0xC1, 0xE0, 0x04, 0x05};
    static const std::uint16_t kObjectIndex[] = {0x81, 0xF9, 0x00, 0x01, 0x00, 0x00, 0x73, 0x1D, 0x8B, 0xC1, 0x69, 0xC0, 0xA0, 0xDB,
                                                 0x00, 0x00, 0x05};
    static const std::uint16_t kObjectOwn[] = {0x39, 0x88, 0x90, 0xDB, 0x00, 0x00, 0x75, 0x08, 0x39, 0x90, 0x94, 0xDB, 0x00, 0x00};
    static const std::uint16_t kTimeRead[] = {0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x80, 0x60, 0xDB, 0x00, 0x00, 0x8B, 0x0D,
                                              0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xB8, 0xA8, 0x02, 0x00, 0x00};
    // (0.1.23) the controller array's address left out (0.1.22 had it: Windows moves LC2.exe when it loads it, so the
    // check failed in game; Points checks it moved)
    static const std::uint16_t kApexRead[] = {0x8B, 0x80, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x10, 0x80, 0xB4, 0x0F, 0x00,
                                              0x00, 0xF3, 0x0F, 0x5C, 0x41, 0x18};
    g_flyAirKnown = Game::Matches(0x50FDF0, kObjectLookup, std::size(kObjectLookup)) && Game::Points(0x50FE0B, kPlayerObjectTable) &&
                    Game::Matches(0x50FE22, kObjectIndex, std::size(kObjectIndex)) && Game::Points(0x50FE33, kPlayerObjectArray) &&
                    Game::Matches(0x50FE37, kObjectOwn, std::size(kObjectOwn)) &&
                    Game::Matches(0x9271C9, kTimeRead, std::size(kTimeRead)) && CallsTo(0x9271C9, 0x50FDF0) &&
                    Game::Points(0x9271D6, kGameClock) && Game::Matches(0x92701A, kApexRead, std::size(kApexRead)) &&
                    Game::Points(0x92701C, kControllerArray);
    if (g_flyAirKnown) {
        g_playerObjectTable = Game::At(kPlayerObjectTable);
        g_playerObjectArray = Game::At(kPlayerObjectArray);
        g_gameClock = Game::At(kGameClock);
    }
    // (0.1.24) ApplyDamage 0x5D0550 (its start, its call from TakeDamage at 0x5B8BDF), hooked: no damage while she flies
    static const std::uint16_t kApplyStart[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B,
                                                0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x83, 0xEC, 0x68, 0x8D, 0x45, 0xA0,
                                                0x56, 0x57, 0x8B, 0x7B, 0x08, 0x50, 0x57, 0x8B, 0xF1, 0xE8};
    static const std::uint16_t kApplyCall[] = {0x57, 0x8B, 0xCE, 0xE8};
    if (Game::Matches(kApplyDamage, kApplyStart, std::size(kApplyStart)) && Game::Matches(0x5B8BDC, kApplyCall, std::size(kApplyCall)) &&
        CallsTo(0x5B8BDF, kApplyDamage)) {
        void* target = reinterpret_cast<void*>(Game::At(kApplyDamage));
        g_flyNoDamage = MH_CreateHook(target, reinterpret_cast<void*>(&HookApplyDamage), reinterpret_cast<void**>(&g_applyDamage)) == MH_OK &&
                        MH_EnableHook(target) == MH_OK;
    }
    // (0.1.25) the state machine's change 0x90C3F0 (its start: the pending transition +0x16F4, the target's index; its
    // enter 0x901D90 at 0x90C4D8 with the current state +0x16F0), 0x901D90's run of the enter functions 0x90C7F0 (the
    // parent at +0, [[+4]+0x18] the states; the parts' count +6 and list +0x14; 0x44 bytes a part, its functions at
    // +0x1718 / +0x171C, called with the state machine), the kill part 0x8C8E50 (its TakeDamage at 0x8C8F4C), and the
    // transition check's call 0x92B8B9
    static const std::uint16_t kChangeStart[] = {0x55, 0x8B, 0xEC, 0x53, 0x56, 0x57, 0x8B, 0x7D, 0x08, 0x8B, 0xF1, 0xEB, 0x03, 0x8D,
                                                 0x49, 0x00, 0x8A, 0x47, 0x06, 0xC0, 0xE8, 0x04, 0xA8, 0x01, 0x74, 0x0B, 0x8B, 0x86,
                                                 0xF4, 0x16, 0x00, 0x00, 0x85, 0xC0, 0x0F, 0x45, 0xF8, 0x0F, 0xB7, 0x07};
    static const std::uint16_t kChangeEnter[] = {0x53, 0x50, 0x8B, 0xCE, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x57, 0xFF, 0xB6,
                                                 0xF0, 0x16, 0x00, 0x00, 0x8B, 0xCE, 0x53, 0xE8};
    static const std::uint16_t kEnterRun[] = {0xFF, 0x75, 0x0C, 0x8B, 0xCB, 0x57, 0xE8};
    static const std::uint16_t kRunStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x53, 0x56, 0x57, 0x8B, 0x7D, 0x08, 0x8B, 0xF1, 0x0F,
                                              0xB7, 0x07, 0x66, 0x85, 0xC0, 0x78, 0x1B, 0x0F, 0xBF, 0xC8, 0x8B, 0x46, 0x04, 0x8B, 0x40,
                                              0x18, 0x8B, 0x04, 0x88};
    static const std::uint16_t kRunParts[] = {0x0F, 0xB7, 0x5F, 0x06, 0x8B, 0x57, 0x14};
    static const std::uint16_t kRunPart[] = {0x0F, 0xB7, 0x02, 0x0F, 0xBF, 0xC8, 0x89, 0x45, 0xF8, 0x8B, 0xC1, 0xC1, 0xE0, 0x04, 0x03,
                                             0xC1, 0x83, 0xC1, 0x57, 0x8D, 0x04, 0x86, 0x89, 0x45, 0x08, 0x8B, 0xD0, 0x8B, 0xC1, 0xC1,
                                             0xE0, 0x04, 0x03, 0xC1, 0x33, 0xC9, 0x8B, 0x3C, 0x86, 0x85, 0xFF, 0x0F, 0x95, 0xC1, 0x33,
                                             0xC0, 0x39, 0x82, 0x18, 0x17, 0x00, 0x00};
    static const std::uint16_t kRunCall[] = {0x8B, 0x45, 0x08, 0x8B, 0xB8, 0x18, 0x17, 0x00, 0x00, 0x85, 0xFF, 0x74, 0x06, 0x56, 0xFF, 0xD7};
    static const std::uint16_t kKillStart[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B,
                                               0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x81, 0xEC, 0xC8, 0x00, 0x00, 0x00, 0x56, 0x57,
                                               0x8B, 0x7B, 0x08};
    static const std::uint16_t kStateClock[] = {0xF3, 0x0F, 0x10, 0x86, 0x64, 0x05, 0x00, 0x00, 0xF3, 0x0F, 0x58, 0x05, 0xFFFF,
                                                0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x11, 0x86, 0x64, 0x05, 0x00, 0x00};
    static const std::uint16_t kStateClockReset[] = {0xC7, 0x83, 0x64, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const std::uint16_t kParkTransition[] = {0x89, 0xBE, 0xF4, 0x16, 0x00, 0x00};
    static const std::uint16_t kConditionList[] = {0x8B, 0x45, 0x08, 0x53, 0x56, 0x8B, 0x70, 0x0C, 0x57, 0x0F, 0xB7, 0x78, 0x04};
    static const std::uint16_t kConditionCheck[] = {0x05, 0xCF, 0x05, 0x00, 0x00, 0x8B, 0x4C, 0x83, 0xD4};
    if (Game::Matches(kStateTransition, kChangeStart, std::size(kChangeStart)) &&
        Game::Matches(0x90C4C5, kChangeEnter, std::size(kChangeEnter)) && CallsTo(0x90C4D8, 0x901D90) &&
        Game::Matches(0x901DE9, kEnterRun, std::size(kEnterRun)) && CallsTo(0x901DEF, 0x90C7F0) &&
        Game::Matches(0x90C7F0, kRunStart, std::size(kRunStart)) && Game::Matches(0x90C821, kRunParts, std::size(kRunParts)) &&
        Game::Matches(0x90C834, kRunPart, std::size(kRunPart)) && Game::Matches(0x90C888, kRunCall, std::size(kRunCall)) &&
        Game::Matches(kStateKill, kKillStart, std::size(kKillStart)) && CallsTo(0x8C8F4C, kTakeDamage) &&
        CallsTo(0x92B8B9, kStateTransition) &&
        // (0.1.26) the time in state: 0x92A478 adds the frame time ([0x52CD334]) to +0x564, 0x901D9A sets it 0 on entry;
        // the finder parks a transition at 0x908CBF (+0x16F4); the conditions (0x907763: +0xC the list, +4 the count) and
        // their check functions (0x9077C1: the part table's +0x1710)
        Game::Matches(0x92A478, kStateClock, std::size(kStateClock)) && Game::Points(0x92A484, 0x52CD334) &&
        Game::Matches(0x901D9A, kStateClockReset, std::size(kStateClockReset)) &&
        Game::Matches(0x908CBF, kParkTransition, std::size(kParkTransition)) &&
        Game::Matches(0x907763, kConditionList, std::size(kConditionList)) &&
        Game::Matches(0x9077C1, kConditionCheck, std::size(kConditionCheck))) {
        void* target = reinterpret_cast<void*>(Game::At(kStateTransition));
        g_flyNoDeathState = MH_CreateHook(target, reinterpret_cast<void*>(&HookStateTransition), reinterpret_cast<void**>(&g_stateTransition)) == MH_OK &&
                            MH_EnableHook(target) == MH_OK;
    }
    Log::Writef("F2 (fly): ready (the player controller's own move, 0xA2A970, on the game's thread%s%s%s)",
                g_flyAirKnown ? "; no long-fall death while flying" : "; the time in the air not found: a long fall may still kill her",
                g_flyNoDamage ? "; no damage while flying (HealthComponent's ApplyDamage 0x5D0550)" : "; ApplyDamage not hooked",
                g_flyNoDeathState ? "; no death state while flying (her state machine's change 0x90C3F0)" : "; the death state not hooked");
}
// (0.1.4) F6: TR2013's ScaleformManager in LC2.exe (found by SetLayerDisabled's code, TRAS_win32_final's
// ScaleformManager::SetLayerDisabled: the same instructions with the masks at +0x10 here, +0x14 there)
void InitHud() {
    static const std::uint16_t kSet[] = {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x10, 0x8B, 0x45, 0x08, 0x83, 0xFA, 0x01, 0x75, 0x1A, 0x80, 0x7D,
                                         0x0C, 0x00, 0x74, 0x08, 0x09, 0x54, 0x81, 0x10, 0x5D, 0xC2, 0x0C, 0x00};
    static const std::uint16_t kLayers[] = {0x42, 0x83, 0xC0, 0x04, 0x83, 0xFA, 0x10, 0x7C};   // 0xAE45BB: 16 layers
    static const std::uint16_t kGet[] = {0xA1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xA8, 0x01, 0x75, 0x1F, 0x83, 0xC8, 0x01, 0xB9};
    static const std::uint16_t kGetEnd[] = {0xB8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xC3};   // 0x53E948
    if (!g_gameThreadAvailable) {
        Log::Write("F6 (hide UI): unavailable: the game's thread is not reached");
        return;
    }
    if (!Game::Matches(kSetLayerDisabled, kSet, std::size(kSet)) || !Game::Matches(0xAE45BB, kLayers, std::size(kLayers)) ||
        !Game::Matches(kScaleformManagerGet, kGet, std::size(kGet)) || !Game::Points(0x53E92D, kScaleformManager) ||
        !Game::Matches(0x53E948, kGetEnd, std::size(kGetEnd)) || !Game::Points(0x53E949, kScaleformManager)) {
        Log::Write("F6 (hide UI): unavailable: LC2.exe differs at the ScaleformManager (0xAE4540, 0x53E920; another build?)");
        return;
    }
    g_scaleformManagerGet = reinterpret_cast<ScaleformManagerGetFn>(Game::At(kScaleformManagerGet));
    g_setLayerDisabled = reinterpret_cast<SetLayerDisabledFn>(Game::At(kSetLayerDisabled));
    g_hudAvailable = true;
    Log::Write("F6 (hide UI): ready (ScaleformManager::SetLayerDisabled 0xAE4540, 16 layers, on the game's thread)");
}
}  // namespace

void Init() {
    Log::Writef("LC2.exe at %p, time stamp %08X%s", reinterpret_cast<void*>(Game::Base()), Game::TimeStamp(),
                Game::SteamBuild() ? " (Steam 1.1.240.4)" : " (not the build LC2Hook was made for: features are checked one by one)");
    InitHealth();
    InitPause();
    InitGameThread();
    InitFreeCamera();
    InitKill();
    InitFly();
    InitHud();
    // (0.1.24) the game's window procedure (0x4066C0) keeps whether its window is active in four flags (0xFA7584 active,
    // +1 its frame active, +2 minimised, +3 being moved; read by 0x406C80 and the input poll 0x406DC0 directly), set
    // from WM_ACTIVATE (0x406772) and WM_NCACTIVATE (0x4068AE); a change calls 0x406CE0, and the input stops reading
    // the pads while inactive (0x40AC80). The overlay's window hook keeps those messages "active" when this is on.
    static const std::uint16_t kActivate[] = {0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xCE, 0xC1, 0xE9, 0x10, 0x85, 0xC9, 0x0F, 0x95,
                                              0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x66, 0x85, 0xF6, 0x8A, 0xD8, 0x0F, 0x95, 0x05};
    static const std::uint16_t kNcActivate[] = {0x8A, 0x1D};
    const bool windowKnown = Game::Matches(0x406772, kActivate, std::size(kActivate)) && CallsTo(0x406772, 0x406C80) &&
                             Game::Points(0x406781, 0xFA7586) && Game::Points(0x40678D, 0xFA7584) &&
                             Game::Matches(0x4068AE, kNcActivate, std::size(kNcActivate)) && Game::Points(0x4068B0, 0xFA7584);
    g_noFocusPause = Settings::GetBool(L"General", L"DoNotPauseOnFocusLoss", true);
    Log::Writef("Do not pause on focus loss: %s (%s)", g_noFocusPause ? "on" : "off",
                windowKnown ? "the game's window procedure 0x4066C0 keeps its active flags from WM_ACTIVATE / WM_NCACTIVATE"
                            : "LC2.exe's window procedure differs: the messages are still kept active, untested here");
}

void Tick() {
    if (g_healthAvailable) TickHealth();
}

// ---- (0.1.27) the microphone ---------------------------------------------------------------------------------------
// The user: "For whatever reason, the game mutes my microphone when starting up". LC2.exe's voice chat ("[voicechat]
// Initialize voice chat at %d hz", 0x5AC4D0) uses the old Windows mixer API (winmm): its set-up (the loop at 0x5AC3A0)
// goes through every mixer device and every source line of each destination and calls 0x5ACC90 (mixer, line, mute 1)
// on each: mixerGetLineControlsW by type MIXERCONTROL_CONTROLTYPE_MUTE (0x20010002, 0x5ACCC5), the old value read
// (mixerGetControlDetailsW) and kept, then mixerSetControlDetails (0x5ACD69) sets the mute; then it looks up the line of
// component type 0x1003 (SRC_MICROPHONE) and unmutes only that (mute 0). On Windows 7 and later each capture device is a
// mixer of its own whose source line is the microphone itself, not typed 0x1003: it is muted (the endpoint's own mute).
// The kept values are written back only by the voice chat's shut-down (0x5AC020 -> 0x5AC7B0, mixerSetControlDetails at
// 0x5AC8E7), which a forced exit (LC2Hook's Alt + F4 too) never runs: the microphone stays muted after the game.
// These two are LC2.exe's only mixerSetControlDetails calls. Hooked (winmm's export, as LC2Hook starts): a call returning
// to either is let go (MMSYSERR_NOERROR), so no line is ever muted (or written back).
using MixerSetControlDetailsFn = MMRESULT(WINAPI*)(HMIXEROBJ, LPMIXERCONTROLDETAILS, DWORD);
MixerSetControlDetailsFn g_mixerSetControlDetails = nullptr;
std::atomic_bool g_keepMicrophone{true};
std::uintptr_t g_muteSetReturn = 0, g_muteRestoreReturn = 0;
std::atomic<int> g_muteLogs{0};

MMRESULT WINAPI HookMixerSetControlDetails(HMIXEROBJ mixer, LPMIXERCONTROLDETAILS details, DWORD flags) {
    const auto from = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    if (g_keepMicrophone.load(std::memory_order_relaxed) && from && (from == g_muteSetReturn || from == g_muteRestoreReturn)) {
        if (g_muteLogs.fetch_add(1, std::memory_order_relaxed) < 8) {
            DWORD value = 0;
            if (details && details->paDetails && details->cbDetails >= sizeof(DWORD))
                Read::Value(reinterpret_cast<std::uintptr_t>(details->paDetails), value);
            Log::Writef("Microphone: the game's voice chat %s a sound mixer line's mute (control %u, mute %u): left as it is",
                        from == g_muteSetReturn ? "set" : "put back", details ? unsigned(details->dwControlID) : 0u, unsigned(value));
        }
        return MMSYSERR_NOERROR;
    }
    return g_mixerSetControlDetails(mixer, details, flags);
}

void InstallEarly() {
    g_keepMicrophone = Settings::GetBool(L"General", L"KeepMicrophone", true);
    // the two calls (call [mixerSetControlDetails's import 0xD3375C]) and the mute control type they look up
    static const std::uint16_t kCallImport[] = {0xFF, 0x15};
    static const std::uint16_t kMuteTypeSet[] = {0xC7, 0x45, 0xD0, 0x02, 0x00, 0x01, 0x20};
    static const std::uint16_t kMuteTypeRestore[] = {0xC7, 0x45, 0xC4, 0x02, 0x00, 0x01, 0x20};
    const bool known = Game::Matches(0x5ACD69, kCallImport, std::size(kCallImport)) && Game::Points(0x5ACD6B, 0xD3375C) &&
                       Game::Matches(0x5AC8E7, kCallImport, std::size(kCallImport)) && Game::Points(0x5AC8E9, 0xD3375C) &&
                       Game::Matches(0x5ACCC5, kMuteTypeSet, std::size(kMuteTypeSet)) &&
                       Game::Matches(0x5AC846, kMuteTypeRestore, std::size(kMuteTypeRestore));
    HMODULE winmm = GetModuleHandleW(L"winmm.dll");
    void* target = winmm ? reinterpret_cast<void*>(GetProcAddress(winmm, "mixerSetControlDetails")) : nullptr;
    if (!known || !target) {
        Log::Writef("Microphone: unavailable (%s)", known ? "winmm's mixerSetControlDetails not found" : "LC2.exe differs at its voice chat's mixer calls");
        return;
    }
    g_muteSetReturn = Game::At(0x5ACD6F);
    g_muteRestoreReturn = Game::At(0x5AC8ED);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&HookMixerSetControlDetails), reinterpret_cast<void**>(&g_mixerSetControlDetails)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        Log::Write("Microphone: unavailable (mixerSetControlDetails could not be hooked)");
        g_mixerSetControlDetails = nullptr;
        return;
    }
    Log::Writef("Microphone: %s (the voice chat's mute of every sound mixer line, mixerSetControlDetails from 0x5ACD69 / 0x5AC8E7)",
                g_keepMicrophone ? "never muted by the game" : "the game may mute it (LC2Hook.ini)");
}
bool KeepMicrophone() { return g_keepMicrophone.load(std::memory_order_relaxed); }
void SetKeepMicrophone(bool on) {
    g_keepMicrophone = on;
    Settings::SetBool(L"General", L"KeepMicrophone", on);
    Log::Writef("Do not mute the microphone %s", on ? "on" : "off (from the game's next start)");
}

bool DoNotPauseOnFocusLoss() { return g_noFocusPause.load(std::memory_order_relaxed); }
void SetDoNotPauseOnFocusLoss(bool on) {
    g_noFocusPause = on;
    Settings::SetBool(L"General", L"DoNotPauseOnFocusLoss", on);
    Log::Writef("Do not pause on focus loss %s", on ? "on" : "off");
}

bool InfiniteHealthAvailable() { return g_healthAvailable; }
const std::string& InfiniteHealthStatus() { return g_healthStatus; }
bool InfiniteHealth() { return g_infiniteHealth; }
void SetInfiniteHealth(bool on) {
    if (!g_healthAvailable || g_infiniteHealth == on) return;
    g_infiniteHealth = on;
    Settings::SetBool(L"Player", L"InfiniteHealth", on);
    Log::Writef("Infinite Health %s", on ? "on" : "off");
}
std::vector<PlayerHealth> Players() {
    std::lock_guard<std::mutex> guard(g_playersLock);
    return g_players;
}

bool PauseAvailable() { return g_pauseAvailable; }
const std::string& PauseStatus() { return g_pauseStatus; }
bool GamePaused() {
    std::uint8_t state = 0;
    return g_pauseAvailable && Read::Value(g_gameState, state) && state == kStatePaused;
}
// (on the game window's thread, as the game pauses: Overlay posts the menu's requests to it)
bool SetGamePaused(bool on) {
    if (!g_pauseAvailable || on == GamePaused()) return false;
    if (on) g_pauseGame(1, kPauseKind);
    else g_resumeGame(kPauseKind);
    return true;
}

bool FreeCameraAvailable() { return g_freeCamAvailable; }
const std::string& FreeCameraStatus() {
    static const std::string kNoCamera = "the game has not made a camera view yet";
    return g_freeCamAvailable && !g_cameraSeen.load(std::memory_order_acquire) ? kNoCamera : g_freeCamStatus;
}
bool FreeCamera() { return g_freeCamera.load(std::memory_order_relaxed); }
// (any thread: the free camera starts from the game's next view, on the game's thread)
bool SetFreeCamera(bool on) {
    if (!g_freeCamAvailable) return false;
    if (on) {
        if (!g_cameraSeen.load(std::memory_order_acquire)) return false;
        g_freeCamera.store(false, std::memory_order_release);
        g_freeCamSeedPending.store(true, std::memory_order_release);
        g_freeCamera.store(true, std::memory_order_release);
        return true;
    }
    g_freeCamera.store(false, std::memory_order_release);
    g_freeCamSeedPending.store(false, std::memory_order_release);
    g_freeCamInputResetRequested.store(true, std::memory_order_release);
    return true;
}
float FreeCameraMoveSpeed() { return g_freeCamMoveSpeed.load(std::memory_order_relaxed); }
void SetFreeCameraMoveSpeed(float value) {
    g_freeCamMoveSpeed.store(std::clamp(value, 0.1f, 1024.0f), std::memory_order_relaxed);
    Settings::SetFloat(L"Camera", L"FreecamSpeed", g_freeCamMoveSpeed.load());
}
float FreeCameraMouseSensitivity() { return g_freeCamMouseSensitivity.load(std::memory_order_relaxed); }
void SetFreeCameraMouseSensitivity(float value) {
    g_freeCamMouseSensitivity.store(std::clamp(value, 0.0001f, 0.02f), std::memory_order_relaxed);
    Settings::SetFloat(L"Camera", L"MouseSensitivity", g_freeCamMouseSensitivity.load());
}
float FreeCameraFovMultiplier() { return g_freeCamFovMultiplier.load(std::memory_order_relaxed); }
void NotifyFreeCameraFocusLost() { g_freeCamInputResetRequested.store(true, std::memory_order_release); }

// ---- (0.1.3)
bool GameThreadAvailable() { return g_gameThreadAvailable; }
bool RunOnGameThread(void (*fn)(void* context), void* context) {
    if (!g_gameThreadAvailable || !fn) return false;
    std::lock_guard<std::mutex> guard(g_gameThreadLock);
    g_gameThreadQueue.emplace_back(fn, context);
    return true;
}
std::uintptr_t LocalPlayerInstance() { return FirstLocalPlayerInstance(); }
bool LocalPlayer(std::uintptr_t& player, std::uintptr_t& instance) {
    player = 0;
    instance = FirstLocalPlayer(&player);
    return instance && player;
}
bool AddGameThreadTick(void (*fn)(bool paused)) {
    const int count = g_gameThreadTickCount.load(std::memory_order_relaxed);
    if (!fn) return false;
    if (count >= static_cast<int>(std::size(g_gameThreadTicks))) {   // (0.1.47: never silently)
        Log::Writef("Game thread: no room for another per-frame job (%d already): a feature's per-frame work will not run", count);
        return false;
    }
    g_gameThreadTicks[count] = fn;
    g_gameThreadTickCount.store(count + 1, std::memory_order_release);
    return true;
}
bool InstanceHasHealthAvailable() { return g_playersAvailable; }
bool InstanceHasHealth(std::uintptr_t instance) { return g_playersAvailable && HealthOfInstance(instance) != 0; }

bool HudAvailable() { return g_hudAvailable; }
bool HudHidden() { return g_hudHidden.load(std::memory_order_relaxed); }
bool SetHudHidden(bool hidden) {
    if (!g_hudAvailable) return false;
    g_hudHidden.store(hidden, std::memory_order_relaxed);
    Log::Write(hidden ? "World: all Scaleform game UI hidden" : "World: all Scaleform game UI restored");
    return true;
}

bool PlayerKillAvailable() { return g_killAvailable; }
const std::string& PlayerKillStatus() { return g_killStatus; }
bool RequestKillPlayer() {
    if (!g_killAvailable) return false;
    g_killQueued.store(true, std::memory_order_release);
    return true;
}

bool FlyModeAvailable() { return g_flyAvailable; }
const std::string& FlyModeStatus() { return g_flyStatus; }
bool FlyModeEnabled() { return g_flyMode.load(std::memory_order_relaxed); }
bool SetFlyMode(bool on) {
    if (on && !g_flyAvailable) return false;
    g_flyMode.store(on, std::memory_order_release);
    return true;
}

bool GetDrawCamera(DrawCamera& out) {
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> guard(g_drawCameraLock);
    const ManagerView* best = nullptr;
    for (const ManagerView& view : g_managerViews) {
        if (!view.manager || now - view.lastSeen > 500) continue;   // (still making views)
        if (!best || view.firstSeen > best->firstSeen) best = &view;
    }
    // none lately (the game paused: its camera system not ticked, its last views drawn): the last one made
    if (!best)
        for (const ManagerView& view : g_managerViews)
            if (view.manager && (!best || view.lastSeen > best->lastSeen)) best = &view;
    if (!best) return false;
    out = best->camera;
    return std::isfinite(out.fov) && out.fov > 0.0f;
}
}  // namespace Features
