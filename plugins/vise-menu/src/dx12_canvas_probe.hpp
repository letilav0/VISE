#pragma once

#include <imgui.h>

#include <cstdint>

namespace vise_menu {

// Probes the GPU ImTextureID of a live DX12 canvas without relying on a zero-area
// clip rect or zero-alpha tint (ImGui::AddImage early-returns when alpha == 0,
// and restores the previous texture via PopTextureID so CmdBuffer.back() holds
// the font texture rather than the canvas texture).
template <typename DrawFn>
[[nodiscard]] inline std::uint64_t probe_draw_list_canvas_texture_id(
    ImDrawList* dl, DrawFn&& draw_sentinel) noexcept {
    if (dl == nullptr) {
        return 0u;
    }
    const unsigned int idx_before = static_cast<unsigned int>(dl->IdxBuffer.Size);
    // Use a valid non-empty 1x1 clip rect while drawing an off-screen (-4,-4)-(-3,-3)
    // quad so ImGui preserves the ImDrawCmd and GPU rasterizes zero visible pixels.
    dl->PushClipRect(ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), false);
    const bool ready = draw_sentinel();
    dl->PopClipRect();
    if (!ready || static_cast<unsigned int>(dl->IdxBuffer.Size) <= idx_before) {
        return 0u;
    }
    for (int i = dl->CmdBuffer.Size - 1; i >= 0; --i) {
        const ImDrawCmd& cmd = dl->CmdBuffer[i];
        if (cmd.ElemCount > 0u &&
            cmd.IdxOffset <= idx_before &&
            idx_before < cmd.IdxOffset + cmd.ElemCount) {
            return static_cast<std::uint64_t>(cmd.GetTexID());
        }
    }
    return 0u;
}

} // namespace vise_menu
