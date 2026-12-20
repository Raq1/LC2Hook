#pragma once
// (0.1.49) A diagnostic for World > Extended draw distance (the user: "still nothing, those fire effects and objects are
// disappearing"; their video: two lamp pillars with flames and the candles by them gone a few metres after Lara runs
// off, back as she returns, while the statue and pots beside them stay - at x16 as at x1). While Extended draw distance is
// on and LC2Hook.ini [Debug] FarProbe is 1 (0.1.50: off unless asked for; it found the radial introduction, render.cpp),
// every quarter second on the game's thread each instance within 60 m of
// her is looked at: does it still exist, its drawable's flags (+0x78), how many of its drawable's entities are hidden,
// how many of its lights are on (the light manager's records), how many of its particle emitters' scene entities are
// enabled. Each change is logged with its object's name and its distance from her and from the camera (300 lines at
// most): what the game does to the lamps as she runs off names the mechanism.
namespace FarProbe {
void Init();   // after Features::Init (the game's thread)
}
