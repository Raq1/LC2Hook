#pragma once
// (0.1.3) F9 and the Outfits menu: the costumes of the character the local player plays (Lara, Isis, Carter, Horus), put
// on as the game's in-level inventory menu does: InventoryComponent::EquipItem(the costume, slot 4) on the game's thread;
// the component then loads the costume's object and swaps the character's model in place (no respawn), and the other
// players' machines get it as the game sends any costume change. F9 goes to the next costume the player owns (in the
// game's menu's order); the menu can put on any costume the character can wear (also ones not won yet), as
// ROTTRFramework's Outfits menu lists every outfit.
#include <cstdint>
#include <string>
#include <vector>

namespace Outfits {
void Init();   // after Features::Init and Zones::Init
bool Available();
std::string Status();   // why not, or what the last request did
bool RequestNext();            // F9 (any thread; done on the game's thread)
bool Request(int item);        // a costume by its item (the menu)
// (0.1.44) after F1: when the costume worn is not one the character played can wear (each costume's wearer bytes), the
// character's first costume in the game's menu order that is owned (its default) is put on
bool RequestFitCharacter();

struct Entry {
    int item = -1;                // its place in the game's item list (generalbank's DTP 2978)
    std::uint32_t objectId = 0;   // its object (zone) ID
    std::string name;             // its object's name
    bool owned = false;           // won (the game's item state 2)
    bool dlcOwned = true;         // its DLC pack is owned (the game puts on no costume of a DLC not owned)
};
struct State {
    bool valid = false;           // a local player with an inventory
    int character = -1;           // 0 Lara, 1 Isis, 2 Carter, 3 Horus
    int current = -1;             // the item worn
    bool busy = false;            // a costume is still loading
    std::vector<Entry> entries;   // the character's costumes, in the game's menu's order
};
State Snapshot();   // as the game's thread last read it (about 4 times a second)
const char* CharacterName(int character);
}  // namespace Outfits
