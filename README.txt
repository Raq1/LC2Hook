LC2Hook - a mod menu for Lara Croft and the Temple of Osiris (Steam, LC2.exe 1.1.240.4)
==================================================================================

Install: copy package\faultrep.dll and package\LC2Hook.asi into the game's folder (the one with LC2.exe).
Remove:  delete those two files (and LC2Hook.ini / LC2Hook.log if you like).

With faultrep.dll in place, Temple of Osiris and Tomb Raider Underworld can run at the same time (0.1.12): both games
used the same name for their "already running" check (Underworld's TRUMUTEX); Temple of Osiris now uses LC2MUTEX.

Mods (0.1.13): the Tomb Raider Editor (formerly the ROTTR Modding Suite; 2.0.244 and later) writes the mods applied in its Mods tab into their own
archive, bigfile._mod.lc2hook.000.000.tiger + .nfo in the game's folder (as ROTTRFramework's bigfile._mod.rottrframework
in Rise); faultrep.dll gives the game that archive to mount over its own (a ninth package of the game's fixed table).
The game's own files are not changed. Without LC2Hook the game reads none of them; LC2Hook.log says whether it mounted.

In the game:
  F8          the menu (Shift + F8: the menu stays drawn, the game gets the keys and mouse back)
  F1          play the next character (Lara, Isis, Carter, Horus) where you stand: the game's own respawn in place
              (her body taken away with its effect, the new character's born there in its own first costume, with its
              own weapons and tools);
              a character another player plays is skipped; not while a player of another machine is in the game.
              The game's rule for who may play together (alone: Lara) is judged with the menus' characters
  F2          Fly mode: W A S D along the camera's view, Q up, Z down, Shift 3x faster; the game gets no keys or mouse
              while it is on, and nothing hurts or kills her while flying (no damage, no death state); turned off,
              she drops where she is and falls as the game has her (over a pit she still dies)
  F3          pause the game (its own pause, without the pause menu)
  F4          free camera: mouse to look, W A S D to fly, E / Q up and down, Shift faster, Ctrl slower, Z / X roll,
              numpad + / - the field of view; the game gets no keys or mouse while it is on. It flies while paused too.
  F5          3rd person camera: the camera behind your character, placed as Rise of the Tomb Raider's exploration
              camera (its distance, height, side offset and field of view); the mouse or the right stick turns it and
              walking follows it. She aims where it looks, up and down too (with the mouse always; on a pad while the
              right trigger is held); the aim's reticle and her red see-through silhouette are hidden while it is on.
              A shoulder view moves it 50 cm to her right while she shoots; the game's target cursor is hidden while
              it has the mouse, and it still turns in Fly mode. Running on the keyboard she keeps a steady direction
              (the game's random wobble of up to 1.8 degrees on keyboard moves is replaced by its own tiny, steady one
              while it is on). It stops in front
              of walls and ceilings (the game's own camera collision) and moves back out once clear. Cutscenes keep the
              game's own camera. F5 again gives the game its own camera back. Kept between runs. Its place can be set
              in the Menu window's General tab.
  F6          hide the game's UI (all of it, the menus too; F6 again shows it)
  F7          the game's depth of field and camera motion blur off (F7 again: as the game has them); your saved
              graphics options are not changed; kept between runs
  F9          the next costume your character has won (Lara, Isis, Carter or Horus), put on as the game's inventory does
  F11         kill your character (the game's own damage)
  Alt + F4    the game closed at once (its quit question skipped)

The menu (version 1.0.0, laid out as ROTTRFramework's):
  Draw        Draw instances (names, IDs), Draw markup (ledges, poles, ziplines...), Draw skeletons, Draw wireframe
              (the distances are from your character)
  Outfits     your character's costumes (pick one; F9 goes to the next one won)
  Camera      Free camera (F4), 3rd Person Camera (F5), Depth of field and motion blur (F7), Freecam speed, Mouse
              sensitivity (the free camera's and the 3rd person camera's)
  World       Pause game (F3), Hide UI (F6), Hide character rings (the ring on the ground around each player's
              character; kept between runs), Extended draw distance (objects, effects, lights and the level drawn
              farther away before the game stops drawing them: the engine's level-of-detail scale (the objects the game
              keeps from it too), the props' LOD cut-off, the lights' distance fade and the effects' sleep distance; off
              to start with) and its Draw distance (x1 - x16, x4 to start with); kept between runs
  Settings    UI scale, Theme
  Debug       Diagnostics (frame rate, game build, what LC2Hook found, every player's hit points)
  Help        About, the keys
  Menu window General: Birth Instance (an object by name or ID, born where you stand); General: Do not pause on
              focus loss (on to start with: the game keeps running behind other windows, the mouse cursor let go),
              Do not mute the microphone (on to start with: the game's voice chat no longer mutes your sound
              devices' lines as it starts);
              3rd Person Camera: on or off (F5), its place (distance 300, height 120, side 0, forward 0, field of view
              55, tilt 0 to start with; kept between runs), Camera collides with walls (on to start with), Shoulder
              view while shooting (off to start with: 50 cm to her right while the fire key or the pad's right
              trigger is held, back behind her half a second after the last shot), Reset camera place
              Player: Infinite Health (your characters' hit points kept at their maximum; players on this machine),
              Character (F1: Lara, Isis, Carter or Horus, as F1 does),
              Lara's gear: Hide Lower Gear (her holstered pistols and torch: marker_pistolOneAway,
              marker_pistolTwoAway, marker_torch), Hide Upper Gear (the weapons on her back: marker_SMGAway,
              marker_rifleAway), Hide Torch (only the torch on her belt: marker_torch); what hangs there is not
              drawn and its own lights and effects are off (the staff's glow, the torch's flame);
              in her hands they are drawn and lit; all off to start with, kept between runs;
              Death: Kill Lara (F11), LAU Ragdoll (on to start with: the heroes' and the humanoid enemies' death
              ragdolls as Tomb Raider Anniversary's, its physics converted to this game's sizes and weights: each
              body part with its own weight, Anniversary's joint holds, the limbs colliding with each other, at
              rest within a few seconds; from the next ragdoll; the animals keep their own; kept between runs,
              LC2Hook.ini [Ragdoll] LauRagdoll, LauEnemies (0: the heroes only), RestAfter / RestBy the seconds it
              starts and finishes coming to rest)

LC2Hook.log (the game's folder) says what LC2Hook found in the game and what it did; LC2Hook.ini keeps the menu's
choices.

How it loads: LC2.exe imports ReportFault from faultrep.dll, which Windows looks for in the game's folder first. LC2Hook's
faultrep.dll passes ReportFault on to Windows' own and loads LC2Hook.asi from the same folder (as ROTTRFramework does in
Rise of the Tomb Raider).

Source
  bootstrap\        faultrep.dll (the loader)
  src\              LC2Hook.asi: dllmain, game (LC2.exe in memory), features, overlay (Direct3D 11 + Dear ImGui), ui,
                    settings, log, probe (a diagnostic: LC2Hook.ini [Debug] Probe=1), draw (the Draw menu's world
                    drawing), wireframe, outfits (F9), birth, zones (the game's object names), ragdoll
                    (LAU Ragdoll), render (F7, Extended draw distance), character (F1)
  third_party\      Dear ImGui 1.92.2b, MinHook 1.3.4 (no network needed to build)
  docs\notes.md     what LC2.exe was found to do (addresses, structures), and changes\ (each version's diff):
                    kept out of the public repository

Build (Visual Studio 2026, 32-bit):
  cmake -S . -B build -G "Visual Studio 18 2026" -A Win32
  cmake --build build --config Release
The outputs are copied into package\.
