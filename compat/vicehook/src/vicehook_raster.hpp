#pragma once

// CPU picture of a ViceHook overlay frame, painted the way ViceHook paints it.
//
// ViceHook draws its overlay with Direct2D and DirectWrite on the CPU (software
// target, 96 dpi, grayscale text antialiasing) into a premultiplied picture that
// covers the game window. This class paints a bridge frame the same way on a
// worker thread and hands each new picture, as straight-alpha RGBA8, to a sink
// that shows it over the game (the DX12 overlay draws it as one full-viewport
// texture). Text keeps ViceHook's fonts, images their bilinear scaling, and
// drawImageAdd its additive light, so a plugin looks the same under VISE.

#include "compat_overlay.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace vise::compat {

class ViceHookRaster {
public:
    using Command = CompatOverlayState::DrawCommand;
    // Receives a w x h straight-alpha RGBA8 picture (tight rows). Called on the
    // raster thread. Returns false when the picture could not be shown.
    using SinkFn = int (*)(void* ctx, const uint8_t* rgba, uint32_t w, uint32_t h);

    ViceHookRaster() = default;
    ViceHookRaster(const ViceHookRaster&) = delete;
    ViceHookRaster& operator=(const ViceHookRaster&) = delete;
    ~ViceHookRaster();

    // Starts the raster thread. False if Direct2D, DirectWrite or the thread are unavailable.
    bool start(SinkFn sink, void* sink_ctx);
    // Stops and joins the raster thread. Never call it while holding a lock the sink takes.
    void stop() noexcept;
    bool running() const noexcept { return running_.load(std::memory_order_acquire); }

    // Viewport size in pixels, from the HUD render thread.
    void set_viewport(uint32_t width, uint32_t height) noexcept;
    // The frame to show (image commands carry their texture path in text).
    void submit(std::vector<Command> commands) noexcept;
    // True while the last submitted frame draws something and its picture has been delivered.
    bool showing() const noexcept;
    // True when the sink refused the last picture (the host could not show it).
    bool refused() const noexcept { return refused_.load(std::memory_order_acquire); }

    // Decodes textures ahead of time on a worker thread.
    void preload(std::vector<std::string> utf8_paths) noexcept;
    // Lets a texture's decoded pixels go (decoded again if drawn later).
    void release(std::string utf8_path) noexcept;

    // Paints commands synchronously into a w x h straight-alpha RGBA8 picture (tests).
    static bool paint_once(const std::vector<Command>& commands, uint32_t width, uint32_t height,
                           std::vector<uint8_t>& out_rgba);
    // Measures drawText (font 0) width as a fraction of viewport_w, trailing spaces included.
    static float measure_text_width(std::string_view utf8, float size,
                                    float viewport_w, float viewport_h) noexcept;

    struct Impl;

private:
    void thread_main() noexcept;

    std::shared_ptr<Impl> impl_;
    std::atomic_int ready_{0};
    std::thread thread_;
    std::atomic_bool running_{false};
    std::atomic_bool has_content_{false};
    std::atomic_bool delivered_{false};
    std::atomic_bool refused_{false};

    std::mutex mutex_;
    std::condition_variable wake_;
    bool quit_ = false;
    bool frame_ready_ = false;
    std::vector<Command> next_;
    uint32_t width_ = 0u;
    uint32_t height_ = 0u;
    std::vector<std::string> releases_;
    SinkFn sink_ = nullptr;
    void* sink_ctx_ = nullptr;
};

} // namespace vise::compat
