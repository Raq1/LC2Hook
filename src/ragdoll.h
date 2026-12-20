#pragma once
// (0.1.38) Player > Death > LAU Ragdoll: ROTTRFramework's LAU Ragdoll (its ragdoll_tweaks.cpp, 1.1.26) for Temple of
// Osiris. Both games run Crystal Dynamics' ragdoll code (cdc::Ragdoll on the multibody solver; Tomb Raider Anniversary's
// the same solver), and Lara's ragdoll tune here is Rise's death tune: the same 15 bones as Anniversary's, in Rise's
// units (115 kg, radius scale 0.4). Each ragdoll made from such a tune (Lara's, and the other three heroes': the same
// data) gets Anniversary's settings in those units, as in Rise: its joint frictions per body part for these bones'
// masses, its ground friction, damping, no bounce, rigid joints, normal gravity, 10 passes, its contact rank and sleep
// thresholds, and its limbs collide with each other; it comes to rest between [Ragdoll] RestAfter and RestBy seconds.
// (0.1.40) The humanoid enemies' death tunes too ([Ragdoll] LauEnemies, on): 'default' tunes whose bones are all known
// body parts (the skeletons', mummies', crocodile warriors' and the Osiris friend's 11: hips, chest, neck, shoulders,
// elbows, thighs, knees), each bone given Anniversary's values for its body part and its own weight, as Rise's humans
// and corpses; the animals' tunes ('body': scarabs, jackals, swimming crocodiles) keep their own.
// What Temple of Osiris adds: its tunes' inertia scale is 0, so the game made every bone of the ragdoll a 666 kg
// placeholder ("bad mass properties"): Anniversary's (and Rise's) x4 is given; and its tunes never sleep (autoSleep off):
// Anniversary's do. Turned off, the next ragdoll is the game's own again. Kept in LC2Hook.ini ([Ragdoll] LauRagdoll).
#include <string>

namespace Ragdoll {
void Init();   // after Features::Init (the game's thread)
bool Available();
std::string Status();   // why not, or what it did so far
bool LauRagdoll();
void SetLauRagdoll(bool on);
}  // namespace Ragdoll
