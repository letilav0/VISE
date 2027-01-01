#pragma once

#include "preview.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace vise_menu::art {

struct Frame;

enum class PresetCaptureTier : std::uint8_t {
    None = 0u,
    AutoSnap = 1u,
    Studio = 2u,
};

struct CropRectNormalized {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
};

struct FrameDiffMetrics {
    float mean_abs_diff = 0.0f;    // Mean per-channel absolute diff [0..255]
    float changed_fraction = 0.0f; // Fraction of pixels with max-channel diff > 16
};

// Computes pixel difference metrics between two 512x256 RGBA8 frames (used to
// verify vehicle presence against the empty studio baseline and dual-frame
// streaming convergence before saving).
[[nodiscard]] FrameDiffMetrics compute_frame_diff_512x256(
    const std::uint32_t* a_rgba,
    const std::uint32_t* b_rgba) noexcept;

// Composites a converged high-altitude studio vehicle frame onto a clean
// silver-white studio cyclorama gradient with a soft grounded contact shadow,
// using border-seeded flood fill against empty_stage_rgba so interior chrome,
// glass, and blue paint never get punched out.
// Falls back cleanly (leaving out_rgba = car_rgba) if the mask fails sanity checks.
[[nodiscard]] bool composite_studio_cyclorama_512x256(
    const std::uint32_t* car_rgba,
    const std::uint32_t* empty_stage_rgba,
    std::vector<std::uint32_t>& out_rgba);

// Area-averaged downscale (or bilinear upscale) of a normalized crop from an
// RGBA8 backbuffer into an exact 512x256 (2:1) RGBA8 thumbnail.
// Adjusts the crop to exact 2:1 pixel aspect ratio around its center while
// clamping strictly inside [0, src_w] x [0, src_h].
[[nodiscard]] bool crop_and_scale_rgba_to_512x256(
    const std::uint8_t* src_rgba,
    std::uint32_t src_w,
    std::uint32_t src_h,
    CropRectNormalized crop,
    std::vector<std::uint32_t>& out_rgba_512x256);

// Builds a dimmed, frosted-glass freeze-frame curtain texture from a full
// RGBA8 game frame for zero-flicker studio capture.
[[nodiscard]] bool make_curtain_frame_rgba(
    const std::uint8_t* src_rgba,
    std::uint32_t src_w,
    std::uint32_t src_h,
    std::uint32_t dst_w,
    std::uint32_t dst_h,
    std::vector<std::uint32_t>& out_rgba);

// Explicit stack-scoped COM/WIC session for background worker threads.
// Owns an IWICImagingFactory on the current thread stack and guarantees
// IWICImagingFactory::Release() completes before CoUninitialize() and before
// std::thread::join(), avoiding any thread_local COM/WIC teardown under the
// Windows DLL_PROCESS_DETACH loader lock. Supports nesting via prev_ chaining.
class ScopedWicSession {
public:
    ScopedWicSession() noexcept;
    ~ScopedWicSession() noexcept;

    ScopedWicSession(const ScopedWicSession&) = delete;
    ScopedWicSession& operator=(const ScopedWicSession&) = delete;
    ScopedWicSession(ScopedWicSession&&) = delete;
    ScopedWicSession& operator=(ScopedWicSession&&) = delete;

    [[nodiscard]] bool ready() const noexcept { return factory_ != nullptr; }

private:
    friend struct WicSessionAccess;

    ScopedWicSession* prev_ = nullptr;
    void* factory_ = nullptr;
#ifdef _WIN32
    bool com_initialized_ = false;
#endif
};

// Thread-safe persistent store for locally captured vehicle preset 2D previews:
//   <dir>/<8HEX>.jpg      (Studio-grade capture; highest priority)
//   <dir>/<8HEX>.auto.jpg (Silent live hover auto-capture; upgradable by studio)
// Falls back to uncompressed 24-bit BMP (.bmp / .auto.bmp) if WIC is unavailable.
class PresetPreviewStore {
public:
    static constexpr int kWidth = 512;
    static constexpr int kHeight = 256;

    PresetPreviewStore() = default;
    PresetPreviewStore(const PresetPreviewStore&) = delete;
    PresetPreviewStore& operator=(const PresetPreviewStore&) = delete;

    void set_directory_override(std::filesystem::path dir);
    void clear_directory_override();
    [[nodiscard]] std::filesystem::path directory();

    void rescan();
    [[nodiscard]] PresetCaptureTier tier(std::uint32_t preset);
    [[nodiscard]] std::uint32_t revision(std::uint32_t preset);
    [[nodiscard]] std::uint32_t global_revision() const noexcept;

    [[nodiscard]] std::size_t count_studio(std::span<const std::uint32_t> presets);
    [[nodiscard]] std::size_t count_any(std::span<const std::uint32_t> presets);

    // Returns a hot in-memory Frame immediately when the requested preset and
    // revision were captured in this session (0 ms disk latency).
    [[nodiscard]] std::shared_ptr<const Frame> get_hot_frame(
        std::uint32_t preset, std::uint32_t expected_rev);

    // Encodes and atomically saves a 512x256 RGBA8 capture to disk and updates
    // the in-memory index and hot frame cache.
    // Saving PresetCaptureTier::Studio automatically removes any stale AutoSnap file.
    [[nodiscard]] bool save(std::uint32_t preset,
                            PresetCaptureTier tier,
                            const std::uint32_t* rgba_512x256);

    // Loads a 512x256 RGBA8 frame from hot cache or disk (Studio preferred over AutoSnap).
    [[nodiscard]] bool load(std::uint32_t preset,
                            std::vector<std::uint32_t>& out_rgba,
                            PresetCaptureTier* out_tier = nullptr);

    // Deletes all cached preset preview images from disk and clears the index.
    std::size_t clear_all();

private:
    struct Impl;
    Impl& impl();
    const Impl& impl() const;
};

[[nodiscard]] PresetPreviewStore& global_preset_preview_store() noexcept;

} // namespace vise_menu::art
