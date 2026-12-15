// The ViceHook bridge's own overlay picture: with layer services, the bridge paints
// a frame the way ViceHook does (Direct2D/DirectWrite on the CPU) and hands the
// picture to the host; without them it keeps drawing through vise_draw_api_v1.

#include <vicehook/main.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/offline_core.hpp>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <vector>

namespace {

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (false)

constexpr uint32_t kW = 64u;
constexpr uint32_t kH = 32u;

struct Layer {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<uint8_t> rgba;
    uint32_t w = 0u;
    uint32_t h = 0u;
    unsigned pictures = 0;
    unsigned draws = 0;
    bool refuse = false;

    std::array<uint8_t, 4> at(uint32_t x, uint32_t y)
    {
        std::lock_guard lock(mutex);
        const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 4u;
        return {rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]};
    }
};

struct Fixture {
    vise::offline::Core core{nullptr, nullptr, true};
    vise::compat::ViceHookHostAttachment attachment{core};
    Layer layer;
    unsigned fallback_rects = 0;

    int hud()
    {
        vise_draw_api_v1 draw{};
        draw.size = sizeof(draw);
        draw.ctx = this;
        draw.viewport_width = static_cast<float>(kW);
        draw.viewport_height = static_cast<float>(kH);
        draw.draw_rect = [](void* ctx, float, float, float, float, float, float, float, float, float) noexcept {
            ++static_cast<Fixture*>(ctx)->fallback_rects;
        };
        return core.dispatch_hud(&draw) == VISE_OK ? 0 : 1;
    }

    // Publishes what was drawn since the last tick and waits for its picture.
    bool frame(const std::function<void()>& draw_calls)
    {
        unsigned before = 0;
        {
            std::lock_guard lock(layer.mutex);
            before = layer.pictures;
        }
        draw_calls();
        if (core.dispatch(0.016) != VISE_OK)
            return false;
        std::unique_lock lock(layer.mutex);
        return layer.changed.wait_for(lock, std::chrono::seconds(5), [&] { return layer.pictures > before; });
    }
};

bool close_to(std::array<uint8_t, 4> px, int r, int g, int b, int a, int tolerance = 2)
{
    const int want[4] = {r, g, b, a};
    for (int i = 0; i < 4; ++i) {
        const int d = static_cast<int>(px[static_cast<std::size_t>(i)]) - want[i];
        if (d < -tolerance || d > tolerance)
            return false;
    }
    return true;
}

// 4 x 4 white 24-bit BMP.
std::filesystem::path write_white_bmp(const std::filesystem::path& dir)
{
    const auto path = dir / L"vh_overlay_white.bmp";
    std::array<uint8_t, 54 + 48> bmp{};
    auto put32 = [&](std::size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i)
            bmp[at + static_cast<std::size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
    };
    bmp[0] = 'B';
    bmp[1] = 'M';
    put32(2, static_cast<uint32_t>(bmp.size()));
    put32(10, 54u);
    put32(14, 40u);
    put32(18, 4u);
    put32(22, 4u);
    bmp[26] = 1;
    bmp[28] = 24;
    put32(34, 48u);
    for (std::size_t i = 54; i < bmp.size(); ++i)
        bmp[i] = 0xFF;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
    return path;
}

} // namespace

int test_vicehook_overlay_layer()
{
    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t file[MAX_PATH]{};
    CHECK(dll && GetModuleFileNameW(dll, file, MAX_PATH) > 0);
    for (const char* name : {"drawTextFont", "drawPoly", "drawLine", "beginMask", "endMask", "drawImageAdd",
                             "preloadTextures", "releaseTexture"})
        CHECK(GetProcAddress(dll, name) != nullptr);

    Fixture fx;
    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.ctx = &fx.layer;
    services.layer_update = [](void* ctx, const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t stride) -> int {
        auto& layer = *static_cast<Layer*>(ctx);
        {
            std::lock_guard lock(layer.mutex);
            if (layer.refuse) {
                ++layer.pictures;
            } else {
                layer.w = w;
                layer.h = h;
                layer.rgba.assign(rgba, rgba + static_cast<std::size_t>(stride) * h);
                ++layer.pictures;
            }
        }
        layer.changed.notify_all();
        return layer.refuse ? 0 : 1;
    };
    services.layer_draw = [](void* ctx, float x, float y, float w, float h) -> int {
        auto& layer = *static_cast<Layer*>(ctx);
        std::lock_guard lock(layer.mutex);
        ++layer.draws;
        return x == 0.0f && y == 0.0f && w == static_cast<float>(kW) && h == static_cast<float>(kH) ? 1 : 0;
    };
    CHECK(fx.attachment.attach_from_path(file, &services));

    // The first tick starts the painter; the HUD pass tells it the viewport size.
    CHECK(fx.core.dispatch(0.016) == VISE_OK);
    CHECK(fx.hud() == 0);

    // Rectangles: opaque red on the left, half-transparent blue on the right (straight alpha).
    CHECK(fx.frame([] {
        drawRect(0.0f, 0.0f, 0.5f, 1.0f, 0xFF0000FFu);
        drawRect(0.5f, 0.0f, 0.5f, 1.0f, 0x0000FF80u);
    }));
    CHECK(fx.layer.w == kW && fx.layer.h == kH);
    CHECK(close_to(fx.layer.at(10, 10), 255, 0, 0, 255));
    CHECK(close_to(fx.layer.at(50, 10), 0, 0, 255, 128));
    CHECK(fx.hud() == 0);
    CHECK(fx.layer.draws == 1u && fx.fallback_rects == 0u);

    // Polygon and line.
    CHECK(fx.frame([] {
        const float tri[] = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f};
        drawPoly(tri, 3, 0x00FF00FFu);
        drawLine(0.0f, 0.9f, 1.0f, 0.9f, 0.1f, 0xFFFFFFFFu);
    }));
    CHECK(close_to(fx.layer.at(4, 4), 0, 255, 0, 255));
    CHECK(fx.layer.at(60, 20)[3] == 0u);
    CHECK(close_to(fx.layer.at(60, 29), 255, 255, 255, 255));

    // Text: drawn, and in the requested font.
    std::vector<uint8_t> impact;
    std::vector<uint8_t> light;
    CHECK(fx.frame([] { drawTextFont("Hamburg", 0.05f, 0.1f, 0.6f, 0xFFFFFFFFu, 0, 1); }));
    impact = fx.layer.rgba;
    CHECK(fx.frame([] { drawTextFont("Hamburg", 0.05f, 0.1f, 0.6f, 0xFFFFFFFFu, 0, 4); }));
    light = fx.layer.rgba;
    std::size_t lit = 0;
    for (std::size_t i = 3; i < impact.size(); i += 4)
        lit += impact[i] != 0u;
    CHECK(lit > 20u && impact != light);

    // Mask: nothing shows through a closed grid.
    CHECK(fx.frame([] {
        const uint8_t closed[4] = {};
        beginMask(closed, 2, 2);
        drawRect(0.0f, 0.0f, 1.0f, 1.0f, 0xFFFFFFFFu);
        endMask();
        drawRect(0.0f, 0.0f, 0.1f, 0.1f, 0xFF00FFFFu);
    }));
    CHECK(fx.layer.at(32, 16)[3] == 0u);
    CHECK(close_to(fx.layer.at(2, 1), 255, 0, 255, 255));

    // Additive light: a white picture tinted red adds red to black.
    const auto dll_dir = std::filesystem::path(file).parent_path();
    const auto bmp = write_white_bmp(dll_dir);
    const int tex = createTexture("vh_overlay_white.bmp");
    CHECK(tex > 0);
    preloadTextures(&tex, 1);
    CHECK(fx.frame([tex] {
        drawRect(0.0f, 0.0f, 1.0f, 1.0f, 0x000000FFu);
        drawImageAdd(tex, 0.0f, 0.0f, 1.0f, 1.0f, 0xFF000080u);
    }));
    CHECK(close_to(fx.layer.at(32, 16), 255, 0, 0, 255));
    CHECK(fx.frame([tex] { drawImage(tex, 0.0f, 0.0f, 0.5f, 0.0f, 1.0f); }));
    CHECK(close_to(fx.layer.at(10, 10), 255, 255, 255, 255)); // h <= 0 keeps the aspect: 32 x 32
    CHECK(fx.layer.at(10, 31)[3] != 0u && fx.layer.at(40, 10)[3] == 0u);
    releaseTexture(tex);

    // An empty frame shows nothing.
    CHECK(fx.core.dispatch(0.016) == VISE_OK);
    {
        const unsigned draws = fx.layer.draws;
        CHECK(fx.hud() == 0);
        CHECK(fx.layer.draws == draws && fx.fallback_rects == 0u);
    }

    // ViceHook's notification: bottom left.
    CHECK(fx.frame([] { showNotification("Round 2"); }));
    CHECK(fx.layer.at(3, static_cast<uint32_t>(0.88f * kH))[3] > 100u);
    CHECK(fx.layer.at(60, 2)[3] == 0u);

    // A refused picture falls back to the host's draw API.
    {
        std::lock_guard lock(fx.layer.mutex);
        fx.layer.refuse = true;
    }
    CHECK(fx.frame([] { drawRect(0.1f, 0.1f, 0.2f, 0.2f, 0xFFFFFFFFu); }));
    drawRect(0.1f, 0.1f, 0.2f, 0.2f, 0xFFFFFFFFu);
    CHECK(fx.core.dispatch(0.016) == VISE_OK);
    CHECK(fx.hud() == 0);
    CHECK(fx.fallback_rects >= 1u);

    fx.attachment.detach();
    std::error_code ec;
    std::filesystem::remove(bmp, ec);
    return 0;
}
