#pragma once
// (v1.1.30) LC2Hook's hover help (ROTTRFramework's, as it is): a tooltip shows only after its item has been hovered for kUiTooltipDelay
// seconds without a break (the user: 2 s in 1.1.30, 1 s since 1.1.31), so the menus can be read and clicked without
// boxes popping up.
// UiSetTooltip replaces ImGui::SetTooltip after an IsItemHovered check; UiTooltipReady is the same timer for a tooltip
// built by hand (BeginTooltip ... EndTooltip). Main thread (the overlay's ImGui frame).
#include <cstdarg>

#include <imgui.h>

constexpr double kUiTooltipDelay = 1.0;

// True once the last item (ImGui's "last item": the one the caller found hovered) has been asked about every frame for
// kUiTooltipDelay seconds; another item, a moved item or a frame without asking starts the wait again.
inline bool UiTooltipReady() {
    static ImGuiID s_id = 0;
    static ImVec2 s_min{};
    static int s_frame = -100;
    static double s_since = 0.0;
    const ImGuiID id = ImGui::GetItemID();
    const ImVec2 min = ImGui::GetItemRectMin();
    const int frame = ImGui::GetFrameCount();
    const double now = ImGui::GetTime();
    const bool same = id == s_id && min.x == s_min.x && min.y == s_min.y && frame - s_frame <= 1;
    if (!same) {
        s_id = id;
        s_min = min;
        s_since = now;
    }
    s_frame = frame;
    return now - s_since >= kUiTooltipDelay;
}

inline void UiSetTooltip(const char* fmt, ...) IM_FMTARGS(1);
inline void UiSetTooltip(const char* fmt, ...) {
    if (!UiTooltipReady()) return;
    va_list args;
    va_start(args, fmt);
    ImGui::SetTooltipV(fmt, args);
    va_end(args);
}
