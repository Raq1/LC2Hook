#include "log.h"

#include "game.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace Log {
namespace {
std::mutex g_lock;
FILE* g_file = nullptr;
}  // namespace

void Init() {
    std::lock_guard<std::mutex> guard(g_lock);
    if (g_file) return;
    g_file = _wfopen((Game::Folder() + L"\\LC2Hook.log").c_str(), L"w");
}

void Write(const std::string& line) {
    std::lock_guard<std::mutex> guard(g_lock);
    if (!g_file) return;
    SYSTEMTIME t{};
    GetLocalTime(&t);
    std::fprintf(g_file, "%02u:%02u:%02u.%03u %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, line.c_str());
    std::fflush(g_file);
}

void Writef(const char* format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    Write(text);
}
}  // namespace Log
