// OverlayD3D11 worker lifecycle, including recovery from a closed overlay HWND.

#include "../src/external_hud_render.hpp"
#include "../src/external_hud_images_dx11.hpp"
#include <vise/external_hud_images.hpp>
#include <fstream>
#include "../src/input_nav.hpp"
#include "../src/menu_ui.hpp"
#include "../src/overlay_boot_wait.hpp"
#include "../src/overlay_d3d11.hpp"
#include "../src/studio_overlay_render.hpp"
#include "staged_core.hpp"

#include <vise/dx12_hook_discovery.hpp>
#include <vise/dx12_imgui_overlay.hpp>
#include <vise/external_hud.hpp>
#include <vise/vise_ini_path.hpp>

#include <imgui.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <unordered_set>
#include <windows.h>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "FAIL (line %d): %s\n", __LINE__, #cond); \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)

int VISE_CALL read_test_image(vise_external_hud_image_v1_t* req) {
    return vise::core::external_hud_read_image(req);
}
void test_external_image_gpu_cache() {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)));
    if (!device) return;
    const uint8_t rgba[8] = {255,0,0,255, 0,255,0,255};
    CHECK(vise::core::external_hud_store_atlas(rgba, 2, 1));
    const auto id = vise::core::external_hud_atlas_id();
    vise_menu::ExternalHudImagesD3D11 cache;
    cache.set_reader(&read_test_image);
    const auto texture = cache.resolve(device.Get(), id);
    CHECK(texture != 0);
    for (int frame = 0; frame < 10000; ++frame) {
        cache.begin_frame();
        CHECK(cache.resolve(device.Get(), id) == texture);
        CHECK(cache.resource_count() == 1 && cache.resource_bytes() == 8);
    }
    CHECK(vise::core::external_hud_store_atlas(rgba, 2, 1));
    CHECK(cache.resolve(device.Get(), id) == texture); // same frame keeps its SRV
    cache.begin_frame();
    CHECK(cache.resolve(device.Get(), id) != 0);
    CHECK(cache.resource_count() == 1 && cache.resource_bytes() == 8);
    cache.reset();
    CHECK(cache.resource_count() == 0 && cache.resource_bytes() == 0);
    CHECK(cache.resolve(device.Get(), id) != 0);
}

void test_external_image_cache_drops_old_canvases() {
    using namespace vise::core;
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)));
    if (!device) return;
    vise_menu::ExternalHudImagesD3D11 cache;
    cache.set_reader(&read_test_image);
    const auto kept = external_hud_create_canvas(4u, 4u);
    for (int frame = 0; frame < 300; ++frame) {
        external_hud_begin_canvas_frame();
        const auto id = external_hud_create_canvas(8u, 8u);
        CHECK(id != 0u && external_hud_destroy_canvas(id));
        cache.begin_frame();
        // Drawn first, so a full cache must not take it from this draw list.
        const auto texture = cache.resolve(device.Get(), kept);
        CHECK(texture != 0 && cache.resolve(device.Get(), id) != 0);
        CHECK(cache.resolve(device.Get(), kept) == texture);
    }
    CHECK(cache.resource_count() <= 81u);

    // One draw list may use more canvases than can be live at once.
    std::vector<uint32_t> many;
    external_hud_begin_canvas_frame();
    for (int i = 0; i < 200; ++i) {
        many.push_back(external_hud_create_canvas(8u, 8u));
        CHECK(external_hud_destroy_canvas(many.back()));
    }
    cache.begin_frame();
    for (const auto id : many)
        CHECK(cache.resolve(device.Get(), id) != 0);
    CHECK(external_hud_destroy_canvas(kept));
}

void test_worker_exit_callback_runs_once_per_worker() {
    vise_menu::MenuUi ui;
    vise_menu::OverlayD3D11 overlay;
    std::atomic<int> exits{0};
    auto hud = []() { return vise_menu::HudState{}; };
    auto on_exit = [&exits]() { exits.fetch_add(1, std::memory_order_acq_rel); };

    // A stop straight after start may reach the worker before its loop does;
    // the exit callback still runs.
    CHECK(overlay.start(&ui, hud, {}, on_exit));
    overlay.stop();
    CHECK(!overlay.is_running());
    CHECK(exits.load() == 1);

    // A second worker runs it again, once.
    CHECK(overlay.start(&ui, hud, {}, on_exit));
    overlay.stop();
    CHECK(exits.load() == 2);

    // stop() on a stopped overlay runs nothing more.
    overlay.stop();
    CHECK(exits.load() == 2);
}

void test_no_exit_callback_is_fine() {
    vise_menu::MenuUi ui;
    vise_menu::OverlayD3D11 overlay;
    CHECK(overlay.start(&ui, []() { return vise_menu::HudState{}; }));
    overlay.stop();
    CHECK(!overlay.is_running());
}

template <typename Predicate>
bool wait_for(Predicate&& ready) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < end) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (ready()) return true;
        Sleep(16);
    }
    return false;
}

void test_worker_recovers_window_close() {
    const HWND game = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, L"STATIC", L"Game window fixture",
                                     WS_POPUP | WS_VISIBLE, 0, 0, 800, 600,
                                     nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(game != nullptr);
    if (!game) return;

    vise_menu::MenuUi ui;
    vise_menu::OverlayD3D11 overlay;
    std::atomic<bool> menu_reported_open{false};
    std::atomic<int> exits{0};
    CHECK(overlay.start(&ui, [&]() {
        menu_reported_open.store(ui.is_open());
        return vise_menu::HudState{};
    }, {}, [&]() { ++exits; }));
    ui.request_open();

    constexpr auto overlay_class = L"ViseMenuTransparentOverlayClass";
    HWND first = nullptr;
    const bool opened = wait_for([&]() {
        first = FindWindowW(overlay_class, nullptr);
        return first && IsWindowVisible(first) && menu_reported_open.load();
    });
    CHECK(opened);
    if (opened) {
        CHECK(PostMessageW(first, WM_CLOSE, 0, 0));
        CHECK(wait_for([&]() {
            const HWND replacement = FindWindowW(overlay_class, nullptr);
            return replacement && replacement != first && IsWindowVisible(replacement);
        }));
        CHECK(overlay.is_running());
        CHECK(exits.load() == 0);
    }

    // Losing the game HWND must also release the published menu/input state.
    DestroyWindow(game);
    CHECK(wait_for([&]() { return !menu_reported_open.load(); }));
    overlay.stop();
    CHECK(exits.load() == 1);
}

vise::core::ExternalHudBuffer* g_test_ext_hud_buf = nullptr;

int VISE_CALL test_poll_external_hud(vise_external_hud_poll_v1_t* io_poll) {
    if (!g_test_ext_hud_buf)
        return 0;
    return g_test_ext_hud_buf->read_snapshot(io_poll, false);
}

void test_external_hud_client_and_imgui_render() {
    using namespace vise::core;

    ExternalHudBuffer buf;
    g_test_ext_hud_buf = &buf;

    vise_menu::ExternalHudClient client;
    client.set_poll_fn_for_test(&test_poll_external_hud);

    // Build a minimal headless ImGui context (CPU font atlas only, zero GPU).
    ImGuiContext* ctx = ImGui::CreateContext();
    CHECK(ctx != nullptr);
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(2560.0f, 1440.0f);
    ImFont* font = io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    int tex_w = 0, tex_h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &tex_w, &tex_h);
    CHECK(font != nullptr && font->IsLoaded());

    // 1. When DX12 overlay is active, external HUD is suppressed -> overlay stays idle.
    buf.set_mode(ExternalHudMode::dx12_active);
    client.poll(2560.0f, 1440.0f, font, font);
    CHECK(!client.active());
    CHECK(!client.has_commands());
    CHECK(!vise_menu::overlay_hwnd_should_show(false, client.has_commands(), true, false, false));

    // 2. When DX12 Present is skipped (frame_gen_compat = safe), external HUD activates.
    buf.set_mode(ExternalHudMode::external_active);
    const auto asset_dir = std::filesystem::temp_directory_path() / "vise-external-image-test";
    std::filesystem::create_directories(asset_dir);
    // 1x1 24-bit BMP (red).
    const uint8_t bmp[58] = {0x42,0x4d,58,0,0,0,0,0,0,0,54,0,0,0,
        40,0,0,0,1,0,0,0,1,0,0,0,1,0,24,0,0,0,0,0,4,0,0,0,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,255,0};
    { std::ofstream out(asset_dir / "test.bmp", std::ios::binary);
      out.write(reinterpret_cast<const char*>(bmp), sizeof(bmp)); }
    external_hud_set_asset_roots({asset_dir});
    const uint8_t atlas_pixel[4] = {255,255,255,255};
    CHECK(store_installed_game_atlas(atlas_pixel, 1, 1));

    // An image that finds the store full of canvases loads once they have gone.
    for (const uint32_t size : {1024u, 128u, 16u, 1u})
        while (const uint32_t id = external_hud_create_canvas(size, size))
            external_hud_destroy_canvas(id);
    CHECK(external_hud_load_image("test.bmp") == 0u);
    external_hud_begin_canvas_frame();
    external_hud_begin_canvas_frame();
    CHECK(external_hud_load_image("test.bmp") != 0u);

    ExternalHudCaptureContext cap;
    cap.reset(1920.0f, 1080.0f);
    cap.record_push_clip_rect(10.0f, 10.0f, 600.0f, 400.0f);
    cap.record_rect(20.0f, 20.0f, 280.0f, 90.0f, 0.08f, 0.10f, 0.16f, 0.88f, 8.0f);
    cap.record_rect_outline(20.0f, 20.0f, 280.0f, 90.0f, 0.40f, 0.80f, 1.00f, 0.90f, 8.0f, 1.5f);
    cap.record_rect_gradient(24.0f, 24.0f, 272.0f, 12.0f,
                             1.0f, 0.2f, 0.6f, 0.9f,
                             0.2f, 0.8f, 1.0f, 0.9f,
                             VISE_GRADIENT_HORIZONTAL);
    cap.record_line(30.0f, 60.0f, 290.0f, 60.0f, 0.9f, 0.9f, 0.9f, 0.7f, 1.5f);
    cap.record_text(160.0f, 70.0f, "Emotes", 18.0f, 1.0f,
                    VISE_TEXT_WEIGHT_BOLD, 1.0f, 1.0f, 1.0f, 1.0f, VISE_TEXT_ALIGN_CENTER);
    // Intentionally leave clip rect unpopped before publish; finish_frame balances it.
    buf.publish(cap);

    client.poll(2560.0f, 1440.0f, font, font);
    CHECK(client.active());
    CHECK(client.has_commands());
    // Menu closed + non-empty external HUD => D3D11 overlay HWND wakes up.
    CHECK(vise_menu::overlay_hwnd_should_show(false, client.has_commands(), true, false, false));

    ImGui::NewFrame();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const int clip_depth_before = dl->_ClipRectStack.Size;
    const int vtx_before = dl->VtxBuffer.Size;
    const std::size_t rendered = client.render(dl, 2560.0f, 1440.0f, font, font);
    CHECK(rendered == 5u);
    CHECK(dl->VtxBuffer.Size > vtx_before);
    CHECK(dl->_ClipRectStack.Size == clip_depth_before);

    // Also verify render_external_hud_commands itself balances an unmatched raw PUSH_CLIP.
    vise_external_hud_cmd_v1_t raw_cmds[2]{};
    raw_cmds[0].kind = VISE_EXT_HUD_CMD_PUSH_CLIP;
    raw_cmds[0].x = 0.0f; raw_cmds[0].y = 0.0f; raw_cmds[0].w = 100.0f; raw_cmds[0].h = 100.0f;
    raw_cmds[1].kind = VISE_EXT_HUD_CMD_RECT;
    raw_cmds[1].x = 5.0f; raw_cmds[1].y = 5.0f; raw_cmds[1].w = 20.0f; raw_cmds[1].h = 20.0f;
    raw_cmds[1].r = 1.0f; raw_cmds[1].g = 1.0f; raw_cmds[1].b = 1.0f; raw_cmds[1].a = 1.0f;
    CHECK(vise_menu::render_external_hud_commands(
              dl, 2560.0f, 1440.0f, 1920.0f, 1080.0f, font, font, raw_cmds, 2u, nullptr, 0u) == 1u);
    CHECK(dl->_ClipRectStack.Size == clip_depth_before);
    ImGui::EndFrame();

    // 3. Consumer stops drawing -> zero stale frames, overlay returns to idle/hidden.
    cap.reset(2560.0f, 1440.0f);
    buf.publish(cap);
    client.poll(2560.0f, 1440.0f, font, font);
    CHECK(client.active());
    CHECK(!client.has_commands());
    CHECK(!vise_menu::overlay_hwnd_should_show(false, client.has_commands(), true, false, false));

    ImGui::DestroyContext(ctx);
    g_test_ext_hud_buf = nullptr;
}

void test_dx12_bridge_and_public_api_external_hud_routing() {
    using namespace vise::core;

    // Ensure no ImGui context is current during capture — proves the bridge and
    // public draw API route cleanly to ExternalHudCaptureContext without DX12 ImGui.
    ImGui::SetCurrentContext(nullptr);

    auto& global_buf = external_hud_buffer();
    global_buf.set_mode(ExternalHudMode::external_active);
    global_buf.set_viewport_size(1920.0f, 1080.0f);

    const ViseUiDrawBridge bridge = make_imgui_ui_draw_bridge();
    CHECK(bridge.draw_rect != nullptr);
    CHECK(bridge.draw_rect_outline != nullptr);
    CHECK(bridge.draw_rect_gradient != nullptr);
    CHECK(bridge.draw_line != nullptr);
    CHECK(bridge.draw_text != nullptr);
    CHECK(bridge.draw_text_ex != nullptr);
    CHECK(bridge.draw_text_px != nullptr);
    CHECK(bridge.measure_text != nullptr);
    CHECK(bridge.measure_text_px != nullptr);
    CHECK(bridge.get_viewport_size != nullptr);
    CHECK(bridge.push_clip_rect != nullptr);
    CHECK(bridge.pop_clip_rect != nullptr);

    // Outside capture scope, get_viewport_size still returns the external overlay size.
    float vp_w = 0.0f;
    float vp_h = 0.0f;
    bridge.get_viewport_size(bridge.ctx, &vp_w, &vp_h);
    CHECK(vp_w == 1920.0f && vp_h == 1080.0f);

    // Scripts also make, fill and free canvases outside a capture: at load, on a tick, on unload.
    const uint32_t canvas = bridge.create_canvas(bridge.ctx, 2u, 1u);
    const uint8_t canvas_pixels[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(canvas != 0u && external_hud_has_canvas(canvas));
    CHECK(bridge.update_canvas(bridge.ctx, canvas, canvas_pixels, sizeof(canvas_pixels), 0u) == 1);
    bridge.destroy_canvas(bridge.ctx, canvas);
    CHECK(!external_hud_has_canvas(canvas));

    const auto asset_dir = std::filesystem::temp_directory_path() / "vise-external-image-test";
    std::filesystem::create_directories(asset_dir);
    // 1x1 24-bit BMP (red).
    const uint8_t bmp[58] = {0x42,0x4d,58,0,0,0,0,0,0,0,54,0,0,0,
        40,0,0,0,1,0,0,0,1,0,0,0,1,0,24,0,0,0,0,0,4,0,0,0,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,255,0};
    { std::ofstream out(asset_dir / "test.bmp", std::ios::binary);
      out.write(reinterpret_cast<const char*>(bmp), sizeof(bmp)); }
    external_hud_set_asset_roots({asset_dir});
    const uint8_t atlas_pixel[4] = {255,255,255,255};
    CHECK(store_installed_game_atlas(atlas_pixel, 1, 1));
    ExternalHudCaptureContext cap;
    cap.reset(1920.0f, 1080.0f);
    {
        ScopedExternalHudCapture scope(&cap);

        float cap_w = 0.0f;
        float cap_h = 0.0f;
        bridge.get_viewport_size(bridge.ctx, &cap_w, &cap_h);
        CHECK(cap_w == 1920.0f && cap_h == 1080.0f);

        CHECK(bridge.draw_image(bridge.ctx, "test.bmp", 10,20,30,40, 1,1,1,1) == 1);
        CHECK(bridge.draw_image(bridge.ctx, "../test.bmp", 10,20,30,40, 1,1,1,1) == 0);
        CHECK(bridge.draw_game_atlas(bridge.ctx, 10,20,30,40, .1f,.2f,.8f,.9f, 1,1,1,1) == 1);

        // Emulate vi_emotes.luau calling vise.ui.* bridge methods.
        bridge.push_clip_rect(bridge.ctx, 0.0f, 0.0f, 800.0f, 600.0f);
        bridge.draw_rect(bridge.ctx, 40.0f, 40.0f, 220.0f, 64.0f, 0.05f, 0.05f, 0.08f, 0.85f, 6.0f);
        bridge.draw_rect_outline(bridge.ctx, 40.0f, 40.0f, 220.0f, 64.0f, 1.0f, 1.0f, 1.0f, 0.5f, 6.0f, 1.0f);
        bridge.draw_rect_gradient(bridge.ctx, 44.0f, 44.0f, 212.0f, 8.0f,
                                  1.0f, 0.3f, 0.5f, 1.0f,
                                  0.2f, 0.7f, 1.0f, 1.0f,
                                  VISE_GRADIENT_HORIZONTAL);
        bridge.draw_line(bridge.ctx, 44.0f, 72.0f, 256.0f, 72.0f, 1.0f, 1.0f, 1.0f, 0.4f, 1.0f);
        bridge.draw_text(bridge.ctx, 52.0f, 52.0f, "Wave", 1.0f, 1.0f, 1.0f, 1.0f);
        bridge.draw_text_ex(bridge.ctx, 52.0f, 76.0f, "Dance", 0.9f, 0.9f, 1.0f, 1.0f, 0u);
        bridge.draw_text_px(bridge.ctx, 150.0f, 90.0f, "Sit", 16.0f, VISE_TEXT_WEIGHT_BOLD,
                            1.0f, 0.9f, 0.2f, 1.0f, VISE_TEXT_ALIGN_CENTER);
        float tw = 0.0f;
        float th = 0.0f;
        bridge.measure_text(bridge.ctx, "Wave", 0u, &tw, &th);
        CHECK(tw > 0.0f && th > 0.0f);
        bridge.measure_text_px(bridge.ctx, "Wave", 24.0f, VISE_TEXT_WEIGHT_BOLD, &tw, &th);
        CHECK(tw > 0.0f && th >= 20.0f);
        bridge.pop_clip_rect(bridge.ctx);

        // Emulate a native register_hud plugin calling vise_draw_api_v1.
        const vise_draw_api_v1 api = make_external_overlay_draw_api(1920.0f, 1080.0f);
        CHECK(api.viewport_width == 1920.0f && api.viewport_height == 1080.0f);
        CHECK(api.draw_rect != nullptr);
        CHECK(api.draw_text != nullptr);
        CHECK(api.draw_text_px != nullptr);
        CHECK(api.measure_text != nullptr);
        CHECK(api.measure_text_px != nullptr);
        CHECK(api.draw_rect_gradient != nullptr);
        api.draw_rect(api.ctx, 300.0f, 40.0f, 120.0f, 40.0f, 0.1f, 0.2f, 0.3f, 0.9f, 4.0f);
        const vise_str_view_t sv_pose{"Pose", 4u};
        const vise_str_view_t sv_active{"Active", 6u};
        api.draw_text(api.ctx, 310.0f, 50.0f, sv_pose, 1.25f, 1.0f, 1.0f, 1.0f, 1.0f, VISE_TEXT_ALIGN_LEFT);
        api.draw_text_px(api.ctx, 360.0f, 65.0f, sv_active, 15.0f, VISE_TEXT_WEIGHT_REGULAR,
                         0.4f, 1.0f, 0.6f, 1.0f, VISE_TEXT_ALIGN_CENTER);
        float ptw = 0.0f;
        float pth = 0.0f;
        api.measure_text(api.ctx, sv_pose, 1.5f, &ptw, &pth);
        CHECK(ptw > 0.0f && pth > 0.0f);
    }

    global_buf.publish(cap);
    CHECK(global_buf.has_published_commands());

    g_test_ext_hud_buf = &global_buf;
    vise_menu::ExternalHudClient client;
    client.set_poll_fn_for_test(&test_poll_external_hud);

    ImGuiContext* ctx = ImGui::CreateContext();
    CHECK(ctx != nullptr);
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    ImFont* font = io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    int tex_w = 0, tex_h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &tex_w, &tex_h);

    client.poll(1920.0f, 1080.0f, font, font);
    CHECK(client.active());
    CHECK(client.has_commands());

    ImGui::NewFrame();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    // 7 visible bridge primitives + 3 visible native API primitives = 10 drawn primitives
    // (PUSH_CLIP / POP_CLIP are applied and balanced, not counted as drawn primitives).
    const std::size_t rendered = client.render(dl, 1920.0f, 1080.0f, font, font);
    CHECK(rendered == 10u); // no image resolver: skip images safely
    const int image_vertex_start = dl->VtxBuffer.Size;
    const auto with_images = client.render(dl, 1920,1080, font,font,
        +[](void*, uint32_t id) -> ImTextureID { return static_cast<ImTextureID>(id); });
    CHECK(with_images == 12u);
    CHECK(dl->VtxBuffer.Size >= image_vertex_start + 8);
    CHECK(dl->VtxBuffer[image_vertex_start].pos.x == 10.0f);
    CHECK(dl->VtxBuffer[image_vertex_start].pos.y == 20.0f);
    CHECK(dl->VtxBuffer[image_vertex_start + 4].uv.x == .1f);
    CHECK(dl->VtxBuffer[image_vertex_start + 4].uv.y == .2f);
    ImGui::EndFrame();

    ImGui::DestroyContext(ctx);
    std::filesystem::remove(asset_dir / "test.bmp");
    std::filesystem::remove(asset_dir);
    global_buf.clear_published();
    global_buf.set_mode(ExternalHudMode::disabled);
    g_test_ext_hud_buf = nullptr;
}

struct SpyFallbackState {
    std::unordered_set<std::uint32_t> codepoints;
    std::size_t calls = 0u;
};

bool spy_lookup_glyph(void* ctx, std::uint32_t cp, vise_menu::FallbackGlyphMetrics& out) noexcept {
    auto* state = static_cast<SpyFallbackState*>(ctx);
    if (!state) {
        return false;
    }
    ++state->calls;
    state->codepoints.insert(cp);
    out.valid = true;
    out.advance_x = 18.0f;
    out.x0 = 0.0f;
    out.y0 = 0.0f;
    out.x1 = 16.0f;
    out.y1 = 18.0f;
    out.u0 = 0.1f;
    out.v0 = 0.2f;
    out.u1 = 0.3f;
    out.v1 = 0.4f;
    return true;
}

bool draw_list_has_tex(const ImDrawList* dl, ImTextureID tex_id) {
    if (!dl) {
        return false;
    }
    for (int i = 0; i < dl->CmdBuffer.Size; ++i) {
        const ImDrawCmd& cmd = dl->CmdBuffer[i];
        if (cmd.ElemCount > 0u && cmd.GetTexID() == tex_id) {
            return true;
        }
    }
    return false;
}

void test_studio_curtain_cjk_fallback_and_null_provider() {
    auto& i18n = vise_menu::global_menu_i18n();
    const std::filesystem::path prev_locales_dir = i18n.locales_dir();
    const std::string prev_lang = i18n.language();

    const std::filesystem::path tmp_locales =
        std::filesystem::temp_directory_path() / "vise-studio-curtain-cjk-test-locales";
    std::error_code ec;
    std::filesystem::remove_all(tmp_locales, ec);
    std::filesystem::create_directories(tmp_locales, ec);
    {
        std::ofstream out(tmp_locales / "zh-CN.json", std::ios::binary | std::ios::trunc);
        out << "{\n"
               "  \"_name\": \"简体中文\",\n"
               "  \"Studio 2D Preview Capture\": \"摄影棚 2D 预览图采集\",\n"
               "  \"Preparing studio camera...\": \"正在准备摄影棚镜头...\",\n"
               "  \"Cancelling and restoring view...\": \"正在中止并恢复视角...\",\n"
               "  \"Press Esc or Gamepad B to cancel anytime (saved previews are kept).\": "
               "\"按 Esc 或手柄 B 可随时取消（已保存预览将保留）。\"\n"
               "}\n";
    }
    i18n.set_locales_dir(tmp_locales);
    i18n.refresh_locales();
    CHECK(i18n.set_language("zh-CN"));

    ImGuiContext* ctx = ImGui::CreateContext();
    CHECK(ctx != nullptr);
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    ImFont* font = io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    int tex_w = 0, tex_h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &tex_w, &tex_h);
    CHECK(font != nullptr && font->IsLoaded());

    constexpr std::uint64_t kFakeAtlasTex = 0xC0DEC0DEu;
    SpyFallbackState spy{};
    vise_menu::FallbackGlyphProvider fb{};
    fb.ctx = &spy;
    fb.reference_size_px = 24.0f;
    fb.texture_id = kFakeAtlasTex;
    fb.lookup_glyph = &spy_lookup_glyph;

    // 1. Active capture without thumbnail: all 7 text slots hit the CJK fallback provider.
    ImGui::NewFrame();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    vise_menu::StudioOverlaySnapshot snap{};
    snap.curtain_visible = true;
    snap.completed = 3u;
    snap.total = 10u;
    snap.saved = 2u;
    snap.skipped = 1u;
    snap.failed = 1u;
    snap.eta_sec = 75.0;
    snap.heading_text = "全部载具预设";
    snap.current_label = "跑车";
    snap.status_detail = "等待模型流式加载";

    bool thumb_called = false;
    vise_menu::render_studio_capture_curtain(
        dl, 1920.0f, 1080.0f, font, font, snap,
        [](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
           float, float, float, float) { return false; },
        [&](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
            float, float, float, float) {
            thumb_called = true;
            return true;
        },
        &fb);

    CHECK(!thumb_called);
    CHECK(dl->VtxBuffer.Size >= 4 && ((dl->VtxBuffer[0].col >> 24u) == 255u));
    CHECK(spy.calls > 0u);
    CHECK(draw_list_has_tex(dl, static_cast<ImTextureID>(kFakeAtlasTex)));

    // Key Hanzi across title, placeholder, item label, stats/ETA, stage, and cancel hint.
    constexpr std::uint32_t kRequiredActive[] = {
        U'摄', U'影', U'棚', U'预', U'览', U'图', U'采', U'集',
        U'镜', U'头', U'全', U'部', U'载', U'具', U'保', U'存',
        U'跳', U'过', U'失', U'败', U'计', U'剩', U'余', U'阶',
        U'段', U'按', U'取', U'消',
    };
    for (std::uint32_t cp : kRequiredActive) {
        CHECK(spy.codepoints.count(cp) > 0u);
    }
    ImGui::EndFrame();

    // 2. Cancelling state with thumbnail present.
    spy = SpyFallbackState{};
    auto thumb = std::make_shared<std::vector<std::uint32_t>>(
        static_cast<std::size_t>(vise_menu::art::PresetPreviewStore::kWidth *
                                 vise_menu::art::PresetPreviewStore::kHeight),
        0xFF203040u);
    snap.last_thumb_rgba = thumb;
    snap.thumb_revision = 1u;
    snap.cancelling = true;

    ImGui::NewFrame();
    dl = ImGui::GetForegroundDrawList();
    vise_menu::render_studio_capture_curtain(
        dl, 1920.0f, 1080.0f, font, font, snap,
        [](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
           float, float, float, float) { return false; },
        [&](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
            float, float, float, float) {
            thumb_called = true;
            return true;
        },
        &fb);

    CHECK(thumb_called);
    CHECK(spy.calls > 0u);
    CHECK(draw_list_has_tex(dl, static_cast<ImTextureID>(kFakeAtlasTex)));
    constexpr std::uint32_t kRequiredCancel[] = {
        U'中', U'止', U'恢', U'复', U'视', U'角', U'阶', U'段',
    };
    for (std::uint32_t cp : kRequiredCancel) {
        CHECK(spy.codepoints.count(cp) > 0u);
    }
    ImGui::EndFrame();

    // 3. Backward compatibility: null FallbackGlyphProvider must not crash and still draws.
    ImGui::NewFrame();
    dl = ImGui::GetForegroundDrawList();
    const int vtx_before = dl->VtxBuffer.Size;
    vise_menu::render_studio_capture_curtain(
        dl, 1920.0f, 1080.0f, font, font, snap,
        [](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
           float, float, float, float) { return false; },
        [](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
           float, float, float, float) { return false; });
    CHECK(dl->VtxBuffer.Size > vtx_before);
    ImGui::EndFrame();

    // 4. Non-zh-CN external locale pack (zh-TW): stats, ETA, Stage prefix, status_detail,
    //    and cancelling message must all route through global_menu_i18n().translate().
    {
        std::ofstream out(tmp_locales / "zh-TW.json", std::ios::binary | std::ios::trunc);
        out << "{\n"
               "  \"_name\": \"繁體中文\",\n"
               "  \"Studio 2D Preview Capture\": \"攝影棚 2D 預覽圖擷取\",\n"
               "  \"All Vehicle Presets\": \"全部載具預設\",\n"
               "  \"Preparing studio backdrop...\": \"準備高空背景中...\",\n"
               "  \"Cancelling and restoring view...\": \"取消並還原鏡頭...\",\n"
               "  \"Press Esc or Gamepad B to cancel anytime (saved previews are kept).\": "
               "\"按 Esc 或手把 B 隨時取消（已儲存預覽會保留）。\",\n"
               "  \" | \": \" · \",\n"
               "  \"Saved\": \"已儲存\",\n"
               "  \"Skipped\": \"已略過\",\n"
               "  \"Failed\": \"失敗\",\n"
               "  \"ETA ~\": \"預估剩餘 \",\n"
               "  \"m\": \" 分\",\n"
               "  \"s\": \" 秒\",\n"
               "  \"Stage: \": \"目前階段：\",\n"
               "  \"Restoring camera and studio state...\": \"正在還原攝影棚鏡頭...\"\n"
               "}\n";
    }
    i18n.refresh_locales();
    CHECK(i18n.set_language("zh-TW"));

    spy = SpyFallbackState{};
    snap.cancelling = false;
    snap.heading_text = "All Vehicle Presets";
    snap.current_label = "Coquette D10";
    snap.status_detail = "Preparing studio backdrop...";
    snap.eta_sec = 75.0;

    ImGui::NewFrame();
    dl = ImGui::GetForegroundDrawList();
    vise_menu::render_studio_capture_curtain(
        dl, 1920.0f, 1080.0f, font, font, snap,
        [](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
           float, float, float, float) { return false; },
        [](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
           float, float, float, float) { return false; },
        &fb);
    CHECK(spy.calls > 0u);
    constexpr std::uint32_t kRequiredZhTwActive[] = {
        U'攝', U'覽', U'擷', U'載', U'儲', U'略', U'敗', U'估', U'餘', U'階', U'準', U'備', U'景',
    };
    for (std::uint32_t cp : kRequiredZhTwActive) {
        CHECK(spy.codepoints.count(cp) > 0u);
    }
    ImGui::EndFrame();

    spy = SpyFallbackState{};
    snap.cancelling = true;
    ImGui::NewFrame();
    dl = ImGui::GetForegroundDrawList();
    vise_menu::render_studio_capture_curtain(
        dl, 1920.0f, 1080.0f, font, font, snap,
        [](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
           float, float, float, float) { return false; },
        [](std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t*,
           float, float, float, float) { return false; },
        &fb);
    constexpr std::uint32_t kRequiredZhTwCancel[] = {
        U'還', U'鏡', U'頭', U'階', U'段',
    };
    for (std::uint32_t cp : kRequiredZhTwCancel) {
        CHECK(spy.codepoints.count(cp) > 0u);
    }
    ImGui::EndFrame();

    ImGui::DestroyContext(ctx);

    // 5. Curtain input poller invariants (#5, #6, #13):
    //    - Gamepad B cancels when menu is closed but curtain is visible (open || curtain_visible).
    //    - Keyboard Escape cancels when foreground + curtain visible even if menu is closed,
    //      and produces NO cancel action when the game is NOT in the foreground.
    {
        vise_menu::GamepadNavPoller pad_nav;
        vise_menu::GamepadSnapshot b_down{};
        b_down.connected = true;
        b_down.buttons = vise_menu::kPadBtnEast;
        const auto act_closed_no_curtain = pad_nav.poll_snapshot(
            b_down, /*menu_open=*/false, true, 0, 80);
        CHECK(!act_closed_no_curtain.back);
        const auto act_closed_with_curtain = pad_nav.poll_snapshot(
            b_down, /*menu_open=*/false || /*curtain_visible=*/true, true, 0, 100);
        CHECK(act_closed_with_curtain.back);

        vise_menu::KbdNavPoller kbd_nav;
        auto esc_only = [](int vk) noexcept { return vk == VK_ESCAPE; };
        auto no_char = [](int, bool, bool) noexcept { return vise_menu::FilterKeyText{}; };
        const auto kbd_bg = kbd_nav.poll(
            /*foreground=*/false, /*menu_open=*/true, false, false, false,
            VK_F4, 0, true, 100, esc_only, no_char);
        CHECK(!kbd_bg.back);
        const auto kbd_fg_curtain = kbd_nav.poll(
            /*foreground=*/true, /*menu_open=*/false || /*curtain_visible=*/true,
            false, false, false, VK_F4, 0, true, 120, esc_only, no_char);
        CHECK(kbd_fg_curtain.back);
    }

    i18n.set_locales_dir(prev_locales_dir);
    i18n.refresh_locales();
    (void)i18n.set_language(prev_lang);
    std::filesystem::remove_all(tmp_locales, ec);
}

void test_menu_window_ini() {
    using vise_menu::overlay_popup_suppressed;
    using vise_menu::parse_menu_window_ini;

    const auto defaults = parse_menu_window_ini("[vise]\ntick_hz = 60\n");
    CHECK(defaults.enable_overlay && !defaults.menu_window_hidden);
    CHECK(!overlay_popup_suppressed(false, defaults));
    CHECK(!overlay_popup_suppressed(true, defaults));

    for (const char* text : {"[vise]\nmenu_window = hidden\n", "[VISE]\r\nMenu_Window=OFF ; note\r\n",
                             "menu_window = none"}) {
        const auto hidden = parse_menu_window_ini(text);
        CHECK(hidden.menu_window_hidden);
        CHECK(overlay_popup_suppressed(false, hidden));
        CHECK(overlay_popup_suppressed(true, hidden));
    }
    CHECK(!parse_menu_window_ini("[luau]\nmenu_window = hidden\n").menu_window_hidden);

    // enable_overlay = false hides the popup under Wine only.
    const auto no_overlay = parse_menu_window_ini("[vise]\nenable_overlay = false\n");
    CHECK(!no_overlay.enable_overlay);
    CHECK(!overlay_popup_suppressed(false, no_overlay));
    CHECK(overlay_popup_suppressed(true, no_overlay));

    // A suppressed popup ignores HUD content and still shows the open menu.
    using vise_menu::overlay_hwnd_should_show;
    CHECK(overlay_hwnd_should_show(false, true, true, false, false));
    CHECK(!overlay_hwnd_should_show(false, true, true, false, true));
    CHECK(overlay_hwnd_should_show(true, true, true, false, true));
}

void test_vise_ini_path_order() {
    using vise::core::pick_vise_ini_path;
    using vise_menu_tests::write_text;

    const vise_menu_tests::TempRoot root;
    const auto exe_dir = root.path() / L"native";
    std::error_code ec;
    CHECK(std::filesystem::create_directories(exe_dir, ec));
    const auto core = root.path() / L"vise_core.dll";
    const auto exe = exe_dir / L"game.exe";
    const auto core_ini = root.path() / L"vise.ini";
    const auto exe_ini = exe_dir / L"vise.ini";

    // Neither file: where vise_core would read it.
    CHECK(pick_vise_ini_path(core, exe) == core_ini);
    CHECK(pick_vise_ini_path({}, exe) == exe_ini);
    CHECK(pick_vise_ini_path({}, {}).empty());

    CHECK(write_text(exe_ini, "[vise]\n"));
    CHECK(pick_vise_ini_path(core, exe) == exe_ini);

    // Both: the one vise_core loaded.
    CHECK(write_text(core_ini, "[vise]\n"));
    CHECK(pick_vise_ini_path(core, exe) == core_ini);
    CHECK(pick_vise_ini_path({}, exe) == exe_ini);

    CHECK(std::filesystem::remove(exe_ini, ec));
    CHECK(pick_vise_ini_path(core, exe) == core_ini);
    CHECK(pick_vise_ini_path({}, exe) == exe_ini);

    // A folder of that name is not a config file.
    CHECK(std::filesystem::remove(core_ini, ec));
    CHECK(std::filesystem::create_directory(core_ini, ec));
    CHECK(write_text(exe_ini, "[vise]\n"));
    CHECK(pick_vise_ini_path(core, exe) == exe_ini);
}

void test_overlay_reads_the_ini_vise_core_loaded() {
    const vise_menu_tests::StagedCore core;
    CHECK(core.loaded());
    CHECK(vise_menu_tests::write_text(core.ini(),
                                      "[vise]\n"
                                      "menu_window = hidden\n"
                                      "enable_overlay = false\n"
                                      "overlay_defer_until_ready = false\n"
                                      "overlay_init_delay_ms = 1234\n"
                                      "frame_gen_compat = safe\n"));
    std::error_code ec;
    CHECK(std::filesystem::equivalent(vise::core::find_vise_ini_path(), core.ini(), ec));

    const auto window = vise_menu::load_menu_window_ini();
    CHECK(window.menu_window_hidden);
    CHECK(!window.enable_overlay);

    const auto boot = vise_menu::OverlayBootWait::capture();
    CHECK(!boot.policy.defer_until_ready);
    CHECK(boot.policy.init_delay_ms == 1234u);

    using vise::core::FrameGenCompatMode;
    CHECK(vise::core::resolve_frame_gen_mode(FrameGenCompatMode::automatic) == FrameGenCompatMode::safe);
}

} // namespace

int main() {
    test_menu_window_ini();
    test_vise_ini_path_order();
    test_external_image_gpu_cache();
    test_external_image_cache_drops_old_canvases();
    test_worker_exit_callback_runs_once_per_worker();
    test_no_exit_callback_is_fine();
    test_worker_recovers_window_close();
    test_external_hud_client_and_imgui_render();
    test_dx12_bridge_and_public_api_external_hud_routing();
    test_studio_curtain_cjk_fallback_and_null_provider();
    // Last: a loaded vise_core.dll makes the overlay worker wait for a game.
    test_overlay_reads_the_ini_vise_core_loaded();
    if (g_failures > 0) {
        std::fprintf(stderr, "vise_menu_overlay_tests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    std::puts("vise_menu_overlay_tests PASS");
    return 0;
}
