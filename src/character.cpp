#include "character.h"

#include "draw.h"
#include "features.h"
#include "game.h"
#include "log.h"
#include "outfits.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>

// (0.1.41) What LC2.exe (Steam 1.1.240.4) does to give a player another character (file addresses):
//   The character a player plays: the byte at its network object's +0x21 (player +0x22C): 0 Lara, 1 Isis, 2 Carter,
//   3 Horus (0x8107C0 names them), 0xFF none. The characters: [0x7A1A224] -> +0 the records (0x78 bytes each), +4 their
//   count (a byte; 0xA8FF30); 0xA8F090 (cdecl: the character) gives one, +0x1C the object its body is (lc2_laracroft,
//   lc2_companion, _2, _3). The player's own setter 0x818360 (thiscall: the character, notify) writes the byte, marks
//   the network object changed (0x5A8BD0) and tells the player manager (0x811CF0, event 2); the menus call it (going
//   alone, 0xAD8CEA, makes the player Lara).
//   A respawn: 0x816EA0 (thiscall on the player: position, rotation, character; a character under 0 keeps the one
//   played) for a local player (+0x453C) sets the character as 0x818360 does, then +0x23C (a respawn waiting) and the
//   place (+0x240 position, +0x250 rotation), and calls 0x80E390, which, the player having a body (+0x4538, its player
//   controller), keeps its inventory (0xA13D90), and destroys the body: 0xA162D0 (the "PlayerDestroyed" event, the
//   game's effect, then the instance's removal 0x6F11E0; the controller's teardown 0xA3A6F0 then sets the player's body
//   to none, 0x818E00(0)). The player's next update (0x81B9F0 / 0x81BB30: a local player, no body, a respawn waiting)
//   births the body of its character's record (0xA8F090 of +0x21) at that place with the player's spawn 0x80C520 (the
//   object, its loadout 0xA265F0 / 0xA26050: weapons, the costume when the loadout's character is this one, the
//   tools; the HUD's character) and clears the wait. The script action 0x8CAB50 respawns a player so in place:
//   position = its instance +0x10, rotation = 0x6E88C0 (thiscall on the instance: an out buffer, from its +0x30).
//   (0.1.43) The lineup rule: 0xAD45A0 (no arguments; ecx unused) is true when the players with a character are one and
//   that one is Lara, or two or more with at least one Lara and one Isis or Horus (Carter counts for neither). The
//   playing state (GAME_STATE_PLAYING, vtable 0xD6DAF4) asks it on entering (0x812A5B) and in its Process each frame
//   (0x81AF30) while its +0x1C is set (its OnEnter sets it outside online games) and every player is still marked ready
//   from the menus (network object +0x40; set only by the character select screens, 0x818980): false -> the session's
//   0x817100(1), the game back to the main menu. So the user's first F1 (0.1.41: Lara -> Isis alone) showed Isis for a
//   moment, then the main menu (its log: the voice chat's mute put back 90 ms later as the session ended).
//   LC2Hook's switch is no menu choice: the rule is asked with the character the player had before LC2Hook's first
//   switch (the menus' choice) in place of the one LC2Hook gave, the byte put back at once after; a character the game
//   sets itself (the menus again) ends that. And F1 is refused while a player of another machine is in the session
//   (the other machines would ask the rule with the new character).
namespace Character {
namespace {
constexpr std::uint32_t kRequestRespawn = 0x816EA0, kRotationOf = 0x6E88C0, kRespawnHere = 0x8CAB6E,
                        kRespawnUpdate = 0x81B9F3, kDestroyBody = 0x80E390, kCharacterRecord = 0xA8F090,
                        kCharacterCount = 0xA8FF30, kCharacterTable = 0x7A1A224, kPlayerManagerRef = 0x54E1F58,
                        kPlayerDestroyed = 0xA162D0, kPlayerDestroyedName = 0xD88A54, kPlayerSpawn = 0x80C520,
                        kLineupValid = 0xAD45A0, kSessionLeave = 0x817100, kSessionRef = 0x54E1F60;   // (0.1.43)
constexpr std::size_t kPlayerNet = 0x22C, kPlayerLocal = 0x453C, kPlayerBody = 0x4538, kPlayerRespawnWaiting = 0x23C,
                      kNetCharacter = 0x21, kManagerCount = 0x224, kManagerPlayers = 0x22C, kRecordSize = 0x78,
                      kRecordObject = 0x1C, kInstancePosition = 0x10, kInstanceGeneration = 0xDC, kNetMachineId = 0x18;
constexpr int kMaxCharacters = 8;
constexpr const char* kNames[] = {"Lara", "Isis", "Carter", "Horus"};

using RequestRespawnFn = void(__thiscall*)(void* player, const float* position, const float* rotation, int character);
using RotationOfFn = float*(__thiscall*)(void* instance, float* out);
using LineupFn = bool(__thiscall*)(void* self);
RequestRespawnFn g_requestRespawn = nullptr;
RotationOfFn g_rotationOf = nullptr;
LineupFn g_originalLineup = nullptr;   // (0.1.43)
std::uintptr_t g_table = 0, g_playerManager = 0, g_session = 0;

// (0.1.43) the menus' character of the player LC2Hook switched (-1: none switched), and the one LC2Hook gave
std::atomic<std::uintptr_t> g_switchedPlayer{0};
std::atomic<int> g_menuCharacter{-1}, g_givenCharacter{-1};
std::atomic<std::uint32_t> g_lineupAsked{0};

bool g_available = false;
std::mutex g_lock;   // g_status
std::string g_status = "not checked yet";
std::atomic<int> g_request{-2};   // -2 none, -1 the next one, else that character
std::atomic<int> g_current{-1};   // the local player's (the game's thread writes it)
std::atomic<int> g_count{0};
bool g_waitLogged = false;
struct Pending {   // the game's thread only: a switch made, its new body not seen yet
    bool active = false;
    std::uintptr_t oldInstance = 0;   // (0.1.44) the old body: its instance and its slot's generation (+0xDC): a new body
    std::uint32_t oldGeneration = 0;  // may take the old one's slot, and keeps the player's instance ID (+0x260)
    int character = -1;
    ULONGLONG since = 0;
} g_pending;

template <typename T> bool Read(std::uintptr_t address, T& out) {
    __try {
        out = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void SetStatus(const std::string& text) {
    std::lock_guard<std::mutex> guard(g_lock);
    g_status = text;
}

bool CallsTo(std::uint32_t fileAddress, std::uint32_t target) {
    const std::uint16_t call[] = {0xE8};
    if (!Game::Matches(fileAddress, call, 1)) return false;
    std::int32_t distance = 0;
    if (!Read(Game::At(fileAddress + 1), distance)) return false;
    return Game::At(fileAddress) + 5 + distance == Game::At(target);
}

const char* NameOf(int character) {
    return character >= 0 && character < int(std::size(kNames)) ? kNames[character] : "?";
}

int CharacterOf(std::uintptr_t player) {
    std::uintptr_t net = 0;
    std::uint8_t character = 0xFF;
    if (!Read(player + kPlayerNet, net) || !net || !Read(net + kNetCharacter, character) || character == 0xFF) return -1;
    return character;
}

// the characters the game knows, and a record's object
int CharacterCount() {
    std::uintptr_t table = 0;
    std::uint8_t count = 0;
    if (!Read(g_table, table) || !table || !Read(table + 4, count)) return 0;
    return count > kMaxCharacters ? 0 : count;
}
int ObjectOf(int character) {
    std::uintptr_t table = 0, records = 0;
    std::uint16_t object = 0;
    if (!Read(g_table, table) || !table || !Read(table, records) || !records ||
        !Read(records + std::uintptr_t(character) * kRecordSize + kRecordObject, object))
        return -1;
    return object;
}

// a character another player of the session plays
bool TakenByAnother(std::uintptr_t self, int character) {
    std::uintptr_t manager = 0, list = 0;
    std::uint32_t count = 0;
    if (!Read(g_playerManager, manager) || !manager || !Read(manager + kManagerCount, count) || count > 16 ||
        !Read(manager + kManagerPlayers, list) || !list)
        return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uintptr_t player = 0;
        if (!Read(list + i * 4, player) || !player || player == self) continue;
        if (CharacterOf(player) == character) return true;
    }
    return false;
}

// (0.1.43) a player of the session played on another machine (its network object's machine ID not this one's)
bool AnotherMachinePlays() {
    std::uintptr_t session = 0, vtable = 0, function = 0, manager = 0, list = 0;
    std::uint32_t count = 0;
    if (!Read(g_session, session) || !session || !Read(session, vtable) || !Read(vtable + 0xC, function) || !function) return false;
    std::uint64_t self = 0;
    __try {
        self = reinterpret_cast<std::uint64_t(__thiscall*)(void*)>(function)(reinterpret_cast<void*>(session));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (!Read(g_playerManager, manager) || !manager || !Read(manager + kManagerCount, count) || count > 16 ||
        !Read(manager + kManagerPlayers, list) || !list)
        return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uintptr_t player = 0, net = 0;
        std::uint64_t machine = 0;
        if (!Read(list + i * 4, player) || !player || !Read(player + kPlayerNet, net) || !net) continue;
        if (Read(net + kNetMachineId, machine) && machine != self) return true;
    }
    return false;
}

// (0.1.43) the player still one of the player manager's (a pointer kept from before may be stale)
bool StillAPlayer(std::uintptr_t wanted) {
    std::uintptr_t manager = 0, list = 0;
    std::uint32_t count = 0;
    if (!wanted || !Read(g_playerManager, manager) || !manager || !Read(manager + kManagerCount, count) || count > 16 ||
        !Read(manager + kManagerPlayers, list) || !list)
        return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uintptr_t player = 0;
        if (Read(list + i * 4, player) && player == wanted) return true;
    }
    return false;
}

bool WriteCharacter(std::uintptr_t player, std::uint8_t character) {
    std::uintptr_t net = 0;
    if (!Read(player + kPlayerNet, net) || !net) return false;
    __try {
        *reinterpret_cast<std::uint8_t*>(net + kNetCharacter) = character;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallLineup(void* self) {
    __try {
        return g_originalLineup(self);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// (0.1.43) The game's lineup rule, asked with the menus' character of the player LC2Hook switched (the game's thread:
// the playing state's OnEnter and Process).
bool __fastcall HookLineup(void* self, void*) {
    const std::uintptr_t player = g_switchedPlayer.load(std::memory_order_acquire);
    const int menu = g_menuCharacter.load(std::memory_order_acquire);
    if (!player || menu < 0) return CallLineup(self);
    const int now = StillAPlayer(player) ? CharacterOf(player) : -2;
    if (now != g_givenCharacter.load(std::memory_order_acquire)) {   // (the game set another: its own choice again)
        g_switchedPlayer.store(0, std::memory_order_release);
        g_menuCharacter.store(-1, std::memory_order_release);
        Log::Writef("Character: the game gave the player a character itself (%s): its lineup rule as the game asks it again",
                    NameOf(now));
        return CallLineup(self);
    }
    if (g_lineupAsked.fetch_add(1, std::memory_order_relaxed) == 0)
        Log::Writef("Character: the game's lineup rule (0xAD45A0) asked with %s, the menus' choice, in place of %s", NameOf(menu),
                    NameOf(now));
    if (!WriteCharacter(player, static_cast<std::uint8_t>(menu))) return CallLineup(self);
    const bool valid = CallLineup(self);
    WriteCharacter(player, static_cast<std::uint8_t>(now));
    return valid;
}

int CallRespawn(std::uintptr_t player, std::uintptr_t instance, int character, float* position, float* rotation) {
    __try {
        std::memcpy(position, reinterpret_cast<const void*>(instance + kInstancePosition), 16);
        g_rotationOf(reinterpret_cast<void*>(instance), rotation);
        g_requestRespawn(reinterpret_cast<void*>(player), position, rotation, character);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void Switch(int request) {
    std::uintptr_t player = 0, instance = 0;
    if (!Features::LocalPlayer(player, instance)) {
        SetStatus("No player of this machine in the world now");
        Log::Write("Character: no player of this machine in the world now: nothing changed");
        return;
    }
    std::uint8_t local = 0, waiting = 0;
    std::uintptr_t body = 0;
    if (!Read(player + kPlayerLocal, local) || !local || !Read(player + kPlayerBody, body) || !body) {
        SetStatus("Not a player of this machine with a body");
        Log::Write("Character: the player is not this machine's or has no body now: nothing changed");
        return;
    }
    if (Read(player + kPlayerRespawnWaiting, waiting) && waiting) {
        SetStatus("A respawn is already waiting");
        Log::Write("Character: the game already has a respawn waiting for the player: nothing changed");
        return;
    }
    if (AnotherMachinePlays()) {   // (0.1.43)
        SetStatus("Not while a player of another machine is in the game");
        Log::Write("Character: a player of another machine is in the game (its game would judge the lineup with the new "
                   "character): nothing changed");
        return;
    }
    const int count = CharacterCount();
    const int current = CharacterOf(player);
    if (count <= 0 || current < 0) {
        SetStatus("The game's characters are not known now");
        Log::Writef("Character: the game's characters are not known now (%d characters, this one %d): nothing changed", count, current);
        return;
    }
    int target = request;
    if (request < 0) {   // (F1: the next one no other player plays)
        target = -1;
        for (int step = 1; step < count; ++step) {
            const int c = (current + step) % count;
            if (!TakenByAnother(player, c)) {
                target = c;
                break;
            }
        }
        if (target < 0) {
            SetStatus("Every other character is played by another player");
            Log::Write("Character: every other character is played by another player: nothing changed");
            return;
        }
    } else if (target >= count) {
        return;
    } else if (target == current) {
        SetStatus(std::string("Already ") + NameOf(target));
        return;
    } else if (TakenByAnother(player, target)) {
        SetStatus(std::string(NameOf(target)) + " is played by another player");
        Log::Writef("Character: %s is played by another player: nothing changed", NameOf(target));
        return;
    }
    // (0.1.43) the menus' character kept for the game's lineup rule (the first switch of this player), the one given
    if (g_switchedPlayer.load() != player || g_menuCharacter.load() < 0) {
        g_menuCharacter.store(current, std::memory_order_release);
        g_switchedPlayer.store(player, std::memory_order_release);
    }
    g_givenCharacter.store(target, std::memory_order_release);
    if (target == g_menuCharacter.load()) {   // (back to the menus' own: nothing of LC2Hook's left)
        g_switchedPlayer.store(0, std::memory_order_release);
        g_menuCharacter.store(-1, std::memory_order_release);
    }
    alignas(16) float position[4]{};
    alignas(16) float rotation[4]{};
    if (!CallRespawn(player, instance, target, position, rotation)) {
        SetStatus("The game's respawn faulted");
        Log::Writef("Character: the game's respawn (0x816EA0) faulted for %s", NameOf(target));
        return;
    }
    char object[64] = {};
    Draw::ObjectNameOf(instance, object, sizeof(object));
    Log::Writef("Character: %s -> %s (its body object %d): the game's own respawn in her place (0x816EA0: at %.0f, %.0f, %.0f; "
                "'%s' taken away as the game destroys a player's body)",
                NameOf(current), NameOf(target), ObjectOf(target), position[0], position[1], position[2], object);
    SetStatus(std::string(NameOf(current)) + " -> " + NameOf(target));
    std::uint32_t generation = 0;
    Read(instance + kInstanceGeneration, generation);
    g_pending = {true, instance, generation, target, GetTickCount64()};
}

// The game's thread (Features' ticks: after the world's update, and from the paused loop)
void Tick(bool paused) {
    std::uintptr_t player = 0, instance = 0;
    const bool have = Features::LocalPlayer(player, instance);
    g_current = have ? CharacterOf(player) : -1;
    g_count = CharacterCount();
    if (g_pending.active) {
        std::uint32_t generation = 0;
        if (have && Read(instance + kInstanceGeneration, generation) &&
            (instance != g_pending.oldInstance || generation != g_pending.oldGeneration)) {
            char object[64] = {};
            Draw::ObjectNameOf(instance, object, sizeof(object));
            const int now = CharacterOf(player);
            // (0.1.44) the costume: the respawn keeps the player's inventory, so the new body still wore the old
            // character's costume (the user: "the character is still Lara even if the UI image shows another"); the game
            // equips a loadout's costume only for the loadout's own character
            const bool fit = now == g_pending.character && Outfits::RequestFitCharacter();
            Log::Writef("Character: now %s (its body '%s'%s)%s", NameOf(now), object,
                        now == g_pending.character ? "" : "; not the one asked for",
                        fit ? "; her own costume put on if she wears another's" : "");
            g_pending.active = false;
        } else if (GetTickCount64() - g_pending.since > 10000) {
            Log::Writef("Character: no new body 10 s after the switch to %s", NameOf(g_pending.character));
            g_pending.active = false;
        }
    }
    const int request = g_request.load(std::memory_order_acquire);
    if (request == -2) return;
    if (paused) {   // (the respawn is the player's update's, which waits while paused)
        if (!g_waitLogged) {
            g_waitLogged = true;
            Log::Write("Character: the switch waits for the game to run again");
        }
        return;
    }
    if (g_pending.active) return;   // (one at a time)
    g_request.store(-2, std::memory_order_release);
    g_waitLogged = false;
    Switch(request);
}
}  // namespace

void Init() {
    if (!Features::GameThreadAvailable()) {
        SetStatus("the game's thread is not reached");
        Log::Write("F1 (characters): unavailable: the game's thread is not reached");
        return;
    }
    // 0x816EA0: a local player's respawn in place, its character set first
    static const std::uint16_t kRespawn[] = {
        0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x80, 0xBE, 0x3C, 0x45, 0x00, 0x00, 0x00, 0x74, 0x7E, 0x53, 0x8A, 0x5D, 0x10, 0x80,
        0xFB, 0xFF, 0x7E, 0x2E, 0x8B, 0x06, 0xFF, 0x90, 0xB4, 0x00, 0x00, 0x00, 0x85, 0xC0, 0x75, 0x22, 0x8B, 0x86, 0x2C, 0x02,
        0x00, 0x00, 0x88, 0x58, 0x21, 0x8B, 0x8E, 0x2C, 0x02, 0x00, 0x00, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x0D,
        0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x56, 0x6A, 0x02, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x45, 0x08, 0xC6, 0x86,
        0x3C, 0x02, 0x00, 0x00, 0x01, 0xF3, 0x0F, 0x7E, 0x00, 0x66, 0x0F, 0xD6, 0x86, 0x40, 0x02, 0x00, 0x00, 0xF3, 0x0F, 0x7E,
        0x40, 0x08, 0x8B, 0x45, 0x0C, 0x66, 0x0F, 0xD6, 0x86, 0x48, 0x02, 0x00, 0x00, 0xF3, 0x0F, 0x7E, 0x00, 0x66, 0x0F, 0xD6,
        0x86, 0x50, 0x02, 0x00, 0x00, 0xF3, 0x0F, 0x7E, 0x40, 0x08, 0x8B, 0xCE, 0x66, 0x0F, 0xD6, 0x86, 0x58, 0x02, 0x00, 0x00,
        0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x5B, 0x5E, 0x5D, 0xC2};
    // 0x6E88C0: an instance's rotation (from its +0x30) into an out buffer, returned
    static const std::uint16_t kRotation[] = {
        0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04,
        0x8B, 0xEC, 0x83, 0xEC, 0x40, 0x8D, 0x41, 0x30, 0x50, 0x8D, 0x4D, 0xC0, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x4B,
        0x08, 0x8D, 0x45, 0xC0, 0x50, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x43, 0x08, 0x8B, 0xE5, 0x5D, 0x8B, 0xE3, 0x5B,
        0xC2, 0x04, 0x00};
    // the script action 0x8CAB50: a player respawned in place (its instance's +0x10, 0x6E88C0, the character kept: -1)
    static const std::uint16_t kHere[] = {0x8B, 0x78, 0x08, 0x6A, 0xFF, 0x8B, 0x47, 0x68, 0xC1, 0xE0, 0x04, 0x8B, 0xCF, 0x8B, 0x80,
                                          0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x69, 0xC0, 0x10, 0x03, 0x00, 0x00, 0x8B, 0xB0, 0xFFFF,
                                          0xFFFF, 0xFFFF, 0xFFFF, 0x8D, 0x45, 0xF0, 0x50, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                                          0x50, 0x8D, 0x47, 0x10, 0x50, 0x8B, 0xCE, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B,
                                          0xC8, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    // the player's update: a local player with no body and a respawn waiting gets its character's body at the place kept
    static const std::uint16_t kUpdate[] = {
        0x80, 0xBE, 0x3C, 0x45, 0x00, 0x00, 0x00, 0x0F, 0x84, 0x8E, 0x00, 0x00, 0x00, 0x83, 0xBE, 0x38, 0x45, 0x00, 0x00, 0x00,
        0x75, 0x5E, 0x80, 0xBE, 0x3C, 0x02, 0x00, 0x00, 0x00, 0x74, 0x55, 0x8B, 0x86, 0x2C, 0x02, 0x00, 0x00, 0x57, 0x0F, 0xB6,
        0x40, 0x21, 0x50, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x68, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xF8, 0xE8, 0xFFFF,
        0xFFFF, 0xFFFF, 0xFFFF, 0x83, 0xC4, 0x08, 0x8B, 0xD0, 0x85, 0xFF, 0x74, 0x1E, 0x85, 0xD2, 0x74, 0x1A, 0x6A, 0x00, 0x8D,
        0x8E, 0x50, 0x02, 0x00, 0x00, 0x51, 0x8D, 0x86, 0x40, 0x02, 0x00, 0x00, 0x50, 0x57, 0xFF, 0x32, 0x8B, 0xCE, 0xE8, 0xFFFF,
        0xFFFF, 0xFFFF, 0xFFFF, 0x83, 0xBE, 0x38, 0x45, 0x00, 0x00, 0x00, 0x5F, 0x74, 0x07};
    // 0x80E390: the body destroyed when a respawn waits (its inventory kept first)
    static const std::uint16_t kDestroy[] = {
        0x56, 0x8B, 0xF1, 0x83, 0xBE, 0x38, 0x45, 0x00, 0x00, 0x00, 0x74, 0x69, 0x80, 0xBE, 0x3C, 0x45, 0x00, 0x00, 0x00, 0x74,
        0x60, 0x80, 0xBE, 0x3C, 0x02, 0x00, 0x00, 0x00, 0x74, 0x4C, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x85, 0xC0, 0x74, 0x31,
        0x8B, 0x86, 0x38, 0x45, 0x00, 0x00, 0x85, 0xC0, 0x74, 0x08, 0x8B, 0x80, 0xB8, 0x20, 0x00, 0x00, 0xEB, 0x02, 0x33, 0xC0,
        0x8B, 0x40, 0x68, 0xC1, 0xE0, 0x04, 0x8B, 0x88, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x69, 0xC9, 0x20, 0x02, 0x00, 0x00, 0x81,
        0xC1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0xCE, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF,
        0xFFFF, 0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x8E, 0x38, 0x45, 0x00,
        0x00, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    static const std::uint16_t kDestroyedName[] = {0x50, 0x6C, 0x61, 0x79, 0x65, 0x72, 0x44, 0x65, 0x73, 0x74, 0x72, 0x6F, 0x79,
                                                   0x65, 0x64, 0x00};
    // the characters: 0xA8F090 (a record, 0x78 bytes each), 0xA8FF30 (their count)
    static const std::uint16_t kRecord[] = {0x55, 0x8B, 0xEC, 0x8A, 0x45, 0x08, 0x56, 0x84, 0xC0, 0x78, 0x20, 0x8B, 0x35, 0xFFFF,
                                            0xFFFF, 0xFFFF, 0xFFFF, 0x0F, 0xBE, 0xD0, 0x0F, 0xB6, 0x46, 0x04, 0x3B, 0xD0, 0x7D, 0x0F,
                                            0x8B, 0x06, 0x8B, 0xCA, 0xC1, 0xE1, 0x04, 0x2B, 0xCA, 0x5E, 0x8D, 0x04, 0xC8, 0x5D, 0xC3};
    static const std::uint16_t kCount[] = {0xA1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8A, 0x40, 0x04, 0xC3};
    // (0.1.43) the lineup rule (the players with a character counted, then Lara and Isis / Horus), and the playing
    // state's Process: the rule false -> the session's 0x817100(1)
    static const std::uint16_t kLineup[] = {
        0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x53, 0x56, 0x57, 0xE8, 0xFFFF, 0xFFFF,
        0xFFFF, 0xFFFF, 0x8B, 0xD8, 0x33, 0xFF, 0x33, 0xF6, 0x89, 0x7D, 0xF4, 0x85, 0xDB, 0x7E, 0x21, 0x8B, 0x0D, 0xFFFF, 0xFFFF,
        0xFFFF, 0xFFFF, 0x56, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x80, 0x2C, 0x02, 0x00, 0x00, 0x80, 0x78, 0x21, 0xFF,
        0x74, 0x01, 0x47, 0x46, 0x3B, 0xF3, 0x7C, 0xE2, 0x89, 0x7D, 0xF4, 0x33, 0xC9};
    static const std::uint16_t kPlayingLineup[] = {
        0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8D, 0x45, 0xF0, 0x50, 0xC7, 0x45, 0xF0, 0x86, 0x00, 0x00, 0x00, 0xE8, 0xFFFF,
        0xFFFF, 0xFFFF, 0xFFFF, 0x84, 0xC0, 0x75, 0x18, 0x8B, 0xCE, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x84, 0xC0, 0x75, 0x0D,
        0x8B, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x6A, 0x01};
    const bool ok = Game::Matches(kRequestRespawn, kRespawn, std::size(kRespawn)) && Game::Points(0x816EDA, kPlayerManagerRef) &&
                    CallsTo(0x816F27, kDestroyBody) && Game::Matches(kRotationOf, kRotation, std::size(kRotation)) &&
                    Game::Matches(kRespawnHere, kHere, std::size(kHere)) && CallsTo(0x8CAB91, kRotationOf) &&
                    CallsTo(0x8CABA4, kRequestRespawn) && Game::Matches(kRespawnUpdate, kUpdate, std::size(kUpdate)) &&
                    CallsTo(0x81BA1E, kCharacterRecord) && CallsTo(0x81BA51, kPlayerSpawn) &&
                    Game::Matches(kDestroyBody, kDestroy, std::size(kDestroy)) && CallsTo(0x80E400, kPlayerDestroyed) &&
                    Game::Points(0xA16325, kPlayerDestroyedName) &&
                    Game::Matches(kPlayerDestroyedName, kDestroyedName, std::size(kDestroyedName)) &&
                    Game::Matches(kCharacterRecord, kRecord, std::size(kRecord)) && Game::Points(0xA8F09D, kCharacterTable) &&
                    Game::Matches(kCharacterCount, kCount, std::size(kCount)) && Game::Points(0xA8FF31, kCharacterTable) &&
                    Game::Matches(kLineupValid, kLineup, std::size(kLineup)) && Game::Points(0xAD45A8, kPlayerManagerRef) &&
                    Game::Matches(0x81AF14, kPlayingLineup, std::size(kPlayingLineup)) && CallsTo(0x81AF30, kLineupValid) &&
                    Game::Points(0x81AF3B, kSessionRef) && CallsTo(0x81AF41, kSessionLeave) && CallsTo(0x812A5B, kLineupValid);
    if (!ok) {
        SetStatus("LC2.exe differs at the player's respawn (0x816EA0, 0x80E390, 0x81B9F0, 0xA8F090; another build?)");
        Log::Write("F1 (characters): unavailable: LC2.exe differs at the player's respawn (0x816EA0, 0x80E390, 0x81B9F0, "
                   "0xA8F090; another build?)");
        return;
    }
    // (0.1.43) the lineup rule hooked: asked with the menus' character after an F1 switch
    void* lineup = reinterpret_cast<void*>(Game::At(kLineupValid));
    if (MH_CreateHook(lineup, reinterpret_cast<void*>(&HookLineup), reinterpret_cast<void**>(&g_originalLineup)) != MH_OK ||
        MH_EnableHook(lineup) != MH_OK) {
        MH_RemoveHook(lineup);
        SetStatus("the hook on the game's lineup rule (0xAD45A0) was not made");
        Log::Write("F1 (characters): unavailable: the hook on the game's lineup rule (0xAD45A0) was not made (a switch would "
                   "send the game back to the main menu)");
        return;
    }
    g_session = Game::At(kSessionRef);
    g_requestRespawn = reinterpret_cast<RequestRespawnFn>(Game::At(kRequestRespawn));
    g_rotationOf = reinterpret_cast<RotationOfFn>(Game::At(kRotationOf));
    g_table = Game::At(kCharacterTable);
    g_playerManager = Game::At(kPlayerManagerRef);
    g_available = true;
    SetStatus("");
    Features::AddGameThreadTick(&Tick);
    Log::Write("F1 (characters): ready (the game's own respawn in place, 0x816EA0: the player's character set, her body "
               "destroyed, the new character's born there at the player's next update, 0x81B9F0; the game's lineup rule "
               "0xAD45A0 asked with the menus' character)");
}

bool Available() { return g_available; }
std::string Status() {
    std::lock_guard<std::mutex> guard(g_lock);
    return g_status;
}
int Current() { return g_current.load(std::memory_order_relaxed); }
int Count() {
    const int count = g_count.load(std::memory_order_relaxed);
    return count > 0 ? count : int(std::size(kNames));
}
const char* Name(int character) { return NameOf(character); }
bool RequestNext() {
    if (!g_available) return false;
    g_request.store(-1, std::memory_order_release);
    return true;
}
bool Request(int character) {
    if (!g_available || character < 0 || character >= kMaxCharacters) return false;
    g_request.store(character, std::memory_order_release);
    return true;
}
}  // namespace Character
