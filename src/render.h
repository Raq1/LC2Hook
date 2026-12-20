#pragma once
// (0.1.41) Two of the game's own graphics settings, changed while the game runs:
// - F7 / Camera > Depth of field and motion blur: off turns both off as the game's own options would (the depth of
//   field quality 0, the camera's motion blur off), for every view; on gives them back as the game had them. Temple of
//   Osiris' lens effects read both from its graphics settings every frame (its options menu offers only the depth of
//   field; the motion blur has no option). LC2Hook changes the device manager's working copy only: the game's saved
//   options (the registry) never see it. Kept in LC2Hook.ini ([Camera] DepthOfField).
// - World > Extended draw distance: objects, effects and the level drawn farther away before the game stops drawing
//   them (and their detailed models kept farther): (0.1.43, dropped in 0.1.45) the screen camera's LOD distance scale (what the game's
//   CalculateLODDistanceScale returns, which every distance cull, fade and LOD choice multiplies by after the game's own
//   clamps) divided by Draw distance, x1 - x16 (0.1.41 changed TR2013's level-of-detail option's scale instead: the
//   objects are clamped to x1 of it, so only the level went farther); (0.1.44) the lights' distance fade and the
//   particle emitters' sleep distance (their own tests, no LOD scale in them) the same; (0.1.45) the camera's scale did
//   not reach the objects: the level-of-detail option's scale again, and the entities clamped to x1 of it given their
//   cull's scale / Draw distance. Kept in LC2Hook.ini ([World]
//   ExtendedDrawDistance, DrawDistance).
// The depth of field is written on the game's thread each frame, so a device reset (a changed option) is followed.
#include <string>

namespace Render {
void Init();   // after Features::Init (the game's thread)
bool EffectsAvailable();
bool DepthOfFieldEnabled();   // true: the game's own depth of field and motion blur
void SetDepthOfFieldEnabled(bool on);
bool DrawDistanceAvailable();
bool ExtendedDrawDistance();
void SetExtendedDrawDistance(bool on);
float DrawDistance();          // x1 .. x16 (used while Extended draw distance is on)
void SetDrawDistance(float value);
std::string Status();
}  // namespace Render
