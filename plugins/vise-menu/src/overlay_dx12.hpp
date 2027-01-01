#pragma once

#include "dx12_hook_policy.hpp"
#include "menu_ui.hpp"
#include "preview_cache.hpp"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>

namespace vise::core {
class Dx12ImGuiOverlay;
}

namespace vise_menu {

// Draws MenuUi into the game's own D3D12 backbuffer through the core's
// Dx12ImGuiOverlay (Present / ExecuteCommandLists / ResizeBuffers hooks).
//
// The Windows runner presents D3D12, so the old D3D11 window overlay could never
// draw here (a layered window plus a flip-model swapchain is not possible under
// DXVK). This uses the same renderer as the working Luau overlay: one ImGui
// instance compiled into this plugin, one DX12 ImGui backend, drawing into the
// swapchain the game already presents.
class OverlayDx12 {
public:
    OverlayDx12();
    ~OverlayDx12();

    OverlayDx12(const OverlayDx12&) = delete;
    OverlayDx12& operator=(const OverlayDx12&) = delete;
    OverlayDx12(OverlayDx12&&) = delete;
    OverlayDx12& operator=(OverlayDx12&&) = delete;

    // `on_quick_waypoint` kept for call-site compatibility (polled on the script
    // thread by the trainer, as with the D3D11 overlay). `on_outcome` runs once on
    // the installer thread, unless stop() comes first. For any outcome other than
    // in_process nothing of this overlay is left, and the caller may start another
    // backend from there. The HRESULT bits are those of a failed install.
    bool start(MenuUi* ui,
               Dx12HookPolicy policy,
               std::function<HudState()> hud_provider,
               std::function<void()> on_quick_waypoint = {},
               std::function<void()> on_worker_exit = {},
               std::function<void(Dx12StartOutcome, std::uint32_t)> on_outcome = {});
    void stop();

    // vise_core's decision, for the follow_core policy.
    void note_core_hook(bool keeps) noexcept {
        core_hook_.store(keeps ? CoreHookAnswer::yes : CoreHookAnswer::no, std::memory_order_release);
    }

    [[nodiscard]] bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    // vise_core installs its own hook only while this is false: the menu's hook
    // has to be the lower one, and it has to be gone before the menu gives up on it.
    [[nodiscard]] bool install_pending() const noexcept { return install_pending_.load(std::memory_order_acquire); }

private:
    void render();
    // Takes out the hook and everything else start() set up. Runs on the installer
    // thread, or in stop() once that thread has ended. A hand-off to the other
    // backend is not the end of the menu's worker: on_worker_exit is not called.
    void release(bool worker_ended);

    MenuUi* ui_ = nullptr;
    std::function<HudState()> hud_provider_;
    std::function<void()> on_quick_waypoint_;
    std::function<void()> on_worker_exit_;

    std::unique_ptr<vise::core::Dx12ImGuiOverlay> overlay_;
    std::jthread installer_;
    std::atomic<bool> running_{false};
    std::atomic<bool> install_pending_{false};
    std::atomic<CoreHookAnswer> core_hook_{CoreHookAnswer::unknown};

    float font_density_ = 0.0f;
    std::uint32_t font_body_ = 0u;
    std::uint32_t font_bold_ = 0u;
    std::uint32_t font_title_ = 0u;

    struct CjkGlyphAtlas;
    std::unique_ptr<CjkGlyphAtlas> cjk_atlas_;
    std::uint32_t cjk_canvas_id_ = 0u;
    std::unique_ptr<art::PreviewCache> pictures_;
    std::uint32_t picture_canvas_ = 0;
    std::uint64_t picture_shown_ = 0;
    std::uint32_t picture_shown_preset_ = 0;
    std::uint32_t picture_shown_rev_ = 0;
    std::uint32_t studio_curtain_canvas_ = 0;
    std::uint32_t studio_curtain_rev_ = 0;
    std::uint32_t studio_curtain_w_ = 0;
    std::uint32_t studio_curtain_h_ = 0;
    std::uint32_t studio_thumb_canvas_ = 0;
    std::uint32_t studio_thumb_rev_ = 0;
};

} // namespace vise_menu
