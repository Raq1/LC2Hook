#pragma once
// LC2Hook.ini in the game's folder: the menu's choices, kept between runs.
#include <string>

namespace Settings {
bool GetBool(const wchar_t* section, const wchar_t* key, bool fallback);
void SetBool(const wchar_t* section, const wchar_t* key, bool value);
int GetInt(const wchar_t* section, const wchar_t* key, int fallback);
void SetInt(const wchar_t* section, const wchar_t* key, int value);
float GetFloat(const wchar_t* section, const wchar_t* key, float fallback);
bool Has(const wchar_t* section, const wchar_t* key);
void SetFloat(const wchar_t* section, const wchar_t* key, float value);
}  // namespace Settings
