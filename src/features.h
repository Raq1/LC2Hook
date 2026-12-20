#pragma once
// LC2Hook's game features. Init finds the game code each needs (checked against LC2.exe's bytes; a feature whose code
// is not as expected stays off and says why). Tick runs once a frame on the render thread.
#include <cstdint>
#include <string>
#include <vector>

namespace Features {
void Init();
void Tick();

// ---- Infinite Health: the local players' hit points kept at their maximum -----------------------------------------
bool InfiniteHealthAvailable();
const std::string& InfiniteHealthStatus();   // why not, when not available
bool InfiniteHealth();
void SetInfiniteHealth(bool on);
struct PlayerHealth {
    int slot = 0;            // its place in the game's player list
    bool local = false;      // played on this machine
    int hitPoints = 0, maxHitPoints = 0;
};
std::vector<PlayerHealth> Players();   // as the last frame read them

// ---- F3: pause the game's time; F4: free camera -----------------------------------------------------------------------
bool PauseAvailable();
const std::string& PauseStatus();
bool GamePaused();
bool SetGamePaused(bool on);

// (0.1.2) The free camera: ROTTRFramework's (mouse look, W A S D / E Q to fly, Shift / Ctrl faster / slower, Z / X roll,
// numpad + / - the field of view), in place of the game's camera views. Overlay::SetFreeCameraEnabled turns it on with
// the game's keys and mouse held back from the game (as ROTTRFramework locks the player's input).
bool FreeCameraAvailable();
const std::string& FreeCameraStatus();
bool FreeCamera();
bool SetFreeCamera(bool on);
float FreeCameraMoveSpeed();                     // units a second (LC2Hook.ini [Camera] FreecamSpeed)
void SetFreeCameraMoveSpeed(float value);
float FreeCameraMouseSensitivity();              // radians a mouse step ([Camera] MouseSensitivity)
void SetFreeCameraMouseSensitivity(float value);
float FreeCameraFovMultiplier();
void NotifyFreeCameraFocusLost();

// ---- (0.1.3) the game's own thread, once a frame: (0.1.4) after the world's update (0x75CD30) in play, from the paused
// loop's 0x71B1D0 while paused. What changes the game (a kill, a costume, a birth, Fly mode's moves) is done there.
bool GameThreadAvailable();
// Something to run there at the next frame (any thread). False when the game's thread is not reached.
bool RunOnGameThread(void (*fn)(void* context), void* context);
// The first local player's instance (the game's thread or under SEH: may be stale on another thread). 0 when none.
std::uintptr_t LocalPlayerInstance();
// ... and its player object (the player manager's: +0x22C its network object, +0x260 its instance's ID)
bool LocalPlayer(std::uintptr_t& player, std::uintptr_t& instance);
// Called on the game's thread each frame (after LC2Hook's own work there): the Draw menu's snapshots, F9, Birth.
// (0.1.47) false (and a log line) when the list is full: 32 jobs.
bool AddGameThreadTick(void (*fn)(bool paused));
// The instance has a HealthComponent (a character: the players, enemies, animals). Any thread (reads under SEH).
bool InstanceHasHealthAvailable();
bool InstanceHasHealth(std::uintptr_t instance);

// ---- (0.1.4) F6: the game's UI hidden (every Scaleform layer given LC2Hook's disable reason, ROTTRFramework's way)
bool HudAvailable();
bool HudHidden();
bool SetHudHidden(bool hidden);

// ---- (0.1.3) F11: kill Lara (the game's own damage: a DamageInfo past invulnerability through
// HealthComponent::TakeDamage, on the game's thread), as ROTTRFramework's native InstantKill
bool PlayerKillAvailable();
const std::string& PlayerKillStatus();
bool RequestKillPlayer();

// ---- (0.1.3) F2: Fly mode (ROTTRFramework's keys: W A S D along the camera's view, Q up, Z down, Shift 3x). Each frame on
// the game's thread the player is moved where Fly mode has her (the player controller's own move, 0xA2A970) with her
// fall speed taken away (the game's gravity reset, 0xA32020, at the start and the end).
bool FlyModeAvailable();
const std::string& FlyModeStatus();
bool FlyModeEnabled();
bool SetFlyMode(bool on);

// (0.1.24) Menu > General: Do not pause on focus loss (LC2Hook.ini [General] DoNotPauseOnFocusLoss, on by default as
// ROTTRFramework's): the game's window procedure is never told its window lost focus (the overlay's window hook), and
// the game's cursor clip is let go while another window is in front.
bool DoNotPauseOnFocusLoss();
void SetDoNotPauseOnFocusLoss(bool on);

// (0.1.27) Menu > General: Do not mute the microphone (LC2Hook.ini [General] KeepMicrophone, on by default): the game's
// voice chat set-up mutes every source line of every sound mixer (on Windows 7 and later a microphone is one) and puts
// them back only when it is shut down properly; its mixerSetControlDetails calls are let go. InstallEarly: before
// Features::Init, as early as LC2Hook starts (the voice chat starts with the game).
void InstallEarly();
bool KeepMicrophone();
void SetKeepMicrophone(bool on);

// ---- (0.1.3) the camera the game draws with (its camera managers' main view, as the free camera sees it): for the Draw
// menu's world drawing
struct DrawCamera {
    float position[3]{};
    float quaternion[4]{0.0f, 0.0f, 0.0f, 1.0f};   // its matrix: row 0 right, row 1 forward, row 2 up
    float fov = 0.0f;                              // vertical, radians
};
bool GetDrawCamera(DrawCamera& out);
}  // namespace Features
