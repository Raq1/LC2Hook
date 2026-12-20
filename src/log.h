#pragma once
// LC2Hook.log in the game's folder: one line per event, a time stamp each (any thread).
#include <string>

namespace Log {
void Init();
void Write(const std::string& line);
void Writef(const char* format, ...);
}  // namespace Log
