#pragma once
// (0.1.2) A diagnostic, off unless LC2Hook.ini has [Debug] Probe=1: game functions watched without changing what they do
// (a stub before each counts its calls and passes them on with every register as it was). LC2Hook.log gets each one's
// first calls (its this pointer and first stack arguments), the calls of each second and the Escape key's presses: how
// the game's pause and camera were found.
namespace Probe {
void Install();     // after MH_Initialize
void Tick();        // once a frame (the summary each second)
void KeyEvent(unsigned key, bool down);
}  // namespace Probe
