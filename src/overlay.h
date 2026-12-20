#pragma once
// The in-game menu: Dear ImGui drawn over the game's frame (IDXGISwapChain::Present hooked), its keys and mouse taken from
// the game's window while it is open (ROTTRFramework's overlay, for Direct3D 11).
//   F8        the menu (Shift + F8: visible pass-through: the menu stays drawn, the game gets the keys and mouse)
//   F3 / F4   pause / free camera
//   (0.1.3) F2 Fly mode, F9 the next costume, F11 kill Lara, Alt + F4 the game closed at once
struct ID3D11Device;
struct ID3D11DeviceContext;
namespace Overlay {
bool Install();
bool MenuOpen();
const char* RendererName();
// (0.1.2) The game's pause asked for from the menu: done on the game window's thread (as F3, and as the game pauses).
void RequestPause(bool on);
// The menu takes the keys and mouse (open, not passed through).
bool OwnsInput();
// (0.1.2) The free camera on or off (F4, Camera > Free camera), ROTTRFramework's: on, the game's keys and mouse are held
// back from it (the player's input locked) until it is off again.
bool SetFreeCameraEnabled(bool on);
bool PlayerInputLocked();
// (0.1.3) F2 Fly mode on or off: the game's keys and mouse held back while it is on, as with the free camera
bool SetFlyModeEnabled(bool on);
// (0.1.3) the game's device and immediate context (once the menu has started), for the wireframe
ID3D11Device* Device();
ID3D11DeviceContext* Context();
// (0.1.3) true while the overlay draws its own (its draws are not the game's)
bool DrawingOverlay();
}
