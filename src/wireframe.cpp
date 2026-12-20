#include "wireframe.h"

#include "lightcapture.h"

#include "log.h"
#include "overlay.h"
#include "settings.h"

#include <MinHook.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

// (0.1.3) ROTTRFramework's Draw wireframe (DirectX 12: each eligible pipeline's wireframe twin with a flat pixel shader,
// eight_weight_patch.cpp's WireframeRecord) made for Direct3D 11, where the states are separate objects: after each of
// the game's draws (DrawIndexed, Draw, DrawIndexedInstanced, DrawInstanced on its immediate context) whose states make it
// a geometry draw (as WireframeRecord::Capture decides its overlay_: an input layout, triangles or patches, render target
// 0 bound, not an integer format, not blended, writing red / green / blue; a depth-stencil view; the depth test on, not
// ALWAYS / NEVER, writing), the same draw is made again with LC2Hook's states: the game's rasterizer state as wireframe
// (no culling for Back faces) pulled toward the camera (ROTTRFramework's depth bias: 16 units, slope 1.5; 2 units for a
// 16-bit depth buffer), its depth test as LESS_EQUAL (GREATER_EQUAL for a game whose depth is reversed) without writing
// (off: See through), render target 0 blended by the line colour's opacity, the other targets left as the game wrote
// them, and a pixel shader of one colour. Lines only first makes it again with the game's rasterizer state in the surface
// colour, the depth test as LESS_EQUAL / GREATER_EQUAL without writing (what the game's own draw covers: its own LESS test
// would refuse the depth it has just written).
namespace Wireframe {
namespace {
using DrawIndexedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using DrawFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using DrawIndexedInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
using DrawInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
DrawIndexedFn g_drawIndexed = nullptr;
DrawFn g_draw = nullptr;
DrawIndexedInstancedFn g_drawIndexedInstanced = nullptr;
DrawInstancedFn g_drawInstanced = nullptr;
using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                      ID3DBlob**, ID3DBlob**);
D3DCompileFn g_compile = nullptr;

ID3D11Device* g_device = nullptr;
bool g_available = false;
std::atomic_bool g_enabled{false};
Options g_options;
bool g_optionsDirty = true;   // the shaders and states to make again (the render thread)
char g_status[160] = "Not started yet (the menu starts it)";

ID3D11PixelShader* g_linePs = nullptr;
ID3D11PixelShader* g_fillPs = nullptr;
ID3D11BlendState* g_lineBlend = nullptr;
ID3D11BlendState* g_fillBlend = nullptr;
ID3D11DepthStencilState* g_lineDepth = nullptr;
ID3D11DepthStencilState* g_fillDepth = nullptr;   // (the surfaces: equal depth passes, nothing written)
struct RasterVariant {
    D3D11_RASTERIZER_DESC key{};
    bool backFaces = false;
    ID3D11RasterizerState* state = nullptr;
};
std::vector<RasterVariant> g_rasterVariants;
bool g_reversedDepth = false;
int g_lessThisFrame = 0, g_greaterThisFrame = 0;
int g_drawnThisFrame = 0, g_drawnLastFrame = 0;
bool g_inRedraw = false;
DXGI_FORMAT g_lastDepthFormat = DXGI_FORMAT_UNKNOWN;

template <typename T> void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

bool IsIntegerFormat(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT: case DXGI_FORMAT_R32G32B32_UINT:
        case DXGI_FORMAT_R32G32B32_SINT: case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SINT:
        case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R10G10B10A2_UINT:
        case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R16G16_UINT:
        case DXGI_FORMAT_R16G16_SINT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_SINT: case DXGI_FORMAT_R8G8_UINT:
        case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_R8_UINT:
        case DXGI_FORMAT_R8_SINT:
            return true;
        default:
            return false;
    }
}

ID3D11PixelShader* FlatShader(float r, float g, float b, float a) {
    if (!g_compile || !g_device) return nullptr;
    char source[256];
    std::snprintf(source, sizeof(source), "float4 main() : SV_Target0 { return float4(%.6f, %.6f, %.6f, %.6f); }", r, g, b, a);
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    ID3D11PixelShader* shader = nullptr;
    if (SUCCEEDED(g_compile(source, std::strlen(source), "lc2hook_wireframe", nullptr, nullptr, "main", "ps_4_0",
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) &&
        code)
        g_device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);
    SafeRelease(code);
    SafeRelease(errors);
    return shader;
}

// The lines' and the surfaces' shaders and states, for the options as they are (the render thread)
void MakeStates() {
    g_optionsDirty = false;
    SafeRelease(g_linePs);
    SafeRelease(g_fillPs);
    SafeRelease(g_lineBlend);
    SafeRelease(g_fillBlend);
    SafeRelease(g_lineDepth);
    SafeRelease(g_fillDepth);
    for (auto& v : g_rasterVariants) SafeRelease(v.state);
    g_rasterVariants.clear();
    const Options& o = g_options;
    g_linePs = FlatShader(o.lineColor[0], o.lineColor[1], o.lineColor[2], o.lineColor[3]);
    g_fillPs = FlatShader(o.fillColor[0], o.fillColor[1], o.fillColor[2], 1.0f);
    D3D11_BLEND_DESC blend{};
    blend.IndependentBlendEnable = TRUE;
    for (auto& target : blend.RenderTarget) {   // the other targets (normals, ...) left as the game wrote them
        target.SrcBlend = D3D11_BLEND_ONE;
        target.DestBlend = D3D11_BLEND_ZERO;
        target.BlendOp = D3D11_BLEND_OP_ADD;
        target.SrcBlendAlpha = D3D11_BLEND_ONE;
        target.DestBlendAlpha = D3D11_BLEND_ZERO;
        target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        target.RenderTargetWriteMask = 0;
    }
    D3D11_BLEND_DESC fill = blend;
    fill.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    g_device->CreateBlendState(&fill, &g_fillBlend);
    auto& lines = blend.RenderTarget[0];
    lines.BlendEnable = TRUE;
    lines.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    lines.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    lines.SrcBlendAlpha = D3D11_BLEND_ZERO;
    lines.DestBlendAlpha = D3D11_BLEND_ONE;
    lines.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    g_device->CreateBlendState(&blend, &g_lineBlend);
    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = o.seeThrough ? FALSE : TRUE;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = g_reversedDepth ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
    depth.StencilEnable = FALSE;
    g_device->CreateDepthStencilState(&depth, &g_lineDepth);
    // the surfaces over the game's own: its depth already written, so equal passes (the game's LESS would refuse them)
    depth.DepthEnable = TRUE;
    g_device->CreateDepthStencilState(&depth, &g_fillDepth);
    if (!g_linePs || !g_fillPs || !g_lineBlend || !g_fillBlend || !g_lineDepth)
        std::snprintf(g_status, sizeof(g_status), "Could not make its shaders or states");
}

// The game's rasterizer state as wireframe pulled toward the camera (made once per distinct state)
ID3D11RasterizerState* LineRaster(ID3D11RasterizerState* game) {
    D3D11_RASTERIZER_DESC desc{};
    if (game) game->GetDesc(&desc);
    else {
        desc.FillMode = D3D11_FILL_SOLID;
        desc.CullMode = D3D11_CULL_BACK;
        desc.DepthClipEnable = TRUE;
    }
    for (const auto& v : g_rasterVariants)
        if (v.backFaces == g_options.backFaces && std::memcmp(&v.key, &desc, sizeof(desc)) == 0) return v.state;
    RasterVariant variant;
    variant.key = desc;
    variant.backFaces = g_options.backFaces;
    D3D11_RASTERIZER_DESC lines = desc;
    lines.FillMode = D3D11_FILL_WIREFRAME;
    if (g_options.backFaces) lines.CullMode = D3D11_CULL_NONE;
    lines.AntialiasedLineEnable = FALSE;
    const int units = g_lastDepthFormat == DXGI_FORMAT_D16_UNORM ? 2 : 16;
    lines.DepthBias = g_reversedDepth ? units : -units;
    lines.SlopeScaledDepthBias = g_reversedDepth ? 1.5f : -1.5f;
    lines.DepthBiasClamp = 0.0f;
    g_device->CreateRasterizerState(&lines, &variant.state);
    g_rasterVariants.push_back(variant);
    return variant.state;
}

// The states the game's draw has, when it is a geometry draw (see the top); kept for the redraw
struct GameStates {
    ID3D11BlendState* blend = nullptr;
    float blendFactor[4]{};
    UINT sampleMask = 0;
    ID3D11DepthStencilState* depth = nullptr;
    UINT stencilRef = 0;
    ID3D11RasterizerState* raster = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11ClassInstance* instances[256]{};
    UINT instanceCount = 0;
    void Release() {
        SafeRelease(blend);
        SafeRelease(depth);
        SafeRelease(raster);
        SafeRelease(ps);
        for (UINT i = 0; i < instanceCount; ++i) SafeRelease(instances[i]);
        instanceCount = 0;
    }
};

bool GeometryDraw(ID3D11DeviceContext* context, GameStates& s) {
    ID3D11InputLayout* layout = nullptr;
    context->IAGetInputLayout(&layout);
    if (!layout) return false;
    layout->Release();
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    context->IAGetPrimitiveTopology(&topology);
    const bool triangles = topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST || topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP ||
                           topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ || topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ ||
                           (topology >= D3D11_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST &&
                            topology <= D3D11_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST);
    if (!triangles) return false;
    ID3D11RenderTargetView* target = nullptr;
    ID3D11DepthStencilView* depthView = nullptr;
    context->OMGetRenderTargets(1, &target, &depthView);
    bool ok = target && depthView;
    if (ok) {
        D3D11_RENDER_TARGET_VIEW_DESC td{};
        target->GetDesc(&td);
        ok = td.Format != DXGI_FORMAT_UNKNOWN && !IsIntegerFormat(td.Format);
        D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
        depthView->GetDesc(&dd);
        g_lastDepthFormat = dd.Format;
    }
    SafeRelease(target);
    SafeRelease(depthView);
    if (!ok) return false;
    context->OMGetDepthStencilState(&s.depth, &s.stencilRef);
    D3D11_DEPTH_STENCIL_DESC depth{};
    if (s.depth) s.depth->GetDesc(&depth);
    else {
        depth.DepthEnable = TRUE;
        depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        depth.DepthFunc = D3D11_COMPARISON_LESS;
    }
    if (!depth.DepthEnable || depth.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ALL || depth.DepthFunc == D3D11_COMPARISON_ALWAYS ||
        depth.DepthFunc == D3D11_COMPARISON_NEVER)
        return false;
    if (depth.DepthFunc == D3D11_COMPARISON_LESS || depth.DepthFunc == D3D11_COMPARISON_LESS_EQUAL) ++g_lessThisFrame;
    else if (depth.DepthFunc == D3D11_COMPARISON_GREATER || depth.DepthFunc == D3D11_COMPARISON_GREATER_EQUAL) ++g_greaterThisFrame;
    context->OMGetBlendState(&s.blend, s.blendFactor, &s.sampleMask);
    if (s.blend) {
        D3D11_BLEND_DESC blend{};
        s.blend->GetDesc(&blend);
        const auto& t0 = blend.RenderTarget[0];
        if (t0.BlendEnable || (t0.RenderTargetWriteMask & 7) != 7) return false;
    }
    context->RSGetState(&s.raster);
    s.instanceCount = 256;
    context->PSGetShader(&s.ps, s.instances, &s.instanceCount);
    return true;
}

template <typename DrawAgain> void AfterGameDraw(ID3D11DeviceContext* context, DrawAgain drawAgain) {
    if (!g_enabled.load(std::memory_order_relaxed) || g_inRedraw || Overlay::DrawingOverlay() || !g_linePs || !g_lineBlend ||
        !g_lineDepth)
        return;
    GameStates s;
    if (GeometryDraw(context, s)) {
        g_inRedraw = true;
        if (g_options.style == 1 && g_fillPs && g_fillBlend && g_fillDepth) {   // the surfaces first, flat (the game's rasterizer)
            context->PSSetShader(g_fillPs, nullptr, 0);
            context->OMSetBlendState(g_fillBlend, nullptr, 0xFFFFFFFF);
            context->OMSetDepthStencilState(g_fillDepth, 0);
            drawAgain();
        }
        if (ID3D11RasterizerState* raster = LineRaster(s.raster)) {
            context->PSSetShader(g_linePs, nullptr, 0);
            context->OMSetBlendState(g_lineBlend, nullptr, 0xFFFFFFFF);
            context->OMSetDepthStencilState(g_lineDepth, 0);
            context->RSSetState(raster);
            drawAgain();
        }
        context->PSSetShader(s.ps, s.instances, s.instanceCount);
        context->OMSetBlendState(s.blend, s.blendFactor, s.sampleMask);
        context->OMSetDepthStencilState(s.depth, s.stencilRef);
        context->RSSetState(s.raster);
        g_inRedraw = false;
        ++g_drawnThisFrame;
    }
    s.Release();
}

void STDMETHODCALLTYPE HookDrawIndexed(ID3D11DeviceContext* c, UINT count, UINT start, INT base) {
    LightCapture::BeforeDraw(c);   // (0.1.5)
    g_drawIndexed(c, count, start, base);
    AfterGameDraw(c, [&] { g_drawIndexed(c, count, start, base); });
}
void STDMETHODCALLTYPE HookDraw(ID3D11DeviceContext* c, UINT count, UINT start) {
    LightCapture::BeforeDraw(c);   // (0.1.5)
    g_draw(c, count, start);
    AfterGameDraw(c, [&] { g_draw(c, count, start); });
}
void STDMETHODCALLTYPE HookDrawIndexedInstanced(ID3D11DeviceContext* c, UINT count, UINT instances, UINT start, INT base, UINT first) {
    LightCapture::BeforeDraw(c);   // (0.1.5)
    g_drawIndexedInstanced(c, count, instances, start, base, first);
    AfterGameDraw(c, [&] { g_drawIndexedInstanced(c, count, instances, start, base, first); });
}
void STDMETHODCALLTYPE HookDrawInstanced(ID3D11DeviceContext* c, UINT count, UINT instances, UINT start, UINT first) {
    LightCapture::BeforeDraw(c);   // (0.1.5)
    g_drawInstanced(c, count, instances, start, first);
    AfterGameDraw(c, [&] { g_drawInstanced(c, count, instances, start, first); });
}

void LoadOptions() {
    Options o;
    o.style = std::clamp(Settings::GetInt(L"Draw", L"WireframeStyle", 0), 0, 1);
    static const wchar_t* const kLine[4] = {L"WireframeColorR", L"WireframeColorG", L"WireframeColorB", L"WireframeColorA"};
    static const wchar_t* const kFill[3] = {L"WireframeBackgroundR", L"WireframeBackgroundG", L"WireframeBackgroundB"};
    for (int i = 0; i < 4; ++i) o.lineColor[i] = std::clamp(Settings::GetFloat(L"Draw", kLine[i], o.lineColor[i]), 0.0f, 1.0f);
    for (int i = 0; i < 3; ++i) o.fillColor[i] = std::clamp(Settings::GetFloat(L"Draw", kFill[i], o.fillColor[i]), 0.0f, 1.0f);
    o.seeThrough = Settings::GetBool(L"Draw", L"WireframeSeeThrough", false);
    o.backFaces = Settings::GetBool(L"Draw", L"WireframeBackFaces", false);
    g_options = o;
}
}  // namespace

void Install(ID3D11Device* device, ID3D11DeviceContext* context) {
    if (g_available || !device || !context) return;
    HMODULE compiler = LoadLibraryW(L"d3dcompiler_47.dll");
    g_compile = compiler ? reinterpret_cast<D3DCompileFn>(GetProcAddress(compiler, "D3DCompile")) : nullptr;
    if (!g_compile) {
        std::snprintf(g_status, sizeof(g_status), "Unavailable: d3dcompiler_47.dll (Windows' shader compiler) not found");
        Log::Write("Draw wireframe: unavailable: d3dcompiler_47.dll not found");
        return;
    }
    void** vtable = *reinterpret_cast<void***>(context);
    const bool ok =
        MH_CreateHook(vtable[12], reinterpret_cast<void*>(&HookDrawIndexed), reinterpret_cast<void**>(&g_drawIndexed)) == MH_OK &&
        MH_CreateHook(vtable[13], reinterpret_cast<void*>(&HookDraw), reinterpret_cast<void**>(&g_draw)) == MH_OK &&
        MH_CreateHook(vtable[20], reinterpret_cast<void*>(&HookDrawIndexedInstanced), reinterpret_cast<void**>(&g_drawIndexedInstanced)) == MH_OK &&
        MH_CreateHook(vtable[21], reinterpret_cast<void*>(&HookDrawInstanced), reinterpret_cast<void**>(&g_drawInstanced)) == MH_OK &&
        MH_EnableHook(vtable[12]) == MH_OK && MH_EnableHook(vtable[13]) == MH_OK && MH_EnableHook(vtable[20]) == MH_OK &&
        MH_EnableHook(vtable[21]) == MH_OK;
    if (!ok) {
        std::snprintf(g_status, sizeof(g_status), "Unavailable: the game's draws could not be hooked");
        Log::Write("Draw wireframe: unavailable: ID3D11DeviceContext's draws could not be hooked");
        return;
    }
    g_device = device;
    LoadOptions();
    g_available = true;
    std::snprintf(g_status, sizeof(g_status), "Ready");
    Log::Write("Draw wireframe: ready (the immediate context's DrawIndexed, Draw, DrawIndexedInstanced, DrawInstanced)");
}

void Tick() {
    if (!g_available) return;
    g_drawnLastFrame = g_drawnThisFrame;
    g_drawnThisFrame = 0;
    if (g_lessThisFrame + g_greaterThisFrame > 0) {
        const bool reversed = g_greaterThisFrame > g_lessThisFrame;
        if (reversed != g_reversedDepth) {
            g_reversedDepth = reversed;
            g_optionsDirty = true;
            Log::Writef("Draw wireframe: the game's depth is %s", reversed ? "reversed (GREATER)" : "standard (LESS)");
        }
    }
    g_lessThisFrame = g_greaterThisFrame = 0;
    if (g_optionsDirty && g_enabled.load(std::memory_order_relaxed)) MakeStates();
    if (g_enabled.load(std::memory_order_relaxed))
        std::snprintf(g_status, sizeof(g_status), "Drawing: %d of the game's draws last frame", g_drawnLastFrame);
}

bool Available() { return g_available; }
bool Enabled() { return g_enabled.load(std::memory_order_relaxed); }
void SetEnabled(bool value) {
    if (value && !g_available) return;
    if (g_enabled.exchange(value) != value) Log::Writef("Draw wireframe %s", value ? "on" : "off");
    if (!value && g_available) std::snprintf(g_status, sizeof(g_status), "Ready");
}
Options GetOptions() { return g_options; }
void SetOptions(const Options& options) {
    g_options = options;
    g_optionsDirty = true;
    Settings::SetInt(L"Draw", L"WireframeStyle", options.style);
    static const wchar_t* const kLine[4] = {L"WireframeColorR", L"WireframeColorG", L"WireframeColorB", L"WireframeColorA"};
    static const wchar_t* const kFill[3] = {L"WireframeBackgroundR", L"WireframeBackgroundG", L"WireframeBackgroundB"};
    for (int i = 0; i < 4; ++i) Settings::SetFloat(L"Draw", kLine[i], options.lineColor[i]);
    for (int i = 0; i < 3; ++i) Settings::SetFloat(L"Draw", kFill[i], options.fillColor[i]);
    Settings::SetBool(L"Draw", L"WireframeSeeThrough", options.seeThrough);
    Settings::SetBool(L"Draw", L"WireframeBackFaces", options.backFaces);
}
const char* Status() { return g_status; }
}  // namespace Wireframe
