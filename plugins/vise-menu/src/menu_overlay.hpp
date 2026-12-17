#pragma once

#include "menu_ui.hpp"
#include "overlay_d3d11.hpp"
#include "overlay_dx12.hpp"

#include <functional>

namespace vise_menu {

// Picks the renderer for the runner it finds itself in:
//   * Wine / Proton on a D3D12-only runner: the DX12 overlay (a layered D3D11
//     window plus a flip-model swap chain is not possible under DXVK, so the
//     D3D11 overlay draws nothing there).
//   * ReShade present on Windows: the in-process DX12 overlay, so VISE Menu
//     never spins up a separate D3D11 device/swapchain/HWND for ReShade's
//     dxgi/d3d11 proxy to intercept or occlude.
//   * Native Windows (no ReShade): the trusted D3D11 overlay, as before.
//   * VISE_MENU_OVERLAY=dx12 or d3d11 overrides the automatic choice.
// Each is the other's fallback if it fails to start.
class MenuOverlay {
public:
    MenuOverlay() = default;

    bool start(MenuUi* ui,
               std::function<HudState()> hud_provider,
               std::function<void()> on_quick_waypoint = {},
               std::function<void()> on_worker_exit = {},
               const vise_host_api_v1* host = nullptr);
    void stop();

    [[nodiscard]] bool is_running() const noexcept {
        return using_dx12_ ? dx12_.is_running() : d3d11_.is_running();
    }
    [[nodiscard]] const char* backend() const noexcept {
        return using_dx12_ ? "DX12" : "D3D11";
    }
    [[nodiscard]] const char* backend_reason() const noexcept {
        return backend_reason_;
    }

private:
    OverlayDx12 dx12_;
    OverlayD3D11 d3d11_;
    const char* backend_reason_ = nullptr;
    bool using_dx12_ = false;
    bool started_ = false;
};

} // namespace vise_menu
