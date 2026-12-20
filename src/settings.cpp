#include "settings.h"

#include "game.h"

#include <windows.h>

#include <cwchar>

namespace Settings {
namespace {
std::wstring File() { return Game::Folder() + L"\\LC2Hook.ini"; }
std::wstring Get(const wchar_t* section, const wchar_t* key) {
    wchar_t text[256]{};
    GetPrivateProfileStringW(section, key, L"", text, 256, File().c_str());
    return text;
}
}  // namespace

bool GetBool(const wchar_t* section, const wchar_t* key, bool fallback) {
    const std::wstring v = Get(section, key);
    return v.empty() ? fallback : v != L"0";
}
void SetBool(const wchar_t* section, const wchar_t* key, bool value) {
    WritePrivateProfileStringW(section, key, value ? L"1" : L"0", File().c_str());
}
int GetInt(const wchar_t* section, const wchar_t* key, int fallback) {
    const std::wstring v = Get(section, key);
    return v.empty() ? fallback : static_cast<int>(std::wcstol(v.c_str(), nullptr, 10));
}
void SetInt(const wchar_t* section, const wchar_t* key, int value) {
    WritePrivateProfileStringW(section, key, std::to_wstring(value).c_str(), File().c_str());
}
bool Has(const wchar_t* section, const wchar_t* key) { return !Get(section, key).empty(); }
float GetFloat(const wchar_t* section, const wchar_t* key, float fallback) {
    const std::wstring v = Get(section, key);
    return v.empty() ? fallback : static_cast<float>(std::wcstod(v.c_str(), nullptr));
}
void SetFloat(const wchar_t* section, const wchar_t* key, float value) {
    wchar_t text[64];
    std::swprintf(text, 64, L"%g", value);
    WritePrivateProfileStringW(section, key, text, File().c_str());
}
}  // namespace Settings
