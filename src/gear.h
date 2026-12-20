#pragma once
// (0.1.29) Player > Lara's gear: Hide Upper Gear (what hangs on her marker_SMGAway and marker_rifleAway) and Hide Lower
// Gear (marker_pistolOneAway, marker_pistolTwoAway, marker_torch), as ROTTRFramework's Hide Upper / Lower Gear in Rise.
// Her weapons and gear are instances linked to her character on those markers while put away (in her hands they are
// linked to other markers and drawn as usual). On the game's thread each frame, the instances linked to the local
// player's character on one of those markers (and what is linked to them) are hidden with the game's own drawable calls;
// one taken into her hands, or the option turned off, is shown again as the game had it. The markers are found by name
// in her character's own marker list, so another costume's markers are found too. Kept in LC2Hook.ini ([Player]
// HideUpperGear, HideLowerGear). (0.1.41) Hide Torch: what hangs on marker_torch alone (her holstered torch, its fire and
// its light; [Player] HideTorch).
#include <string>

namespace Gear {
void Init();   // after Features::Init (the game's thread and the players)
bool Available();
std::string Status();   // why not, or what is hidden now
bool UpperHidden();
void SetUpperHidden(bool hidden);
bool LowerHidden();
void SetLowerHidden(bool hidden);
bool TorchHidden();   // (0.1.41)
void SetTorchHidden(bool hidden);
}  // namespace Gear
