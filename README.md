# LC2Hook

A mod menu for **Lara Croft and the Temple of Osiris** (PC, Steam). It loads into the game as an `.asi` and adds an in-game menu (**F8**), a camera behind your character, a free camera, Fly mode, character and costume switching, Tomb Raider Anniversary's ragdolls, a longer draw distance and tools for modding and research. It is the Temple of Osiris counterpart of [ROTTRFramework](https://github.com/Raq1/ROTTRFramework) for Rise of the Tomb Raider, and its menu is laid out the same way.

Current version: **1.0.0**

The mod has been tested with the current Steam build of the game (`LC2.exe` 1.1.240.4). Other builds are untested.

## Features

Everything is in the in-game menu (**F8**) unless a hotkey is given.

### Camera
- **3rd person camera** (F5): the camera behind your character, placed as Rise of the Tomb Raider's exploration camera. The mouse or the right stick turns it and walking follows it; your character aims where it looks, up and down too. It stops in front of walls and ceilings (the game's own camera collision), keeps the game's camera in cutscenes, and hides the aim reticle and the red see-through silhouette while it is on. Its distance, height, side offset, forward offset, field of view and tilt can be set (Menu > General)
- **Shoulder view while shooting**: the 3rd person camera moves 50 cm to her right while she shoots
- **Free camera** (F4): fly anywhere, also while the game is paused, with its own speed, mouse sensitivity, roll and field of view
- **Depth of field and motion blur** off or on (F7), without changing your saved graphics options

### Player
- **Infinite Health** for the players on this machine
- **Fly mode** (F2): fly with W A S D along the camera's view; nothing hurts or kills your character while flying
- **Character** (F1): play Lara, Isis, Carter or Horus where you stand (the game's own respawn in place), each in their own costume, weapons and tools
- **Costumes** (F9, or the Outfits menu): put on any costume your character has won
- **Kill your character** (F11)
- **Lara's gear**: hide the weapons on her back, the pistols and torch on her belt, or only the torch; what is hidden also has its lights and effects turned off (the staff's glow, the torch's flame)
- **LAU Ragdoll**: the heroes' and the humanoid enemies' death ragdolls as in Tomb Raider Anniversary, its physics converted to this game's sizes and weights: each body part with its own weight, Anniversary's joints, the limbs colliding with each other, coming to rest within a few seconds. The animals keep their own

### World and display
- **Extended draw distance** with its own **Draw distance** (x1 to x16): the objects and effects the game only creates near the players (torches, braziers, plants, chests) are created and kept farther away, and the level, objects, lights and effects are drawn farther before the game stops drawing them (made for the 3rd person camera, where the game's short distances show)
- **Pause** (F3): the game's own pause, without its pause menu
- **Hide UI** (F6)
- **Hide character rings**: the ring on the ground around each player's character
- **Do not pause on focus loss**: the game keeps running behind other windows
- **Do not mute the microphone**: the game's voice chat no longer mutes your sound devices' microphone lines when it starts
- **Temple of Osiris and Tomb Raider Underworld at the same time**: both games use the same name for their "already running" check; with LC2Hook, Temple of Osiris uses its own

### Modding and research
- **Mods archive**: `bigfile._mod.lc2hook.000.000.tiger` (and its `.nfo`) in the game folder is mounted over the game's own archives. The game's own files are not changed
- **Draw** menu: instances (names, IDs), markup (ledges, poles, ziplines...), skeletons and wireframe
- **Birth Instance**: create any object by name or ID where you stand
- **Diagnostics** window: frame rate, game build, what LC2Hook found in the game, every player's hit points

### Hotkeys

| Key | Action |
|---|---|
| F1 | Next character (Lara, Isis, Carter, Horus) |
| F2 | Fly mode |
| F3 | Pause |
| F4 | Free camera |
| F5 | 3rd person camera |
| F6 | Hide UI |
| F7 | Depth of field and motion blur |
| F8 | Menu (Shift+F8: keep it on screen while you play) |
| F9 | Next costume |
| F11 | Kill your character |
| Alt+F4 | Close the game at once |

In multiplayer, F1 skips the characters other players play, and is not available while a player of another machine is in the game. Infinite Health only covers the players on your machine.

## Install

1. Download the release zip (or build LC2Hook, see below).
2. Copy `LC2Hook.asi` and `faultrep.dll` into the game folder, next to `LC2.exe`.
3. Start the game and press **F8** for the menu.

To remove it, delete those two files (and `LC2Hook.ini` / `LC2Hook.log` if you like).

The log is written to `LC2Hook.log` and the menu's choices are kept in `LC2Hook.ini`, both in the game folder.

`faultrep.dll` is a small loader: the game imports `faultrep.dll`, and this copy passes the game's calls on to Windows' own and loads the `.asi`. Windows Defender sometimes flags such loaders as a false positive.

## Settings

Most options are in the F8 menu, which writes them to `LC2Hook.ini`. Some useful entries:

| Section | Key | Default | What it does |
|---|---|---|---|
| `[Camera]` | `BehindLara` | `0` | The 3rd person camera (F5) |
| `[Camera]` | `BehindDistance` / `BehindHeight` / `BehindSide` / `BehindForward` | `300` / `120` / `0` / `0` | Its place, in cm |
| `[Camera]` | `BehindFov` / `BehindTilt` | `55` / `0` | Its field of view and tilt, in degrees |
| `[Camera]` | `BehindCollision` | `1` | It stops in front of walls and ceilings |
| `[Camera]` | `BehindShoulder` | `0` | The shoulder view while shooting |
| `[Camera]` | `DepthOfField` | `1` | `0`: the game's depth of field and motion blur off (F7) |
| `[Camera]` | `FreecamSpeed` / `MouseSensitivity` | `256` / `0.0025` | The free camera's speed and the mouse sensitivity |
| `[World]` | `ExtendedDrawDistance` | `0` | Extended draw distance |
| `[World]` | `DrawDistance` | `4` | How much farther (1 to 16) |
| `[World]` | `HideCharacterRings` | `0` | No rings around the characters |
| `[Player]` | `InfiniteHealth` | `0` | Infinite Health |
| `[Player]` | `HideUpperGear` / `HideLowerGear` / `HideTorch` | `0` | Lara's weapons on her back / her belt's pistols and torch / only the torch not drawn |
| `[Ragdoll]` | `LauRagdoll` | `1` | LAU Ragdoll |
| `[Ragdoll]` | `LauEnemies` | `1` | LAU Ragdoll for the humanoid enemies too (`0`: the heroes only) |
| `[Ragdoll]` | `RestAfter` / `RestBy` | `2.5` / `8` | The seconds after which ragdolls start and finish coming to rest |
| `[General]` | `DoNotPauseOnFocusLoss` | `1` | The game keeps running behind other windows |
| `[General]` | `KeepMicrophone` | `1` | The voice chat no longer mutes your microphone lines |
| `[UI]` | `Scale` / `Theme` | `1` / `0` | The menu's size and theme |

## Build

You need Visual Studio 2026 with **Desktop development with C++** and the **C++ CMake tools**. The libraries are included in `third_party\`, so the build does not need a network connection. The game is 32-bit, so LC2Hook is too:

```bat
cmake -S . -B build -G "Visual Studio 18 2026" -A Win32
cmake --build build --config Release
```

The outputs (`LC2Hook.asi`, `faultrep.dll`) are copied into `package\`.

## Repository layout

| Folder | Contents |
|---|---|
| `src\` | LC2Hook's source (C++20), one module per feature |
| `bootstrap\` | The `faultrep.dll` loader |
| `third_party\` | Dear ImGui 1.92.2b, MinHook 1.3.4 |

## Game version

LC2Hook targets the current Steam build of `LC2.exe` (1.1.240.4). Before it patches the game, it checks the game's code at that place; if the code is different (another build), that feature stays off and the menu shows it as unavailable instead of patching the wrong place. The log says what it found.

## Credits

- **Raq**: LC2Hook
- **Claude** (Anthropic's AI): contributor, writing and researching much of LC2Hook's code

## Support

If you'd like to support the work, you can donate on Ko-fi: [ko-fi.com/raq](https://ko-fi.com/raq)

## License

LC2Hook's own code is under the [MIT License](LICENSE). The libraries in `third_party\` keep their own licenses (included in each folder). No game files are included: you need your own copy of Lara Croft and the Temple of Osiris.

Lara Croft, Tomb Raider and Lara Croft and the Temple of Osiris are trademarks of their respective owners. This project is not affiliated with or endorsed by them.
