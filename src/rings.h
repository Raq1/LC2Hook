#pragma once
// (0.1.9) World > Hide character rings: the coloured ring the game draws on the ground around each player's character.
// Its instance (the object lc2_player_indicator_ring, 1066, placed by the character's own object) draws nothing itself
// (the game gives it NoDraw); the ring is a mesh its object places, kept in the instance's MeshInstance component.
// (0.1.12) The mesh is an entity of the instance's own InstanceDrawable (a "meshref" record), drawn whatever the
// drawable's NoDraw says. While the option is on, every entity of each ring's drawable is hidden on the game's thread with
// the game's own render show / hide (0x6E2A70, as the ring's action graph does it); a ring born later, or shown again by
// the game, is hidden at once. Turned off, they are shown again as the game last had them. Kept in LC2Hook.ini ([World]
// HideCharacterRings). (0.1.9 and 0.1.10 changed the drawable's own flags, which the game had set to NoDraw already;
// 0.1.11 hid the MeshInstance component's meshes, which are collision.)
#include <string>

namespace Rings {
void Init();   // after Draw::Init (the live instance list)
bool Available();
std::string Status();   // why not, or how many rings are hidden
bool Hidden();
void SetHidden(bool hidden);
}  // namespace Rings
