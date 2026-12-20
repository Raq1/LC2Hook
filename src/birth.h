#pragma once
// (0.1.3) Menu > General > Birth Instance, ROTTRFramework's: an object (zone) by name or ID, its object loaded if it is not
// (the game's own request, as its spawners do), then born where the local player stands, facing her way, with the game's
// spawn (0x832700, as its enemy spawners and AI birth instances), on the game's thread.
#include <cstdint>
#include <string>

namespace Birth {
void Init();   // after Features::Init and Zones::Init
bool Available();
bool Busy();
bool Request(const char* nameOrId);
const char* Status();   // "" while ready (and 3 s after a birth)
}  // namespace Birth
