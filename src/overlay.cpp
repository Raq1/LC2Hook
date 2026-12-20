#include "overlay.h"

#include "behind_camera.h"
#include "character.h"
#include "features.h"
#include "lightcapture.h"
#include "log.h"
#include "outfits.h"
#include "probe.h"
#include "render.h"
#include "ui.h"
#include "wireframe.h"

#include <MinHook.h>
#include <d3d11.h>
#include <dxgi.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace Overlay {
namespace {
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
using SetCursorFn = HCURSOR(WINAPI*)(HCURSOR);   // (0.1.27)
PresentFn g_present = nullptr;
ResizeBuffersFn g_resizeBuffers = nullptr;
SetCursorPosFn g_setCursorPos = nullptr;
ClipCursorFn g_clipCursor = nullptr;
SetCursorFn g_setCursor = nullptr;   // (0.1.27)
bool g_cursorHiddenLogged = false;

HWND g_window = nullptr;
WNDPROC g_oldWndProc = nullptr;
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
bool g_rtvIsSrgb = false;
bool g_ready = false;
bool g_failed = false;
bool g_drawingOverlay = false;   // (0.1.3) the render thread's
std::atomic_bool g_menuOpen{false};
std::atomic_bool g_menuPassThrough{false};
// (0.1.2) ROTTRFramework's player input lock, set with the free camera
std::atomic_bool g_playerInputLocked{false};
bool g_freeCameraAutoLockedPlayerInput = false;
HCURSOR g_arrowCursor = nullptr;
// ROTTRFramework's style state: the theme applied (and for an sRGB target or not), the UI scale applied
bool g_styleApplied = false;
bool g_styleAppliedForSrgb = false;
int g_appliedUiTheme = -1;
float g_appliedUiScale = 1.0f;

bool OverlayOwnsInput() { return g_menuOpen && !g_menuPassThrough; }

// While the menu takes the mouse: the game neither holds the cursor in place nor in its window.
BOOL WINAPI HookSetCursorPos(int x, int y) { return OverlayOwnsInput() ? TRUE : g_setCursorPos(x, y); }
// (0.1.24) With Do not pause on focus loss the game keeps clipping the cursor to its window each frame (0x402FDF) while it
// thinks it is active: let go while another window is in front.
bool GameWindowBehind() { return g_window && Features::DoNotPauseOnFocusLoss() && GetForegroundWindow() != g_window; }
BOOL WINAPI HookClipCursor(const RECT* rect) { return g_clipCursor(OverlayOwnsInput() || GameWindowBehind() ? nullptr : rect); }
// (0.1.27) The user: "The cursor target still shows in 3rd person camera" (and: "it's an UI element that gets hidden when
// taking screenshots"): the game's mouse cursor, a Windows cursor shaped as its target (screenshots leave the cursor
// out). LC2.exe picks it each frame in 0x402EE0 (its cursors at 0xEA6D38; SetCursor at 0x402F7D and the window class's
// cursor, SetClassLongW GCL_HCURSOR at 0x402F87; ShowCursor by the flag 0xDE0040), and the 3rd person camera keeps it
// above her on screen for the aim. While the camera has the mouse: no cursor (the game's SetCursor calls and WM_SETCURSOR
// give none); the menu's arrow is not touched.
bool HideGameCursor() { return !OverlayOwnsInput() && BehindCamera::TakesMouse(); }
HCURSOR WINAPI HookSetCursor(HCURSOR cursor) { return g_setCursor(HideGameCursor() ? nullptr : cursor); }

float SrgbToLinear(float c) {
    if (c <= 0.04045f) return c / 12.92f;
    return powf((c + 0.055f) / 1.055f, 2.4f);
}
bool IsSrgbFormat(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
}

void ApplyMenuFocusState() {
    if (!g_ready) return;
    ImGuiIO& io = ImGui::GetIO();
    io.MouseDrawCursor = OverlayOwnsInput();
    ImGui::GetStyle().MouseCursorScale = 1.0f;
    if (OverlayOwnsInput()) {
        g_clipCursor(nullptr);
        if (!g_arrowCursor) g_arrowCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (g_arrowCursor) SetCursor(g_arrowCursor);
    }
}

// ROTTRFramework's ApplyLauMenuHookStyle: ImGui's Dark (or Light, Classic) colors, made linear for an sRGB target.
void ApplyStyle() {
    const int theme = std::clamp(UI::Theme(), 0, 2);
    if (g_styleApplied && g_styleAppliedForSrgb == g_rtvIsSrgb && g_appliedUiTheme == theme) return;
    switch (theme) {
        case 1: ImGui::StyleColorsLight(); break;
        case 2: ImGui::StyleColorsClassic(); break;
        default: ImGui::StyleColorsDark(); break;
    }
    if (g_rtvIsSrgb) {
        ImGuiStyle& style = ImGui::GetStyle();
        for (int i = 0; i < ImGuiCol_COUNT; ++i) {
            ImVec4& c = style.Colors[i];
            c.x = SrgbToLinear(c.x);
            c.y = SrgbToLinear(c.y);
            c.z = SrgbToLinear(c.z);
        }
    }
    g_styleApplied = true;
    g_styleAppliedForSrgb = g_rtvIsSrgb;
    g_appliedUiTheme = theme;
}

// ROTTRFramework's ApplyUiScaleIfNeeded: the sizes scaled from the last scale to the one asked for, the font with them.
void ApplyUiScale() {
    const float requested = std::clamp(UI::Scale(), 1.0f, 2.5f);
    if (std::fabs(requested - g_appliedUiScale) <= 0.0001f) return;
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(requested / g_appliedUiScale);
    style.MouseCursorScale = 1.0f;
    ImGui::GetIO().FontGlobalScale = requested;
    g_appliedUiScale = requested;
}

// ROTTRFramework's first run: the menu's scale from the game's picture once its size has held for 120 presents, 1080
// lines = 100%, the nearest of Settings > UI scale's sizes; saved, so the user's later choice is used from then on.
void ChooseFirstRunUiScale(IDXGISwapChain* swap) {
    if (UI::ScaleSaved() || !swap) return;
    static UINT s_height = 0, s_width = 0;
    static int s_steady = 0;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swap->GetDesc(&desc)) || !desc.BufferDesc.Height || !desc.BufferDesc.Width) return;
    if (desc.BufferDesc.Height != s_height || desc.BufferDesc.Width != s_width) {
        s_height = desc.BufferDesc.Height;
        s_width = desc.BufferDesc.Width;
        s_steady = 0;
        return;
    }
    if (++s_steady < 120) return;
    static constexpr float kScales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f};
    const float wanted = static_cast<float>(s_height) / 1080.0f;
    float best = kScales[0];
    for (const float scale : kScales)
        if (std::fabs(scale - wanted) < std::fabs(best - wanted)) best = scale;
    UI::SetScale(best, true);
    Log::Writef("UI: first run: the menu's scale %.0f%% for the game's %u x %u picture (Settings > UI scale changes it)",
                best * 100.0f, s_width, s_height);
}

bool IsInputMessage(UINT msg) {
    return (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_INPUT;
}

constexpr UINT kPauseRequest = WM_APP + 0x4C32;   // (0.1.2) wParam 1 pause, 0 go on
DWORD g_windowThread = 0;

LRESULT CALLBACK HookWndProc(HWND window, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!g_windowThread) {
        g_windowThread = GetCurrentThreadId();
        Log::Writef("Overlay: the game window's thread %u", unsigned(g_windowThread));
    }
    if (msg == kPauseRequest) {
        if (Features::SetGamePaused(wParam != 0)) Log::Writef("Menu: game pause %s", wParam ? "enabled" : "disabled");
        return 0;
    }
    // (0.1.2) the game's window left: the cursor let go, the free camera's mouse and timer started again (ROTTRFramework's)
    if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATEAPP && wParam == FALSE) || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)) {
        ClipCursor(nullptr);
        Features::NotifyFreeCameraFocusLost();
        BehindCamera::NotifyFocusLost();   // (0.1.14)
    }
    // (0.1.24) Do not pause on focus loss: the game's window procedure is told its window stays active (its flags, its
    // pads' input and its 0x406CE0 follow WM_ACTIVATE and WM_NCACTIVATE)
    if (Features::DoNotPauseOnFocusLoss()) {
        static int keptLogs = 0;
        if (msg == WM_ACTIVATE && (LOWORD(wParam) == WA_INACTIVE || HIWORD(wParam) != 0)) {
            if (keptLogs < 6) {
                ++keptLogs;
                Log::Write("Do not pause on focus loss: the game's window left; the game is told it is still active");
            }
            wParam = MAKEWPARAM(WA_ACTIVE, 0);
        } else if (msg == WM_NCACTIVATE && wParam == FALSE) {
            wParam = TRUE;
        }
    }
    const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN, up = msg == WM_KEYUP || msg == WM_SYSKEYUP;
    const bool repeat = (static_cast<unsigned>(lParam) & (1u << 30)) != 0;
    if ((down && !repeat) || up) Probe::KeyEvent(static_cast<unsigned>(wParam), down);
    // (0.1.3) Alt + F4: the game closed at once, its quit question skipped (ROTTRFramework's)
    const bool altF4 = down && wParam == VK_F4 &&
                       (((static_cast<unsigned long long>(lParam) & (1ull << 29)) != 0) || ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0));
    if (altF4) {
        // (0.1.4) TerminateProcess, not ExitProcess: ExitProcess ran the process's shutdown from inside this window
        // procedure, an exception then unwound through its frame after the C++ runtime's thread data was gone and the
        // game aborted (a crash dump at every Alt + F4 in 0.1.3)
        Log::Write("Input: ALT+F4 received; exiting LC2 immediately (quit confirmation bypassed)");
        TerminateProcess(GetCurrentProcess(), 0);
    }
    // (0.1.3) F2 Fly mode, F9 the next costume, F11 kill Lara (ROTTRFramework's keys, acted on when let go)
    if ((down || up) && wParam == VK_F2) {
        if (up) {
            const bool next = !Features::FlyModeEnabled();
            if (SetFlyModeEnabled(next)) Log::Writef("Input: F2 fly mode %s", next ? "enabled" : "disabled");
            else Log::Write("Input: F2 ignored; fly mode unavailable (" + Features::FlyModeStatus() + ")");
        }
        return 0;
    }
    // (0.1.4) F6: the game's UI hidden or shown (ROTTRFramework's key)
    if ((down || up) && wParam == VK_F6) {
        if (up) {
            if (Features::HudAvailable()) {
                const bool next = !Features::HudHidden();
                Features::SetHudHidden(next);
                Log::Writef("Input: F6 game UI %s", next ? "hidden" : "shown");
            } else {
                Log::Write("Input: F6 ignored; game UI control unavailable");
            }
        }
        return 0;
    }
    if ((down || up) && wParam == VK_F9) {
        if (up) {
            if (Outfits::RequestNext()) Log::Write("Input: F9 queued next outfit");
            else Log::Write("Input: F9 outfit cycle unavailable/busy (" + Outfits::Status() + ")");
        }
        return 0;
    }
    if ((down || up) && wParam == VK_F11) {
        if (up && !Features::RequestKillPlayer())
            Log::Write("Input: F11 ignored; kill unavailable (" + Features::PlayerKillStatus() + ")");
        return 0;
    }
    if ((down || up) && wParam == VK_F3) {
        if (up) {
            if (Features::PauseAvailable()) {
                const bool next = !Features::GamePaused();
                if (Features::SetGamePaused(next)) Log::Writef("Input: F3 %s game pause", next ? "enabled" : "disabled");
            } else {
                Log::Write("Input: F3 ignored; pause control unavailable (" + Features::PauseStatus() + ")");
            }
        }
        return 0;
    }
    if ((down || up) && wParam == VK_F4) {
        if (up) {
            const bool next = !Features::FreeCamera();
            if (Features::FreeCameraAvailable() && SetFreeCameraEnabled(next))
                Log::Writef("Input: F4 free camera %s", next ? "enabled" : "disabled");
            else
                Log::Write("Input: F4 ignored; free camera unavailable (" + Features::FreeCameraStatus() + ")");
        }
        return 0;
    }
    // (0.1.41) F1: the next character (Lara, Isis, Carter, Horus), the game's own respawn in place
    if ((down || up) && wParam == VK_F1) {
        if (up) {
            if (Character::RequestNext()) Log::Write("Input: F1 next character");
            else Log::Write("Input: F1 ignored; characters unavailable (" + Character::Status() + ")");
        }
        return 0;
    }
    // (0.1.41) F7: the game's depth of field and motion blur off or on (ROTTRFramework's key)
    if ((down || up) && wParam == VK_F7) {
        if (up) {
            if (Render::EffectsAvailable()) {
                const bool next = !Render::DepthOfFieldEnabled();
                Render::SetDepthOfFieldEnabled(next);
                Log::Writef("Input: F7 depth of field and motion blur %s", next ? "on" : "off");
            } else {
                Log::Write("Input: F7 ignored; depth of field unavailable (" + Render::Status() + ")");
            }
        }
        return 0;
    }
    // (0.1.14) F5: the behind-Lara camera on or off
    if ((down || up) && wParam == VK_F5) {
        if (up) {
            if (BehindCamera::Available()) {
                BehindCamera::SetEnabled(!BehindCamera::Enabled());
                Log::Writef("Input: F5 3rd person camera %s", BehindCamera::Enabled() ? "on" : "off");
            } else {
                Log::Write("Input: F5 ignored; 3rd person camera unavailable (" + BehindCamera::Status() + ")");
            }
        }
        return 0;
    }
    if (down && wParam == VK_F8 && !repeat) {
        const bool shiftHeld = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        if (g_menuOpen && shiftHeld) {
            g_menuPassThrough = !g_menuPassThrough;
        } else {
            g_menuOpen = !g_menuOpen;
            g_menuPassThrough = false;
        }
        ApplyMenuFocusState();
        return 0;
    }
    if (up && wParam == VK_F8) return 0;
    // (0.1.27) the 3rd person camera has the mouse: no cursor over the game's window
    if (msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT && g_setCursor && HideGameCursor()) {
        g_setCursor(nullptr);
        if (!g_cursorHiddenLogged) {
            g_cursorHiddenLogged = true;
            Log::Write("3rd person camera: the game's target cursor hidden while the camera has the mouse");
        }
        return TRUE;
    }
    if (g_ready && OverlayOwnsInput()) {
        ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam);
        if (msg == WM_INPUT) return DefWindowProcW(window, msg, wParam, lParam);   // (the game does not see it)
        if (msg == WM_SETCURSOR) {
            if (g_arrowCursor) SetCursor(g_arrowCursor);
            return TRUE;
        }
        if (IsInputMessage(msg) || msg == WM_CHAR) return 0;
    }
    // (0.1.2) the player's input locked (the free camera): the game gets no keys or mouse
    if (g_playerInputLocked && (IsInputMessage(msg) || msg == WM_CHAR)) {
        if (msg == WM_INPUT) {
            BehindCamera::TakeRawInput(static_cast<std::uintptr_t>(lParam));   // (0.1.27: the camera still turns in Fly mode)
            return DefWindowProcW(window, msg, wParam, lParam);
        }
        return 0;
    }
    return CallWindowProcW(g_oldWndProc, window, msg, wParam, lParam);
}

void DestroyRtv() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
    g_rtvIsSrgb = false;
}
void CreateRtv(IDXGISwapChain* swap) {
    DestroyRtv();
    ID3D11Texture2D* backBuffer = nullptr;
    if (SUCCEEDED(swap->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer) {
        if (SUCCEEDED(g_device->CreateRenderTargetView(backBuffer, nullptr, &g_rtv)) && g_rtv) {
            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
            g_rtv->GetDesc(&rtvDesc);
            g_rtvIsSrgb = IsSrgbFormat(rtvDesc.Format);
        }
        backBuffer->Release();
    }
}

bool InitImGui(IDXGISwapChain* swap) {
    if (FAILED(swap->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&g_device))) || !g_device) {
        Log::Write("Overlay: the game's swap chain has no Direct3D 11 device");
        return false;
    }
    g_device->GetImmediateContext(&g_context);
    DXGI_SWAP_CHAIN_DESC desc{};
    swap->GetDesc(&desc);
    g_window = desc.OutputWindow;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.MouseDrawCursor = OverlayOwnsInput();
    ImGui::GetStyle().MouseCursorScale = 1.0f;
    if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
    if (!ImGui_ImplWin32_Init(g_window) || !ImGui_ImplDX11_Init(g_device, g_context)) {
        Log::Write("Overlay: Dear ImGui could not start");
        return false;
    }
    g_oldWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HookWndProc)));
    CreateRtv(swap);
    Wireframe::Install(g_device, g_context);   // (0.1.3)
    LightCapture::Install(g_device, g_context);   // (0.1.5: [Debug] LightCapture=1 only)
    Log::Writef("Overlay: ready (Direct3D 11, %u x %u, back buffer format %u%s); F8 opens the menu", desc.BufferDesc.Width,
                desc.BufferDesc.Height, unsigned(desc.BufferDesc.Format), g_rtvIsSrgb ? ", sRGB" : "");
    return true;
}

}  // namespace
void UpdatePlayerInputLock();
namespace {
HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* swap, UINT syncInterval, UINT flags) {
    if (flags & DXGI_PRESENT_TEST) return g_present(swap, syncInterval, flags);
    static bool s_threadLogged = false;
    if (!s_threadLogged) {
        s_threadLogged = true;
        Log::Writef("Overlay: Present's thread %u", unsigned(GetCurrentThreadId()));
    }
    BehindCamera::TracePresent();   // (0.1.32: the run trace, while it records)
    Features::Tick();
    Probe::Tick();
    if (!g_ready && !g_failed) {
        g_ready = InitImGui(swap);
        g_failed = !g_ready;
    }
    ChooseFirstRunUiScale(swap);
    Wireframe::Tick();   // (0.1.3)
    LightCapture::Tick();   // (0.1.5)
    UpdatePlayerInputLock();   // (0.1.3: Fly mode can end by itself: F11, a fault)
    // (0.1.3) the Draw menu's world drawing also while the menu is closed (as ROTTRFramework's)
    const bool worldOverlay = g_ready && UI::WorldOverlayActive();
    if (g_ready && (g_menuOpen || worldOverlay)) {
        // (with the menu closed the game's cursor is left alone: ImGui changes no cursor then)
        ImGuiIO& frameIo = ImGui::GetIO();
        if (g_menuOpen) {
            frameIo.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
            ApplyMenuFocusState();
        } else {
            frameIo.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
            frameIo.MouseDrawCursor = false;
        }
        if (!g_rtv) CreateRtv(swap);
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        if (g_menuOpen && g_menuPassThrough) SetCursor(nullptr);
        ImGui::NewFrame();
        ApplyStyle();
        ApplyUiScale();
        if (worldOverlay) UI::DrawWorldOverlay();
        if (g_menuOpen) UI::Draw();
        ImGui::Render();
        ID3D11RenderTargetView* previous[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ID3D11DepthStencilView* previousDepth = nullptr;
        g_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, previous, &previousDepth);
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_drawingOverlay = true;
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_drawingOverlay = false;
        g_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, previous, previousDepth);
        for (auto* view : previous)
            if (view) view->Release();
        if (previousDepth) previousDepth->Release();
    }
    return g_present(swap, syncInterval, flags);
}

HRESULT STDMETHODCALLTYPE HookResizeBuffers(IDXGISwapChain* swap, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) {
    DestroyRtv();
    return g_resizeBuffers(swap, count, width, height, format, flags);
}

// IDXGISwapChain's Present (8) and ResizeBuffers (13), from a swap chain of our own on a hidden window (every swap chain
// of the process shares them).
bool SwapChainFunctions(void*& present, void*& resizeBuffers) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"LC2HookProbe";
    RegisterClassExW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    if (!window) return false;
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 1;
    desc.BufferDesc.Width = 64;
    desc.BufferDesc.Height = 64;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = window;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* swapChain = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    HRESULT hr = E_FAIL;
    for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &swapChain, &device,
                                           nullptr, &context);
        if (SUCCEEDED(hr)) break;
    }
    if (SUCCEEDED(hr) && swapChain) {
        void** vtable = *reinterpret_cast<void***>(swapChain);
        present = vtable[8];
        resizeBuffers = vtable[13];
    }
    if (SUCCEEDED(hr) && device) LightCapture::InstallEarly(*reinterpret_cast<void***>(device));   // (0.1.6: LightCapture=1 only)
    if (swapChain) swapChain->Release();
    if (context) context->Release();
    if (device) device->Release();
    DestroyWindow(window);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return SUCCEEDED(hr);
}
}  // namespace

bool Install() {
    UI::LoadSettings();
    void* present = nullptr;
    void* resizeBuffers = nullptr;
    if (!SwapChainFunctions(present, resizeBuffers)) {
        Log::Write("Overlay: no Direct3D 11 swap chain could be made: no menu");
        return false;
    }
    bool ok = MH_CreateHook(present, reinterpret_cast<void*>(&HookPresent), reinterpret_cast<void**>(&g_present)) == MH_OK &&
              MH_CreateHook(resizeBuffers, reinterpret_cast<void*>(&HookResizeBuffers), reinterpret_cast<void**>(&g_resizeBuffers)) == MH_OK;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    ok = ok && MH_CreateHook(reinterpret_cast<void*>(GetProcAddress(user32, "SetCursorPos")), reinterpret_cast<void*>(&HookSetCursorPos),
                             reinterpret_cast<void**>(&g_setCursorPos)) == MH_OK &&
         MH_CreateHook(reinterpret_cast<void*>(GetProcAddress(user32, "ClipCursor")), reinterpret_cast<void*>(&HookClipCursor),
                       reinterpret_cast<void**>(&g_clipCursor)) == MH_OK;
    if (!ok || MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        Log::Write("Overlay: the hooks could not be set: no menu");
        return false;
    }
    // (0.1.27) SetCursor: the game's target cursor hidden while the 3rd person camera has the mouse
    if (void* setCursor = reinterpret_cast<void*>(GetProcAddress(user32, "SetCursor"))) {
        if (MH_CreateHook(setCursor, reinterpret_cast<void*>(&HookSetCursor), reinterpret_cast<void**>(&g_setCursor)) != MH_OK ||
            MH_EnableHook(setCursor) != MH_OK)
            g_setCursor = nullptr;
    }
    Log::Writef("Overlay: hooks set (Present, ResizeBuffers, SetCursorPos, ClipCursor%s)", g_setCursor ? ", SetCursor" : "");
    return true;
}

bool MenuOpen() { return g_menuOpen; }
bool OwnsInput() { return OverlayOwnsInput(); }
bool PlayerInputLocked() { return g_playerInputLocked; }
// (0.1.3) the player's input locked while the free camera or Fly mode is on (each locks it when it begins and the lock
// goes when neither is on)
void UpdatePlayerInputLock() {
    const bool wanted = Features::FreeCamera() || Features::FlyModeEnabled();
    if (wanted && !g_playerInputLocked) {
        g_playerInputLocked = true;
        g_freeCameraAutoLockedPlayerInput = true;
    } else if (!wanted && g_freeCameraAutoLockedPlayerInput) {
        g_playerInputLocked = false;
        g_freeCameraAutoLockedPlayerInput = false;
    }
}
bool SetFreeCameraEnabled(bool value) {
    if (!Features::SetFreeCamera(value)) return false;
    UpdatePlayerInputLock();
    return true;
}
bool SetFlyModeEnabled(bool value) {
    if (!Features::SetFlyMode(value)) return false;
    UpdatePlayerInputLock();
    return true;
}
void RequestPause(bool on) {
    if (g_window) PostMessageW(g_window, kPauseRequest, on ? 1 : 0, 0);
}
const char* RendererName() { return "DirectX 11"; }
ID3D11Device* Device() { return g_device; }
ID3D11DeviceContext* Context() { return g_context; }
bool DrawingOverlay() { return g_drawingOverlay; }
}  // namespace Overlay
