#pragma once
// (0.1.3) The game's objects by name: LC2.exe's zone manager ([0x27EEA58], filled from zonelist.ids at start: +0x50 the
// highest zone ID, +0x54 the names, 0x64 bytes each, ID - 1 the index, as ZoneName 0x5C44C0 reads them). An object's ID
// is its zone ID (Rise's zoneGID): a costume's object, a birth's. Any thread (reads under SEH; the list does not change
// once the game has started).
#include <cstdint>
#include <string>
#include <vector>

namespace Zones {
bool Init();
bool Available();
struct Zone {
    std::uint32_t id = 0;
    std::string name;
};
// Every named zone (read once, again when the game's count changes)
const std::vector<Zone>& All();
std::string Name(std::uint32_t id);   // "" when none
std::uint32_t IdByName(const char* name);   // case ignored, or the ID typed as a number; 0 when none
}  // namespace Zones
