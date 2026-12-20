#include "ui.h"

#include "behind_camera.h"
#include "birth.h"
#include "character.h"
#include "draw.h"
#include "features.h"
#include "game.h"
#include "gear.h"
#include "outfits.h"
#include "overlay.h"
#include "ragdoll.h"
#include "render.h"
#include "rings.h"
#include "settings.h"
#include "ui_tooltip.h"
#include "version.h"
#include "wireframe.h"
#include "zones.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// (0.1.1) The menu as ROTTRFramework draws its own, 1:1: its main menu bar (here the menus LC2Hook has: Camera, World,
// Settings, Debug, Help, in its order), its "Menu" window (18, 48; 610 x 610 at the UI scale) with tabs, sections as a
// line of text over a separator, About and Diagnostics windows, hover help after 1 s (UiSetTooltip), ImGui's own font and
// themes at the UI scale.
namespace UI {
namespace {
float g_uiScale = 1.0f;
bool g_uiScaleSaved = false;
int g_uiTheme = 0;
bool g_showDiagnostics = false;
bool g_showAbout = false;
// (0.1.3) Menu > General > Birth Instance (ROTTRFramework's)
char g_birthObjectName[128]{};
char g_lastBirthSearch[128]{};
std::vector<Zones::Zone> g_birthSuggestions;
bool g_showBirthSuggestions = false;
// (0.1.3) the Draw menu (this session's, as ROTTRFramework's)
int g_drawInstanceLabelLimit = 150;
bool g_drawInstanceDetails = true;
bool g_drawMarkupLabels = true;
bool g_drawMarkupLegend = true;
char g_outfitSearch[64]{};

float UiPx(float value) { return value > 0.0f ? value * Scale() : value; }
ImVec2 UiSize(float x, float y) { return ImVec2(UiPx(x), UiPx(y)); }

bool ContainsNoCase(const char* text, const char* needle) {
    if (!needle || !needle[0]) return true;
    if (!text) return false;
    for (const char* start = text; *start; ++start) {
        const char* a = start;
        const char* b = needle;
        while (*a && *b && std::tolower(static_cast<unsigned char>(*a)) == std::tolower(static_cast<unsigned char>(*b))) {
            ++a;
            ++b;
        }
        if (!*b) return true;
    }
    return false;
}

void DrawPlayerTab() {
    ImGui::TextUnformatted("Misc");
    ImGui::Separator();

    bool infiniteHealth = Features::InfiniteHealth();
    if (!Features::InfiniteHealthAvailable()) ImGui::BeginDisabled();
    if (ImGui::Checkbox("Infinite Health", &infiniteHealth)) Features::SetInfiniteHealth(infiniteHealth);
    if (!Features::InfiniteHealthAvailable()) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("Health is restored as soon as it drops, for every player on this machine (not other players online).");

    // (0.1.41) the character played (F1: the next one)
    ImGui::Spacing();
    ImGui::TextUnformatted("Character");
    ImGui::Separator();
    {
        const bool available = Character::Available();
        const int current = Character::Current();
        if (!available) ImGui::BeginDisabled();
        ImGui::SetNextItemWidth(UiPx(170.0f));
        if (ImGui::BeginCombo("Character (F1)", current >= 0 ? Character::Name(current) : "-")) {
            for (int c = 0; c < Character::Count(); ++c)
                if (ImGui::Selectable(Character::Name(c), c == current) && c != current) Character::Request(c);
            ImGui::EndCombo();
        }
        if (!available) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            UiSetTooltip("Play as Lara, Isis, Carter or Horus (F1: the next one). She becomes the new character where she\n"
                         "stands, as the game respawns a player in place: her body is taken away with the game's own effect\n"
                         "and the new character's is born there in its own costume (its first one; F9 for the others),\n"
                         "with its own weapons and tools (Isis and Horus have no\n"
                         "grapple). One another player plays is skipped; not in a game with players on other\n"
                         "machines. The game's rule for who may play together (alone: Lara) is judged with the\n"
                         "characters chosen in its menus.%s",
                         available ? "" : ("\nUnavailable: " + Character::Status()).c_str());
    }

    // (0.1.29) ROTTRFramework's Lara's gear: Hide Lower Gear, Hide Upper Gear
    ImGui::Spacing();
    ImGui::TextUnformatted("Lara's gear");
    ImGui::Separator();
    const bool gear = Gear::Available();
    if (!gear) ImGui::BeginDisabled();
    bool lowerGear = Gear::LowerHidden();
    if (ImGui::Checkbox("Hide Lower Gear", &lowerGear)) Gear::SetLowerHidden(lowerGear);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("Her holstered pistols and the torch on her belt (what hangs on marker_pistolOneAway,\n"
                     "marker_pistolTwoAway and marker_torch) are not drawn on her, nor lit, nor their effects (in her hands they are).%s",
                     gear ? "" : ("\nUnavailable: " + Gear::Status()).c_str());
    ImGui::SameLine();
    bool upperGear = Gear::UpperHidden();
    if (ImGui::Checkbox("Hide Upper Gear", &upperGear)) Gear::SetUpperHidden(upperGear);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("The weapons on her back (what hangs on marker_SMGAway and marker_rifleAway) are not drawn,\n"
                     "and their own lights and effects (the staff's glow) are off (in her hands they are drawn and lit).%s",
                     gear ? "" : ("\nUnavailable: " + Gear::Status()).c_str());
    // (0.1.41) the holstered torch alone
    ImGui::SameLine();
    bool torch = Gear::TorchHidden();
    if (ImGui::Checkbox("Hide Torch", &torch)) Gear::SetTorchHidden(torch);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("Only the torch on her belt (what hangs on marker_torch) is not drawn, nor its flame and light;\n"
                     "her pistols stay. In her hands it is drawn and lit as usual. Kept between runs.%s",
                     gear ? "" : ("\nUnavailable: " + Gear::Status()).c_str());
    if (!gear) ImGui::EndDisabled();

    // (0.1.3) ROTTRFramework's Death part: Kill Lara (F11)
    ImGui::Spacing();
    ImGui::TextUnformatted("Death");
    ImGui::Separator();
    const bool killOff = !Features::PlayerKillAvailable();
    if (killOff) ImGui::BeginDisabled();
    if (ImGui::Button("Kill Lara")) Features::RequestKillPlayer();
    if (killOff) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("The character of this machine's player dies at once, from the game's own damage (F11 too). Not while\n"
                     "the game is paused.%s", killOff ? ("\nUnavailable: " + Features::PlayerKillStatus()).c_str() : "");

    // (0.1.38) ROTTRFramework's LAU Ragdoll
    const bool ragdoll = Ragdoll::Available();
    if (!ragdoll) ImGui::BeginDisabled();
    bool lau = Ragdoll::LauRagdoll();
    if (ImGui::Checkbox("LAU Ragdoll", &lau)) Ragdoll::SetLauRagdoll(lau);
    if (!ragdoll) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("Death ragdolls as in Legend, Anniversary and Underworld: Tomb Raider Anniversary's ragdoll\n"
                     "physics. Both games run the same physics engine and Lara's ragdoll is built the same way;\n"
                     "this gives her (and the other three heroes) Anniversary's settings, converted to this game's\n"
                     "sizes and weights, and the humanoid enemies (skeletons, mummies, crocodile warriors) the same,\n"
                     "each body part as Lara's for its own weight:\n"
                     "- each body part with its own weight (the game's data leaves every part at one 666 kg\n"
                     "  placeholder, hands and feet as heavy as her hips);\n"
                     "- joints held as much as in Anniversary, and rigid;\n"
                     "- body parts collide with each other (the game lets them all pass through each other);\n"
                     "- a body keeps moving until it is nearly still, as in Anniversary, then comes to rest\n"
                     "  within a few seconds (the game's never does);\n"
                     "- Anniversary's ground friction, damping, no bounce and 10 solver passes.\n"
                     "The animals (scarabs, jackals, swimming crocodiles) keep their own. From the next ragdoll\n"
                     "([Ragdoll] LauEnemies=0 in LC2Hook.ini: the heroes only).%s",
                     ragdoll ? "" : ("\nUnavailable: " + Ragdoll::Status()).c_str());
}

// (0.1.3) ROTTRFramework's Birth Instance: the object's name (suggestions from the game's object list) or zone ID
void RebuildBirthSuggestions() {
    std::snprintf(g_lastBirthSearch, sizeof(g_lastBirthSearch), "%s", g_birthObjectName);
    g_birthSuggestions.clear();
    if (!g_birthObjectName[0]) {
        g_showBirthSuggestions = false;
        return;
    }
    constexpr std::size_t kMaxSuggestions = 10000;
    for (const Zones::Zone& zone : Zones::All()) {
        char id[16];
        std::snprintf(id, sizeof(id), "%u", zone.id);
        if (ContainsNoCase(zone.name.c_str(), g_birthObjectName) || std::strcmp(id, g_birthObjectName) == 0) {
            g_birthSuggestions.push_back(zone);
            if (g_birthSuggestions.size() >= kMaxSuggestions) break;
        }
    }
    g_showBirthSuggestions = !g_birthSuggestions.empty();
}

void DrawBehindCameraSection();   // (0.1.16, below)

void DrawGeneralTab() {
    const float kBirthFieldWidth = UiPx(345.0f);
    const float kBirthButtonWidth = UiPx(94.0f);

    ImGui::TextUnformatted("Birth Instance");
    ImGui::Separator();

    ImGui::SetNextItemWidth(kBirthFieldWidth);
    const bool birthInputChanged = ImGui::InputTextWithHint("##birth_instance_name", "Object name or zone ID...", g_birthObjectName,
                                                            sizeof(g_birthObjectName));
    if (birthInputChanged || std::strcmp(g_birthObjectName, g_lastBirthSearch) != 0) RebuildBirthSuggestions();

    if (g_showBirthSuggestions && !g_birthSuggestions.empty()) {
        ImGui::TextDisabled("%d matching ObjectZones", static_cast<int>(g_birthSuggestions.size()));
        const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
        const float listHeight = std::min(8.0f, static_cast<float>(g_birthSuggestions.size())) * rowHeight + UiPx(8.0f);
        ImGui::BeginChild("birth_autocomplete", ImVec2(kBirthFieldWidth, listHeight), true);
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(g_birthSuggestions.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const auto& suggestion = g_birthSuggestions[static_cast<std::size_t>(row)];
                char label[180]{};
                std::snprintf(label, sizeof(label), "%5u  %s##birth_zone_%u", suggestion.id, suggestion.name.c_str(), suggestion.id);
                if (ImGui::Selectable(label, false)) {
                    std::snprintf(g_birthObjectName, sizeof(g_birthObjectName), "%s", suggestion.name.c_str());
                    std::snprintf(g_lastBirthSearch, sizeof(g_lastBirthSearch), "%s", g_birthObjectName);
                    g_showBirthSuggestions = false;
                }
            }
        }
        ImGui::EndChild();
    }

    const bool busy = Birth::Busy();
    const bool canBirth = Birth::Available() && !busy && g_birthObjectName[0] != '\0';
    if (!canBirth) ImGui::BeginDisabled();
    if (ImGui::Button("Birth", ImVec2(kBirthButtonWidth, 0.0f))) Birth::Request(g_birthObjectName);
    if (!canBirth) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("Births the object where this machine's player stands, facing her way (its object loaded first if the\n"
                     "level has not got it). Levels and units in the list are refused.");

    const char* birthStatus = Birth::Status();   // (empty while ready, 3 s after a success)
    if (std::strncmp(birthStatus, "Birth cancelled:", 16) == 0 || std::strncmp(birthStatus, "Unavailable", 11) == 0)
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.25f, 1.0f), "%s", birthStatus);
    else if (birthStatus[0])
        ImGui::TextDisabled("%s", birthStatus);

    // (0.1.24) General (ROTTRFramework's General tab keeps Do not pause on focus loss after Birth Instance)
    ImGui::Spacing();
    ImGui::TextUnformatted("General");
    ImGui::Separator();
    bool noFocusPause = Features::DoNotPauseOnFocusLoss();
    if (ImGui::Checkbox("Do not pause on focus loss", &noFocusPause)) Features::SetDoNotPauseOnFocusLoss(noFocusPause);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("The game keeps running when another window is in front (Alt + Tab): it is never told it lost its window.\n"
                     "Its hold on the mouse cursor is let go meanwhile.");
    // (0.1.27)
    bool keepMicrophone = Features::KeepMicrophone();
    if (ImGui::Checkbox("Do not mute the microphone", &keepMicrophone)) Features::SetKeepMicrophone(keepMicrophone);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("The game's voice chat mutes every sound mixer line as it starts, your microphone too, and unmutes them only\n"
                     "when it closes normally. With this on, it never touches them.");

    ImGui::Spacing();
    DrawBehindCameraSection();   // (0.1.16)
}

// (0.1.15) the behind-Lara camera's place: at a level view (the camera at her height), as Rise's mid point set; looking
// down or up it moves as Rise's does by the same amounts. Live while dragged, saved when let go. (0.1.16) In the General
// tab (ROTTRFramework keeps its camera offsets there, after Birth Instance), its defaults the user's.
void DrawBehindCameraSection() {
    ImGui::TextUnformatted("3rd Person Camera");   // (0.1.24: was "Behind-Lara camera")
    ImGui::Separator();
    if (!BehindCamera::Available()) ImGui::BeginDisabled();
    // (0.1.24) on or off here too (F5, Camera menu)
    bool cameraOn = BehindCamera::Enabled();
    if (ImGui::Checkbox("3rd Person Camera (F5)", &cameraOn)) BehindCamera::SetEnabled(cameraOn);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("%s", BehindCamera::Available()
                               ? "The camera behind Lara, as Rise of the Tomb Raider's. The mouse or the right stick turns it, walking "
                                 "follows it, and she aims where it looks. F5 too. Kept between runs."
                               : BehindCamera::Status().c_str());
    BehindCamera::Placement p = BehindCamera::GetPlacement();
    const BehindCamera::Placement defaults = BehindCamera::DefaultPlacement(), rise = BehindCamera::RisePlacement();
    bool changed = false, release = false;
    auto slider = [&](const char* label, float* value, float lo, float hi, const char* format, const char* help, float defaultValue,
                      float riseValue) {
        ImGui::SetNextItemWidth(UiPx(260.0f));
        changed |= ImGui::SliderFloat(label, value, lo, hi, format);
        release |= ImGui::IsItemDeactivatedAfterEdit();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            UiSetTooltip("%s Default: %.0f (Rise's: %.0f).", help, defaultValue, riseValue);
    };
    slider("Camera distance", &p.distance, 40.0f, 600.0f, "%.0f cm",
           "How far the 3rd person camera (F5) is from the point it turns round (looking down it comes closer, as Rise's).",
           defaults.distance, rise.distance);
    slider("Camera height", &p.height, 0.0f, 300.0f, "%.0f cm", "How high above Lara's feet the point it turns round is.",
           defaults.height, rise.height);
    slider("Camera side", &p.side, -150.0f, 150.0f, "%.0f cm",
           "How far to Lara's right (more than 0) or left (less than 0) the point it turns round is: she sits on the other "
           "side of the screen.",
           defaults.side, rise.side);
    slider("Camera forward", &p.forward, -150.0f, 150.0f, "%.0f cm",
           "How far ahead of Lara (more than 0) or behind her (less than 0) the point it turns round is.", defaults.forward,
           rise.forward);
    slider("Camera field of view", &p.fov, 20.0f, 100.0f, "%.0f deg", "The 3rd person camera's vertical field of view.",
           defaults.fov, rise.fov);
    slider("Camera tilt", &p.tilt, -30.0f, 30.0f, "%.0f deg",
           "Turns the view down (less than 0) or up (more than 0) without moving the camera.", defaults.tilt, rise.tilt);
    if (changed || release) BehindCamera::SetPlacement(p, release);
    // (0.1.23) walls
    if (!BehindCamera::CollisionAvailable()) ImGui::BeginDisabled();
    bool collide = BehindCamera::CollisionEnabled();
    if (ImGui::Checkbox("Camera collides with walls", &collide)) BehindCamera::SetCollisionEnabled(collide);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("%s", BehindCamera::CollisionAvailable()
                         ? "The 3rd person camera comes in front of walls, ceilings and other level collision between it and Lara "
                           "(the game's own camera probe, as Rise's camera does), and moves back out once it is clear."
                         : "The game's camera probe was not found in this LC2.exe.");
    if (!BehindCamera::CollisionAvailable()) ImGui::EndDisabled();
    // (0.1.24) the shoulder view; (0.1.28) only while she shoots
    bool shoulder = BehindCamera::ShoulderView();
    if (ImGui::Checkbox("Shoulder view while shooting", &shoulder)) BehindCamera::SetShoulderView(shoulder);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("%s", BehindCamera::ShootingKnown()
                         ? "While Lara shoots (the fire key or the pad's right trigger held), the camera moves smoothly 50 cm to "
                           "her right, so she stands left of the middle and what she shoots at is in view. Half a second after "
                           "the last shot it moves back behind her. Kept between runs."
                         : "The game's fire key was not found in this LC2.exe and the pad's trigger is not read: the camera "
                           "stays behind her.");
    if (ImGui::Button("Reset camera place")) BehindCamera::SetPlacement(defaults, true);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("The 3rd person camera's distance, height, side, forward, field of view and tilt back to the defaults.");
    if (!BehindCamera::Available()) ImGui::EndDisabled();
}

void DrawPersistentMenuWindow() {
    ImGui::SetNextWindowPos(UiSize(18.0f, 48.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(UiSize(610.0f, 610.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Menu", nullptr)) {
        if (ImGui::BeginTabBar("menu_tabs")) {
            // (0.1.24) General first, then Player (the user; ROTTRFramework's order)
            if (ImGui::BeginTabItem("General")) {   // (0.1.3: Birth Instance)
                DrawGeneralTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Player")) {
                DrawPlayerTab();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

// the hotkeys, one a line (About and the Help menu)
void DrawHotkeyLines(bool faint) {
    static const char* const kKeys[] = {"F1: next character", "F2: fly", "F3: pause", "F4: freecam", "F5: 3rd person camera", "F6: UI",
                                        "F7: depth of field and motion blur", "F8: menu", "Shift+F8: visible pass-through",
                                        "F9: next outfit", "F11: kill Lara"};
    for (const char* key : kKeys) {
        if (faint) ImGui::TextDisabled("%s", key);
        else ImGui::TextUnformatted(key);
    }
}

void DrawAboutWindow() {
    if (!g_showAbout) return;
    ImGui::SetNextWindowSize(UiSize(360.0f, 360.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("About LC2Hook", &g_showAbout)) {
        ImGui::Text("LC2Hook v" LC2HOOK_VERSION);
        ImGui::TextDisabled("Lara Croft and the Temple of Osiris");
        ImGui::Separator();
        DrawHotkeyLines(false);
        ImGui::Spacing();
        ImGui::Text("Renderer: %s", Overlay::RendererName());
    }
    ImGui::End();
}

void DrawDiagnosticsWindow() {
    if (!g_showDiagnostics) return;
    ImGui::SetNextWindowSize(UiSize(620.0f, 620.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Diagnostics", &g_showDiagnostics)) {
        ImGuiIO& io = ImGui::GetIO();
        const float fps = io.Framerate;
        ImGui::Text("FPS: %.1f", fps);
        ImGui::Text("Frame time: %.3f ms", fps > 0.0f ? 1000.0f / fps : 0.0f);
        ImGui::Separator();
        ImGui::Text("Game build: %s (%s)", Game::SteamBuild() ? "Steam 1.1.240.4" : "unknown", Game::SteamBuild() ? "Supported" : "Unsupported");
        ImGui::Text("LC2 base: 0x%p", reinterpret_cast<void*>(Game::Base()));
        ImGui::Text("Renderer: %s", Overlay::RendererName());
        ImGui::Text("Infinite Health access: %s", Features::InfiniteHealthAvailable() ? "Available" : "Unavailable");
        if (!Features::InfiniteHealthAvailable()) ImGui::TextDisabled("%s", Features::InfiniteHealthStatus().c_str());
        for (const auto& p : Features::Players())
            ImGui::Text("Player %d: %d / %d hit points (%s)", p.slot + 1, p.hitPoints, p.maxHitPoints, p.local ? "local" : "online");
        ImGui::Text("Pause access: %s", Features::PauseAvailable() ? "Available" : "Unavailable");
        ImGui::Text("Free-camera path: %s", Features::FreeCameraAvailable() ? "Available" : "Unavailable");
        // (0.1.3)
        ImGui::Text("Game thread: %s", Features::GameThreadAvailable() ? "Available" : "Unavailable");
        ImGui::Text("HUD layer access: %s", Features::HudAvailable() ? "Available" : "Unavailable");
        ImGui::Text("F2 fly mode: %s", !Features::FlyModeAvailable() ? "Unavailable" : Features::FlyModeEnabled() ? "Active" : "Ready");
        if (!Features::FlyModeAvailable()) ImGui::TextDisabled("%s", Features::FlyModeStatus().c_str());
        ImGui::Text("F11 kill path: %s", Features::PlayerKillAvailable() ? "Available" : "Unavailable");
        if (!Features::PlayerKillAvailable()) ImGui::TextDisabled("%s", Features::PlayerKillStatus().c_str());
        ImGui::Text("F9 outfits: %s", Outfits::Available() ? "Available" : "Unavailable");
        if (!Outfits::Status().empty()) ImGui::TextDisabled("%s", Outfits::Status().c_str());
        ImGui::Text("Birth: %s", Birth::Available() ? "Available" : "Unavailable");
        ImGui::Text("Draw tools: %s (markup %s, skeletons %s)", Draw::Available() ? "Available" : "Unavailable",
                    Draw::MarkupAvailable() ? "yes" : "no", Draw::SkeletonsAvailable() ? "yes" : "no");
        ImGui::Text("Draw wireframe: %s", Wireframe::Status());
        ImGui::Text("Character rings: %s", Rings::Available() ? Rings::Status().c_str() : "Unavailable");   // (0.1.9)
        ImGui::Text("Lara's gear: %s", Gear::Available() ? Gear::Status().c_str() : "Unavailable");   // (0.1.29)
        ImGui::Text("LAU Ragdoll: %s", Ragdoll::Available() ? Ragdoll::Status().c_str() : "Unavailable");   // (0.1.38)
        if (!Ragdoll::Available()) ImGui::TextDisabled("%s", Ragdoll::Status().c_str());
        if (!Gear::Available()) ImGui::TextDisabled("%s", Gear::Status().c_str());
        ImGui::Text("3rd Person Camera: %s", BehindCamera::Available() ? "Available" : BehindCamera::Status().c_str());   // (0.1.14)
        ImGui::Text("Depth of field / draw distance: %s", Render::Status().c_str());   // (0.1.41)
        ImGui::Text("F1 characters: %s", Character::Available() ? "Available" : "Unavailable");   // (0.1.41)
        if (!Character::Status().empty()) ImGui::TextDisabled("%s", Character::Status().c_str());
        if (!Rings::Available()) ImGui::TextDisabled("%s", Rings::Status().c_str());
    }
    ImGui::End();
}

// ---- (0.1.3) the Draw menu's world drawing: ROTTRFramework's (ui.cpp: DrawCameraBasis, ProjectDrawPoint / Line,
// MarkupTypeColor, DrawMarkupLegend, DrawSkeletons, DrawWorldOverlay), from the camera the game draws with
std::vector<Draw::InstanceLabel> g_drawInstanceCache;
std::vector<Draw::MarkupLine> g_drawMarkupCache;
std::vector<Draw::Character> g_skeletonCharacters;
std::vector<Draw::Bone> g_skeletonBones;
std::uint64_t g_drawCacheVersion = ~std::uint64_t{0};
std::array<int, 26> g_drawMarkupTypeCounts{};   // boxes a type in the cache

ImU32 MarkupTypeColor(int type) {
    switch (type) {
        case 1: return IM_COL32(255, 215, 60, 240);    // LedgeGrab
        case 2: return IM_COL32(150, 240, 120, 235);   // JumpLanding
        case 3: return IM_COL32(170, 170, 170, 220);   // EnemyDropdown
        case 4: case 5: case 6: return IM_COL32(255, 140, 40, 240);   // poles
        case 7: case 11: return IM_COL32(240, 90, 240, 240);          // Zipline, Rope
        case 8: return IM_COL32(255, 120, 170, 240);   // RailSlide
        case 9: return IM_COL32(80, 160, 255, 240);    // Ladder
        case 10: return IM_COL32(60, 120, 255, 200);   // Water
        case 12: case 13: return IM_COL32(180, 150, 230, 210);        // cover
        case 14: return IM_COL32(255, 70, 70, 240);    // Perch
        case 15: return IM_COL32(190, 255, 60, 240);   // BalanceBeam
        case 16: return IM_COL32(60, 220, 200, 240);   // Pillar
        case 17: return IM_COL32(255, 255, 255, 230);  // VehicleJumpTarget
        case 18: return IM_COL32(190, 140, 90, 230);   // ConstrainedGround
        case 19: return IM_COL32(200, 40, 40, 230);    // EdgeStop
        case 23: case 24: return IM_COL32(90, 210, 90, 240);          // trees
        default: return IM_COL32(70, 210, 255, 235);
    }
}

void DrawShadowedText(ImDrawList* draw, ImVec2 at, ImU32 color, const char* text) {
    draw->AddText(ImVec2(at.x + 1.0f, at.y + 1.0f), IM_COL32(0, 0, 0, (color >> IM_COL32_A_SHIFT) & 0xFF), text);
    draw->AddText(at, color, text);
}

// The markup types present, with their colors (a small window at the screen's lower left).
void DrawMarkupLegend() {
    int types = 0;
    for (const int count : g_drawMarkupTypeCounts) types += count > 0 ? 1 : 0;
    if (!types) return;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(UiPx(12.0f), display.y - UiPx(12.0f)), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.55f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##markup_legend", nullptr, flags)) {
        ImGui::TextUnformatted("Markup");
        for (int type = 0; type < static_cast<int>(g_drawMarkupTypeCounts.size()); ++type) {
            if (!g_drawMarkupTypeCounts[type]) continue;
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(MarkupTypeColor(type)), "%s  %d", Draw::MarkupTypeName(type),
                               g_drawMarkupTypeCounts[type]);
        }
    }
    ImGui::End();
}

struct DrawCameraBasis {
    float pos[3]{};
    float right[3]{};
    float forward[3]{};
    float up[3]{};
    float tanHalfFov{};
    float aspect{};
    float width{};
    float height{};
};

bool BuildDrawCameraBasis(const Features::DrawCamera& camera, DrawCameraBasis& out) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (display.x <= 1.0f || display.y <= 1.0f) return false;
    float qx = camera.quaternion[0], qy = camera.quaternion[1];
    float qz = camera.quaternion[2], qw = camera.quaternion[3];
    const float lenSq = qx * qx + qy * qy + qz * qz + qw * qw;
    if (!(lenSq > 1.0e-10f) || !std::isfinite(lenSq)) return false;
    const float invLen = 1.0f / std::sqrt(lenSq);
    qx *= invLen; qy *= invLen; qz *= invLen; qw *= invLen;
    out.pos[0] = camera.position[0]; out.pos[1] = camera.position[1]; out.pos[2] = camera.position[2];
    out.right[0] = 1.0f - 2.0f * (qy * qy + qz * qz);
    out.right[1] = 2.0f * (qx * qy + qz * qw);
    out.right[2] = 2.0f * (qx * qz - qy * qw);
    out.forward[0] = 2.0f * (qx * qy - qz * qw);
    out.forward[1] = 1.0f - 2.0f * (qx * qx + qz * qz);
    out.forward[2] = 2.0f * (qy * qz + qx * qw);
    out.up[0] = 2.0f * (qx * qz + qy * qw);
    out.up[1] = 2.0f * (qy * qz - qx * qw);
    out.up[2] = 1.0f - 2.0f * (qx * qx + qy * qy);
    float fov = camera.fov;
    if (fov > 3.2f) fov *= 0.01745329251994329577f;
    fov = std::clamp(fov, 0.01f, 3.05f);
    out.tanHalfFov = std::tan(fov * 0.5f);
    out.aspect = display.x / display.y;
    out.width = display.x;
    out.height = display.y;
    return std::isfinite(out.tanHalfFov) && out.tanHalfFov > 0.0001f;
}

float DrawDepth(const DrawCameraBasis& camera, const float point[3]) {
    const float dx = point[0] - camera.pos[0];
    const float dy = point[1] - camera.pos[1];
    const float dz = point[2] - camera.pos[2];
    return dx * camera.forward[0] + dy * camera.forward[1] + dz * camera.forward[2];
}

bool ProjectDrawPoint(const DrawCameraBasis& camera, const float point[3], ImVec2& screen, bool requireOnScreen = true) {
    const float dx = point[0] - camera.pos[0];
    const float dy = point[1] - camera.pos[1];
    const float dz = point[2] - camera.pos[2];
    const float depth = dx * camera.forward[0] + dy * camera.forward[1] + dz * camera.forward[2];
    if (depth <= 0.05f) return false;
    const float x = dx * camera.right[0] + dy * camera.right[1] + dz * camera.right[2];
    const float z = dx * camera.up[0] + dy * camera.up[1] + dz * camera.up[2];
    const float ndcX = x / (depth * camera.tanHalfFov * camera.aspect);
    const float ndcY = z / (depth * camera.tanHalfFov);
    if (!std::isfinite(ndcX) || !std::isfinite(ndcY)) return false;
    screen.x = camera.width * (0.5f + 0.5f * ndcX);
    screen.y = camera.height * (0.5f - 0.5f * ndcY);
    if (requireOnScreen && (screen.x < -64.0f || screen.x > camera.width + 64.0f || screen.y < -32.0f || screen.y > camera.height + 32.0f))
        return false;
    return true;
}

bool ProjectDrawLine(const DrawCameraBasis& camera, const float aIn[3], const float bIn[3], ImVec2& aOut, ImVec2& bOut) {
    float a[3]{aIn[0], aIn[1], aIn[2]};
    float b[3]{bIn[0], bIn[1], bIn[2]};
    const float da = DrawDepth(camera, a);
    const float db = DrawDepth(camera, b);
    constexpr float nearDepth = 0.05f;
    if (da <= nearDepth && db <= nearDepth) return false;
    if (da <= nearDepth || db <= nearDepth) {
        const float denom = db - da;
        if (std::fabs(denom) < 1.0e-7f) return false;
        const float t = (nearDepth - da) / denom;
        float clipped[3]{};
        for (int i = 0; i < 3; ++i) clipped[i] = a[i] + (b[i] - a[i]) * t;
        if (da <= nearDepth) { for (int i = 0; i < 3; ++i) a[i] = clipped[i]; }
        else { for (int i = 0; i < 3; ++i) b[i] = clipped[i]; }
    }
    if (!ProjectDrawPoint(camera, a, aOut, false) || !ProjectDrawPoint(camera, b, bOut, false)) return false;
    if ((aOut.x < 0.0f && bOut.x < 0.0f) || (aOut.x > camera.width && bOut.x > camera.width) ||
        (aOut.y < 0.0f && bOut.y < 0.0f) || (aOut.y > camera.height && bOut.y > camera.height))
        return false;
    return true;
}

void RefreshDrawOverlayCaches() {
    const std::uint64_t version = Draw::Version();
    if (version == g_drawCacheVersion) return;
    g_drawCacheVersion = version;
    if (Draw::Instances()) Draw::CopyInstances(g_drawInstanceCache);
    else g_drawInstanceCache.clear();
    if (Draw::Markup()) {
        Draw::CopyMarkup(g_drawMarkupCache);
        g_drawMarkupTypeCounts.fill(0);
        std::uint32_t lastBox = ~0u;
        for (const auto& line : g_drawMarkupCache) {
            if (line.box == lastBox) continue;
            lastBox = line.box;
            if (line.type < g_drawMarkupTypeCounts.size()) ++g_drawMarkupTypeCounts[line.type];
        }
    } else {
        g_drawMarkupCache.clear();
    }
    if (Draw::GetSkeletonOptions().enabled) Draw::CopySkeletons(g_skeletonCharacters, g_skeletonBones);
    else {
        g_skeletonCharacters.clear();
        g_skeletonBones.clear();
    }
}

ImU32 SkeletonHueColor(float hue, float alpha) {
    float r = 0.0f, g = 0.0f, b = 0.0f;
    ImGui::ColorConvertHSVtoRGB(hue - std::floor(hue), 0.75f, 1.0f, r, g, b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, alpha));
}

void DrawSkeletons(ImDrawList* draw, const DrawCameraBasis& basis) {
    auto& characters = g_skeletonCharacters;
    auto& bones = g_skeletonBones;
    if (characters.empty()) return;
    const Draw::SkeletonOptions o = Draw::GetSkeletonOptions();
    const float maxDistance = o.distance > 0.0f ? o.distance * 100.0f : 6000.0f;
    // farthest first: the nearest on top
    static std::vector<int> order;
    order.resize(characters.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int>(i);
    std::sort(order.begin(), order.end(), [&](int a, int b) { return characters[a].distance > characters[b].distance; });
    for (const int ci : order) {
        const Draw::Character& c = characters[static_cast<std::size_t>(ci)];
        if (c.first < 0 || c.count <= 0 || static_cast<std::size_t>(c.first + c.count) > bones.size()) continue;
        const float fade = o.fade ? std::clamp(1.0f - 0.7f * c.distance / maxDistance, 0.3f, 1.0f) : 1.0f;
        const float alpha = o.color[3] * fade;
        const ImU32 single = ImGui::ColorConvertFloat4ToU32(ImVec4(o.color[0], o.color[1], o.color[2], alpha));
        const ImU32 own = SkeletonHueColor(0.33f + 0.618034f * static_cast<float>(ci), alpha);
        const Draw::Bone* b = bones.data() + c.first;
        auto colorOf = [&](const Draw::Bone& bone) {
            return o.colorMode == 1 ? own : o.colorMode == 2 ? SkeletonHueColor(0.6f - 0.045f * bone.depth, alpha) : single;
        };
        for (int i = 0; i < c.count; ++i) {
            const Draw::Bone& bone = b[i];
            if (bone.parent < 0) continue;
            ImVec2 p0{}, p1{};
            if (ProjectDrawLine(basis, b[bone.parent].pos, bone.pos, p0, p1)) draw->AddLine(p0, p1, colorOf(bone), o.thickness);
        }
        if (o.axes) {
            const float length = o.axisLength;
            const ImU32 axisColors[3]{IM_COL32(255, 70, 70, static_cast<int>(230 * fade)), IM_COL32(70, 255, 70, static_cast<int>(230 * fade)),
                                      IM_COL32(80, 140, 255, static_cast<int>(230 * fade))};
            for (int i = 0; i < c.count; ++i) {
                if (b[i].parent == -2) continue;
                for (int k = 0; k < 3; ++k) {
                    const float end[3]{b[i].pos[0] + b[i].axis[k][0] * length, b[i].pos[1] + b[i].axis[k][1] * length,
                                       b[i].pos[2] + b[i].axis[k][2] * length};
                    ImVec2 p0{}, p1{};
                    if (ProjectDrawLine(basis, b[i].pos, end, p0, p1)) draw->AddLine(p0, p1, axisColors[k], 1.0f);
                }
            }
        }
        const bool labels = o.labels > 0 && c.distance <= o.labelDistance * 100.0f;
        if (o.joints || labels) {
            for (int i = 0; i < c.count; ++i) {
                const Draw::Bone& bone = b[i];
                if (bone.parent == -2) continue;
                ImVec2 p{};
                if (!ProjectDrawPoint(basis, bone.pos, p, true)) continue;
                const ImU32 color = colorOf(bone);
                if (o.joints) {
                    draw->AddCircleFilled(p, o.jointSize, color);
                    if (bone.parent == -1) draw->AddCircle(p, o.jointSize + 2.0f, IM_COL32(255, 255, 255, static_cast<int>(200 * fade)));
                }
                if (labels) {
                    char text[32];
                    if (o.labels == 1 || bone.global == 0xFFFF) std::snprintf(text, sizeof(text), "%d", i);
                    else if (o.labels == 2) std::snprintf(text, sizeof(text), "%u", static_cast<unsigned>(bone.global));
                    else std::snprintf(text, sizeof(text), "%d (%u)", i, static_cast<unsigned>(bone.global));
                    DrawShadowedText(draw, ImVec2(p.x + o.jointSize + 2.0f, p.y - 7.0f), color | 0xFF000000u, text);
                }
            }
        }
        if (o.names) {
            const float above[3]{c.head[0], c.head[1], c.head[2] + 25.0f};
            ImVec2 p{};
            if (ProjectDrawPoint(basis, above, p, true)) {
                char text[96];
                std::snprintf(text, sizeof(text), "%s  %d bones  %.1f m", c.name, c.count, c.distance / 100.0f);
                const ImVec2 size = ImGui::CalcTextSize(text);
                DrawShadowedText(draw, ImVec2(p.x - size.x * 0.5f, p.y - size.y), (o.colorMode == 1 ? own : single) | 0xFF000000u, text);
            }
        }
    }
}

// (0.1.3) Draw > Draw wireframe and its options (wireframe.h; ROTTRFramework's DrawWireframeOptions). The colours apply
// when the colour control is let go: each change makes the lines' shader again.
void DrawWireframeOptions() {
    const bool available = Wireframe::Available();
    bool on = Wireframe::Enabled();
    if (!available) ImGui::BeginDisabled();
    if (ImGui::Checkbox("Draw wireframe", &on)) Wireframe::SetEnabled(on);
    if (!available) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        UiSetTooltip("The edges of the triangles of everything the game draws solid: the level, the characters, objects\n"
                     "(not glass, particles, water or the shadows). Not saved; the options below are.%s",
                     available ? "" : "\nUnavailable: see LC2Hook.log (Draw wireframe).");
    if (!on) return;

    static Wireframe::Options s_edit{};
    static bool s_editing = false;   // a colour being changed (applied when let go)
    Wireframe::Options options = s_editing ? s_edit : Wireframe::GetOptions();
    bool apply = false;
    ImGui::Indent();
    static const char* const kStyles[] = {"Over the picture", "Lines only"};
    ImGui::SetNextItemWidth(UiPx(160.0f));
    if (ImGui::Combo("Style##wireframe", &options.style, kStyles, IM_ARRAYSIZE(kStyles))) apply = true;
    if (ImGui::IsItemHovered())
        UiSetTooltip("Over the picture: the game's image as it is, with the lines on it.\n"
                     "Lines only: the surfaces in one flat colour (Surfaces, below) and the lines on them: no\n"
                     "textures, lighting or shadows on what gets lines.");
    const ImGuiColorEditFlags colorFlags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR;
    ImGui::SetNextItemWidth(UiPx(220.0f));
    if (ImGui::ColorEdit4("Lines##wireframe", options.lineColor, colorFlags | ImGuiColorEditFlags_AlphaBar)) s_editing = true;
    if (ImGui::IsItemHovered())
        UiSetTooltip("The lines' colour and opacity (A). The game's exposure and tone mapping apply to it as to the\n"
                     "rest of its picture: past 1 for brighter lines in dark places.");
    if (options.style == 1) {
        ImGui::SetNextItemWidth(UiPx(220.0f));
        if (ImGui::ColorEdit3("Surfaces##wireframe", options.fillColor, colorFlags)) s_editing = true;
        if (ImGui::IsItemHovered())
            UiSetTooltip("Lines only: the colour the surfaces are drawn in, under the lines (the game's exposure and\n"
                         "tone mapping apply to it too).");
    }
    if (ImGui::Checkbox("See through##wireframe", &options.seeThrough)) apply = true;
    if (ImGui::IsItemHovered())
        UiSetTooltip("The lines of what is hidden behind other surfaces too (everything drawn on screen, whatever is in\n"
                     "front of it).");
    ImGui::SameLine();
    if (ImGui::Checkbox("Back faces##wireframe", &options.backFaces)) apply = true;
    if (ImGui::IsItemHovered())
        UiSetTooltip("The edges of the triangles facing away from the camera too (the game leaves most of them out).\n"
                     "With See through: both sides of every model.");
    if (s_editing) {
        s_edit = options;
        if (!ImGui::IsAnyItemActive()) apply = true;   // the colour let go
    }
    if (apply) {
        Wireframe::SetOptions(options);
        s_editing = false;
    }
    ImGui::TextDisabled("%s", Wireframe::Status());
    ImGui::Unindent();
}

// (0.1.3) ROTTRFramework's Draw menu: Draw instances, Draw markup, Draw skeletons, Draw wireframe
void DrawDrawMenu() {
    if (!Draw::Available()) {
        ImGui::TextDisabled("World debug drawing is unavailable for this executable build.");
        ImGui::TextDisabled("%s", Draw::Status());
    } else {
        auto statusLine = [](const char* text) {
            if (text && text[0]) {
                ImGui::Indent();
                ImGui::TextDisabled("%s", text);
                ImGui::Unindent();
            }
        };
        bool instances = Draw::Instances();
        if (ImGui::Checkbox("Draw instances", &instances)) Draw::SetInstances(instances);
        if (ImGui::IsItemHovered())
            UiSetTooltip("Draw the name of each Instance near your character (the nearest ones first; farther ones fainter).\n"
                         "Close ones also show their Instance ID, object ID, stream unit and distance. The distance is set below it.");
        if (instances) {
            ImGui::Indent();
            float distance = Draw::InstancesDistance();
            ImGui::SetNextItemWidth(UiPx(120.0f));
            if (ImGui::InputFloat("Distance##instances", &distance, 5.0f, 25.0f, "%.1f")) Draw::SetInstancesDistance(distance);
            if (ImGui::IsItemHovered())
                UiSetTooltip("How far from your character Instance names are drawn (game units).\n0 = unlimited. Lower values reduce clutter.");
            ImGui::SetNextItemWidth(UiPx(120.0f));
            ImGui::SliderInt("Labels at most", &g_drawInstanceLabelLimit, 10, 1000);
            if (ImGui::IsItemHovered())
                UiSetTooltip("How many Instance names are drawn: the nearest ones. Fewer is faster and easier to read.");
            ImGui::Checkbox("Details close by", &g_drawInstanceDetails);
            if (ImGui::IsItemHovered())
                UiSetTooltip("Instances within 10 m also show their Instance ID (#), object ID, stream unit and distance.");
            ImGui::Unindent();
            statusLine(Draw::InstancesStatus());
        }

        if (!Draw::MarkupAvailable()) ImGui::BeginDisabled();
        bool markup = Draw::Markup();
        if (ImGui::Checkbox("Draw markup", &markup)) Draw::SetMarkup(markup);
        if (!Draw::MarkupAvailable()) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            UiSetTooltip("Draw the game's live traversal markup (ledges, perches, ladders, balance beams, poles, ropes, ziplines\n"
                         "and the rest), one color a type, faint when the game has it disabled. Close ones are labeled with\n"
                         "their type. The distance is set below it.");
        if (markup) {
            ImGui::Indent();
            float distance = Draw::MarkupDistance();
            ImGui::SetNextItemWidth(UiPx(120.0f));
            if (ImGui::InputFloat("Distance##markup", &distance, 25.0f, 100.0f, "%.1f")) Draw::SetMarkupDistance(distance);
            if (ImGui::IsItemHovered())
                UiSetTooltip("How far from your character markup is drawn (game units).\n0 = unlimited. Large values can make a dense overlay.");
            ImGui::Checkbox("Type labels", &g_drawMarkupLabels);
            ImGui::SameLine();
            ImGui::Checkbox("Legend", &g_drawMarkupLegend);
            ImGui::Unindent();
            statusLine(Draw::MarkupStatus());
        }

        // every character's skeleton (ROTTRFramework's v1.1.47)
        {
            Draw::SkeletonOptions o = Draw::GetSkeletonOptions();
            bool changed = false;
            if (!Draw::SkeletonsAvailable()) ImGui::BeginDisabled();
            changed |= ImGui::Checkbox("Draw skeletons", &o.enabled);
            if (!Draw::SkeletonsAvailable()) ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                UiSetTooltip("Draw every character's skeleton over the game: the players, and the enemies and animals around\n"
                             "them. Each bone is a line to its parent; the root is ringed.");
            if (o.enabled) {
                ImGui::Indent();
                changed |= ImGui::Checkbox("Lara##skeleton", &o.player);
                if (ImGui::IsItemHovered()) UiSetTooltip("This machine's player (whichever character is played).");
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Other characters##skeleton", &o.npcs);
                ImGui::SetNextItemWidth(UiPx(160.0f));
                changed |= ImGui::Combo("Colors##skeleton", &o.colorMode, "One color\0One a character\0By depth\0");
                if (ImGui::IsItemHovered())
                    UiSetTooltip("One color: the color chosen beside it. One a character: each character its own.\n"
                                 "By depth: the bones' colors change down each chain from the root.");
                if (o.colorMode == 0) {
                    ImGui::SameLine();
                    changed |= ImGui::ColorEdit4("##skeletoncolor", o.color, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar);
                }
                ImGui::SetNextItemWidth(UiPx(160.0f));
                changed |= ImGui::SliderFloat("Line width##skeleton", &o.thickness, 0.5f, 8.0f, "%.1f px");
                changed |= ImGui::Checkbox("Joints##skeleton", &o.joints);
                if (o.joints) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(UiPx(110.0f));
                    changed |= ImGui::SliderFloat("##skeletonjoint", &o.jointSize, 1.0f, 10.0f, "%.1f px");
                }
                ImGui::SetNextItemWidth(UiPx(160.0f));
                changed |= ImGui::Combo("Bone labels##skeleton", &o.labels, "None\0Index\0Global ID\0Index and global ID\0");
                if (ImGui::IsItemHovered())
                    UiSetTooltip("The game keeps no bone names: a bone is known by its index in the character's\n"
                                 "skeleton and its global ID (the Modding Suite's names, bone_<global>_<index>).\n"
                                 "Shown on the characters within the label distance.");
                if (o.labels > 0) {
                    ImGui::SetNextItemWidth(UiPx(160.0f));
                    changed |= ImGui::SliderFloat("Label distance##skeleton", &o.labelDistance, 0.5f, 50.0f, "%.1f m");
                }
                changed |= ImGui::Checkbox("Bone axes##skeleton", &o.axes);
                if (ImGui::IsItemHovered()) UiSetTooltip("Each bone's orientation: its x axis red, y green, z blue.");
                if (o.axes) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(UiPx(110.0f));
                    changed |= ImGui::SliderFloat("##skeletonaxes", &o.axisLength, 1.0f, 50.0f, "%.0f cm");
                }
                changed |= ImGui::Checkbox("Names##skeleton", &o.names);
                if (ImGui::IsItemHovered()) UiSetTooltip("Each character's name, bone count and distance over its head.");
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Fade with distance##skeleton", &o.fade);
                ImGui::SetNextItemWidth(UiPx(160.0f));
                changed |= ImGui::SliderFloat("Distance##skeleton", &o.distance, 0.0f, 300.0f, o.distance > 0.0f ? "%.0f m" : "no limit");
                if (ImGui::IsItemHovered()) UiSetTooltip("How far from your character skeletons are drawn. 0 = no limit.");
                ImGui::Unindent();
                statusLine(Draw::SkeletonsStatus());
            }
            // (saved to the ini once a slider or color is let go)
            static bool unsaved = false;
            if (changed) {
                const bool active = ImGui::IsAnyItemActive();
                Draw::SetSkeletonOptions(o, !active);
                unsaved = active;
            } else if (unsaved && !ImGui::IsAnyItemActive()) {
                Draw::SetSkeletonOptions(o, true);
                unsaved = false;
            }
        }
        if (!Draw::MarkupAvailable() && Draw::MarkupStatus()[0]) {
            ImGui::Separator();
            ImGui::TextDisabled("%s", Draw::MarkupStatus());
        }
    }
    DrawWireframeOptions();
}

// (0.1.3) ROTTRFramework's Outfits menu: the costumes of the character this machine's player plays
void DrawOutfitsMenu() {
    if (!Outfits::Available()) {
        ImGui::TextDisabled("Outfit switching is unavailable for this executable build.");
        return;
    }
    const Outfits::State state = Outfits::Snapshot();
    if (!state.valid) {
        ImGui::TextDisabled("No player of this machine with an inventory in the game now.");
        return;
    }
    std::string current = "none";
    for (const auto& e : state.entries)
        if (e.item == state.current) current = e.name;
    ImGui::TextDisabled("%s wears: %s", Outfits::CharacterName(state.character), current.c_str());
    if (state.busy) ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "A costume is loading...");
    if (Features::GamePaused())
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "The game is paused: a costume chosen now is put on once it goes on.");
    const std::string status = Outfits::Status();
    if (!status.empty()) ImGui::TextDisabled("%s", status.c_str());
    ImGui::Separator();
    if (state.entries.empty()) {
        ImGui::TextDisabled("No costume data is loaded.");
        return;
    }
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(UiPx(260.0f));
    ImGui::InputTextWithHint("##outfit_search", "Search by object name or ID...", g_outfitSearch, sizeof(g_outfitSearch));
    if (g_outfitSearch[0]) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear##outfit_search_clear")) g_outfitSearch[0] = '\0';
    }
    int shown = 0;
    for (const auto& e : state.entries) {
        if (g_outfitSearch[0]) {
            char idText[16];
            std::snprintf(idText, sizeof(idText), "%u", e.objectId);
            if (!ContainsNoCase(e.name.c_str(), g_outfitSearch) && !ContainsNoCase(idText, g_outfitSearch)) continue;
        }
        ++shown;
        const bool selected = e.item == state.current;
        const bool enabled = !state.busy && !selected && e.dlcOwned;
        char label[160];
        std::snprintf(label, sizeof(label), "%s%s##outfit_%d", e.name.c_str(), e.owned ? "" : "  (not won yet)", e.item);
        if (ImGui::MenuItem(label, nullptr, selected, enabled)) Outfits::Request(e.item);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            UiSetTooltip("Object: %s\nObject ID: %u\nItem: %d\n%s%s", e.name.c_str(), e.objectId, e.item,
                         e.owned ? "Won" : "Not won yet (F9 skips it)",
                         !e.dlcOwned ? "\nIts DLC is not owned: the game puts it on for no one" : selected ? "\nCurrently worn" : "");
    }
    if (!shown) ImGui::TextDisabled("No costume's object name or ID has \"%s\".", g_outfitSearch);
}
}  // namespace

void LoadSettings() {
    g_uiScaleSaved = Settings::Has(L"UI", L"Scale");
    g_uiScale = std::clamp(Settings::GetFloat(L"UI", L"Scale", 1.0f), 1.0f, 2.5f);
    g_uiTheme = std::clamp(Settings::GetInt(L"UI", L"Theme", 0), 0, 2);
}
float Scale() { return std::clamp(g_uiScale, 1.0f, 2.5f); }
bool ScaleSaved() { return g_uiScaleSaved; }
void SetScale(float scale, bool usersChoice) {
    g_uiScale = std::clamp(scale, 1.0f, 2.5f);
    if (usersChoice) g_uiScaleSaved = true;
    Settings::SetFloat(L"UI", L"Scale", g_uiScale);
}
int Theme() { return g_uiTheme; }
float Px(float value) { return UiPx(value); }
ImVec2 Size(float x, float y) { return UiSize(x, y); }

void Draw() {
    if (ImGui::BeginMainMenuBar()) {
        // (0.1.3) ROTTRFramework's Draw and Outfits menus, before Camera as there
        if (ImGui::BeginMenu("Draw")) {
            DrawDrawMenu();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Outfits")) {
            DrawOutfitsMenu();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Camera")) {
            bool freeCam = Features::FreeCamera();
            if (!Features::FreeCameraAvailable()) ImGui::BeginDisabled();
            if (ImGui::MenuItem("Free camera", nullptr, freeCam)) Overlay::SetFreeCameraEnabled(!freeCam);
            if (!Features::FreeCameraAvailable()) ImGui::EndDisabled();
            // (0.1.14) the camera behind Lara, as Rise's
            bool behind = BehindCamera::Enabled();
            if (!BehindCamera::Available()) ImGui::BeginDisabled();
            if (ImGui::MenuItem("3rd Person Camera (F5)", nullptr, behind)) BehindCamera::SetEnabled(!behind);   // (0.1.24: renamed)
            if (!BehindCamera::Available()) ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                if (BehindCamera::Available())
                    UiSetTooltip("The camera sits behind Lara as Rise of the Tomb Raider's does (its default exploration camera's "
                                 "distance, height, side offset and field of view). The mouse or the right stick turns it, and "
                                 "walking follows it. She aims where it looks, up and down too (the mouse's aim; on a pad while "
                                 "the right trigger is held); the aim's reticle and her see-through silhouette are hidden while it "
                                 "is on. It stops in front of walls. Cutscenes keep the game's own camera. Kept between runs.");
                else
                    UiSetTooltip("Unavailable: %s", BehindCamera::Status().c_str());
            }
            // (0.1.41) ROTTRFramework's F7 (its depth of field), with the game's motion blur here
            bool depthOfField = Render::DepthOfFieldEnabled();
            if (!Render::EffectsAvailable()) ImGui::BeginDisabled();
            if (ImGui::MenuItem("Depth of field and motion blur", "F7", depthOfField)) Render::SetDepthOfFieldEnabled(!depthOfField);
            if (!Render::EffectsAvailable()) ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                UiSetTooltip("The game's depth of field (the blur in front of and behind what the camera looks at) and its\n"
                             "camera's motion blur. Off: both off, as the game's own options would turn them off (your saved\n"
                             "graphics options are not changed). On: as the game has them. Kept between runs.%s",
                             Render::EffectsAvailable() ? "" : ("\nUnavailable: " + Render::Status()).c_str());
            float freeCamSpeed = Features::FreeCameraMoveSpeed();
            if (!Features::FreeCameraAvailable()) ImGui::BeginDisabled();
            ImGui::SetNextItemWidth(UiPx(190.0f));
            if (ImGui::SliderFloat("Freecam speed", &freeCamSpeed, 0.5f, 1024.0f, "%.1f")) Features::SetFreeCameraMoveSpeed(freeCamSpeed);
            float freeCamSensitivity = Features::FreeCameraMouseSensitivity() * 1000.0f;
            ImGui::SetNextItemWidth(UiPx(190.0f));
            if (ImGui::SliderFloat("Mouse sensitivity", &freeCamSensitivity, 0.5f, 8.0f, "%.2f"))
                Features::SetFreeCameraMouseSensitivity(freeCamSensitivity / 1000.0f);
            if (!Features::FreeCameraAvailable()) ImGui::EndDisabled();
            ImGui::TextDisabled("Freecam FOV: %.2fx", Features::FreeCameraFovMultiplier());
            ImGui::TextDisabled("Player input: %s", Overlay::PlayerInputLocked() ? "LOCKED" : "UNLOCKED");
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("World")) {
            bool paused = Features::GamePaused();
            if (!Features::PauseAvailable()) ImGui::BeginDisabled();
            if (ImGui::MenuItem("Pause game", nullptr, paused)) Overlay::RequestPause(!paused);
            if (!Features::PauseAvailable()) ImGui::EndDisabled();
            // (0.1.4) ROTTRFramework's Hide UI (F6)
            ImGui::Separator();
            bool hidden = Features::HudHidden();
            if (!Features::HudAvailable()) ImGui::BeginDisabled();
            if (ImGui::MenuItem("Hide UI", "F6", hidden)) Features::SetHudHidden(!hidden);
            if (!Features::HudAvailable()) ImGui::EndDisabled();
            // (0.1.9) the ring on the ground around each player's character
            bool rings = Rings::Hidden();
            if (!Rings::Available()) ImGui::BeginDisabled();
            if (ImGui::MenuItem("Hide character rings", nullptr, rings)) Rings::SetHidden(!rings);
            if (!Rings::Available()) ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                UiSetTooltip("The coloured ring on the ground around each player's character is not drawn (hidden as the\n"
                             "game hides it itself). Kept between runs.%s%s",
                             Rings::Available() ? "" : "\n\nUnavailable: ", Rings::Available() ? "" : Rings::Status().c_str());
            // (0.1.41) objects and effects drawn farther away
            ImGui::Separator();
            {
                const bool available = Render::DrawDistanceAvailable();
                bool extended = Render::ExtendedDrawDistance();
                if (!available) ImGui::BeginDisabled();
                if (ImGui::MenuItem("Extended draw distance", nullptr, extended)) Render::SetExtendedDrawDistance(!extended);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    UiSetTooltip("Objects, effects, lights and the level are drawn farther away before the game stops\n"
                                 "drawing them (it keeps them short for its high camera), and their detailed models are kept\n"
                                 "farther too: the engine's level-of-detail scale (also for the objects the game keeps from\n"
                                 "it), the lights' distance fade and the effects' sleep distance. The level's objects the game\n"
                                 "makes only near the players (torches, braziers, plants, chests) are made and kept farther\n"
                                 "away too. Farther costs more GPU and CPU time. Kept between runs.%s",
                                 available ? "" : ("\nUnavailable: " + Render::Status()).c_str());
                if (!extended) ImGui::BeginDisabled();
                float distance = Render::DrawDistance();
                ImGui::SetNextItemWidth(UiPx(190.0f));
                if (ImGui::SliderFloat("Draw distance", &distance, 1.0f, 16.0f, "x%.1f", ImGuiSliderFlags_AlwaysClamp))
                    Render::SetDrawDistance(distance);
                if (!extended) ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    UiSetTooltip("How much farther than the game's own (x1) while Extended draw distance is on: x4 draws\n"
                                 "everything four times as far. Up to x16.");
                if (!available) ImGui::EndDisabled();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Settings")) {
            if (ImGui::BeginMenu("UI scale")) {
                struct UiScaleOption {
                    const char* label;
                    float value;
                };
                static constexpr UiScaleOption kUiScaleOptions[] = {
                    {"100%", 1.00f}, {"125%", 1.25f}, {"150%", 1.50f}, {"175%", 1.75f}, {"200%", 2.00f}, {"250%", 2.50f},
                };
                for (const auto& option : kUiScaleOptions) {
                    const bool selected = std::fabs(g_uiScale - option.value) < 0.001f;
                    if (ImGui::MenuItem(option.label, nullptr, selected)) SetScale(option.value, true);
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Theme")) {
                static constexpr const char* kThemeNames[] = {"Dark", "Light", "Classic"};
                for (int theme = 0; theme < 3; ++theme) {
                    if (ImGui::MenuItem(kThemeNames[theme], nullptr, g_uiTheme == theme)) {
                        g_uiTheme = theme;
                        Settings::SetInt(L"UI", L"Theme", theme);
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Debug")) {
            ImGui::MenuItem("Diagnostics", nullptr, &g_showDiagnostics);
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Help")) {
            ImGui::MenuItem("About", nullptr, &g_showAbout);
            ImGui::Separator();
            DrawHotkeyLines(true);
            ImGui::EndMenu();
        }

        ImGui::EndMainMenuBar();
    }

    DrawPersistentMenuWindow();
    DrawDiagnosticsWindow();
    DrawAboutWindow();
}

bool WorldOverlayActive() {
    return Draw::Available() && (Draw::Instances() || Draw::Markup() || Draw::GetSkeletonOptions().enabled);
}

// (0.1.3) ROTTRFramework's DrawWorldOverlay (its skeletons, markup and Instance names; no triggers)
void DrawWorldOverlay() {
    if (!WorldOverlayActive()) return;
    Features::DrawCamera camera;
    if (!Features::GetDrawCamera(camera)) return;
    DrawCameraBasis basis{};
    if (!BuildDrawCameraBasis(camera, basis)) return;
    RefreshDrawOverlayCaches();
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    if (!draw) return;
    // (0.1.4) distances (fading, labels, details) from the player, as the snapshot's (Draw::Focus)
    float focus[3]{};
    Draw::Focus(focus);
    if (Draw::GetSkeletonOptions().enabled) DrawSkeletons(draw, basis);   // (under the labels drawn below)

    if (Draw::Markup()) {
        // one color a markup type; disabled boxes faint; the type's name over the nearest boxes
        std::uint32_t lastBox = ~0u;
        int labels = 0;
        for (const auto& line : g_drawMarkupCache) {
            ImU32 color = MarkupTypeColor(line.type);
            if (line.flags & Draw::kMarkupDisabled) color = (color & 0x00FFFFFFu) | (80u << 24);
            ImVec2 a{}, b{};
            const bool visible = ProjectDrawLine(basis, line.a, line.b, a, b);
            if (visible) draw->AddLine(a, b, color, 2.0f);
            if (line.box != lastBox) {
                lastBox = line.box;
                if (g_drawMarkupLabels && visible && labels < 80) {
                    const float dx = line.a[0] - focus[0], dy = line.a[1] - focus[1], dz = line.a[2] - focus[2];
                    if (dx * dx + dy * dy + dz * dz < 1200.0f * 1200.0f) {
                        char text[64];
                        std::snprintf(text, sizeof(text), "%s%s%s", Draw::MarkupTypeName(line.type),
                                      (line.flags & Draw::kMarkupDynamic) ? " (moving)" : "", (line.flags & Draw::kMarkupDisabled) ? " (off)" : "");
                        DrawShadowedText(draw, ImVec2(a.x + 4.0f, a.y - 16.0f), color | 0xFF000000u, text);
                        ++labels;
                    }
                }
            }
        }
        if (g_drawMarkupLegend) DrawMarkupLegend();
    }

    if (Draw::Instances()) {
        // the nearest labels only (the limit), farther ones fainter, details (ID, object, unit, distance) close by
        struct Candidate {
            float distSq;
            const Draw::InstanceLabel* label;
            ImVec2 screen;
        };
        static std::vector<Candidate> candidates;
        candidates.clear();
        for (const auto& label : g_drawInstanceCache) {
            ImVec2 pos{};
            if (!ProjectDrawPoint(basis, label.position, pos, true)) continue;
            const float dx = label.position[0] - focus[0], dy = label.position[1] - focus[1], dz = label.position[2] - focus[2];
            candidates.push_back({dx * dx + dy * dy + dz * dz, &label, pos});
        }
        const std::size_t limit = std::min<std::size_t>(candidates.size(), static_cast<std::size_t>(std::max(1, g_drawInstanceLabelLimit)));
        std::partial_sort(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(limit), candidates.end(),
                          [](const Candidate& a, const Candidate& b) { return a.distSq < b.distSq; });
        const float maxDistance = std::max(1.0f, Draw::InstancesDistance());
        for (std::size_t i = limit; i-- > 0;) {   // (farthest first: the nearest on top)
            const auto& c = candidates[i];
            const float distance = std::sqrt(c.distSq);
            const float fade = std::clamp(1.0f - distance / maxDistance, 0.0f, 1.0f);
            const auto alpha = static_cast<unsigned int>(110.0f + 145.0f * fade);
            DrawShadowedText(draw, c.screen, IM_COL32(255, 255, 255, alpha), c.label->name);
            if (g_drawInstanceDetails && distance < 1000.0f) {
                char text[128];
                std::snprintf(text, sizeof(text), "#%u  object %u  unit %u  %.1f m", c.label->slot, c.label->objectId,
                              static_cast<unsigned int>(c.label->streamUnit), distance / 100.0f);
                DrawShadowedText(draw, ImVec2(c.screen.x, c.screen.y + ImGui::GetTextLineHeight()), IM_COL32(190, 220, 255, alpha), text);
            }
        }
    }
}
}  // namespace UI
