#pragma once
// (0.1.14) Camera > Behind-Lara camera (F5): the camera behind the first local player, placed as Rise of the Tomb
// Raider's default exploration camera places itself (its data, dtp::ExplorationCamController 897: three point sets
// blended by the camera's pitch). The mouse (taken from the game's own raw input reads) or the pad's right stick turns
// it. The game turns the movement keys and the left stick into a direction from the active camera's matrix
// (Player::UpdateInputToWorldspaceTransforms, 0xA3D930, through CameraManager::GetActiveCamera 0x4F9C30), and that
// active camera is the view builders' record this camera is written into, so walking follows it.
// (0.1.15) Its place adjustable in the Camera menu (kept in LC2Hook.ini), and it follows the root bone of her drawn
// skeleton (as Rise's camera follows segment 0), not her object's position, which the game moves after it has made
// what it draws. (0.1.16) Timed by the game's own frame time (the mean of its last 6 frames), the mouse's turn spread
// over the same 6 frames; the place's sliders in the Menu window's General tab, default distance 300 and side 0.
// (0.1.17) While it is on: her see-through silhouette (SeeThroughComponent) off, and she aims where it points (the game's
// cursor, which it reads from Windows, put there; on a pad the game's right stick forward while the right trigger is down).
// (0.1.18) The cursor straight above her on screen (the game aims along its direction from her), the reticle hidden.
// (0.1.19) Cutscenes keep the game's own camera (its camera manager's cinematic flag, as player_camera_iscinecam reads it).
// (0.1.23) Walls: it stops in front of the level's collision, swept as the game's own cameras sweep theirs.
// (0.1.24) Named "3rd Person Camera" in the menu (a checkbox in the General tab too); the shoulder view; she aims where it
// looks (up and down too).
#include <cstdint>
#include <string>

namespace BehindCamera {
void Init();   // after Features::Init and Draw::Init (the free camera's 0x57FF30 hook calls Apply; the skeletons)
bool Available();
const std::string& Status();   // "ready ..." or why not
bool Enabled();
void SetEnabled(bool on);

// (0.1.15) Where it sits at a level view (the camera at her height, pitch 0: Rise's mid point set); looking down or up
// the camera moves as Rise's does, by the same amounts. cm and degrees.
struct Placement {
    float distance;   // behind the point it turns round
    float height;     // the point it turns round, above her feet
    float side;       // ... to her right (+) or left (-)
    float forward;    // ... ahead of her (+) or behind (-)
    float fov;        // vertical field of view
    float tilt;       // looking down (-) or up (+) on top of the orbit
};
Placement GetPlacement();
Placement DefaultPlacement();   // (0.1.16) the user's: 300, 120, 0, 0, 55, 0 (Rise's mid set, 300 cm away, centred)
Placement RisePlacement();      // Rise's (DTP 897's mid set): 160, 120, 18, 0, 55, 0
void SetPlacement(const Placement& placement, bool save);   // save: into LC2Hook.ini [Camera] Behind*

// The view builders' record (the game's thread, from the free camera's hook): the camera behind the local player
// written into it (position +0x80, rotation +0x90, field of view +0xA0). inputAllowed false (the free camera on): kept
// where it is, the mouse and stick left alone. False when the record was left as the game made it (off, no player).
// (0.1.19) manager: the camera manager making this view; its cinematic camera flag (+0xCF6) on, the game's camera is
// left as it is (cutscenes).
bool Apply(std::uint8_t* record, bool inputAllowed, std::uintptr_t manager);
void NotifyFocusLost();
// (0.1.32) The run trace's rows at each Present (the render thread; nothing unless the trace is recording)
void TracePresent();

// (0.1.23) Walls: the camera comes in front of the level collision between it and her (the game's own camera probe, a
// sphere swept as its cameras sweep theirs), and goes back out once it is clear. On by default.
bool CollisionAvailable();
bool CollisionEnabled();
void SetCollisionEnabled(bool on);   // saved: LC2Hook.ini [Camera] BehindCollision

// (0.1.24) The shoulder view: the camera 50 cm more to her right (she stands left of the middle), moved over smoothly.
// (0.1.28) Only while she shoots: the game's fire key (ShootOrUseTool) or a pad's right trigger down, and 0.5 s after
// the last of it; back behind her after. LC2Hook.ini [Camera] BehindShoulder.
bool ShoulderView();
void SetShoulderView(bool on);
bool ShootingKnown();   // (0.1.28) the game's fire key or the pad's trigger found
// (0.1.24) The game's mouse aim point is set where the camera looks (targets above and below her are found and aimed at).
bool AimsWhereItLooks();

// (0.1.27) The camera has the mouse right now (the overlay hides the game's target cursor then).
bool TakesMouse();
// (0.1.27) A WM_INPUT the game does not get (the player's input lock: Fly mode): its mouse move read for the camera.
void TakeRawInput(std::uintptr_t rawInput);
}  // namespace BehindCamera
