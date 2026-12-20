#include "probe.h"

#include "game.h"
#include "log.h"
#include "settings.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

namespace Probe {
namespace {
// The functions watched (file addresses). (0.1.2, second run) The game's pause and resume (0x745070 / 0x745140: which
// thread calls them) and every camera type's update (the camera factory 0x501940 makes types 0 - 7; their vtables'
// slot 6): which one runs in play, its this pointer, its transform each second. (Fourth run, the free camera's) The
// camera system's tick (0x502B80, [0x19757E8]), a camera manager's update (0x502210) and its two view builders (0x4F26D0,
// 0x4F2BD0): whether they run while the game is paused.
struct Watched {
    std::uint32_t address;
    const char* name;
};
constexpr Watched kWatched[] = {
    {0x745070, "pause"}, {0x745140, "resume"},
    {0x504240, "camera 2 update"}, {0x501B10, "camera 5 update"},
    {0x502B80, "camera system tick"}, {0x502210, "camera manager update"}, {0x4F26D0, "main view"}, {0x4F2BD0, "second view"},
};
constexpr int kCount = static_cast<int>(sizeof(kWatched) / sizeof(kWatched[0]));
constexpr int kFirstCallsLogged = 12;

void* g_original[32]{};
std::atomic<long> g_calls[32]{};
std::atomic<long> g_logged[32]{};
long g_lastCalls[32]{};
bool g_enabled = false;
DWORD g_lastSummary = 0;

static_assert(kCount <= 32, "the stubs");

// regs: pushad's EDI, ESI, EBP, ESP, EBX, EDX, ECX, EAX (0 - 7), pushfd's flags (8), the return address (9), the stack
// arguments (10 on)
void __cdecl ProbeHit(int index, const std::uint32_t* regs) {
    g_calls[index].fetch_add(1, std::memory_order_relaxed);
    if (g_logged[index].fetch_add(1, std::memory_order_relaxed) < kFirstCallsLogged)
        Log::Writef("Probe: %s (0x%06X) on thread %u, called from 0x%06X: this %08X, args %08X %08X %08X %08X, eax %08X edx %08X",
                    kWatched[index].name, kWatched[index].address, unsigned(GetCurrentThreadId()), unsigned(regs[9] - Game::Base() + Game::kImageBase), regs[6],
                    regs[10], regs[11], regs[12], regs[13], regs[7], regs[5]);
}

#define PROBE_STUB(i)                                                \
    __declspec(naked) void Stub##i() {                               \
        __asm pushfd                                                 \
        __asm pushad                                                 \
        __asm push esp                                               \
        __asm push i                                                 \
        __asm call ProbeHit                                          \
        __asm add esp, 8                                             \
        __asm popad                                                  \
        __asm popfd                                                  \
        __asm jmp dword ptr [g_original + i * 4]                     \
    }
PROBE_STUB(0) PROBE_STUB(1) PROBE_STUB(2) PROBE_STUB(3) PROBE_STUB(4) PROBE_STUB(5) PROBE_STUB(6) PROBE_STUB(7)
PROBE_STUB(8) PROBE_STUB(9) PROBE_STUB(10) PROBE_STUB(11) PROBE_STUB(12) PROBE_STUB(13) PROBE_STUB(14) PROBE_STUB(15)
PROBE_STUB(16) PROBE_STUB(17) PROBE_STUB(18) PROBE_STUB(19) PROBE_STUB(20) PROBE_STUB(21) PROBE_STUB(22) PROBE_STUB(23)
PROBE_STUB(24) PROBE_STUB(25) PROBE_STUB(26) PROBE_STUB(27) PROBE_STUB(28) PROBE_STUB(29) PROBE_STUB(30) PROBE_STUB(31)
void (*const kStubs[32])() = {Stub0,  Stub1,  Stub2,  Stub3,  Stub4,  Stub5,  Stub6,  Stub7,  Stub8,  Stub9,  Stub10,
                              Stub11, Stub12, Stub13, Stub14, Stub15, Stub16, Stub17, Stub18, Stub19, Stub20, Stub21,
                              Stub22, Stub23, Stub24, Stub25, Stub26, Stub27, Stub28, Stub29, Stub30, Stub31};

}  // namespace

void Install() {
    g_enabled = Settings::GetBool(L"Debug", L"Probe", false);
    if (!g_enabled) return;
    if (!Game::SteamBuild()) {
        Log::Write("Probe: not the Steam build: off");
        g_enabled = false;
        return;
    }
    int set = 0;
    for (int i = 0; i < kCount; ++i) {
        void* target = reinterpret_cast<void*>(Game::At(kWatched[i].address));
        if (MH_CreateHook(target, reinterpret_cast<void*>(kStubs[i]), &g_original[i]) == MH_OK && MH_EnableHook(target) == MH_OK) ++set;
        else Log::Writef("Probe: %s (0x%06X) could not be watched", kWatched[i].name, kWatched[i].address);
    }
    Log::Writef("Probe: on ([Debug] Probe=1): %d of %d functions watched", set, kCount);
}

void Tick() {
    if (!g_enabled) return;
    const DWORD now = GetTickCount();
    if (now - g_lastSummary < 1000) return;
    g_lastSummary = now;
    std::string line;
    for (int i = 0; i < kCount; ++i) {
        const long calls = g_calls[i].load(std::memory_order_relaxed);
        const long delta = calls - g_lastCalls[i];
        g_lastCalls[i] = calls;
        if (delta) line += std::string(line.empty() ? "" : ", ") + kWatched[i].name + " x" + std::to_string(delta);
    }
    if (!line.empty()) Log::Write("Probe: this second: " + line);
}

void KeyEvent(unsigned key, bool down) {
    if (g_enabled && key == VK_ESCAPE) Log::Writef("Probe: Escape %s", down ? "down" : "up");
}
}  // namespace Probe
