#include "lightcapture.h"

#include "features.h"
#include "game.h"
#include "log.h"
#include "settings.h"

#include <MinHook.h>
#include <d3d11.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// What the game's material shaders read (Temple of Osiris' DXBC; the Suite's docs\materials.md, 2.0.226 - 2.0.228):
//   SceneBuffer (b2, 1536 bytes): float4 rows: 9 FogParams, 10 __CameraPosition, 25 FogParams2, 26 FogParams3,
//     27 GlobalAmbient (the sky's ambient), 28 - 43 GlobalParams[16] (38: the ground's ambient; 38.w the eyes' bounce
//     light; 39 - 41: world -> view, by row, the translation in w), 44 ViewToFogH, 72 - 74 UnitRimData[3] (72 the color,
//     74: front strength, rim strength, front exponent, rim exponent), 94 ColorSSAO, 95 GlobalFogColor.
//   MaterialBuffer (b3): the material's constants (its MaterialParams).
//   IrradianceBuffer (b6, 128 bytes): the ambient harmonics (Red0, Red1, Green0, Green1, Blue0, Blue1, Base, Constant).
//   cbTiledLighting (b7): its first row: the local lights' count, the directional lights' count, the tiles across / down.
//   LightDataBuffer (t53): 352-byte records (STiledLightData: position, segment length, direction, min shadow specular,
//     attenuation, spot, intensity, color, shadow fade, ..., Lambert weights, specular strength, ..., type); positions and
//     directions in view space.
//   The attenuation texture (t44): 256 texels a row, the curve in the shaders' blue (B8G8R8A8: byte 0).
namespace LightCapture {
namespace {
using PSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11PixelShader*, ID3D11ClassInstance* const*, UINT);
using CreatePixelShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
PSSetShaderFn g_psSetShader = nullptr;
CreatePixelShaderFn g_createPixelShader = nullptr;

bool g_enabled = false, g_early = false;
ID3D11Device* g_device = nullptr;
constexpr UINT kBuffers = 14;

// (0.1.6) What a draw reads, asked of the context when it is needed (PSGet* / OMGetRenderTargets: references held, so
// nothing the game has released since is touched; 0.1.5 kept the pointers its PSSet* calls passed).
struct Bound {
    ID3D11Buffer* cb[kBuffers]{};
    ID3D11ShaderResourceView* srv[16]{};
    ID3D11ShaderResourceView* lights = nullptr;    // t53
    ID3D11ShaderResourceView* falloff = nullptr;   // t44
    ID3D11RenderTargetView* target = nullptr;
    void Read(ID3D11DeviceContext* c, bool views, bool target0) {
        c->PSGetConstantBuffers(0, kBuffers, cb);
        c->PSGetShaderResources(53, 1, &lights);
        c->PSGetShaderResources(44, 1, &falloff);
        if (views) c->PSGetShaderResources(0, 16, srv);
        if (target0) c->OMGetRenderTargets(1, &target, nullptr);
    }
    ~Bound() {
        for (auto* b : cb)
            if (b) b->Release();
        for (auto* v : srv)
            if (v) v->Release();
        if (lights) lights->Release();
        if (falloff) falloff->Release();
        if (target) target->Release();
    }
};

// ---- the pixel shaders: their DXBC checksum (bytes 4 - 19) and code, by the interface the game was given
enum class Kind : std::uint8_t { Other, Head, Body, Clothes, Gear, Eyes, Hair };
struct Known {
    std::uint32_t sum[4];
    Kind kind;
    const char* name;
};
// (0.1.8) Every variant of Lara Traditional's (lc2_costume_lara_default) pixel shader libraries: a library holds up to 16
// variants (slot bit 1: the directional light's shadow map; bit 2: the drawable's fade; bit 3: other code); 0.1.6 - 0.1.7
// knew variant 0 of six composites alone (her eyes' and hair's never matched).
struct Variant {
    std::uint32_t sum[4];
    int lib, variant;
    const char* label;
};
constexpr Variant kLaraVariants[] = {
#include "lara_shaders.inc"
};
constexpr int kVariantCount = int(sizeof(kLaraVariants) / sizeof(kLaraVariants[0]));
Kind KindOfLib(int lib) {
    switch (lib) {
        case 7006: return Kind::Head;
        case 7000: return Kind::Body;
        case 7003: return Kind::Clothes;
        case 6919: return Kind::Gear;
        case 2466: case 2468: case 2470: return Kind::Eyes;
        case 7934: case 2473: case 2474: return Kind::Hair;
        default: return Kind::Other;
    }
}
// her shaders lit by the light records (t53): the tiled ones (pass 3: cbTiledLighting b7, the tiles' lists) and the
// forward ones (passes 4 and 8: their own list in LightBuffer b4)
bool LitByRecords(int lib) {
    return lib == 2468 || lib == 7934 || lib == 2473 || lib == 2474 || lib == 2504 || lib == 2506 || lib == 2518 || lib == 2520;
}
bool TiledLib(int lib) { return lib == 2468 || lib == 7934; }
struct ShaderInfo {
    std::uint32_t sum[4]{};
    Kind kind = Kind::Other;
    int variant = -1;   // (0.1.8) its index in kLaraVariants
    std::vector<std::uint8_t> code;
};
std::mutex g_shaderLock;
std::unordered_map<ID3D11PixelShader*, ShaderInfo> g_shaders;
std::size_t g_shaderBytes = 0;
// the shader set (render thread)
std::uint32_t g_psSum[4]{};
Kind g_kind = Kind::Other;
int g_variant = -1;       // (0.1.8)
bool g_psKnown = false;   // (made before the hook: its code unknown)
std::uint32_t g_variantDraws[kVariantCount]{};
bool g_variantLogged[kVariantCount]{};

HRESULT STDMETHODCALLTYPE HookCreatePixelShader(ID3D11Device* device, const void* code, SIZE_T bytes, ID3D11ClassLinkage* linkage,
                                                ID3D11PixelShader** shader) {
    const HRESULT hr = g_createPixelShader(device, code, bytes, linkage, shader);
    if (SUCCEEDED(hr) && shader && *shader && code && bytes >= 20) {
        ShaderInfo info;
        std::memcpy(info.sum, static_cast<const std::uint8_t*>(code) + 4, sizeof(info.sum));
        for (int v = 0; v < kVariantCount; ++v)
            if (std::memcmp(kLaraVariants[v].sum, info.sum, sizeof(info.sum)) == 0) {
                info.variant = v;
                info.kind = KindOfLib(kLaraVariants[v].lib);
            }
        info.code.assign(static_cast<const std::uint8_t*>(code), static_cast<const std::uint8_t*>(code) + bytes);
        std::lock_guard<std::mutex> guard(g_shaderLock);
        auto& slot = g_shaders[*shader];
        g_shaderBytes += bytes;
        g_shaderBytes -= slot.code.size();
        slot = std::move(info);
    }
    return hr;
}
void STDMETHODCALLTYPE HookPSSetShader(ID3D11DeviceContext* c, ID3D11PixelShader* shader, ID3D11ClassInstance* const* instances, UINT count) {
    {
        std::lock_guard<std::mutex> guard(g_shaderLock);
        const auto it = shader ? g_shaders.find(shader) : g_shaders.end();
        g_psKnown = it != g_shaders.end();
        if (g_psKnown) {
            std::memcpy(g_psSum, it->second.sum, sizeof(g_psSum));
            g_kind = it->second.kind;
            g_variant = it->second.variant;
        } else {
            std::memset(g_psSum, 0, sizeof(g_psSum));
            g_kind = Kind::Other;
            g_variant = -1;
        }
    }
    g_psSetShader(c, shader, instances, count);
}

// ---- staging copies: made like the resource (read by the CPU), copied at a draw, read a frame or more later
struct Staging {
    ID3D11Resource* resource = nullptr;
    UINT bytes = 0;   // a buffer's size (0: a texture)
    UINT width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool pending = false;
    void Release() {
        if (resource) resource->Release();
        resource = nullptr;
        pending = false;
    }
};
bool CopyBuffer(ID3D11DeviceContext* c, ID3D11Buffer* source, Staging& to) {
    if (!source || to.pending) return false;
    D3D11_BUFFER_DESC desc{};
    source->GetDesc(&desc);
    if (!to.resource || to.bytes != desc.ByteWidth) {
        to.Release();
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags &= D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        ID3D11Buffer* staging = nullptr;
        if (FAILED(g_device->CreateBuffer(&desc, nullptr, &staging))) return false;
        to.resource = staging;
        to.bytes = desc.ByteWidth;
    }
    c->CopyResource(to.resource, source);
    to.pending = true;
    return true;
}
ID3D11Texture2D* TextureOf(ID3D11View* view) {
    if (!view) return nullptr;
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    ID3D11Texture2D* texture = nullptr;
    if (resource) resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture));
    if (resource) resource->Release();
    return texture;   // (a reference: released by the caller)
}
ID3D11Buffer* BufferOf(ID3D11ShaderResourceView* view) {
    if (!view) return nullptr;
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    ID3D11Buffer* buffer = nullptr;
    if (resource) resource->QueryInterface(__uuidof(ID3D11Buffer), reinterpret_cast<void**>(&buffer));
    if (resource) resource->Release();
    return buffer;
}
// A texture's first level copied (a staging texture made for it each time: these are rare).
bool CopyTexture(ID3D11DeviceContext* c, ID3D11ShaderResourceView* view, Staging& to) {
    if (to.pending) return false;
    ID3D11Texture2D* texture = TextureOf(view);
    if (!texture) return false;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    to.Release();
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.SampleDesc.Count = 1, desc.SampleDesc.Quality = 0;
    ID3D11Texture2D* staging = nullptr;
    const bool ok = SUCCEEDED(g_device->CreateTexture2D(&desc, nullptr, &staging));
    if (ok) {
        to.resource = staging, to.width = desc.Width, to.height = desc.Height, to.format = desc.Format;
        c->CopySubresourceRegion(to.resource, 0, 0, 0, 0, texture, 0, nullptr);
        to.pending = true;
    }
    texture->Release();
    return ok;
}
// The copy's bytes when the GPU has made it (false: not yet: tried again the next frame).
template <typename Read> bool ReadStaging(ID3D11DeviceContext* c, Staging& s, Read read) {
    if (!s.pending || !s.resource) return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = c->Map(s.resource, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return false;
    s.pending = false;
    if (FAILED(hr)) return false;
    read(mapped);
    c->Unmap(s.resource, 0);
    return true;
}

std::string Row(const float* f) {
    char text[128];
    std::snprintf(text, sizeof(text), "(%.5g, %.5g, %.5g, %.5g)", f[0], f[1], f[2], f[3]);
    return text;
}
std::string Sum(const std::uint32_t sum[4]) {
    char text[40];
    std::snprintf(text, sizeof(text), "%08X%08X%08X%08X", sum[0], sum[1], sum[2], sum[3]);
    return text;
}
std::wstring CaptureFolder() {
    const std::wstring folder = Game::Folder() + L"\\LC2HookCapture";
    CreateDirectoryW(folder.c_str(), nullptr);
    return folder;
}
float Half(std::uint16_t h) {
    const int exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
    const float sign = (h & 0x8000) ? -1.0f : 1.0f;
    if (exponent == 0) return sign * std::ldexp(float(mantissa), -24);
    if (exponent == 31) return mantissa ? NAN : sign * INFINITY;
    return sign * std::ldexp(float(mantissa | 0x400), exponent - 25);
}
float Small(std::uint32_t bits, int mantissaBits) {   // R11G11B10's unsigned 11- and 10-bit floats
    const int exponent = int(bits >> mantissaBits) & 0x1F, mantissa = int(bits & ((1u << mantissaBits) - 1));
    if (exponent == 0) return std::ldexp(float(mantissa), -14 - mantissaBits);
    return std::ldexp(float(mantissa | (1 << mantissaBits)), exponent - 15 - mantissaBits);
}
bool FloatFormat(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R16G16B16A16_FLOAT || f == DXGI_FORMAT_R32G32B32A32_FLOAT || f == DXGI_FORMAT_R11G11B10_FLOAT ||
           f == DXGI_FORMAT_R16G16_FLOAT || f == DXGI_FORMAT_R32G32_FLOAT || f == DXGI_FORMAT_R16_FLOAT || f == DXGI_FORMAT_R32_FLOAT ||
           f == DXGI_FORMAT_R32G32B32_FLOAT;
}
bool ScreenFormat(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM ||
           f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8X8_UNORM || f == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB ||
           f == DXGI_FORMAT_R10G10B10A2_UNORM || f == DXGI_FORMAT_R8G8B8A8_TYPELESS || f == DXGI_FORMAT_B8G8R8A8_TYPELESS;
}
// A texel as numbers (the formats an exposure would be in; else its bytes).
std::string Texel(const std::uint8_t* p, DXGI_FORMAT f) {
    char text[160];
    float v[4]{};
    int n = 0;
    switch (f) {
        case DXGI_FORMAT_R32G32B32A32_FLOAT: n = 4; std::memcpy(v, p, 16); break;
        case DXGI_FORMAT_R32G32B32_FLOAT: n = 3; std::memcpy(v, p, 12); break;
        case DXGI_FORMAT_R32G32_FLOAT: n = 2; std::memcpy(v, p, 8); break;
        case DXGI_FORMAT_R32_FLOAT: n = 1; std::memcpy(v, p, 4); break;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: n = 4; [[fallthrough]];
        case DXGI_FORMAT_R16G16_FLOAT: n = n ? n : 2; [[fallthrough]];
        case DXGI_FORMAT_R16_FLOAT: {
            n = n ? n : 1;
            for (int i = 0; i < n; ++i) {
                std::uint16_t h;
                std::memcpy(&h, p + i * 2, 2);
                v[i] = Half(h);
            }
            break;
        }
        case DXGI_FORMAT_R11G11B10_FLOAT: {
            std::uint32_t b;
            std::memcpy(&b, p, 4);
            n = 3, v[0] = Small(b & 0x7FF, 6), v[1] = Small((b >> 11) & 0x7FF, 6), v[2] = Small(b >> 22, 5);
            break;
        }
        default:
            std::snprintf(text, sizeof(text), "%02X %02X %02X %02X", p[0], p[1], p[2], p[3]);
            return text;
    }
    std::string out = "(";
    for (int i = 0; i < n; ++i) {
        std::snprintf(text, sizeof(text), "%s%.5g", i ? ", " : "", v[i]);
        out += text;
    }
    return out + ")";
}
std::string Rows(const D3D11_MAPPED_SUBRESOURCE& m, UINT bytes, UINT first, UINT last) {
    const float* f = static_cast<const float*>(m.pData);
    std::string text;
    for (UINT r = first; r <= last && (r + 1) * 16 <= bytes; ++r) text += " [" + std::to_string(r) + "] " + Row(f + r * 4);
    return text;
}

// ---- the player's position, read now (the instance's +0x10; under the game's update on another thread: a moment's)
bool PlayerPosition(float out[3]) {
    const std::uintptr_t instance = Features::LocalPlayerInstance();
    if (!instance || !Game::Readable(reinterpret_cast<const void*>(instance + 0x10), 12)) return false;
    std::memcpy(out, reinterpret_cast<const void*>(instance + 0x10), 12);
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}
std::string Position(bool ok, const float p[3]) {
    char text[96];
    if (!ok) return "(not known)";
    std::snprintf(text, sizeof(text), "(%.1f, %.1f, %.1f)", p[0], p[1], p[2]);
    return text;
}

// ---- Lara's head: its SceneBuffer, MaterialBuffer and IrradianceBuffer at her head's draw
struct HeadCapture {
    Staging scene, material, irradiance;
    float player[3]{};
    bool playerKnown = false, logged = true;
    std::string sceneText, materialText, irradianceText;
} g_head;
DWORD g_lastHead = 0, g_lastHeadSeen = 0, g_lastNotSeenNote = 0, g_installed = 0;
std::string g_lastHeadText;

// ---- her eyes: the lights' records and counts, their SceneBuffer (its view), the attenuation texture now and then
struct EyesCapture {
    Staging scene, tiles, lights;
    float player[3]{};
    bool playerKnown = false;
    std::uint32_t locals = 0, directionals = 0;
    float view[3][4]{};
    Kind kind = Kind::Other;   // (0.1.7) whose draw it was
    int variant = -1;          // (0.1.8) her shader's variant (kLaraVariants), -1: another object's
    Staging list;              // (0.1.8) LightBuffer (b4): a forward shader's own lights
    std::string listText;
    std::string sceneText;
} g_eyes;
DWORD g_lastEyes = 0, g_firstEyes = 0, g_lastFalloff = 0;
// (0.1.7) the draws of each kind (Other, Lara's head, body, clothes, gear, eyes, hair) since the last minute's count
std::uint32_t g_seen[7]{};
DWORD g_lastSeenNote = 0;
int g_falloffs = 0;
Staging g_falloff;
std::string g_lastLightsText;

// ---- the tone mapping: a frame's HDR -> 8-bit draws
struct PostDraw {
    std::uint32_t sum[4]{};
    bool known = false;
    std::string target, inputs;
    struct Cb {
        UINT slot = 0;
        Staging copy;
        std::string text;
    };
    std::vector<Cb> cbs;
    struct Tiny {
        UINT slot = 0;
        Staging copy;
        std::string text;
    };
    std::vector<Tiny> tiny;
};
std::vector<PostDraw> g_post;
int g_postState = 0;   // 0 waiting, 1 this frame's draws recorded, 2 their copies read
int g_postCaptures = 0;
DWORD g_lastPost = 0;
std::unordered_set<std::string> g_dumped;

void LogHeadIfDone() {
    if (g_head.logged || g_head.scene.pending || g_head.material.pending || g_head.irradiance.pending) return;
    g_head.logged = true;
    const std::string text = "Light: Lara's head (7006): player at " + Position(g_head.playerKnown, g_head.player) + "; SceneBuffer" +
                             g_head.sceneText + "; IrradianceBuffer" + g_head.irradianceText + "; MaterialBuffer" + g_head.materialText;
    if (text == g_lastHeadText) return;
    g_lastHeadText = text;
    Log::Write(text);
}

void LogLights(const D3D11_MAPPED_SUBRESOURCE& m) {
    constexpr UINT kStride = 352;
    const UINT records = g_eyes.lights.bytes / kStride;
    // (0.1.8) with no counts (a forward shader: its own list in b4), every record, those that reach her marked
    const bool counted = g_eyes.locals + g_eyes.directionals > 0;
    const UINT count = std::min<UINT>(counted ? g_eyes.locals + g_eyes.directionals : records, std::min<UINT>(records, 256));
    // the player in view space (the eyes' SceneBuffer: world -> view rows 39 - 41)
    float pv[3]{};
    for (int r = 0; r < 3; ++r)
        pv[r] = g_eyes.view[r][0] * g_eyes.player[0] + g_eyes.view[r][1] * g_eyes.player[1] + g_eyes.view[r][2] * g_eyes.player[2] + g_eyes.view[r][3];
    char head[256];
    static const char* const kKinds[7] = {"another object's", "Lara's head", "Lara's body", "Lara's clothes", "Lara's gear", "Lara's eyes",
                                          "Lara's hair"};
    std::snprintf(head, sizeof(head), "Light: the tiled lights (at %s draw): player at %s, in view space (%.1f, %.1f, %.1f); %u local and %u "
                  "directional lights;", kKinds[int(g_eyes.kind)], Position(g_eyes.playerKnown, g_eyes.player).c_str(), pv[0], pv[1], pv[2],
                  g_eyes.locals, g_eyes.directionals);
    std::string text = head + g_eyes.sceneText;
    if (g_eyes.variant >= 0) text += std::string(" Her shader: ") + kLaraVariants[g_eyes.variant].label + ".";
    if (!g_eyes.listText.empty()) text += " LightBuffer (b4):" + g_eyes.listText;
    for (UINT i = 0; i < count; ++i) {
        const auto* b = static_cast<const std::uint8_t*>(m.pData) + std::size_t(i) * kStride;
        auto fl = [&](int at) { float v; std::memcpy(&v, b + at, 4); return v; };
        auto ui = [&](int at) { std::uint32_t v; std::memcpy(&v, b + at, 4); return v; };
        const float dx = fl(0) - pv[0], dy = fl(4) - pv[1], dz = fl(8) - pv[2];
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!counted && ui(140) != 5 && !(distance * fl(32) < 1.0f)) continue;   // (not near her)
        char line[900];
        std::snprintf(line, sizeof(line),
                      "\nLight:   %u: type %u, %.0f from the player (%.3f x its 1 / range), position (%.1f, %.1f, %.1f), direction (%.3f, %.3f, "
                      "%.3f), attenuation (%.6g, %.6g, %.6g, %.6g), spot (%.5g, %.5g, %.5g), intensity %.5g, color (%.5g, %.5g, %.5g, %.5g), "
                      "Lambert (%.4g, %.4g, %.4g), specular %.4g, min shadow specular %.4g, radius^2 %.6g, segment %.4g, shadows %u, modulation %u",
                      i, ui(140), distance, distance * fl(32), fl(0), fl(4), fl(8), fl(16), fl(20), fl(24), fl(32), fl(36), fl(40), fl(44),
                      fl(48), fl(52), fl(56), fl(60), fl(64), fl(68), fl(72), fl(76), fl(112), fl(116), fl(120), fl(124), fl(28), fl(108),
                      fl(12), ui(156), ui(172));
        text += line;
    }
    if (text == g_lastLightsText) return;
    g_lastLightsText = text;
    Log::Write(text);
}

void WriteFalloff(const D3D11_MAPPED_SUBRESOURCE& m) {
    ++g_falloffs;
    const std::wstring path = CaptureFolder() + L"\\attenuation_" + std::to_wstring(g_falloffs) + L".bin";
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    for (UINT y = 0; y < g_falloff.height; ++y)
        out.write(static_cast<const char*>(m.pData) + std::size_t(y) * m.RowPitch, std::streamsize(std::min<UINT>(m.RowPitch, g_falloff.width * 4)));
    Log::Writef("Light: the attenuation texture (t44) %u: %u x %u, format %d (a row a light's curve; LC2HookCapture\\attenuation_%d.bin, "
                "%u bytes a row)%s", g_falloffs, g_falloff.width, g_falloff.height, int(g_falloff.format), g_falloffs,
                std::min<UINT>(m.RowPitch, g_falloff.width * 4), out ? "" : ": could not be written");
}

void RecordPostDraw(ID3D11DeviceContext* c) {
    if (g_post.size() >= 12) return;
    Bound bound;
    c->OMGetRenderTargets(1, &bound.target, nullptr);   // (the target first: most draws stop there)
    ID3D11Texture2D* target = TextureOf(bound.target);
    if (!target) return;
    D3D11_TEXTURE2D_DESC td{};
    target->GetDesc(&td);
    target->Release();
    if (!ScreenFormat(td.Format)) return;
    bound.Read(c, true, false);
    bool hdrInput = false;
    std::string inputs;
    std::vector<UINT> tinySlots;
    for (UINT slot = 0; slot < 16; ++slot) {
        if (!bound.srv[slot]) continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        bound.srv[slot]->GetDesc(&vd);
        ID3D11Texture2D* texture = TextureOf(bound.srv[slot]);
        char text[96];
        if (texture) {
            D3D11_TEXTURE2D_DESC sd{};
            texture->GetDesc(&sd);
            texture->Release();
            hdrInput = hdrInput || FloatFormat(vd.Format);
            if (sd.Width * sd.Height <= 256) tinySlots.push_back(slot);
            std::snprintf(text, sizeof(text), " t%u format %d %u x %u;", slot, int(vd.Format), sd.Width, sd.Height);
        } else {
            std::snprintf(text, sizeof(text), " t%u (not a 2D texture, format %d);", slot, int(vd.Format));
        }
        inputs += text;
    }
    if (!hdrInput) return;
    PostDraw d;
    std::memcpy(d.sum, g_psSum, sizeof(d.sum));
    d.known = g_psKnown;
    char text[96];
    std::snprintf(text, sizeof(text), "format %d %u x %u", int(td.Format), td.Width, td.Height);
    d.target = text;
    d.inputs = inputs;
    for (UINT slot = 0; slot < kBuffers; ++slot)
        if (bound.cb[slot]) {
            d.cbs.emplace_back();
            d.cbs.back().slot = slot;
            if (!CopyBuffer(c, bound.cb[slot], d.cbs.back().copy)) d.cbs.pop_back();
        }
    for (const UINT slot : tinySlots) {
        d.tiny.emplace_back();
        d.tiny.back().slot = slot;
        if (!CopyTexture(c, bound.srv[slot], d.tiny.back().copy)) d.tiny.pop_back();
    }
    // its shader's code, once
    const std::string name = Sum(d.sum);
    if (d.known && !g_dumped.count(name)) {
        std::vector<std::uint8_t> code;
        {
            std::lock_guard<std::mutex> guard(g_shaderLock);
            for (const auto& [shader, info] : g_shaders)
                if (std::memcmp(info.sum, d.sum, sizeof(d.sum)) == 0) {
                    code = info.code;
                    break;
                }
        }
        if (!code.empty()) {
            const std::wstring path = CaptureFolder() + L"\\ps_" + std::wstring(name.begin(), name.end()) + L".dxbc";
            std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(code.data()), std::streamsize(code.size()));
            g_dumped.insert(name);
        }
    }
    g_post.push_back(std::move(d));
}

void ReadPost(ID3D11DeviceContext* c) {
    bool waiting = false;
    for (PostDraw& d : g_post) {
        for (auto& cb : d.cbs) {
            ReadStaging(c, cb.copy, [&](const D3D11_MAPPED_SUBRESOURCE& m) { cb.text = Rows(m, cb.copy.bytes, 0, 63); });
            waiting = waiting || cb.copy.pending;
        }
        for (auto& t : d.tiny) {
            ReadStaging(c, t.copy, [&](const D3D11_MAPPED_SUBRESOURCE& m) {
                const UINT bpp = t.copy.format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16
                                 : t.copy.format == DXGI_FORMAT_R32G32B32_FLOAT    ? 12
                                 : (t.copy.format == DXGI_FORMAT_R16G16B16A16_FLOAT || t.copy.format == DXGI_FORMAT_R32G32_FLOAT) ? 8
                                 : (t.copy.format == DXGI_FORMAT_R16_FLOAT)                                                       ? 2
                                                                                                                                  : 4;
                for (UINT y = 0; y < t.copy.height && y < 4; ++y)
                    for (UINT x = 0; x < t.copy.width && x < 4; ++x)
                        t.text += " " + Texel(static_cast<const std::uint8_t*>(m.pData) + std::size_t(y) * m.RowPitch + x * bpp, t.copy.format);
            });
            waiting = waiting || t.copy.pending;
        }
    }
    if (waiting) return;
    Log::Writef("Light: tone mapping capture %d: %zu draws from a floating-point texture to an 8-bit target this frame",
                g_postCaptures, g_post.size());
    for (std::size_t i = 0; i < g_post.size(); ++i) {
        PostDraw& d = g_post[i];
        std::string text = "Light:   draw " + std::to_string(i) + ": ps " + (d.known ? Sum(d.sum) : std::string("(made before LC2Hook)")) +
                           " -> " + d.target + ";" + d.inputs;
        for (auto& t : d.tiny) text += " tiny t" + std::to_string(t.slot) + " (format " + std::to_string(int(t.copy.format)) + "):" + t.text + ";";
        for (auto& cb : d.cbs) text += "\nLight:     b" + std::to_string(cb.slot) + " (" + std::to_string(cb.copy.bytes) + " bytes):" + cb.text;
        Log::Write(text);
        for (auto& cb : d.cbs) cb.copy.Release();
        for (auto& t : d.tiny) t.copy.Release();
    }
    g_post.clear();
    g_postState = 0;
}
// (0.1.8) A shader variant's first draw: what it reads (its textures and buffers' formats and sizes) and writes.
void LogBindings(ID3D11DeviceContext* c, int variant) {
    ID3D11ShaderResourceView* views[64]{};
    c->PSGetShaderResources(0, 64, views);
    ID3D11RenderTargetView* targets[4]{};
    ID3D11DepthStencilView* depth = nullptr;
    c->OMGetRenderTargets(4, targets, &depth);
    ID3D11BlendState* blend = nullptr;
    float factor[4];
    UINT mask = 0;
    c->OMGetBlendState(&blend, factor, &mask);
    std::string text = std::string("Light: first draw of ") + kLaraVariants[variant].label + ": reads";
    char item[128];
    for (UINT slot = 0; slot < 64; ++slot) {
        if (!views[slot]) continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        views[slot]->GetDesc(&vd);
        if (ID3D11Texture2D* t = TextureOf(views[slot])) {
            D3D11_TEXTURE2D_DESC td{};
            t->GetDesc(&td);
            t->Release();
            std::snprintf(item, sizeof(item), " t%u %d %ux%u%s;", slot, int(vd.Format), td.Width, td.Height, td.ArraySize > 1 ? " array" : "");
        } else if (ID3D11Buffer* b = BufferOf(views[slot])) {
            D3D11_BUFFER_DESC bd{};
            b->GetDesc(&bd);
            b->Release();
            std::snprintf(item, sizeof(item), " t%u buffer %u bytes (stride %u);", slot, bd.ByteWidth, bd.StructureByteStride);
        } else {
            std::snprintf(item, sizeof(item), " t%u (other);", slot);
        }
        text += item;
        views[slot]->Release();
    }
    text += " writes";
    for (UINT i = 0; i < 4; ++i) {
        if (!targets[i]) continue;
        if (ID3D11Texture2D* t = TextureOf(targets[i])) {
            D3D11_TEXTURE2D_DESC td{};
            t->GetDesc(&td);
            t->Release();
            std::snprintf(item, sizeof(item), " target %u: %d %ux%u;", i, int(td.Format), td.Width, td.Height);
            text += item;
        }
        targets[i]->Release();
    }
    if (blend) {
        D3D11_BLEND_DESC bd{};
        blend->GetDesc(&bd);
        std::snprintf(item, sizeof(item), " blend %s (%d %d %d)", bd.RenderTarget[0].BlendEnable ? "on" : "off", int(bd.RenderTarget[0].SrcBlend),
                      int(bd.RenderTarget[0].DestBlend), int(bd.RenderTarget[0].BlendOp));
        text += item;
        blend->Release();
    }
    if (depth) depth->Release();
    Log::Write(text);
}
}  // namespace

void InstallEarly(void** deviceVtable) {
    if (!Settings::GetBool(L"Debug", L"LightCapture", false) || !deviceVtable || g_early) return;
    g_early = MH_CreateHook(deviceVtable[15], reinterpret_cast<void*>(&HookCreatePixelShader), reinterpret_cast<void**>(&g_createPixelShader)) == MH_OK &&
              MH_EnableHook(deviceVtable[15]) == MH_OK;
    Log::Write(g_early ? "Light: the device's CreatePixelShader hooked (the shaders' checksums and code kept)"
                       : "Light: the device's CreatePixelShader could not be hooked: Lara's draws will not be known");
}

void Install(ID3D11Device* device, ID3D11DeviceContext* context) {
    g_enabled = Settings::GetBool(L"Debug", L"LightCapture", false);
    if (!g_enabled || !device || !context) return;
    void** vtable = *reinterpret_cast<void***>(context);
    const bool ok = MH_CreateHook(vtable[9], reinterpret_cast<void*>(&HookPSSetShader), reinterpret_cast<void**>(&g_psSetShader)) == MH_OK &&
                    MH_EnableHook(vtable[9]) == MH_OK;
    if (!ok) {
        g_enabled = false;
        Log::Write("Light: capture unavailable (the context's PSSetShader could not be hooked)");
        return;
    }
    g_device = device;
    std::size_t shaders = 0, bytes = 0;
    {
        std::lock_guard<std::mutex> guard(g_shaderLock);
        shaders = g_shaders.size(), bytes = g_shaderBytes;
    }
    Log::Writef("Light: capture on ([Debug] LightCapture=1, 0.1.8): Lara Traditional's head and eyes once a second, the tone "
                "mapping every 15 s; %zu pixel shaders known so far (%zu KB)", shaders, bytes / 1024);
}

void BeforeDraw(ID3D11DeviceContext* c) {
    if (!g_enabled) return;
    const DWORD now = GetTickCount();
    if (g_kind == Kind::Head) {
        g_lastHeadSeen = now;
        if (now - g_lastHead >= 1000 && g_head.logged) {
            Bound bound;
            bound.Read(c, false, false);
            if (bound.cb[2]) {
                g_lastHead = now;
                g_head.logged = false;
                g_head.sceneText.clear(), g_head.materialText.clear(), g_head.irradianceText.clear();
                g_head.playerKnown = PlayerPosition(g_head.player);
                CopyBuffer(c, bound.cb[2], g_head.scene);
                if (bound.cb[3]) CopyBuffer(c, bound.cb[3], g_head.material);
                if (bound.cb[6]) CopyBuffer(c, bound.cb[6], g_head.irradiance);
            }
        }
    }
    ++g_seen[int(g_kind)];
    // (0.1.8) each of her shaders' variants: its draws counted; the first time, what it reads and writes
    if (g_variant >= 0) {
        ++g_variantDraws[g_variant];
        if (!g_variantLogged[g_variant]) {
            g_variantLogged[g_variant] = true;
            LogBindings(c, g_variant);
        }
    }
    // (0.1.7) the lights at a draw that reads them, measured from the player; at most once a second, while she is
    // drawn. (0.1.8) At her own draws lit by them (her eyes', hair's, eyebrows', tear lines' forward or tiled shaders:
    // their counts in b7, a forward shader's own list in b4); 0.1.7 took another object's draw, whose b7 was not
    // cbTiledLighting (its counts read 0)
    const bool herLit = g_variant >= 0 && LitByRecords(kLaraVariants[g_variant].lib);
    if (herLit && now - g_lastEyes >= 1000 && !g_eyes.scene.pending && !g_eyes.tiles.pending && !g_eyes.lights.pending &&
        !g_eyes.list.pending) {
        Bound bound;
        bound.Read(c, false, false);
        g_eyes.kind = g_kind;
        g_eyes.variant = g_variant;
        if (ID3D11Buffer* lights = bound.cb[2] ? BufferOf(bound.lights) : nullptr) {
            D3D11_BUFFER_DESC desc{};
            lights->GetDesc(&desc);
            if (desc.StructureByteStride == 352) {
                g_lastEyes = now;
                if (!g_firstEyes) g_firstEyes = now;
                g_eyes.playerKnown = PlayerPosition(g_eyes.player);
                CopyBuffer(c, bound.cb[2], g_eyes.scene);
                g_eyes.locals = g_eyes.directionals = 0;
                if (bound.cb[7] && TiledLib(kLaraVariants[g_variant].lib)) CopyBuffer(c, bound.cb[7], g_eyes.tiles);
                g_eyes.listText.clear();
                if (bound.cb[4]) CopyBuffer(c, bound.cb[4], g_eyes.list);
                CopyBuffer(c, lights, g_eyes.lights);
                // the attenuation curves: 5 s into play, then every 30 s (at most 4)
                if (bound.falloff && g_falloffs < 4 && !g_falloff.pending && now - g_firstEyes >= 5000 &&
                    (g_falloffs == 0 || now - g_lastFalloff >= 30000) && CopyTexture(c, bound.falloff, g_falloff))
                    g_lastFalloff = now;
            }
            lights->Release();
        }
    }
    if (g_postState == 1) RecordPostDraw(c);
}

void Tick() {
    if (!g_enabled || !g_device) return;
    ID3D11DeviceContext* c = nullptr;
    g_device->GetImmediateContext(&c);
    if (!c) return;
    const DWORD now = GetTickCount();
    // Lara's head
    ReadStaging(c, g_head.scene, [](const D3D11_MAPPED_SUBRESOURCE& m) {
        g_head.sceneText = Rows(m, g_head.scene.bytes, 10, 10) + Rows(m, g_head.scene.bytes, 26, 43) + Rows(m, g_head.scene.bytes, 72, 74) +
                           Rows(m, g_head.scene.bytes, 94, 95);
    });
    ReadStaging(c, g_head.material, [](const D3D11_MAPPED_SUBRESOURCE& m) { g_head.materialText = Rows(m, g_head.material.bytes, 0, 15); });
    ReadStaging(c, g_head.irradiance, [](const D3D11_MAPPED_SUBRESOURCE& m) { g_head.irradianceText = Rows(m, g_head.irradiance.bytes, 0, 7); });
    LogHeadIfDone();
    // her eyes' lights
    ReadStaging(c, g_eyes.scene, [](const D3D11_MAPPED_SUBRESOURCE& m) {
        const float* f = static_cast<const float*>(m.pData);
        if (g_eyes.scene.bytes >= 42 * 16) std::memcpy(g_eyes.view, f + 39 * 4, sizeof(g_eyes.view));
        g_eyes.sceneText = " SceneBuffer" + Rows(m, g_eyes.scene.bytes, 10, 10) + Rows(m, g_eyes.scene.bytes, 27, 27) +
                           Rows(m, g_eyes.scene.bytes, 38, 41) + Rows(m, g_eyes.scene.bytes, 72, 74);
    });
    ReadStaging(c, g_eyes.tiles, [](const D3D11_MAPPED_SUBRESOURCE& m) {
        if (g_eyes.tiles.bytes < 16) return;
        const auto* u = static_cast<const std::uint32_t*>(m.pData);
        g_eyes.locals = u[0], g_eyes.directionals = u[1];
    });
    ReadStaging(c, g_eyes.list, [](const D3D11_MAPPED_SUBRESOURCE& m) {
        // (0.1.8) as ints and floats: Rise's forward list is [69 + i]; its layout here not known yet
        const auto* u = static_cast<const std::uint32_t*>(m.pData);
        const UINT rows = std::min<UINT>(g_eyes.list.bytes / 16, 80);
        char text[96];
        for (UINT r = 0; r < rows; ++r) {
            if (!u[r * 4] && !u[r * 4 + 1] && !u[r * 4 + 2] && !u[r * 4 + 3]) continue;
            std::snprintf(text, sizeof(text), " [%u] (%u, %u, %u, %u)", r, u[r * 4], u[r * 4 + 1], u[r * 4 + 2], u[r * 4 + 3]);
            g_eyes.listText += text;
        }
    });
    if (!g_eyes.scene.pending && !g_eyes.tiles.pending && !g_eyes.list.pending) ReadStaging(c, g_eyes.lights, LogLights);
    ReadStaging(c, g_falloff, WriteFalloff);
    // the tone mapping: one frame's draws recorded, then their copies read
    if (g_postState == 2) ReadPost(c);
    if (g_postState == 1) g_postState = 2;
    if (g_postState == 0 && g_postCaptures < 8 && now - g_lastHeadSeen < 2000 && now - g_lastPost >= 15000) {
        g_lastPost = now;
        ++g_postCaptures;
        g_postState = 1;
    }
    // (0.1.7) how many of each of her draws, once a minute (0.1.6 could not say whether her eyes' shader was drawn)
    if (!g_lastSeenNote) g_lastSeenNote = now;
    if (now - g_lastSeenNote >= 60000) {
        g_lastSeenNote = now;
        std::string drawn;
        for (int v = 0; v < kVariantCount; ++v)
            if (g_variantDraws[v]) drawn += std::string("\nLight:   ") + kLaraVariants[v].label + ": " + std::to_string(g_variantDraws[v]);
        Log::Writef("Light: Lara's shaders drawn in the last minute (every variant of her costume's libraries; others %u):%s", g_seen[0],
                    drawn.empty() ? " none" : drawn.c_str());
        std::memset(g_seen, 0, sizeof(g_seen));
        std::memset(g_variantDraws, 0, sizeof(g_variantDraws));
    }
    // Lara Traditional not drawn for a minute (another costume, or not in play): said once a minute
    if (!g_installed) g_installed = now;
    if (now - (g_lastHeadSeen ? g_lastHeadSeen : g_installed) >= 60000 && now - g_lastNotSeenNote >= 60000) {
        g_lastNotSeenNote = now;
        Log::Write("Light: Lara Traditional's head not drawn for a minute (another costume, a menu or a cutscene): nothing captured");
    }
    c->Release();
}
}  // namespace LightCapture
