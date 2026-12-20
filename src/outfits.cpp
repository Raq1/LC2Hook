#include "outfits.h"

#include "features.h"
#include "game.h"
#include "log.h"
#include "zones.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <iterator>
#include <mutex>

// (0.1.3) What LC2.exe (Steam 1.1.240.4) does to put on a costume (file addresses):
//   The character a player plays: the byte at its network object's +0x21 (player +0x22C), 0 Lara, 1 Isis, 2 Carter,
//   3 Horus (the menu's costume list 0xABD050 reads it at 0xABD095).
//   The items (generalbank's DTP 2978, set up by 0xA31910): [0x79C8418] the list, [0x79C841C] their count, 0x68 bytes each:
//   +4 the type (0xCDEE9EDD a costume), +8 its object (zone) ID, +0x2C the menu's order, +0x38 its DLC pack, +0x44 + c who
//   can wear it (one byte a character).
//   The InventoryComponent of a player (the table 0x2089DB0 by the instance's handle +0x68: +0 its index (under 4), +8 the
//   generation; the component 0x20D8050 + index * 0x220, +0x218 / +0x21C its own index and generation; as 0x86DC19 finds
//   it): +0x1D0 + slot a slot's change not yet taken, +0x1DB a costume loading, +0x1E8 what is owned (ItemState 0xA1FDD0,
//   thiscall: the item -> 0 none, 1 to buy, 2 owned), +0x1EC the slots (+0x14 + slot * 4 the item; -1 none; slot 4 the
//   costume, as SlotItem 0xA1BF70 reads them).
//   EquipItem (0xA30FB0, thiscall: the item, the slot, keep it (the menu's 1: the profile saved); true when stored):
//   refuses a costume of a DLC not owned (the DLC manager [0x54E1E40], DlcOwns 0x7EC050: thiscall, the pack); the
//   component's own update (0xA2F5A0, in the world's update: not while paused) loads the object (0xA286D0) and swaps
//   the model once it is loaded (0xA189C0).
namespace Outfits {
namespace {
constexpr std::uint32_t kEquipItem = 0xA30FB0, kItemState = 0xA1FDD0, kDlcOwns = 0x7EC050, kDlcManager = 0x54E1E40,
                        kItems = 0x79C8418, kItemCount = 0x79C841C, kInventoryTable = 0x2089DB0, kInventoryArray = 0x20D8050;
constexpr std::uint32_t kCostumeType = 0xCDEE9EDD, kItemStride = 0x68, kInventoryStride = 0x220;
constexpr int kCostumeSlot = 4;
using EquipItemFn = bool(__thiscall*)(void* inventory, int item, int slot, bool keep);
using ItemStateFn = std::uint8_t(__thiscall*)(void* inventory, int item);
using DlcOwnsFn = bool(__thiscall*)(void* manager, int pack);
EquipItemFn g_equipItem = nullptr;
ItemStateFn g_itemState = nullptr;
DlcOwnsFn g_dlcOwns = nullptr;
std::uintptr_t g_items = 0, g_itemCount = 0, g_inventoryTable = 0, g_inventoryArray = 0, g_dlcManager = 0;
bool g_available = false;
std::string g_status = "not checked yet";
std::mutex g_lock;   // g_status, g_state
State g_state;
std::atomic<int> g_request{-2};   // -2 none, -1 the next one, -3 (0.1.44) one the character can wear, else an item
ULONGLONG g_requestTime = 0, g_lastRefresh = 0;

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

std::uintptr_t InventoryOf(std::uintptr_t instance) {
    std::uint32_t slot = 0, generation = 0, index = 0, entryGeneration = 0, ownIndex = 0, ownGeneration = 0;
    if (!Read(instance + 0x68, slot) || !Read(instance + 0x6C, generation) || !generation || slot >= 20000) return 0;
    const std::uintptr_t entry = g_inventoryTable + std::uintptr_t(slot) * 16;
    if (!Read(entry, index) || !Read(entry + 8, entryGeneration) || entryGeneration != generation || index >= 4) return 0;
    const std::uintptr_t inventory = g_inventoryArray + std::uintptr_t(index) * kInventoryStride;
    if (!Read(inventory + 0x218, ownIndex) || !Read(inventory + 0x21C, ownGeneration) || ownIndex != index || ownGeneration != generation)
        return 0;
    return inventory;
}

int CallItemState(std::uintptr_t inventory, int item) {
    __try {
        return g_itemState(reinterpret_cast<void*>(inventory), item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
bool CallDlcOwns(int pack) {
    std::uintptr_t manager = 0;
    if (!Read(g_dlcManager, manager) || !manager) return true;   // (no manager: let EquipItem decide)
    __try {
        return g_dlcOwns(reinterpret_cast<void*>(manager), pack);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}
int CallEquip(std::uintptr_t inventory, int item) {
    __try {
        return g_equipItem(reinterpret_cast<void*>(inventory), item, kCostumeSlot, true) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// The character's costumes and what is worn (the game's thread)
bool ReadState(State& state, std::uintptr_t& inventory) {
    state = State{};
    std::uintptr_t player = 0, instance = 0, net = 0, items = 0, slots = 0;
    std::int32_t count = 0;
    std::uint8_t character = 0xFF, loading = 0, changing = 0;
    if (!Features::LocalPlayer(player, instance) || !Read(player + 0x22C, net) || !net || !Read(net + 0x21, character) || character > 3)
        return false;
    inventory = InventoryOf(instance);
    if (!inventory || !Read(g_items, items) || !items || !Read(g_itemCount, count) || count <= 0 || count > 4096) return false;
    state.valid = true;
    state.character = character;
    if (Read(inventory + 0x1EC, slots) && slots) Read(slots + 0x14 + kCostumeSlot * 4, state.current);
    Read(inventory + 0x1DB, loading);
    Read(inventory + 0x1D0 + kCostumeSlot, changing);   // (a changed byte a slot from +0x1D0)
    state.busy = loading || changing;
    struct Sortable {
        std::int32_t key;
        Entry entry;
    };
    std::vector<Sortable> found;
    for (int i = 0; i < count; ++i) {
        const std::uintptr_t item = items + std::uintptr_t(i) * kItemStride;
        std::uint32_t type = 0, objectId = 0;
        std::int32_t key = 0, pack = 0;
        std::uint8_t wearer = 0;
        if (!Read(item + 4, type) || type != kCostumeType || !Read(item + 0x44 + character, wearer) || !wearer) continue;
        Read(item + 8, objectId);
        Read(item + 0x2C, key);
        Read(item + 0x38, pack);
        Entry e;
        e.item = i;
        e.objectId = objectId;
        e.name = Zones::Name(objectId);
        if (e.name.empty()) e.name = "costume " + std::to_string(objectId);
        e.owned = CallItemState(inventory, i) == 2;
        e.dlcOwned = CallDlcOwns(pack);
        found.push_back({key, e});
    }
    std::stable_sort(found.begin(), found.end(), [](const Sortable& a, const Sortable& b) { return a.key < b.key; });
    for (auto& f : found) state.entries.push_back(std::move(f.entry));
    return true;
}

void GameThreadTick(bool paused) {
    const int request = g_request.load(std::memory_order_acquire);
    const ULONGLONG now = GetTickCount64();
    if (request == -2 && now - g_lastRefresh < 250) return;
    g_lastRefresh = now;
    State state;
    std::uintptr_t inventory = 0;
    const bool ok = ReadState(state, inventory);
    {
        std::lock_guard<std::mutex> guard(g_lock);
        g_state = state;
    }
    if (request == -2) return;
    if (!ok) {
        g_request = -2;
        SetStatus("No player of this machine with an inventory in the game now");
        Log::Write("Outfits: no player of this machine with an inventory in the game now");
        return;
    }
    if (state.busy) {   // (the costume before still loading: tried again for 3 s)
        if (now - g_requestTime > 3000) {
            g_request = -2;
            SetStatus("The costume before is still loading");
            Log::Write("Outfits: refused: the costume before is still loading");
        }
        return;
    }
    g_request = -2;
    int item = request;
    if (request == -3) {   // (0.1.44) the character's own: kept when the one worn is the character's
        for (const Entry& e : state.entries)
            if (e.item == state.current) {
                Log::Writef("Outfits: %s already wears one of hers (%s)", CharacterName(state.character), e.name.c_str());
                return;
            }
        const Entry* first = nullptr;
        for (const Entry& e : state.entries)
            if (e.owned && e.dlcOwned) {
                first = &e;
                break;
            }
        if (!first && !state.entries.empty()) first = &state.entries.front();
        if (!first) {
            SetStatus(std::string("No costume ") + CharacterName(state.character) + " can wear");
            Log::Writef("Outfits: no costume %s can wear (the one worn, item %d, is not hers)", CharacterName(state.character),
                        state.current);
            return;
        }
        Log::Writef("Outfits: %s wears another character's costume (item %d): her own first one", CharacterName(state.character),
                    state.current);
        item = first->item;
    }
    if (request == -1) {   // the next one owned after the one worn (the menu's order)
        std::vector<const Entry*> owned;
        for (const Entry& e : state.entries)
            if (e.owned && e.dlcOwned) owned.push_back(&e);
        if (owned.empty()) {
            SetStatus(std::string(CharacterName(state.character)) + " owns no costume");
            Log::Writef("Outfits: F9: %s owns no costume", CharacterName(state.character));
            return;
        }
        std::size_t at = 0;
        for (std::size_t i = 0; i < owned.size(); ++i)
            if (owned[i]->item == state.current) at = i + 1;
        item = owned[at % owned.size()]->item;
    }
    const Entry* entry = nullptr;
    for (const Entry& e : state.entries)
        if (e.item == item) entry = &e;
    if (!entry) {
        SetStatus("Not a costume this character can wear");
        return;
    }
    if (item == state.current) {
        SetStatus("Already worn: " + entry->name);
        return;
    }
    const int stored = CallEquip(inventory, item);
    if (stored == 1) {
        SetStatus(std::string("Putting on ") + entry->name + (paused ? " (once the game goes on)" : ""));
        Log::Writef("Outfits: %s: %s (item %d, object %u)%s", CharacterName(state.character), entry->name.c_str(), item,
                    entry->objectId, entry->owned ? "" : ", not won yet");
    } else {
        SetStatus(stored < 0 ? "The game's EquipItem faulted" : "The game refused it (its DLC is not owned?)");
        Log::Writef("Outfits: EquipItem %s for item %d (%s)", stored < 0 ? "faulted" : "refused", item, entry->name.c_str());
    }
}
}  // namespace

void Init() {
    static const std::uint16_t kEquip[] = {0x55, 0x8B, 0xEC, 0x53, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x46, 0x04, 0x8B, 0x40, 0x68, 0xC1,
                                           0xE0, 0x04, 0x8B, 0x80, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x69, 0xC0, 0x10, 0x03, 0x00, 0x00};
    static const std::uint16_t kState[] = {0x55, 0x8B, 0xEC, 0x8B, 0x89, 0xE8, 0x01, 0x00, 0x00, 0x56, 0x8B, 0x75, 0x08, 0x33, 0xD2,
                                           0x8B, 0xC6, 0xF7, 0x71, 0x20};
    static const std::uint16_t kSlot[] = {0x55, 0x8B, 0xEC, 0x8B, 0x89, 0xEC, 0x01, 0x00, 0x00, 0x8B, 0x45, 0x08, 0x8B, 0x44, 0x81, 0x14};
    static const std::uint16_t kUpdate[] = {0x55, 0x8B, 0xEC, 0x51, 0x56, 0x8B, 0xF1, 0x57, 0x80, 0xBE, 0xDB, 0x01, 0x00, 0x00, 0x00};
    static const std::uint16_t kLookup[] = {0x8B, 0x43, 0x04, 0x8B, 0x50, 0x6C, 0x8B, 0x78, 0x68, 0x8B, 0xC2, 0x83, 0xC8, 0x00, 0x0F,
                                            0x84, 0xF1, 0x00, 0x00, 0x00, 0x81, 0xFF, 0x20, 0x4E, 0x00, 0x00, 0x0F, 0x83, 0xE5, 0x00,
                                            0x00, 0x00, 0xC1, 0xE7, 0x04, 0x81, 0xC7};
    static const std::uint16_t kLookupIndex[] = {0x83, 0xF9, 0x04, 0x73, 0x1E, 0x8B, 0xF9, 0x69, 0xFF, 0x20, 0x02, 0x00, 0x00, 0x81, 0xC7};
    static const std::uint16_t kLookupOwn[] = {0x39, 0x8F, 0x18, 0x02, 0x00, 0x00, 0x75, 0x08, 0x39, 0x97, 0x1C, 0x02, 0x00, 0x00};
    static const std::uint16_t kItemList[] = {0x8B, 0x48, 0x04, 0x89, 0x0D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x8B, 0x00, 0x83, 0xC4,
                                              0x08, 0xA3};
    static const std::uint16_t kCharacter[] = {0x8B, 0x80, 0x2C, 0x02, 0x00, 0x00, 0x8A, 0x58, 0x21};
    static const std::uint16_t kWearer[] = {0x84, 0xDB, 0x75, 0x07, 0x38, 0x5E, 0x44};
    static const std::uint16_t kDlc[] = {0x55, 0x8B, 0xEC, 0x56, 0x8B, 0x75, 0x08, 0x3B, 0x71, 0x24};
    static const std::uint16_t kDlcGet[] = {0xA1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xC3};
    const bool ok = Game::Matches(kEquipItem, kEquip, std::size(kEquip)) && Game::Matches(kItemState, kState, std::size(kState)) &&
                    Game::Matches(0xA1BF70, kSlot, std::size(kSlot)) && Game::Matches(0xA2F5A0, kUpdate, std::size(kUpdate)) &&
                    Game::Matches(0x86DC19, kLookup, std::size(kLookup)) && Game::Points(0x86DC3E, kInventoryTable) &&
                    Game::Matches(0x86DC5F, kLookupIndex, std::size(kLookupIndex)) && Game::Points(0x86DC6E, kInventoryArray) &&
                    Game::Matches(0x86DC72, kLookupOwn, std::size(kLookupOwn)) &&
                    Game::Matches(0xA3191D, kItemList, std::size(kItemList)) && Game::Points(0xA31922, kItems) &&
                    Game::Points(0xA3192C, kItemCount) && Game::Matches(0xABD095, kCharacter, std::size(kCharacter)) &&
                    Game::Matches(0xABD178, kWearer, std::size(kWearer)) && Game::Matches(kDlcOwns, kDlc, std::size(kDlc)) &&
                    Game::Matches(0x7EC6C0, kDlcGet, std::size(kDlcGet)) && Game::Points(0x7EC6C1, kDlcManager);
    if (!ok) {
        g_status = "LC2.exe differs at the inventory (0xA30FB0, 0x86DC19; another build?)";
        Log::Write("F9 (outfits): unavailable: " + g_status);
        return;
    }
    if (!Features::GameThreadAvailable() || !Features::InstanceHasHealthAvailable()) {
        g_status = "the game's thread or the players are not found";
        Log::Write("F9 (outfits): unavailable: " + g_status);
        return;
    }
    g_equipItem = reinterpret_cast<EquipItemFn>(Game::At(kEquipItem));
    g_itemState = reinterpret_cast<ItemStateFn>(Game::At(kItemState));
    g_dlcOwns = reinterpret_cast<DlcOwnsFn>(Game::At(kDlcOwns));
    g_items = Game::At(kItems);
    g_itemCount = Game::At(kItemCount);
    g_inventoryTable = Game::At(kInventoryTable);
    g_inventoryArray = Game::At(kInventoryArray);
    g_dlcManager = Game::At(kDlcManager);
    Features::AddGameThreadTick(&GameThreadTick);
    g_available = true;
    g_status.clear();
    Log::Write("F9 (outfits): ready (InventoryComponent::EquipItem 0xA30FB0, slot 4, on the game's thread)");
}

bool Available() { return g_available; }
std::string Status() {
    std::lock_guard<std::mutex> guard(g_lock);
    return g_status;
}
bool RequestNext() {
    if (!g_available) return false;
    g_requestTime = GetTickCount64();
    g_request = -1;
    return true;
}
bool Request(int item) {
    if (!g_available || item < 0) return false;
    g_requestTime = GetTickCount64();
    g_request = item;
    return true;
}
bool RequestFitCharacter() {
    if (!g_available) return false;
    g_requestTime = GetTickCount64();
    g_request = -3;
    return true;
}
State Snapshot() {
    std::lock_guard<std::mutex> guard(g_lock);
    return g_state;
}
const char* CharacterName(int character) {
    static const char* const kNames[] = {"Lara", "Isis", "Carter", "Horus"};
    return character >= 0 && character < 4 ? kNames[character] : "nobody";
}
}  // namespace Outfits
