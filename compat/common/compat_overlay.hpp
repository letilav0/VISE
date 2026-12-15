#pragma once

#include <vise.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace vise::compat {

// Thread-safe immediate-mode 2D draw list and corner notification stack shared
// by the ViceHook and ScriptHook-VI compatibility layers.
//
// Script fibers append normalized (0..1) commands during a tick; begin_frame()
// publishes the previous frame's commands to the render snapshot and clears the
// pending buffer. render() replays the published snapshot plus active toasts
// through VISE's ABI 1.4 vise_draw_api_v1 callback.
class CompatOverlayState {
public:
    static constexpr std::size_t max_draw_commands = 8192u;
    static constexpr std::size_t max_notifications = 5u;
    static constexpr std::size_t max_textures = 1024u;

    using DrawImageFn = int (VISE_CALL *)(void* ctx, vise_str_view_t utf8_path,
                                          float x, float y, float w, float h,
                                          float r, float g, float b, float a);

    enum class CommandKind : uint8_t {
        rect = 0,
        text = 1,
        image = 2,
        // ViceHook overlay extensions (larp-support branch and Leonida Undead).
        image_additive = 3, // rgba = tint; its low byte is the strength, 128 = as is
        polygon = 4,        // points = x0, y0, x1, y1, ...
        line = 5,           // points = x1, y1, x2, y2; w = width in 0..1 of the viewport height
        mask_begin = 6,     // mask = mask_w x mask_h opacities stretched over the viewport
        mask_end = 7,
    };

    static constexpr int32_t max_font = 5;
    static constexpr int max_polygon_points = 64;
    static constexpr int max_mask_dim = 512;

    struct DrawCommand {
        CommandKind kind = CommandKind::rect;
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        float size_or_opacity = 0.0f;
        uint32_t rgba = 0u;
        int32_t align = VISE_TEXT_ALIGN_LEFT;
        uint32_t texture_id = 0u;
        int32_t font = 0;
        uint16_t mask_w = 0u;
        uint16_t mask_h = 0u;
        std::string text;
        std::vector<float> points;
        std::vector<uint8_t> mask;

        bool operator==(const DrawCommand&) const = default;
    };

    struct Notification {
        std::string text;
        std::chrono::steady_clock::time_point expires_at{};
    };

    struct ActiveNotification {
        std::string text;
        std::chrono::milliseconds remaining{};
    };

    struct TextureRecord {
        uint32_t id = 0u;
        void* owner_module = nullptr;
        std::filesystem::path resolved_path;
        std::string resolved_utf8;
        uint32_t width = 0u;
        uint32_t height = 0u;
    };

    struct Stats {
        std::size_t pending_commands = 0u;
        std::size_t published_commands = 0u;
        std::size_t active_notifications = 0u;
        std::size_t loaded_textures = 0u;
    };

    void begin_frame() noexcept;
    void commit_frame() noexcept;
    void clear_all() noexcept;

    void add_rect(float x, float y, float w, float h, uint32_t rgba) noexcept;
    void add_text(std::string_view utf8, float x, float y, float size_fraction,
                  uint32_t rgba, int32_t align, int32_t font = 0) noexcept;
    bool add_image(uint32_t texture_id, float x, float y, float w, float h,
                   uint32_t rgba) noexcept;
    bool add_image_additive(uint32_t texture_id, float x, float y, float w, float h,
                            uint32_t tint) noexcept;
    void add_polygon(const float* xy, int count, uint32_t rgba) noexcept;
    void add_line(float x1, float y1, float x2, float y2, float width, uint32_t rgba) noexcept;
    void begin_mask(const uint8_t* alpha, int w, int h) noexcept;
    void end_mask() noexcept;

    // Registers a texture path (if the file exists and is a regular file).
    // Returns 0 on failure, or a 1-based texture id on success.
    uint32_t register_texture(void* owner_module,
                              const std::filesystem::path& base_dir,
                              std::string_view utf8_path) noexcept;
    void unregister_module_textures(void* owner_module) noexcept;
    bool has_texture(uint32_t texture_id) const noexcept;
    // Resolved UTF-8 path of a registered texture, or an empty string.
    std::string texture_path(uint32_t texture_id) const;

    void push_notification(std::string_view utf8, int32_t duration_ms = 4500) noexcept;

    void render(const vise_draw_api_v1* draw,
                DrawImageFn draw_image_cb = nullptr,
                void* draw_image_ctx = nullptr) const noexcept;

    Stats stats() const noexcept;
    std::vector<DrawCommand> snapshot_commands() const;
    // The commands render() replays, each image command's text set to its
    // texture's resolved UTF-8 path.
    std::vector<DrawCommand> snapshot_resolved() const;
    std::vector<ActiveNotification> active_notifications(
        std::chrono::steady_clock::time_point now) const;

private:
    bool push(DrawCommand&& cmd) noexcept;
    static void unpack_rgba(uint32_t rgba, float& r, float& g, float& b, float& a) noexcept;

    mutable std::mutex mutex_;
    std::vector<DrawCommand> pending_;
    std::vector<DrawCommand> published_;
    std::vector<Notification> notifications_;
    std::vector<TextureRecord> textures_;
    uint32_t next_texture_id_ = 1u;
};

} // namespace vise::compat
