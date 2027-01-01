#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vise_menu {

struct StudioOverlaySnapshot {
    bool curtain_visible = false;
    bool cancelling = false;
    std::uint32_t curtain_revision = 0u;
    std::uint32_t curtain_width = 0u;
    std::uint32_t curtain_height = 0u;
    std::shared_ptr<const std::vector<std::uint32_t>> curtain_rgba{};
    std::uint32_t thumb_revision = 0u;
    std::shared_ptr<const std::vector<std::uint32_t>> last_thumb_rgba{};
    std::string heading_text{};
    std::string current_label{};
    std::string status_detail{};
    std::uint32_t completed = 0u;
    std::uint32_t total = 0u;
    std::uint32_t saved = 0u;
    std::uint32_t skipped = 0u;
    std::uint32_t failed = 0u;
    double elapsed_sec = 0.0;
    double eta_sec = -1.0;
};

// Lock-safe bridge shared between StudioPresetCapture (script thread) and the
// D3D11/DX12 overlay render thread.
class StudioOverlayBridge {
public:
    void publish(StudioOverlaySnapshot snap) {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!state_.curtain_visible && snap.curtain_visible) {
            rendered_frames_.store(0u, std::memory_order_release);
        }
        visible_.store(snap.curtain_visible, std::memory_order_release);
        state_ = std::move(snap);
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mutex_);
        visible_.store(false, std::memory_order_release);
        cancel_.store(false, std::memory_order_release);
        rendered_frames_.store(0u, std::memory_order_release);
        state_ = {};
    }

    [[nodiscard]] StudioOverlaySnapshot snapshot() const {
        std::lock_guard<std::mutex> lk(mutex_);
        return state_;
    }

    [[nodiscard]] bool curtain_visible() const noexcept {
        return visible_.load(std::memory_order_acquire);
    }

    void note_curtain_frame_rendered() noexcept {
        rendered_frames_.fetch_add(1u, std::memory_order_acq_rel);
    }

    [[nodiscard]] std::uint32_t curtain_rendered_frames() const noexcept {
        return rendered_frames_.load(std::memory_order_acquire);
    }

    void request_cancel() noexcept {
        cancel_.store(true, std::memory_order_release);
    }

    void clear_cancel() noexcept {
        cancel_.store(false, std::memory_order_release);
    }

    [[nodiscard]] bool cancel_requested() const noexcept {
        return cancel_.load(std::memory_order_acquire);
    }

private:
    mutable std::mutex mutex_{};
    StudioOverlaySnapshot state_{};
    std::atomic<bool> visible_{false};
    std::atomic<bool> cancel_{false};
    std::atomic<std::uint32_t> rendered_frames_{0u};
};

[[nodiscard]] inline StudioOverlayBridge& global_studio_overlay_bridge() noexcept {
    static StudioOverlayBridge instance{};
    return instance;
}

} // namespace vise_menu
