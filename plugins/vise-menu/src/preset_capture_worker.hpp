#pragma once

#include "preset_preview_store.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace vise_menu {

struct PresetCaptureResult {
    std::uint64_t seq = 0u;
    std::uint32_t preset = 0u;
    art::PresetCaptureTier tier = art::PresetCaptureTier::None;
    bool ok = false;
    std::vector<std::uint32_t> thumb_rgba{};
};

struct CurtainCaptureResult {
    std::uint64_t seq = 0u;
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    bool ok = false;
    std::vector<std::uint32_t> rgba{};
};

struct ProbeFrameResult {
    std::uint64_t seq = 0u;
    bool ok = false;
    std::vector<std::uint32_t> rgba_512x256{};
};

// Dedicated background worker for non-blocking game frame capture, cropping,
// frosting, and disk encoding. Never blocks the script tick or Present thread.
class PresetCaptureWorker {
public:
    using FrameGrabFn = std::function<bool(std::uint32_t& out_w,
                                           std::uint32_t& out_h,
                                           std::vector<std::uint8_t>& out_rgba)>;

    PresetCaptureWorker() = default;
    PresetCaptureWorker(const PresetCaptureWorker&) = delete;
    PresetCaptureWorker& operator=(const PresetCaptureWorker&) = delete;
    ~PresetCaptureWorker();

    // Test hook: override the live DX12/PrintWindow grabber with a synthetic frame source.
    void set_frame_grabber(FrameGrabFn fn);

    // Non-blocking: queues a preset thumbnail capture if worker is idle.
    // Returns job sequence (>0) when accepted, 0 when busy or shutting down.
    [[nodiscard]] std::uint64_t request_preset_capture(
        std::uint32_t preset,
        art::PresetCaptureTier tier,
        art::CropRectNormalized crop);

    // Non-blocking: grabs and crops a 512x256 RGBA8 probe frame WITHOUT saving to
    // disk (used by StudioPresetCapture for empty-stage baseline capture and
    // dual-frame streaming convergence verification).
    [[nodiscard]] std::uint64_t request_probe_frame(art::CropRectNormalized crop);

    // Non-blocking: composites (if empty_stage provided) and saves an already-converged
    // 512x256 studio RGBA8 frame to disk on the worker thread.
    [[nodiscard]] std::uint64_t request_save_studio_frame(
        std::uint32_t preset,
        std::vector<std::uint32_t> car_rgba_512x256,
        std::shared_ptr<const std::vector<std::uint32_t>> empty_stage_512x256);

    // Non-blocking fire-and-forget async studio save on a dedicated save thread so
    // cyclorama compositing + WIC JPEG encoding never stall the capture state machine.
    // Returns seq > 0 when queued (moving car_rgba_512x256), or 0 when the bounded
    // queue is full or shutting down (leaving car_rgba_512x256 intact for retry).
    [[nodiscard]] std::uint64_t enqueue_studio_save(
        std::uint32_t preset,
        std::vector<std::uint32_t>&& car_rgba_512x256,
        std::shared_ptr<const std::vector<std::uint32_t>> empty_stage_512x256);
    [[nodiscard]] std::size_t pending_save_count() const noexcept;
    void drain_save_results(std::vector<PresetCaptureResult>& out);

    // Non-blocking: queues a freeze-frame curtain capture if worker is idle.
    [[nodiscard]] std::uint64_t request_curtain_capture(
        std::uint32_t dst_w = 640u,
        std::uint32_t dst_h = 360u);

    [[nodiscard]] bool is_busy() const noexcept;
    [[nodiscard]] bool take_preset_result(PresetCaptureResult& out);
    [[nodiscard]] bool take_probe_result(ProbeFrameResult& out);
    [[nodiscard]] bool take_curtain_result(CurtainCaptureResult& out);

    void shutdown();

private:
    enum class JobKind : std::uint8_t { None, Preset, Probe, SaveStudio, Curtain };

    struct Job {
        JobKind kind = JobKind::None;
        std::uint64_t seq = 0u;
        std::uint32_t preset = 0u;
        art::PresetCaptureTier tier = art::PresetCaptureTier::None;
        art::CropRectNormalized crop{};
        std::uint32_t curtain_w = 640u;
        std::uint32_t curtain_h = 360u;
        std::vector<std::uint32_t> car_rgba{};
        std::shared_ptr<const std::vector<std::uint32_t>> empty_stage_rgba{};
    };

    struct SaveJob {
        std::uint64_t seq = 0u;
        std::uint32_t preset = 0u;
        std::vector<std::uint32_t> car_rgba{};
        std::shared_ptr<const std::vector<std::uint32_t>> empty_stage_rgba{};
    };

    void ensure_started_locked();
    void ensure_save_worker_started_locked();
    void run();
    void run_save_worker();
    bool grab_live_frame(std::uint32_t& out_w,
                         std::uint32_t& out_h,
                         std::vector<std::uint8_t>& out_rgba) const;
    bool grab_live_frame_scaled(art::CropRectNormalized crop,
                                std::uint32_t dst_w,
                                std::uint32_t dst_h,
                                std::vector<std::uint8_t>& out_rgba) const;

    mutable std::mutex mutex_{};
    std::condition_variable wake_{};
    std::thread worker_{};
    FrameGrabFn grabber_override_{};
    bool stopping_ = false;
    std::atomic<bool> busy_{false};
    std::uint64_t next_seq_ = 1u;
    Job pending_job_{};
    std::optional<PresetCaptureResult> completed_preset_{};
    std::optional<ProbeFrameResult> completed_probe_{};
    std::optional<CurtainCaptureResult> completed_curtain_{};

    mutable std::mutex save_mutex_{};
    std::condition_variable save_wake_{};
    std::thread save_worker_{};
    bool save_stopping_ = false;
    std::uint64_t next_save_seq_ = 1u;
    std::atomic<std::size_t> pending_saves_{0u};
    std::deque<SaveJob> save_queue_{};
    std::deque<PresetCaptureResult> completed_saves_{};
};

} // namespace vise_menu
