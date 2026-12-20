#pragma once
// (0.1.41) F1 / Player > Character: the local player becomes the next character (Lara, Isis, Carter, Horus) where she
// stands, or the one picked in the menu. Done as the game itself respawns a player in place (its "respawn the player
// here" script action): the player's character set to the new one, her body taken away (the game's own player
// destruction, with its effect) and the new character's object born at the same place, facing the same way, with the
// player's loadout, at the player's next update. A character another player of the session plays is skipped (as the
// game's character choice allows only one of each). Temple of Osiris's own lineup rule (alone: Lara; together: a Lara
// and an Isis or Horus) would send the game back to the main menu (0.1.41's test): (0.1.43) it is judged with the
// menus' characters, and F1 is refused while a player of another machine is in the session. (0.1.44) The new body
// keeps the player's inventory, the old character's costume too: once it is there, the new character's own first costume
// (in the game's menu order, owned: its default) is put on through F9's code when she wears another's. The others have their own
// weapons and tools (Isis and Horus: no grapple). On the game's thread, while the game runs.
#include <string>

namespace Character {
void Init();   // after Features::Init (the game's thread and the players)
bool Available();
std::string Status();   // why not, or what was done last
int Current();          // the local player's character (0 Lara, 1 Isis, 2 Carter, 3 Horus), -1 none
int Count();            // the characters the game knows (4)
const char* Name(int character);
bool RequestNext();     // F1 (any thread): false when unavailable
bool Request(int character);
}  // namespace Character
