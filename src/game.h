#pragma once
// LC2.exe in memory. Addresses in LC2Hook are written as the exe's own (its image base 0x400000, as a disassembly of the
// file shows them); the game is loaded elsewhere (ASLR), so At() moves them to where it is.
#include <cstddef>
#include <cstdint>
#include <string>

namespace Game {
constexpr std::uint32_t kImageBase = 0x400000;
constexpr std::uint32_t kSteamTimeStamp = 0x5492ACC1;   // LC2.exe 1.1.240.4 (Steam, 2014-12-18)

bool Init(std::string& error);
std::uintptr_t Base();
std::wstring Folder();          // the game's folder (LC2.exe's)
std::uint32_t TimeStamp();      // the exe's PE time stamp
bool SteamBuild();              // the build these addresses are from

// An address of the exe (as the file has it) where it is in memory.
inline std::uintptr_t At(std::uint32_t fileAddress) { return Base() + (fileAddress - kImageBase); }
// The bytes at a file address match (0xFFFF in pattern: any byte).
bool Matches(std::uint32_t fileAddress, const std::uint16_t* pattern, std::size_t count);
// The 32-bit address an instruction holds (its immediate or displacement at fileAddress), moved by the loader: true
// when it is where `expected` (a file address) is now.
bool Points(std::uint32_t fileAddress, std::uint32_t expected);
// Memory that can be read (a few bytes) without a fault.
bool Readable(const void* address, std::size_t bytes);
}  // namespace Game
