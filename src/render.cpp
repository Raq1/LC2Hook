#include "render.h"

#include "features.h"
#include "game.h"
#include "log.h"
#include "settings.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <vector>

// (0.1.41) What LC2.exe (Steam 1.1.240.4) was found to do (file addresses; TR2013's PDB for the names):
//   Its graphics settings (cdc::PCSettings, TR2013's layout): 0x6498C0 gives the device manager ([0x328D120] while
//   [0x328DD84] is 1, else 0), whose virtual +0x14 gives its settings (the copy it was made with: its init 0x6314D0
//   copies them to its +0x34). +0x4D enableMotionBlur (a byte), +0x68 the level of detail (LODBias, 0 Low .. 4 Ultra),
//   +0x74 the depth of field quality (0 off, 1 normal, 2 ultra); the settings overview 0x649040 names them
//   ("EnableMotionBlur", "LODScale", "DOFQuality"). The options the game saves (the registry, 0x416430) are another
//   struct (0xEA70B8, TOO's NxApp's), copied into the device manager's at a device init: LC2Hook writes only the latter.
//   The lens effects: the camera's lens builder 0xA67A90 (each frame, the game's thread) reads enableMotionBlur
//   (0xA68AEA: 0 -> the frame's "no motion blur" byte +0x20D0, the camera's velocity blur skipped) and the depth of field
//   quality (0xA6918B: 0 -> the depth of field amounts +0x2198 / +0x21A8 / +0x21B8 zeroed); the lens draw 0xA628F0
//   (TR2013's LensEffectRender::Draw) reads the quality again (0xA6297D: 0 -> no depth of field, no focus blur).
//   TOO's own motion blur test there (0xA667D0) always says no: its motion blur is the builder's camera blur.
//   The draw distance: TR2013's g_settingsLODScale at 0xE42674 (the device manager's init sets it from the level of
//   detail: (1 << (4 - LODBias)) / 4, so Normal (2) 1.0 and Ultra (4) 0.25) and g_settingsLODScale_InUse at 0xE42678
//   (CalculateLODDistanceScale 0xA518C0 copies it there each frame, in a level as it is, elsewhere at most 1). The scene
//   entities' distance cull (0x67C9E0, TR2013's DrawableInfo::MaskAndDistanceCull) multiplies each one's distance from
//   the camera by it (and the view's own scale) before its min / max distance test; the model LODs and the instances'
//   fades (0x5FFE90, 0x67CB90, 0x67D810, 0x67D9B0) the same: a smaller scale draws them farther.
//   (0.1.43) But only the level geometry followed (the user: "only seems to extend draw of level geometry, not objects
//   or effects"): an entity whose flags (+0x94 >> 4) say "at least 1" takes max(1, the in-use scale) (0x67D89A,
//   0x67DA3A), and TR2013's instance fade (InstanceDrawable::HandleFadingAndLOD) max(1, min(1, it)): always 1 - the
//   objects are kept from the level-of-detail option. What every one of them multiplies by after that clamp is the
//   view's own scale ([edi+0x30] / [edx+0x34] there): the screen camera's LOD distance scale, the value
//   CalculateLODDistanceScale 0xA518C0 (thiscall: the screen) returns (TR2013's GameRender::UpdateScreens stores it
//   beside the field of view; TOO at 0xA59A22, fstp [esi-0x70]). LC2Hook now leaves g_settingsLODScale alone and
//   divides that returned scale by Draw distance while Extended draw distance is on: the level, the objects, their
//   fades and their LOD choice all xN (0.1.41's change made only the level's farther).
//   (0.1.44) The user's video (x16): far fires and lit braziers still came on only nearer. Two more distance tests that
//   no LOD scale reaches:
//   - the lights: LightManager::UpdateLights 0x722FF0 (TR2013's): a light record with distance fading (+0xDC) is faded
//     by its distance from the camera, GetDistanceToLight 0x704030 (cdecl: the scene light, the camera position; the
//     light's virtual +0xC8; called from there only, 0x723184), against its own fade distance +0xE0 and length +0xE4:
//     past them, off. Hooked: the distance divided by Draw distance.
//   - the particle effects: an emitter instance's distance to each FX camera, FXEmitterInst::UpdateDistToCameras
//     0x663250 (thiscall: the emitter data, the cameras (0x140 bytes each, position +0x100), their count; ret 0xC),
//     kept at the instance's +0x50 (a float a camera); the sleepers' update 0x668190 (and 0x668270, 0x668320) then puts
//     an emitter to sleep or wakes it by them (UpdateSleepStatus 0x668100: asleep while every distance is past its
//     data's +0x54 x 1.3). Hooked: the distances divided by Draw distance after the game's own.
//   (0.1.45) The user (0.1.44): "Draw distance didn't seem to change anything"; its log never had the 10-second check
//   (the render device's view, read on the game's thread, not there). 0.1.43's hook never reached the entities: the
//   cull state's +0x30 is TR2013's SceneGlobalJobState::m_globalLodScale (Scene::DoRender takes it from its render
//   viewport's m_vLODDistanceScale), and the objects stayed. So, by what is known to work: 0.1.41's g_settingsLODScale
//   again (the level geometry and every entity that follows the option), and the entity cull 0x67D810 (thiscall: the
//   drawable info, the state, the entity, an out flag; ret 0xC; TR2013's DrawableInfo::MaskAndDistanceCull) and the
//   entity LOD distance 0x67D9B0 (ret 8) hooked: an entity flagged "at least x1" (+0x94 >> 4, bit 1: max(1, the in-use
//   scale), what kept the objects near) gets a 16-byte-aligned copy of the state with +0x30 divided by Draw distance.
//   0.1.43's CalculateLODDistanceScale hook is gone. A log every 10 s (6 at most) says what the culls saw.
//   (0.1.48) The user (0.1.47): "the draw distance is still broken. Nothing changed." Its log: the entity cull got the
//   in-use scale 0.0625 (x16), none of its entities flagged - so the objects that pop are not culled there. The props
//   placed in a level (TR2013's IMFs: statues, pots, braziers) choose their LOD - and vanish past their last one's
//   maximum - in IMFLodTree::Evaluate, TOO's 0x5FFE90 (thiscall on the tree: the nodes' weights out, the nodes (0x30
//   each: +0x14 / +0x18 min / max distance, +0x1C / +0x20 fade, +0x2C flags), their count, the camera matrix, a scale,
//   three more; ret 0x20; from the model draw 0x627A00): each node's camera distance x the in-use scale (read at
//   0x5FFEE6) clamped by the node's flags (bit 0 at most x1, bit 1 at least x1, as TR2013's +0x16) x the scale
//   argument. A node flagged "at least x1" never follows the level-of-detail option. Now: the scale argument divided by
//   Draw distance, and that one read of the in-use scale pointed at LC2Hook's copy of the game's own value (its
//   displacement at 0x5FFEEA), so every prop's LOD and cut-off go xN, flagged or not (not xN^2). The log samples the
//   trees' flags (every 1024th call).
//   (0.1.50) The user (0.1.48, video 15.10.28): "still nothing, those fire effects and objects are disappearing". 0.1.49's
//   probe (every instance within 60 m of her, 4 times a second, while she ran) found it: nothing was hidden or culled -
//   the objects were deleted. Torches with their flames, glows and moths, braziers, vases and columns were removed at
//   44 - 47 m from her and made again as she came within 43 - 45 m; the bushes and palms at ~35 m, the chests and gems
//   at ~24 m. That is the cdc engine's radial introduction (TR2013: an intro's m_introductionDistance,
//   m_introductionRemoveSlack and the IndividualRadialIntroduction flag; IntroManager::ProcessRadialForIntroduction and
//   Instance::ProcessFunctions). TOO's own: the radial intro manager [0x4F59CA0] (entries 0x40 bytes from its +0x80, as
//   many as the word at +0x271080: +0x00 the intro's place, +0x10 introduced, +0x20 / +0x24 its instance's handle,
//   +0x28 the intro, +0x2C its introduction distance squared, +0x30 its removal distance squared), run by 0x711250
//   (time-sliced, the game's thread): the nearest stream focus's (its main one and up to 8 more, 0x50110E0) distance
//   squared; not introduced and within +0x2C (0x711623: movss xmm0, [esi+edi+0x2C]; comiss xmm0, xmm3; jb skip) ->
//   introduced (0x7014E0, at 0x71164D); introduced and past +0x30 (0x711867: comiss xmm3, [esi+edi+0x30]; jbe skip) ->
//   removed (0x6E3670, at 0x7118B4). Nothing else reads +0x2C / +0x30. Patched: both tests jump to LC2Hook's own
//   copies of them, which multiply the entry's distance squared by Draw distance squared first (1 while Extended draw
//   distance is off: the game's own tests), so the level's objects are made and kept xN as far and deleted again by the
//   game's own rule once it is off. (The instances' deactivation distance, 0x6E0500, is left alone: a deactivated
//   instance is still drawn - TR2013's Instance::Deactivate stops its animation and collision - and its AI stays as
//   the game has it.)
namespace Render {
namespace {
constexpr std::uint32_t kDeviceManagerOf = 0x6498C0, kDeviceManagerReady = 0x328DD84, kDeviceManagerPtr = 0x328D120,
                        kLensBuilderBlurCall = 0xA68ADC, kLensBuilderDofCall = 0xA6917D, kLensDrawDofCall = 0xA6296F,
                        kSettingsOverviewDof = 0x64966C, kSettingsOverviewBlur = 0x64976D, kDofQualityName = 0xD3A500,
                        kMotionBlurName = 0xD55B30, kSettingsLodScale = 0xE42674, kSettingsLodScaleInUse = 0xE42678,
                        kLodScaleEachFrame = 0xA51909, kDistanceCullScale = 0x67CA99, kDeviceInitLodScale = 0x631520,
                        kQuarter = 0xD37400, kLightDistance = 0x704030, kLightUpdate = 0x722FF0,
                        kEmitterCameraDistances = 0x663250, kEmitterSleepTest = 0x668100, kEntityCull = 0x67D810,
                        kEntityLod = 0x67D9B0, kGameFrameTime = 0x52CD348, kPropLodTree = 0x5FFE90, kPropLodInUse = 0x5FFEE6,
                        kPropLodCall = 0x627ED2, kRadialIntros = 0x711250, kRadialIntroduceTest = 0x711623,
                        kRadialIntroduceBack = 0x71162C, kRadialRemoveTest = 0x711867, kRadialRemoveBack = 0x71186C,
                        kRadialIntroduce = 0x7014E0, kRadialRemove = 0x6E3670, kRadialManager = 0x4F59CA0;
constexpr std::uint32_t kRadialCount = 0x271080, kRadialEntry = 0x40, kRadialFirst = 0x80, kRadialMaxEntries = 0x9C00;
constexpr std::size_t kSettingsMotionBlur = 0x4D, kSettingsDofQuality = 0x74, kGetSettingsSlot = 0x14 / 4;
constexpr float kMinDrawDistance = 1.0f, kMaxDrawDistance = 16.0f;

using DeviceManagerFn = void*(__cdecl*)();
using GetSettingsFn = std::uint8_t*(__thiscall*)(void* manager);
DeviceManagerFn g_deviceManager = nullptr;
std::uintptr_t g_imageStart = 0, g_imageEnd = 0;
float* g_lodScale = nullptr;   // (0.1.45: 0.1.41's again) TR2013's g_settingsLODScale
// (0.1.45) the scene entities' distance cull and LOD distance (TR2013's DrawableInfo::MaskAndDistanceCull): thiscall on
// the entity's drawable info, the frame's SceneGlobalJobState, ...
using EntityCullFn = bool(__thiscall*)(void* info, const void* state, void* entity, void* inRange);
using EntityLodFn = bool(__thiscall*)(void* info, const void* state, void* entity);
EntityCullFn g_originalEntityCull = nullptr;
EntityLodFn g_originalEntityLod = nullptr;
std::atomic<std::uint32_t> g_cullScaled{0};   // (0.1.46: only the flagged ones counted; 0.1.45 counted every call)
// (0.1.48) the props' LOD tree (TR2013's IMFLodTree::Evaluate)
using PropLodFn = void(__thiscall*)(void* tree, void* weights, void* nodes, std::uint32_t count, void* matrix, float scale,
                                    float a6, float a7, float a8);
PropLodFn g_originalPropLod = nullptr;
float g_propInUse = 1.0f;   // what its patched read sees: the game's own in-use scale (the game's thread writes it)
std::atomic<std::uint32_t> g_propSamples{0}, g_propNodes{0}, g_propFlagged{0};
std::atomic<float> g_propScale{0.0f};
using LightDistanceFn = float(__cdecl*)(void* light, const void* position);
using EmitterDistancesFn = void(__thiscall*)(void* emitter, void* data, void* cameras, int count);
// (0.1.50) the level's radial introduction: what LC2Hook's copies of its two distance tests multiply by (Draw distance
// squared while Extended draw distance is on, else 1; written on the game's thread, read where the tests run)
float g_introScaleSq = 1.0f;
bool g_radial = false;
int g_radialLogs = 0;
std::uint32_t g_radialLoggedCount = 0;
float g_radialLoggedFactor = 0.0f;
LightDistanceFn g_originalLightDistance = nullptr;          // (0.1.44)
EmitterDistancesFn g_originalEmitterDistances = nullptr;    // (0.1.44)

bool g_effectsAvailable = false, g_drawDistanceAvailable = false;
std::string g_status = "not checked yet";   // (Init only)
std::atomic_bool g_dof{true}, g_far{false};
std::atomic<float> g_drawDistance{4.0f};

// the game's thread only
std::uint8_t* g_dofSettings = nullptr;   // the settings LC2Hook changed
std::uint32_t g_savedDof = 0;            // the game's depth of field quality there (put back when on again)
std::uint8_t g_savedBlur = 0;            // its motion blur
bool g_haveDof = false, g_haveBlur = false, g_effectsLogged = false, g_oddLogged = false;
// the draw distance (the game's thread only): (0.1.45, 0.1.41's) LC2Hook's value in g_settingsLODScale
bool g_wroteLod = false;
int g_lodLogs = 0;   // (the slider: a line a change, 12 at most a run)
float g_gameLod = 1.0f, g_wroteLodValue = 0.0f;

bool CallsTo(std::uint32_t fileAddress, std::uint32_t target) {
    const std::uint16_t call[] = {0xE8};
    if (!Game::Matches(fileAddress, call, 1)) return false;
    __try {
        const std::int32_t distance = *reinterpret_cast<const std::int32_t*>(Game::At(fileAddress + 1));
        return Game::At(fileAddress) + 5 + distance == Game::At(target);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// the device manager's settings (the game's own call), 0 when there is none yet
std::uint8_t* SettingsNow() {
    __try {
        void* manager = g_deviceManager();
        if (!manager) return nullptr;
        void* const* vtable = *reinterpret_cast<void* const* const*>(manager);
        const auto fn = reinterpret_cast<std::uintptr_t>(vtable[kGetSettingsSlot]);
        if (fn < g_imageStart || fn >= g_imageEnd) return nullptr;
        return reinterpret_cast<GetSettingsFn>(fn)(manager);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool ReadEffects(const std::uint8_t* settings, std::uint32_t& dof, std::uint8_t& blur) {
    __try {
        dof = *reinterpret_cast<const std::uint32_t*>(settings + kSettingsDofQuality);
        blur = settings[kSettingsMotionBlur];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool WriteDof(std::uint8_t* settings, std::uint32_t value) {
    __try {
        *reinterpret_cast<std::uint32_t*>(settings + kSettingsDofQuality) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool WriteBlur(std::uint8_t* settings, std::uint8_t value) {
    __try {
        settings[kSettingsMotionBlur] = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void TickEffects() {
    const bool on = g_dof.load(std::memory_order_relaxed);
    if (on && !g_haveDof && !g_haveBlur) return;   // (nothing of LC2Hook's there)
    std::uint8_t* settings = SettingsNow();
    if (!settings) return;
    if (settings != g_dofSettings) {   // (another device manager's settings: the game's own values)
        g_dofSettings = settings;
        g_haveDof = g_haveBlur = false;
    }
    std::uint32_t dof = 0;
    std::uint8_t blur = 0;
    if (!ReadEffects(settings, dof, blur)) return;
    if (dof > 4 || blur > 1) {
        if (!g_oddLogged) {
            g_oddLogged = true;
            Log::Writef("Depth of field and motion blur: the game's settings hold %u / %u (not a depth of field quality / a "
                        "switch): left as they are",
                        dof, blur);
        }
        return;
    }
    if (!on) {
        // (a value the game wrote since, at a device reset: its own, kept to give back)
        if (dof != 0 && WriteDof(settings, 0)) {
            g_savedDof = dof;
            g_haveDof = true;
        }
        if (blur != 0 && WriteBlur(settings, 0)) {
            g_savedBlur = blur;
            g_haveBlur = true;
        }
        if (!g_effectsLogged) {
            g_effectsLogged = true;
            Log::Writef("Depth of field and motion blur: off (the game's depth of field quality %u -> 0, its motion blur %u -> 0; "
                        "its saved options untouched)",
                        g_haveDof ? g_savedDof : dof, g_haveBlur ? unsigned(g_savedBlur) : unsigned(blur));
        }
        return;
    }
    if (g_haveDof && dof == 0) WriteDof(settings, g_savedDof);
    if (g_haveBlur && blur == 0) WriteBlur(settings, g_savedBlur);
    Log::Writef("Depth of field and motion blur: the game's own again (depth of field quality %u, motion blur %u)",
                g_haveDof ? g_savedDof : dof, g_haveBlur ? unsigned(g_savedBlur) : unsigned(blur));
    g_haveDof = g_haveBlur = false;
    g_effectsLogged = false;
}

float DrawDistanceFactor() {
    if (!g_far.load(std::memory_order_relaxed)) return 1.0f;
    return std::clamp(g_drawDistance.load(std::memory_order_relaxed), kMinDrawDistance, kMaxDrawDistance);
}

// (0.1.44) A light's distance from the camera for its distance fade, as if Draw distance times nearer.
float __cdecl HookLightDistance(void* light, const void* position) {
    const float distance = g_originalLightDistance(light, position);
    const float factor = DrawDistanceFactor();
    return (factor > 1.0f && std::isfinite(distance)) ? distance / factor : distance;
}

// (0.1.44) An emitter's distances to the FX cameras (its sleep and wake), as if Draw distance times nearer.
void DivideDistances(void* emitter, int count, float factor) {
    __try {
        float* d = reinterpret_cast<float*>(static_cast<std::uint8_t*>(emitter) + 0x50);
        for (int i = 0; i < count && i < 8; ++i)
            if (std::isfinite(d[i])) d[i] /= factor;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
void __fastcall HookEmitterDistances(void* emitter, void*, void* data, void* cameras, int count) {
    g_originalEmitterDistances(emitter, data, cameras, count);
    const float factor = DrawDistanceFactor();
    if (factor > 1.0f && emitter && count > 0) DivideDistances(emitter, count, factor);
}

// (0.1.45) The entity culls: an entity whose flags (+0x94 >> 4) say "at least x1" (bit 1) takes max(1, the in-use
// scale), so g_settingsLODScale never reaches it; it gets a copy of the frame's state with its global LOD scale (+0x30)
// divided by Draw distance instead (the copy 16-byte aligned: the cull reads its camera centre as a vector).
bool AtLeastOne(const void* info) {
    return ((*reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(info) + 0x94) >> 4) & 2) != 0;
}
struct alignas(16) StateCopy {
    std::uint8_t bytes[0x40];
};
bool __fastcall HookEntityCull(void* info, void*, const void* state, void* entity, void* inRange) {
    const float factor = DrawDistanceFactor();
    // (0.1.46) no shared counter a call: 0.1.45's log showed some 700,000 calls a second from several threads
    if (factor <= 1.0f || !info || !state || !AtLeastOne(info)) return g_originalEntityCull(info, state, entity, inRange);
    g_cullScaled.fetch_add(1, std::memory_order_relaxed);
    StateCopy copy;
    std::memcpy(copy.bytes, state, sizeof(copy.bytes));
    *reinterpret_cast<float*>(copy.bytes + 0x30) /= factor;
    return g_originalEntityCull(info, copy.bytes, entity, inRange);
}
bool __fastcall HookEntityLod(void* info, void*, const void* state, void* entity) {
    const float factor = DrawDistanceFactor();
    if (factor <= 1.0f || !info || !state || !AtLeastOne(info)) return g_originalEntityLod(info, state, entity);
    StateCopy copy;
    std::memcpy(copy.bytes, state, sizeof(copy.bytes));
    *reinterpret_cast<float*>(copy.bytes + 0x30) /= factor;
    return g_originalEntityLod(info, copy.bytes, entity);
}

// (0.1.48) A prop's LOD tree: its scale divided by Draw distance (its in-use read sees the game's own value, so every node
// goes xN); every 1024th call of a thread its nodes' flags counted for the log.
void SampleProp(const void* nodes, std::uint32_t count, float scale) {
    __try {
        std::uint32_t flagged = 0;
        const auto* n = static_cast<const std::uint8_t*>(nodes);
        for (std::uint32_t i = 0; i < count && i < 64; ++i)
            if (n[i * 0x30 + 0x2C] & 2) ++flagged;
        g_propSamples.fetch_add(1, std::memory_order_relaxed);
        g_propNodes.fetch_add(count < 64 ? count : 64, std::memory_order_relaxed);
        g_propFlagged.fetch_add(flagged, std::memory_order_relaxed);
        g_propScale.store(scale, std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
void __fastcall HookPropLod(void* tree, void*, void* weights, void* nodes, std::uint32_t count, void* matrix, float scale,
                            float a6, float a7, float a8) {
    thread_local std::uint32_t calls = 0;
    if ((++calls & 1023) == 0 && nodes) SampleProp(nodes, count, scale);
    const float factor = DrawDistanceFactor();
    if (factor > 1.0f && std::isfinite(scale)) scale /= factor;
    g_originalPropLod(tree, weights, nodes, count, matrix, scale, a6, a7, a8);
}

bool ReadFloat(const float* at, float& out) {
    __try {
        out = *at;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool WriteFloat(float* at, float value) {
    __try {
        *at = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// (0.1.45: 0.1.41's, which the user saw take the level geometry farther) g_settingsLODScale divided by Draw distance
void TickDrawDistance() {
    const bool on = g_far.load(std::memory_order_relaxed);
    {   // (0.1.48) the props' LOD tree reads the game's own in-use scale: LC2Hook's division taken back out
        float inUse = 1.0f;
        if (ReadFloat(reinterpret_cast<const float*>(Game::At(kSettingsLodScaleInUse)), inUse) && std::isfinite(inUse) &&
            inUse > 0.0f)
            g_propInUse = g_wroteLod ? std::min(inUse * DrawDistanceFactor(), std::max(g_gameLod, 1.0f)) : inUse;
    }
    if (!on && !g_wroteLod) return;
    float now = 0.0f;
    if (!ReadFloat(g_lodScale, now)) return;
    if (on) {
        if (!g_wroteLod || now != g_wroteLodValue) {   // (a value LC2Hook did not write: the game's own, at a device init)
            if (!std::isfinite(now) || now <= 0.0f || now > 16.0f) return;
            g_gameLod = now;
        }
        const float want = g_gameLod / DrawDistanceFactor();
        if (now != want && !WriteFloat(g_lodScale, want)) return;
        if ((!g_wroteLod || want != g_wroteLodValue) && g_lodLogs++ < 12)
            Log::Writef("Draw distance: x%.2f (the engine's level-of-detail scale %.4f -> %.4f; the entities kept from it, "
                        "their lights and effects, the same)",
                        DrawDistanceFactor(), g_gameLod, want);
        g_wroteLodValue = want;
        g_wroteLod = true;
        return;
    }
    if (now == g_wroteLodValue) WriteFloat(g_lodScale, g_gameLod);
    Log::Writef("Draw distance: the game's own again (its level-of-detail scale %.4f)", g_gameLod);
    g_wroteLod = false;
}

// (0.1.46) Frame pacing (the user: "still jittery" with F7 on again): every 10 s while the game runs (0.1.47: 6 lines):
// the game's frames (this tick, after the world's update), their mean and worst time, how many took over 1.5x the
// mean, the game's own 6-frame mean (0x52CD348, 30 Hz frames), and what LC2Hook has on that costs frames: the draw
// distance and the flagged entities it scaled. A run with Extended draw distance turned off and on shows its cost.
LARGE_INTEGER g_qpcFrequency{}, g_lastFrame{};
double g_pacingSum = 0.0, g_pacingWorst = 0.0;
std::vector<float> g_pacingFrames;
ULONGLONG g_pacingSince = 0;
int g_pacingLines = 0;
void FramePacing(bool paused) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (paused || g_pacingLines >= 6 || !g_qpcFrequency.QuadPart) {   // (0.1.47: the first minute only)
        g_lastFrame.QuadPart = 0;
        return;
    }
    if (g_lastFrame.QuadPart) {
        const double ms = double(now.QuadPart - g_lastFrame.QuadPart) * 1000.0 / double(g_qpcFrequency.QuadPart);
        if (ms < 1000.0) {   // (a load, a pause: not a frame)
            g_pacingFrames.push_back(float(ms));
            g_pacingSum += ms;
            g_pacingWorst = std::max(g_pacingWorst, ms);
        }
    }
    g_lastFrame = now;
    const ULONGLONG tick = GetTickCount64();
    if (!g_pacingSince) g_pacingSince = tick;
    if (tick - g_pacingSince < 10000) return;
    g_pacingSince = tick;
    if (g_pacingFrames.size() > 10) {
        const double mean = g_pacingSum / double(g_pacingFrames.size());
        int spikes = 0;
        for (float f : g_pacingFrames)
            if (f > 1.5 * mean) ++spikes;
        float gameFrame = 0.0f;
        ReadFloat(reinterpret_cast<const float*>(Game::At(kGameFrameTime)), gameFrame);
        ++g_pacingLines;
        char distance[32];
        if (g_far.load()) std::snprintf(distance, sizeof(distance), "x%.1f", DrawDistanceFactor());
        else std::snprintf(distance, sizeof(distance), "the game's");
        Log::Writef("Frame pacing: %zu frames in 10 s, mean %.2f ms (%.1f fps), worst %.2f ms, %d over 1.5x the mean; the game's "
                    "own 6-frame mean now %.2f ms; draw distance %s, depth of field and motion blur %s, %u flagged entities "
                    "scaled",
                    g_pacingFrames.size(), mean, 1000.0 / mean, g_pacingWorst, spikes, gameFrame * 1000.0f / 30.0f, distance,
                    g_dof.load() ? "the game's" : "off", g_cullScaled.exchange(0));
        const std::uint32_t samples = g_propSamples.exchange(0), nodes = g_propNodes.exchange(0),
                            flagged = g_propFlagged.exchange(0);
        Log::Writef("Frame pacing:   props' LOD trees sampled %u times: %u of %u nodes flagged \"at least x1\"; their scale "
                    "argument %.4f (given / %.1f), their in-use read %.4f",
                    samples, flagged, nodes, g_propScale.load(), DrawDistanceFactor(), g_propInUse);
    }
    g_pacingFrames.clear();
    g_pacingSum = g_pacingWorst = 0.0;
}

template <typename T> bool ReadAt(std::uintptr_t address, T& out) {
    __try {
        out = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// (0.1.50) The radial introduction's scale, and a line when its entries or the scale change (8 at most a run): how many
// objects the level introduces by distance, how many are in now, and their own distances.
void TickRadialIntros() {
    const float factor = DrawDistanceFactor();
    g_introScaleSq = factor * factor;
    if (g_radialLogs >= 8) return;
    std::uintptr_t manager = 0;
    std::uint16_t count = 0;
    if (!ReadAt(Game::At(kRadialManager), manager) || !manager || !ReadAt(manager + kRadialCount, count) || !count ||
        count > kRadialMaxEntries)
        return;
    if (count == g_radialLoggedCount && factor == g_radialLoggedFactor) return;
    if (g_radialLoggedCount && factor == g_radialLoggedFactor &&
        (count > g_radialLoggedCount ? count - g_radialLoggedCount : g_radialLoggedCount - count) * 10 < g_radialLoggedCount)
        return;   // (a few entries more or fewer: not worth a line)
    std::uint32_t in = 0, read = 0;
    float nearest = 1e30f, farthest = 0.0f, slackMin = 1e30f, slackMax = -1e30f;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uintptr_t entry = manager + kRadialFirst + std::uintptr_t(i) * kRadialEntry;
        std::uint8_t introduced = 0;
        float introduce = 0.0f, remove = 0.0f;
        if (!ReadAt(entry + 0x10, introduced) || !ReadAt(entry + 0x2C, introduce) || !ReadAt(entry + 0x30, remove)) break;
        if (!std::isfinite(introduce) || !std::isfinite(remove) || introduce < 0.0f || remove < 0.0f) continue;
        ++read;
        if (introduced) ++in;
        const float a = std::sqrt(introduce), b = std::sqrt(remove);
        nearest = std::min(nearest, a);
        farthest = std::max(farthest, a);
        slackMin = std::min(slackMin, b - a);
        slackMax = std::max(slackMax, b - a);
    }
    if (!read) return;
    ++g_radialLogs;
    g_radialLoggedCount = count;
    g_radialLoggedFactor = factor;
    Log::Writef("Draw distance: the level introduces %u objects by distance, %u in now; their introduction distances "
                "%.1f - %.1f m, removed %.1f - %.1f m past them; x%.1f (%.1f - %.1f m)",
                read, in, nearest / 100.0f, farthest / 100.0f, slackMin / 100.0f, slackMax / 100.0f, factor,
                nearest * factor / 100.0f, farthest * factor / 100.0f);
}

// The game's thread (Features' ticks: after the world's update, and from the paused loop)
void Tick(bool paused) {
    if (g_effectsAvailable) TickEffects();
    if (g_drawDistanceAvailable) {
        TickDrawDistance();
        if (g_radial) TickRadialIntros();
    }
    FramePacing(paused);
}

bool WriteCode(std::uintptr_t at, const std::uint8_t* bytes, std::size_t size) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), size, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(reinterpret_cast<void*>(at), bytes, size);
    VirtualProtect(reinterpret_cast<void*>(at), size, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), size);
    return true;
}

// (0.1.50) The radial introduction's two tests sent to LC2Hook's copies of them (their stubs in a page of their own):
//   introduce: movss xmm0, [esi+edi+0x2C]; mulss xmm0, [g_introScaleSq]; comiss xmm0, xmm3; jmp 0x71162C (its jb)
//   remove:    movss xmm0, [esi+edi+0x30]; mulss xmm0, [g_introScaleSq]; comiss xmm3, xmm0; jmp 0x71186C (its jbe)
// (the removal's copy uses xmm0, which the game's code writes before it reads it again after that test, both ways)
bool PatchRadialIntros() {
    auto* stubs = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!stubs) return false;
    const std::uint32_t scale = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&g_introScaleSq));
    std::uint8_t* s = stubs;
    auto put = [&](std::initializer_list<std::uint8_t> bytes) {
        for (const std::uint8_t b : bytes) *s++ = b;
    };
    auto put32 = [&](std::uint32_t value) {
        std::memcpy(s, &value, 4);
        s += 4;
    };
    auto jumpTo = [&](std::uintptr_t target) {
        *s++ = 0xE9;
        put32(static_cast<std::uint32_t>(target - (reinterpret_cast<std::uintptr_t>(s) + 4)));
    };
    std::uint8_t* introduce = s;
    put({0xF3, 0x0F, 0x10, 0x44, 0x3E, 0x2C, 0xF3, 0x0F, 0x59, 0x05});
    put32(scale);
    put({0x0F, 0x2F, 0xC3});
    jumpTo(Game::At(kRadialIntroduceBack));
    std::uint8_t* remove = s;
    put({0xF3, 0x0F, 0x10, 0x44, 0x3E, 0x30, 0xF3, 0x0F, 0x59, 0x05});
    put32(scale);
    put({0x0F, 0x2F, 0xD8});
    jumpTo(Game::At(kRadialRemoveBack));
    FlushInstructionCache(GetCurrentProcess(), stubs, 64);
    auto jumpFrom = [](std::uintptr_t at, const std::uint8_t* to, std::size_t size) {
        std::uint8_t code[9] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90};
        const std::uint32_t distance = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(to) - (at + 5));
        std::memcpy(code + 1, &distance, 4);
        return WriteCode(at, code, size);
    };
    g_introScaleSq = 1.0f;
    const std::uintptr_t introduceAt = Game::At(kRadialIntroduceTest), removeAt = Game::At(kRadialRemoveTest);
    std::uint8_t savedIntroduce[9], savedRemove[5];
    std::memcpy(savedIntroduce, reinterpret_cast<const void*>(introduceAt), sizeof(savedIntroduce));
    std::memcpy(savedRemove, reinterpret_cast<const void*>(removeAt), sizeof(savedRemove));
    if (!jumpFrom(introduceAt, introduce, 9)) {
        VirtualFree(stubs, 0, MEM_RELEASE);
        return false;
    }
    if (!jumpFrom(removeAt, remove, 5)) {
        WriteCode(introduceAt, savedIntroduce, sizeof(savedIntroduce));
        VirtualFree(stubs, 0, MEM_RELEASE);
        return false;
    }
    return true;
}
}  // namespace

void Init() {
    g_dof = Settings::GetBool(L"Camera", L"DepthOfField", true);
    g_far = Settings::GetBool(L"World", L"ExtendedDrawDistance", false);
    float distance = Settings::GetFloat(L"World", L"DrawDistance", 4.0f);
    if (!std::isfinite(distance)) distance = 4.0f;
    g_drawDistance = std::clamp(distance, kMinDrawDistance, kMaxDrawDistance);
    if (!Features::GameThreadAvailable()) {
        g_status = "the game's thread is not reached";
        Log::Write("Depth of field / draw distance: unavailable: the game's thread is not reached");
        return;
    }
    {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(Game::Base());
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(Game::Base() + dos->e_lfanew);
        g_imageStart = Game::Base();
        g_imageEnd = Game::Base() + nt->OptionalHeader.SizeOfImage;
    }
    // 0x6498C0: the device manager while it is made ([0x328DD84] == 1)
    static const std::uint16_t kDeviceManager[] = {0xA1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x48, 0x74, 0x03, 0x33, 0xC0, 0xC3,
                                                   0xA1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xC3};
    // the lens builder: its settings' enableMotionBlur (+0x4D) 0 -> the frame's "no motion blur" (+0x20D0)
    static const std::uint16_t kBuilderBlur[] = {0x8B, 0x10, 0x8B, 0xC8, 0x8B, 0x42, 0x14, 0xFF, 0xD0, 0x80, 0x78, 0x4D, 0x00,
                                                 0x75, 0x07, 0xC6, 0x87, 0xD0, 0x20, 0x00, 0x00, 0x01, 0x80};
    // ... its depth of field quality (+0x74) 0 -> the depth of field amounts zeroed
    static const std::uint16_t kBuilderDof[] = {0x8B, 0x10, 0x8B, 0xC8, 0x8B, 0x42, 0x14, 0xFF, 0xD0, 0x83, 0x78, 0x74, 0x00,
                                                0x75, 0x1E, 0xC7, 0x87, 0xB8, 0x21, 0x00, 0x00, 0x00};
    // the lens draw: the depth of field quality again
    static const std::uint16_t kDrawDof[] = {0x8B, 0x10, 0x8B, 0xC8, 0x8B, 0x42, 0x14, 0xFF, 0xD0, 0x83, 0x78, 0x74, 0x00};
    // the settings overview: +0x74 "DOFQuality", +0x4D "EnableMotionBlur"
    static const std::uint16_t kOverviewDof[] = {0x8B, 0x73, 0x74, 0x68, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    static const std::uint16_t kOverviewBlur[] = {0x8A, 0x5F, 0x4D, 0x68, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    static const std::uint16_t kDofName[] = {0x44, 0x4F, 0x46, 0x51, 0x75, 0x61, 0x6C, 0x69, 0x74, 0x79, 0x00};
    static const std::uint16_t kBlurName[] = {0x45, 0x6E, 0x61, 0x62, 0x6C, 0x65, 0x4D, 0x6F, 0x74, 0x69, 0x6F, 0x6E, 0x42, 0x6C,
                                              0x75, 0x72, 0x00};
    const bool effects =
        Game::Matches(kDeviceManagerOf, kDeviceManager, std::size(kDeviceManager)) &&
        Game::Points(0x6498C1, kDeviceManagerReady) && Game::Points(0x6498CC, kDeviceManagerPtr) &&
        CallsTo(kLensBuilderBlurCall, kDeviceManagerOf) && Game::Matches(0xA68AE1, kBuilderBlur, std::size(kBuilderBlur)) &&
        CallsTo(kLensBuilderDofCall, kDeviceManagerOf) && Game::Matches(0xA69182, kBuilderDof, std::size(kBuilderDof)) &&
        CallsTo(kLensDrawDofCall, kDeviceManagerOf) && Game::Matches(0xA62974, kDrawDof, std::size(kDrawDof)) &&
        Game::Matches(kSettingsOverviewDof, kOverviewDof, std::size(kOverviewDof)) && Game::Points(0x649670, kDofQualityName) &&
        Game::Matches(kDofQualityName, kDofName, std::size(kDofName)) &&
        Game::Matches(kSettingsOverviewBlur, kOverviewBlur, std::size(kOverviewBlur)) && Game::Points(0x649771, kMotionBlurName) &&
        Game::Matches(kMotionBlurName, kBlurName, std::size(kBlurName));
    // (0.1.45, 0.1.41's) the device manager's init: g_settingsLODScale (and its in-use copy) = (1 << (4 - LODBias)) x 0.25
    static const std::uint16_t kLodFromSettings[] = {
        0xB9, 0x04, 0x00, 0x00, 0x00, 0x2B, 0x8B, 0x9C, 0x00, 0x00, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xD3, 0xE0,
        0x66, 0x0F, 0x6E, 0xC0, 0x0F, 0x5B, 0xC0, 0xF3, 0x0F, 0x59, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x11,
        0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x11, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    // (0.1.45) the entity cull (thiscall, ret 0xC) and the entity LOD distance (ret 8): their starts (the state's mask
    // +0x24 / +0x28), the flags (+0x94 >> 4: 1 at most x1, 2 at least x1) clamping the in-use scale, x the state's +0x30
    static const std::uint16_t kEntityCullHead[] = {0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x7D, 0x08, 0x8B, 0x46, 0x78,
                                                    0x23, 0x47, 0x24, 0x3B, 0x47, 0x28, 0x0F, 0x85, 0xF4, 0x00};
    static const std::uint16_t kEntityCullScale[] = {
        0x8B, 0x86, 0x94, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x1D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x10, 0x0D, 0xFFFF,
        0xFFFF, 0xFFFF, 0xFFFF, 0xC1, 0xE8, 0x04, 0x24, 0x03, 0xF6, 0x86, 0x90, 0x00, 0x00, 0x00, 0x01, 0x0F, 0x84, 0x97, 0x00,
        0x00, 0x00, 0xA8, 0x01, 0x74, 0x08, 0x0F, 0x2F, 0xD9, 0x76, 0x03, 0x0F, 0x28, 0xD9, 0xA8, 0x02, 0x74, 0x07, 0x0F, 0x28,
        0xC1, 0xF3, 0x0F, 0x5F, 0xD8, 0xF3, 0x0F, 0x59, 0x5F, 0x30};
    static const std::uint16_t kEntityLodHead[] = {0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x7D, 0x08, 0x8B, 0x46, 0x78,
                                                   0x23, 0x47, 0x24};
    static const std::uint16_t kEntityLodScale[] = {
        0x8B, 0x86, 0x94, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x1D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x10, 0x0D, 0xFFFF,
        0xFFFF, 0xFFFF, 0xFFFF, 0xC1, 0xE8, 0x04, 0x24, 0x03, 0xA8, 0x01, 0x74, 0x08, 0x0F, 0x2F, 0xD9, 0x76, 0x03, 0x0F, 0x28,
        0xD9, 0xA8, 0x02, 0x74, 0x07, 0x0F, 0x28, 0xC1, 0xF3, 0x0F, 0x5F, 0xD8, 0xF3, 0x0F, 0x59, 0x5F};
    // (0.1.44) GetDistanceToLight (the light's virtual +0xC8) and its one call in the light update, with the record's
    // fade switch +0xDC, fade length +0xE4 and distance +0xE0 read after it
    static const std::uint16_t kLightDistanceCode[] = {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x85, 0xC9, 0x74, 0x0F, 0x8B, 0x01, 0xFF,
                                                       0x75, 0x0C, 0x8B};
    static const std::uint16_t kLightFade[] = {
        0x0F, 0x84, 0xC4, 0x00, 0x00, 0x00, 0x80, 0xBE, 0xDC, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x84, 0xA0, 0x00, 0x00, 0x00, 0x8D, 0x45,
        0xA0, 0x50, 0xFF, 0x75, 0xF4, 0xE8, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xD9, 0x5D, 0xDC, 0xF3, 0x0F, 0x10, 0xA6, 0xE4, 0x00,
        0x00, 0x00, 0xF3, 0x0F, 0x10, 0x9E, 0xE0, 0x00, 0x00, 0x00, 0x0F, 0x28, 0xC4, 0xF3, 0x0F, 0x59, 0x05, 0xFFFF, 0xFFFF,
        0xFFFF, 0xFFFF, 0x8A, 0x86, 0xDD, 0x00, 0x00, 0x00, 0x0F, 0x57, 0xD2, 0xF3, 0x0F, 0x10, 0xD0, 0x0F, 0x28, 0xC3, 0xF3, 0x0F,
        0x59, 0x05, 0xFFFF};
    // (0.1.44) UpdateDistToCameras: its start, its loop (the cameras' positions +0x100, 0x140 apart; the distances from
    // the instance's +0x50); the sleep test reading them against the data's +0x54 x 1.3
    static const std::uint16_t kEmitterHead[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B,
                                                 0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04};
    static const std::uint16_t kEmitterLoop[] = {0x0F, 0x28, 0x5D, 0xF0, 0x8D, 0x86, 0x00, 0x01, 0x00, 0x00, 0x83, 0xC1, 0x50, 0x8D,
                                                 0x9B, 0x00, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x7E, 0x00, 0x66, 0x0F, 0xD6, 0x45, 0xF0,
                                                 0xF3, 0x0F, 0x7E};
    static const std::uint16_t kEmitterSleep[] = {0x8B, 0x55, 0x10, 0xF3, 0x0F, 0x10, 0x46, 0x54, 0xF3, 0x0F, 0x59, 0x05, 0xFFFF,
                                                  0xFFFF, 0xFFFF, 0xFFFF, 0x33, 0xC0, 0x85, 0xD2, 0x7E, 0x10, 0x83, 0xC1, 0x50, 0x0F,
                                                  0x2F, 0x01, 0x77, 0xB0, 0x40, 0x83, 0xC1, 0x04, 0x3B, 0xC2, 0x7C, 0xF3, 0x5F};
    static const std::uint16_t kLodEachFrame[] = {0xF3, 0x0F, 0x10, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x56, 0xF3, 0x0F,
                                                  0x11, 0x05, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x10, 0x05, 0xFFFF};
    // the scene entities' distance cull: the distance x the in-use copy x the view's scale
    static const std::uint16_t kCullScale[] = {0xF3, 0x0F, 0x10, 0x1D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x59, 0x5A,
                                               0x34, 0x0F, 0x59, 0xD2};
    bool lod = Game::Matches(kDeviceInitLodScale, kLodFromSettings, std::size(kLodFromSettings)) &&
                     Game::Points(0x63153D, kQuarter) && Game::Points(0x631545, kSettingsLodScale) &&
                     Game::Points(0x63154D, kSettingsLodScaleInUse) &&
                     Game::Matches(kLodScaleEachFrame, kLodEachFrame, std::size(kLodEachFrame)) &&
                     Game::Points(0xA5190D, kSettingsLodScale) && Game::Points(0xA51916, kSettingsLodScaleInUse) &&
                     Game::Matches(kDistanceCullScale, kCullScale, std::size(kCullScale)) &&
                     Game::Points(0x67CA9D, kSettingsLodScaleInUse);
    if (effects) g_deviceManager = reinterpret_cast<DeviceManagerFn>(Game::At(kDeviceManagerOf));
    if (lod) g_lodScale = reinterpret_cast<float*>(Game::At(kSettingsLodScale));
    // (0.1.45) the entities kept from the level-of-detail option
    bool entities = false;
    if (lod && Game::Matches(kEntityCull, kEntityCullHead, std::size(kEntityCullHead)) &&
        Game::Matches(0x67D866, kEntityCullScale, std::size(kEntityCullScale)) && Game::Points(0x67D870, kSettingsLodScaleInUse) &&
        Game::Matches(kEntityLod, kEntityLodHead, std::size(kEntityLodHead)) &&
        Game::Matches(0x67DA13, kEntityLodScale, std::size(kEntityLodScale)) && Game::Points(0x67DA1D, kSettingsLodScaleInUse) &&
        CallsTo(0x67BFC6, kEntityCull) && CallsTo(0x67CE7B, kEntityLod)) {
        void* cull = reinterpret_cast<void*>(Game::At(kEntityCull));
        void* lodDistance = reinterpret_cast<void*>(Game::At(kEntityLod));
        entities = MH_CreateHook(cull, reinterpret_cast<void*>(&HookEntityCull), reinterpret_cast<void**>(&g_originalEntityCull)) ==
                       MH_OK &&
                   MH_CreateHook(lodDistance, reinterpret_cast<void*>(&HookEntityLod),
                                 reinterpret_cast<void**>(&g_originalEntityLod)) == MH_OK &&
                   MH_EnableHook(cull) == MH_OK && MH_EnableHook(lodDistance) == MH_OK;
        if (!entities) {
            MH_RemoveHook(cull);
            MH_RemoveHook(lodDistance);
        }
    }
    // (0.1.48) the props' LOD tree: its start, its in-use read (patched to LC2Hook's copy), the flags' clamps x the scale
    // argument (+0x18 of its frame), its call from the model draw
    static const std::uint16_t kPropLodHead[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55, 0x8B,
                                                 0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC};
    static const std::uint16_t kPropLodRead[] = {0xF3, 0x0F, 0x10, 0x1D, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xF3, 0x0F, 0x7E, 0x04,
                                                 0xCF, 0x8A, 0x44, 0xCF};
    static const std::uint16_t kPropLodClamp[] = {0x74, 0x08, 0x0F, 0x2F, 0xDE, 0x76, 0x03, 0x0F, 0x28, 0xDE, 0xF6, 0x45, 0xFF, 0x02,
                                                  0x74, 0x0B, 0x0F, 0x57, 0xC0, 0xF3, 0x0F, 0x10, 0xC6, 0xF3, 0x0F, 0x5F, 0xD8, 0xF3,
                                                  0x0F, 0x59, 0x5B, 0x18, 0x0F, 0x2F, 0xDE, 0x76, 0x21, 0xF3, 0x0F, 0x10};
    bool props = false;
    if (lod && Game::Matches(kPropLodTree, kPropLodHead, std::size(kPropLodHead)) &&
        Game::Matches(kPropLodInUse, kPropLodRead, std::size(kPropLodRead)) && Game::Points(0x5FFEEA, kSettingsLodScaleInUse) &&
        Game::Matches(0x5FFF5B, kPropLodClamp, std::size(kPropLodClamp)) && CallsTo(kPropLodCall, kPropLodTree)) {
        void* target = reinterpret_cast<void*>(Game::At(kPropLodTree));
        props = MH_CreateHook(target, reinterpret_cast<void*>(&HookPropLod), reinterpret_cast<void**>(&g_originalPropLod)) ==
                    MH_OK &&
                MH_EnableHook(target) == MH_OK;
        if (props) {   // its in-use read: LC2Hook's copy (the 4-byte address in the instruction)
            g_propInUse = 1.0f;
            const std::uint32_t address = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&g_propInUse));
            auto* at = reinterpret_cast<std::uint8_t*>(Game::At(0x5FFEEA));
            DWORD old = 0;
            if (VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old)) {
                std::memcpy(at, &address, 4);
                VirtualProtect(at, 4, old, &old);
                FlushInstructionCache(GetCurrentProcess(), at, 4);
            } else {
                MH_DisableHook(target);
                MH_RemoveHook(target);
                props = false;
            }
        } else {
            MH_RemoveHook(target);
        }
    }
    // (0.1.50) the level's radial introduction: its two distance tests (from the introduction test's "forced" check to
    // the introduce call's arguments; from the removal test's "forced" check to the handle's read), their calls
    static const std::uint16_t kIntroduceTest[] = {0x80, 0x7B, 0x0C, 0x00, 0x75, 0x0F, 0xF3, 0x0F, 0x10, 0x44, 0x3E, 0x2C, 0x0F,
                                                   0x2F, 0xC3, 0x0F, 0x82, 0x31, 0x03, 0x00, 0x00, 0x8B, 0x44, 0x3E, 0x28, 0x8D,
                                                   0x4D, 0xF4, 0x51, 0x8D, 0x4D, 0xDB, 0x51, 0xFF, 0x30};
    static const std::uint16_t kRemoveTest[] = {0x80, 0x7B, 0x0C, 0x00, 0x0F, 0x85, 0xFC, 0x00, 0x00, 0x00, 0x0F, 0x2F, 0x5C,
                                                0x3E, 0x30, 0x0F, 0x86, 0xF1, 0x00, 0x00, 0x00, 0x8B, 0x4C, 0x3E, 0x20};
    static const std::uint16_t kRadialHead[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF0, 0x83, 0xC4, 0x04, 0x55,
                                                0x8B, 0x6B, 0x04, 0x89, 0x6C, 0x24, 0x04, 0x8B, 0xEC, 0x81, 0xEC, 0x48, 0x01,
                                                0x00, 0x00, 0x83, 0x7B, 0x08, 0x00, 0x0F, 0x31, 0x56, 0x57, 0x8B, 0x3D, 0xFFFF,
                                                0xFFFF, 0xFFFF, 0xFFFF};
    if (lod && Game::Matches(kRadialIntros, kRadialHead, std::size(kRadialHead)) && Game::Points(0x711276, kRadialManager) &&
        Game::Matches(0x71161D, kIntroduceTest, std::size(kIntroduceTest)) &&
        Game::Matches(0x71185D, kRemoveTest, std::size(kRemoveTest)) && CallsTo(0x71164D, kRadialIntroduce) &&
        CallsTo(0x7118B4, kRadialRemove))
        g_radial = PatchRadialIntros();
    // (0.1.44) the lights' and the effects' own distance tests
    bool lights = false, emitters = false;
    if (lod) {
        if (Game::Matches(kLightDistance, kLightDistanceCode, std::size(kLightDistanceCode)) &&
            Game::Matches(0x72316A, kLightFade, std::size(kLightFade)) && CallsTo(0x723184, kLightDistance)) {
            void* target = reinterpret_cast<void*>(Game::At(kLightDistance));
            lights = MH_CreateHook(target, reinterpret_cast<void*>(&HookLightDistance),
                                   reinterpret_cast<void**>(&g_originalLightDistance)) == MH_OK &&
                     MH_EnableHook(target) == MH_OK;
            if (!lights) MH_RemoveHook(target);
        }
        if (Game::Matches(kEmitterCameraDistances, kEmitterHead, std::size(kEmitterHead)) &&
            Game::Matches(0x6632FD, kEmitterLoop, std::size(kEmitterLoop)) &&
            Game::Matches(0x668158, kEmitterSleep, std::size(kEmitterSleep)) && CallsTo(0x66821B, kEmitterCameraDistances) &&
            CallsTo(0x66822B, kEmitterSleepTest)) {
            void* target = reinterpret_cast<void*>(Game::At(kEmitterCameraDistances));
            emitters = MH_CreateHook(target, reinterpret_cast<void*>(&HookEmitterDistances),
                                     reinterpret_cast<void**>(&g_originalEmitterDistances)) == MH_OK &&
                       MH_EnableHook(target) == MH_OK;
            if (!emitters) MH_RemoveHook(target);
        }
    }
    g_effectsAvailable = effects;
    g_drawDistanceAvailable = lod;
    g_status.clear();
    if (!effects) g_status = "LC2.exe differs at the lens effects (0x6498C0, 0xA67A90, 0xA628F0; another build?)";
    if (!lod) {
        if (!g_status.empty()) g_status += "; ";
        g_status += "LC2.exe differs at the level-of-detail scale (0x6314D0, 0xA518C0, 0x67C9E0; another build?)";
    }
    QueryPerformanceFrequency(&g_qpcFrequency);
    if (effects || lod) Features::AddGameThreadTick(&Tick);
    if (effects)
        Log::Writef("F7 (depth of field and motion blur): ready (the device manager's settings: depth of field quality +0x74, "
                    "motion blur +0x4D, read by the lens builder 0xA67A90 and the lens draw 0xA628F0 each frame)%s",
                    g_dof.load() ? "" : "; off (LC2Hook.ini)");
    else
        Log::Write("F7 (depth of field and motion blur): unavailable: " + g_status);
    if (lod)
        Log::Writef("Extended draw distance: ready (the engine's level-of-detail scale 0xE42674; the entities kept from it %s; "
                    "the props' LOD and cut-off %s; the lights' distance fade %s; the particle emitters' sleep distance %s; "
                    "the level's objects made and deleted by distance %s)%s",
                    entities ? "too (their cull 0x67D810 / 0x67D9B0 given the state's scale / Draw distance)"
                             : "NOT (LC2.exe differs at 0x67D810 / 0x67D9B0)",
                    props ? "too (IMFLodTree::Evaluate 0x5FFE90: its scale / Draw distance, its in-use read the game's own)"
                          : "NOT (LC2.exe differs at 0x5FFE90 / 0x5FFEE6)",
                    lights ? "too (GetDistanceToLight 0x704030)" : "NOT (LC2.exe differs at 0x704030 / 0x72316A)",
                    emitters ? "too (UpdateDistToCameras 0x663250)" : "NOT (LC2.exe differs at 0x663250 / 0x668158)",
                    g_radial ? "too (the radial introduction's tests 0x711623 / 0x711867 x Draw distance squared)"
                             : "NOT (LC2.exe differs at 0x711250)",
                    g_far.load() ? "; on (LC2Hook.ini)" : "");
    else
        Log::Write("Extended draw distance: unavailable: " + g_status);
}

bool EffectsAvailable() { return g_effectsAvailable; }
bool DepthOfFieldEnabled() { return g_dof.load(std::memory_order_relaxed); }
void SetDepthOfFieldEnabled(bool on) {
    if (!g_effectsAvailable) return;
    g_dof = on;
    Settings::SetBool(L"Camera", L"DepthOfField", on);
}

bool DrawDistanceAvailable() { return g_drawDistanceAvailable; }
bool ExtendedDrawDistance() { return g_far.load(std::memory_order_relaxed); }
void SetExtendedDrawDistance(bool on) {
    if (!g_drawDistanceAvailable) return;
    g_far = on;
    Settings::SetBool(L"World", L"ExtendedDrawDistance", on);
}
float DrawDistance() { return g_drawDistance.load(std::memory_order_relaxed); }
void SetDrawDistance(float value) {
    if (!std::isfinite(value)) return;
    g_drawDistance = std::clamp(value, kMinDrawDistance, kMaxDrawDistance);
    Settings::SetFloat(L"World", L"DrawDistance", g_drawDistance.load());
}

std::string Status() {
    if (!g_effectsAvailable && !g_drawDistanceAvailable) return g_status;
    char text[160];
    std::snprintf(text, sizeof(text), "depth of field and motion blur %s, draw distance %s",
                  !g_effectsAvailable ? "unavailable" : g_dof.load() ? "the game's" : "off",
                  !g_drawDistanceAvailable ? "unavailable" : g_far.load() ? "extended" : "the game's");
    std::string out = text;
    if (g_far.load() && g_drawDistanceAvailable) {
        std::snprintf(text, sizeof(text), " (x%.1f)", g_drawDistance.load());
        out += text;
    }
    return out;
}
}  // namespace Render
