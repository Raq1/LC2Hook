#pragma once
// The menu, as ROTTRFramework draws its own (1:1, the user's wish in 0.1.1): the main menu bar (0.1.3: Draw, Outfits, Camera,
// World, Settings, Debug, Help), the "Menu" window with its tabs, About and Diagnostics. Drawn by the overlay while the
// menu is open.
#include <imgui.h>

namespace UI {
void Draw();
// (0.1.3) the Draw menu's world drawing (instances, markup, skeletons) over the game, also while the menu is closed
bool WorldOverlayActive();
void DrawWorldOverlay();

// Settings > UI scale and Theme (LC2Hook.ini [UI] Scale, ScaleSaved, Theme), ROTTRFramework's: the scale 1.0 - 2.5 (the
// first run's from the game's picture: 1080 lines = 100%), the theme 0 Dark, 1 Light, 2 Classic.
void LoadSettings();
float Scale();
bool ScaleSaved();
void SetScale(float scale, bool usersChoice);
int Theme();
float Px(float value);            // a size at the UI scale (ROTTRFramework's UiPx)
ImVec2 Size(float x, float y);    // (UiSize)
}  // namespace UI
