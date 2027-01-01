#include <vise/external_hud.hpp>
#include <vise/external_hud_images.hpp>
#include <vise/overlay_asset_validation.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void test_image_transfer_and_capture()
{
    static_assert(sizeof(vise_external_hud_cmd_v1_t) == 80u);
    using namespace vise::core;
    const uint8_t pixels[8] = {255,0,0,255, 0,255,0,128};
    CHECK(!external_hud_store_atlas(nullptr, 2, 1));
    CHECK(external_hud_store_atlas(pixels, 2, 1));
    const auto id = external_hud_atlas_id();
    CHECK(id != 0);
    vise_external_hud_image_v1_t req{};
    req.size = sizeof(req); req.image_id = id;
    CHECK(external_hud_read_image(&req) == 1);
    CHECK(req.width == 2 && req.height == 1 && req.required_bytes == 8);
    uint8_t copy[8]{};
    req.pixels = copy; req.capacity = 7;
    CHECK(external_hud_read_image(&req) == 1 && copy[0] == 0);
    req.capacity = 8;
    CHECK(external_hud_read_image(&req) == 1 && std::memcmp(copy, pixels, 8) == 0);
    req.known_revision = req.revision;
    std::memset(copy, 0, 8);
    CHECK(external_hud_read_image(&req) == 1 && copy[0] == 0);
    CHECK(external_hud_store_atlas(pixels, 2, 1));
    CHECK(external_hud_atlas_id() == id);
    CHECK(external_hud_read_image(&req) == 1 && req.revision != req.known_revision && copy[0] == 255);
    req.image_id = 0;
    CHECK(external_hud_read_image(&req) == 0);

    ExternalHudCaptureContext cap;
    cap.reset(800,600);
    CHECK(!cap.record_image(0, 0,0,20,30, 0,0,1,1, 1,1,1,1));
    CHECK(!cap.record_image(id, 0,0,0,30, 0,0,1,1, 1,1,1,1));
    CHECK(!cap.record_image(id, 0,0,20,30, 0,0,1,1, 1,1,1,0));
    CHECK(cap.record_image(id, 10,20,30,40, .1f,.2f,.8f,.9f, .5f,1,1,.7f));
    cap.finish_frame();
    CHECK(cap.has_drawable_commands() && cap.commands().size() == 1);
    const auto& cmd = cap.commands()[0];
    CHECK(cmd.kind == VISE_EXT_HUD_CMD_IMAGE && cmd.reserved == id);
    CHECK(cmd.r1 == .1f && cmd.g1 == .2f && cmd.b1 == .8f && cmd.a1 == .9f);
    CHECK(cmd.x == 10 && cmd.y == 20 && cmd.a == .7f);
}

void test_live_canvases()
{
    using namespace vise::core;
    const auto id = external_hud_create_canvas(3, 2);
    CHECK(id != 0u && external_hud_has_canvas(id));
    std::vector<uint8_t> pixels(3u * 2u * 4u, 7u);
    CHECK(external_hud_update_canvas(id, pixels.data(), pixels.size(), 0u));

    vise_external_hud_image_v1_t req{};
    req.size = sizeof(req); req.image_id = id;
    std::vector<uint8_t> copy(pixels.size());
    req.pixels = copy.data(); req.capacity = static_cast<uint32_t>(copy.size());
    CHECK(external_hud_read_image(&req) == 1 && req.width == 3u && req.height == 2u && copy == pixels);

    // An update gets a new revision, so the reader fetches the pixels again.
    const auto revision = req.revision;
    pixels[5] = 9u;
    CHECK(external_hud_update_canvas(id, pixels.data(), pixels.size(), 0u));
    CHECK(external_hud_read_image(&req) == 1 && req.revision != revision && copy == pixels);

    // Rows with padding are packed.
    std::vector<uint8_t> padded(2u * 16u, 0xEEu);
    for (std::size_t y = 0; y < 2u; ++y)
        std::memset(padded.data() + y * 16u, static_cast<int>(y) + 1, 12u);
    CHECK(external_hud_update_canvas(id, padded.data(), padded.size(), 16u));
    CHECK(external_hud_read_image(&req) == 1 && copy[11] == 1u && copy[12] == 2u);

    CHECK(!external_hud_update_canvas(id, nullptr, 0u, 0u));
    CHECK(!external_hud_update_canvas(id, pixels.data(), pixels.size() - 1u, 0u));
    CHECK(!external_hud_create_canvas(0u, 4u));

    // Canvases outlive a change of the asset roots and share the DX12 overlay's limit.
    external_hud_set_asset_roots({});
    CHECK(external_hud_has_canvas(id));
    std::vector<uint32_t> others;
    while (const auto next = external_hud_create_canvas(1u, 1u))
        others.push_back(next);
    CHECK(others.size() + 1u == kMaxLiveCanvases);
    for (const auto other : others)
        CHECK(external_hud_destroy_canvas(other));
    CHECK(external_hud_destroy_canvas(id) && !external_hud_destroy_canvas(id) && !external_hud_has_canvas(id));

    // The commands published before a destroy still draw the canvas, until the next capture replaces them.
    CHECK(external_hud_read_image(&req) == 1);
    external_hud_begin_canvas_frame();
    CHECK(external_hud_read_image(&req) == 1);
    external_hud_begin_canvas_frame();
    CHECK(external_hud_read_image(&req) == 0);

    // Destroyed canvases give their memory back: this is far more than the store may hold.
    for (int frame = 0; frame < 100; ++frame)
    {
        external_hud_begin_canvas_frame();
        const auto big = external_hud_create_canvas(1024u, 1024u);
        CHECK((big & kExternalCanvasIdBit) != 0u && external_hud_destroy_canvas(big));
    }
    external_hud_begin_canvas_frame();
    external_hud_begin_canvas_frame();
}

void test_mode_routing_and_dx12_decisions()
{
    using namespace vise::core;

    CHECK(external_hud_mode_for_dx12_install(false, false, frame_gen_safe_skip_hr, false) ==
          ExternalHudMode::disabled);
    CHECK(external_hud_mode_for_dx12_install(true, false, 0x800703E9u, true) ==
          ExternalHudMode::disabled);
    CHECK(external_hud_mode_for_dx12_install(true, true, 0u, false) ==
          ExternalHudMode::dx12_active);
    CHECK(external_hud_mode_for_dx12_install(true, false, frame_gen_safe_skip_hr, false) ==
          ExternalHudMode::external_active);
    CHECK(external_hud_mode_for_dx12_install(true, false, 0x80004005u, false) ==
          ExternalHudMode::external_active);

    CHECK(!external_hud_should_serve(ExternalHudMode::disabled, false));
    CHECK(!external_hud_should_serve(ExternalHudMode::disabled, true));
    CHECK(!external_hud_should_serve(ExternalHudMode::standby, false));
    CHECK(!external_hud_should_serve(ExternalHudMode::standby, true));
    CHECK(!external_hud_should_serve(ExternalHudMode::dx12_active, false));
    CHECK(external_hud_should_serve(ExternalHudMode::dx12_active, true));
    CHECK(external_hud_should_serve(ExternalHudMode::external_active, false));
    CHECK(external_hud_should_serve(ExternalHudMode::external_active, true));
    CHECK(external_hud_mode_after_present_sample(ExternalHudMode::dx12_active, 0u, 29u, false) ==
          ExternalHudMode::dx12_active);
    CHECK(external_hud_mode_after_present_sample(ExternalHudMode::dx12_active, 0u,
                                                 kExternalHudIdlePolls, false) ==
          ExternalHudMode::external_active);
    CHECK(external_hud_mode_after_present_sample(ExternalHudMode::external_active, 4u,
                                                 kExternalHudIdlePolls, true) ==
          ExternalHudMode::dx12_active);
    CHECK(external_hud_mode_after_present_sample(ExternalHudMode::external_active, 0u, 100u,
                                                 false) == ExternalHudMode::external_active);
}

void test_present_watch_sequences()
{
    using namespace vise::core;

    // #701: a hook that services every present keeps the HUD, however little it draws.
    {
        ExternalHudPresentWatch watch;
        ExternalHudMode mode = ExternalHudMode::dx12_active;
        for (std::uint64_t presents = 1u; presents <= 100u; ++presents) {
            mode = watch.sample(mode, presents);
            CHECK(mode == ExternalHudMode::dx12_active);
        }
        CHECK(!watch.promoted_because_idle);
    }

    // A game that stalls after presenting must not lose the HUD to the external window.
    {
        ExternalHudPresentWatch watch;
        ExternalHudMode mode = ExternalHudMode::dx12_active;
        for (int poll = 0; poll < 100; ++poll) {
            mode = watch.sample(mode, 5u);
            CHECK(mode == ExternalHudMode::dx12_active);
        }
        CHECK(!watch.promoted_because_idle);
    }

    // #574: a hook that never presents hands the HUD over, and takes it back on its first present.
    {
        ExternalHudPresentWatch watch;
        ExternalHudMode mode = ExternalHudMode::dx12_active;
        for (std::uint32_t poll = 1u; poll < kExternalHudIdlePolls; ++poll) {
            mode = watch.sample(mode, 0u);
            CHECK(mode == ExternalHudMode::dx12_active);
            CHECK(!watch.promoted_because_idle);
        }
        mode = watch.sample(mode, 0u);
        CHECK(mode == ExternalHudMode::external_active);
        CHECK(watch.promoted_because_idle);
        mode = watch.sample(mode, 0u);
        CHECK(mode == ExternalHudMode::external_active);
        CHECK(watch.promoted_because_idle);
        mode = watch.sample(mode, 1u);
        CHECK(mode == ExternalHudMode::dx12_active);
        CHECK(!watch.promoted_because_idle);
    }

    // The hook's output window was destroyed after it had presented: the count reads 0 again,
    // the HUD is handed over, and it comes back with the count once the hook has a window.
    {
        ExternalHudPresentWatch watch;
        ExternalHudMode mode = watch.sample(ExternalHudMode::dx12_active, 5u);
        for (std::uint32_t poll = 0u; poll < kExternalHudIdlePolls; ++poll) {
            mode = watch.sample(mode, 0u);
            CHECK(mode == ExternalHudMode::dx12_active);
        }
        mode = watch.sample(mode, 0u);
        CHECK(mode == ExternalHudMode::external_active);
        CHECK(watch.promoted_because_idle);
        mode = watch.sample(mode, 5u);
        CHECK(mode == ExternalHudMode::dx12_active);
        CHECK(!watch.promoted_because_idle);
    }

    // Frame generation skipped the hook: no present count may take the HUD back.
    {
        ExternalHudPresentWatch watch;
        ExternalHudMode mode = ExternalHudMode::external_active;
        for (int poll = 0; poll < 50; ++poll)
            mode = watch.sample(mode, 0u);
        CHECK(mode == ExternalHudMode::external_active);
        for (std::uint64_t presents = 1u; presents <= 50u; ++presents) {
            mode = watch.sample(mode, presents);
            CHECK(mode == ExternalHudMode::external_active);
        }
        CHECK(!watch.promoted_because_idle);
    }
}

void test_primitives_and_sanitization()
{
    using namespace vise::core;

    ExternalHudCaptureContext cap;
    cap.reset(1920.0f, 1080.0f);
    CHECK(cap.viewport_w() == 1920.0f);
    CHECK(cap.viewport_h() == 1080.0f);

    // Valid primitives across every supported kind.
    cap.record_push_clip_rect(10.0f, 20.0f, 400.0f, 300.0f);
    cap.record_rect(24.0f, 24.0f, 260.0f, 80.0f, 0.1f, 0.2f, 0.3f, 0.85f, 6.0f);
    cap.record_rect_outline(24.0f, 24.0f, 260.0f, 80.0f, 0.8f, 0.9f, 1.0f, 0.9f, 6.0f, 1.5f);
    cap.record_rect_gradient(30.0f, 30.0f, 240.0f, 12.0f,
                             1.0f, 0.0f, 0.5f, 0.9f,
                             0.0f, 0.8f, 1.0f, 0.9f,
                             VISE_GRADIENT_HORIZONTAL);
    cap.record_line(32.0f, 60.0f, 272.0f, 60.0f, 0.5f, 0.9f, 1.0f, 0.7f, 2.0f);
    cap.record_text(40.0f, 70.0f, "Emote Wheel - Tiếng Việt", 18.0f, 1.0f,
                    VISE_TEXT_WEIGHT_BOLD, 1.0f, 1.0f, 1.0f, 1.0f, VISE_TEXT_ALIGN_CENTER);

    // Invalid / invisible inputs must be ignored cleanly.
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const float inf_v = std::numeric_limits<float>::infinity();
    cap.record_rect(nan_v, 0.0f, 10.0f, 10.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f);
    cap.record_rect(0.0f, 0.0f, 0.0f, 10.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f);
    cap.record_rect(0.0f, 0.0f, 10.0f, 10.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f);
    cap.record_rect_outline(0.0f, 0.0f, -5.0f, 10.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f);
    cap.record_rect_gradient(0.0f, 0.0f, 10.0f, 10.0f,
                             1.0f, 1.0f, 1.0f, 0.0f,
                             1.0f, 1.0f, 1.0f, 0.0f,
                             VISE_GRADIENT_VERTICAL);
    cap.record_line(inf_v, 0.0f, 10.0f, 10.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    cap.record_text(0.0f, 0.0f, "", 16.0f, 1.0f, 0, 1.0f, 1.0f, 1.0f, 1.0f, 0);
    cap.record_text(0.0f, 0.0f, "hidden", 16.0f, 1.0f, 0, 1.0f, 1.0f, 1.0f, 0.0f, 0);
    cap.record_text(0.0f, 0.0f, "negsize", -4.0f, 1.0f, 0, 1.0f, 1.0f, 1.0f, 1.0f, 0);

    // Intentionally leave clip rect unpopped: finish_frame() must balance it.
    cap.finish_frame();
    CHECK(cap.has_drawable_commands());
    // 1 push + 5 drawables + 1 auto-pop = 7 commands.
    CHECK(cap.commands().size() == 7u);
    CHECK(cap.commands()[0].kind == VISE_EXT_HUD_CMD_PUSH_CLIP);
    CHECK(cap.commands()[1].kind == VISE_EXT_HUD_CMD_RECT);
    CHECK(cap.commands()[2].kind == VISE_EXT_HUD_CMD_RECT_OUTLINE);
    CHECK(cap.commands()[3].kind == VISE_EXT_HUD_CMD_RECT_GRADIENT);
    CHECK(cap.commands()[4].kind == VISE_EXT_HUD_CMD_LINE);
    CHECK(cap.commands()[5].kind == VISE_EXT_HUD_CMD_TEXT);
    CHECK(cap.commands()[5].flags == VISE_TEXT_ALIGN_CENTER);
    CHECK(cap.commands()[5].weight == VISE_TEXT_WEIGHT_BOLD);
    CHECK(cap.commands()[5].param0 == 18.0f);
    CHECK(cap.commands()[6].kind == VISE_EXT_HUD_CMD_POP_CLIP);

    const auto& text_cmd = cap.commands()[5];
    const std::string_view extracted(cap.text_pool().data() + text_cmd.text_offset, text_cmd.text_len);
    CHECK(extracted == "Emote Wheel - Tiếng Việt");

    // Clip-only frame with zero drawables must collapse to empty so overlay stays idle.
    cap.reset(1920.0f, 1080.0f);
    cap.record_push_clip_rect(0.0f, 0.0f, 100.0f, 100.0f);
    cap.record_pop_clip_rect();
    cap.finish_frame();
    CHECK(!cap.has_drawable_commands());
    CHECK(cap.commands().empty());
}

void test_zero_stale_frames_and_dx12_suppression()
{
    using namespace vise::core;

    ExternalHudBuffer buf;
    ExternalHudCaptureContext cap;
    std::vector<vise_external_hud_cmd_v1_t> out_cmds(64);
    std::vector<char> out_text(1024);

    auto make_poll = [&]() {
        vise_external_hud_poll_v1_t p{};
        p.size = static_cast<std::uint32_t>(sizeof(p));
        p.out_cmds = out_cmds.data();
        p.cmd_capacity = static_cast<std::uint32_t>(out_cmds.size());
        p.out_text = out_text.data();
        p.text_capacity = static_cast<std::uint32_t>(out_text.size());
        return p;
    };

    // Standby before DX12 decision: inactive and empty.
    buf.set_mode(ExternalHudMode::standby);
    {
        auto p = make_poll();
        CHECK(buf.read_snapshot(&p) == 1);
        CHECK(p.out_active == 0);
        CHECK(p.out_cmd_count == 0u);
    }

    // DX12 Present skipped -> external_active: publishes and serves commands.
    buf.set_mode(ExternalHudMode::external_active);
    cap.reset(2560.0f, 1440.0f);
    cap.record_rect(100.0f, 200.0f, 300.0f, 150.0f, 0.1f, 0.1f, 0.1f, 0.9f, 8.0f);
    cap.record_text(120.0f, 220.0f, "Dance 1", 0.0f, 1.0f, 0, 1.0f, 1.0f, 1.0f, 1.0f, 0);
    buf.publish(cap);

    std::uint64_t gen1 = 0u;
    {
        auto p = make_poll();
        CHECK(buf.read_snapshot(&p) == 1);
        CHECK(p.out_active == 1);
        CHECK(p.out_truncated == 0);
        CHECK(p.out_cmd_count == 2u);
        CHECK(p.out_viewport_width == 2560.0f);
        CHECK(p.out_viewport_height == 1440.0f);
        CHECK(p.out_generation > 0u);
        gen1 = p.out_generation;
    }

    // Consumer stops drawing (empty frame): zero stale frames!
    cap.reset(2560.0f, 1440.0f);
    buf.publish(cap);
    {
        auto p = make_poll();
        CHECK(buf.read_snapshot(&p) == 1);
        CHECK(p.out_active == 1);
        CHECK(p.out_cmd_count == 0u);
        CHECK(p.out_text_bytes == 0u);
        CHECK(p.out_generation > gen1);
    }

    // Draw again, then switch to dx12_active -> immediately suppressed & cleared!
    cap.reset(2560.0f, 1440.0f);
    cap.record_rect(10.0f, 10.0f, 50.0f, 50.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
    buf.publish(cap);
    CHECK(buf.has_published_commands());

    buf.set_mode(ExternalHudMode::dx12_active);
    CHECK(!buf.has_published_commands());
    {
        auto p = make_poll();
        CHECK(buf.read_snapshot(&p, false) == 1);
        CHECK(p.out_active == 0);
        CHECK(p.out_cmd_count == 0u);
    }

    // Publishing while dx12_active is a no-op (zero double-render).
    cap.reset(2560.0f, 1440.0f);
    cap.record_rect(10.0f, 10.0f, 50.0f, 50.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
    buf.publish(cap, false);
    CHECK(!buf.has_published_commands());

    // Late-loaded Streamline restores shared DX12 slots -> external HUD takes over cleanly.
    cap.reset(2560.0f, 1440.0f);
    cap.record_rect(10.0f, 10.0f, 50.0f, 50.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
    buf.publish(cap, /*dx12_slots_restored=*/true);
    {
        auto p = make_poll();
        CHECK(buf.read_snapshot(&p, /*dx12_slots_restored=*/true) == 1);
        CHECK(p.out_active == 1);
        CHECK(p.out_cmd_count == 1u);
    }
}

void test_truncation_and_retry()
{
    using namespace vise::core;

    ExternalHudBuffer buf;
    buf.set_mode(ExternalHudMode::external_active);

    ExternalHudCaptureContext cap;
    cap.reset(1920.0f, 1080.0f);
    for (int i = 0; i < 10; ++i) {
        const std::string label = "Item #" + std::to_string(i);
        cap.record_text(10.0f, static_cast<float>(i * 20), label.c_str(),
                        16.0f, 1.0f, 0, 1.0f, 1.0f, 1.0f, 1.0f, 0);
    }
    buf.publish(cap);

    std::vector<vise_external_hud_cmd_v1_t> small_cmds(2);
    std::vector<char> small_text(4);
    vise_external_hud_poll_v1_t p{};
    p.size = static_cast<std::uint32_t>(sizeof(p));
    p.out_cmds = small_cmds.data();
    p.cmd_capacity = static_cast<std::uint32_t>(small_cmds.size());
    p.out_text = small_text.data();
    p.text_capacity = static_cast<std::uint32_t>(small_text.size());

    CHECK(buf.read_snapshot(&p) == 1);
    CHECK(p.out_active == 1);
    CHECK(p.out_truncated == 1);
    CHECK(p.out_cmd_count == 10u);
    CHECK(p.out_text_bytes == 70u); // 10 * strlen("Item #X")

    std::vector<vise_external_hud_cmd_v1_t> full_cmds(p.out_cmd_count);
    std::vector<char> full_text(p.out_text_bytes);
    p.flags = VISE_EXT_HUD_POLL_READ_ONLY;
    p.out_cmds = full_cmds.data();
    p.cmd_capacity = static_cast<std::uint32_t>(full_cmds.size());
    p.out_text = full_text.data();
    p.text_capacity = static_cast<std::uint32_t>(full_text.size());

    CHECK(buf.read_snapshot(&p) == 1);
    CHECK(p.out_active == 1);
    CHECK(p.out_truncated == 0);
    CHECK(p.out_cmd_count == 10u);
    CHECK(std::string_view(full_text.data() + full_cmds[9].text_offset, full_cmds[9].text_len) == "Item #9");
}

struct MockMeasureState {
    int calls = 0;
    float last_size_px = 0.0f;
    std::int32_t last_weight = -1;
};

void VISE_CALL mock_measure_text(void* ctx, const char*, uint32_t len,
                                 float size_px, int32_t weight,
                                 float* out_w, float* out_h)
{
    auto* st = static_cast<MockMeasureState*>(ctx);
    ++st->calls;
    st->last_size_px = size_px;
    st->last_weight = weight;
    if (out_w) *out_w = static_cast<float>(len) * 10.0f;
    if (out_h) *out_h = size_px;
}

void test_measure_text_and_watermark()
{
    using namespace vise::core;

    // Fallback metric when measure callback is null.
    ExternalHudCaptureContext cap;
    cap.reset(1920.0f, 1080.0f);
    float w = 0.0f, h = 0.0f;
    cap.measure_text("Hello", 0.0f, 1.0f, VISE_TEXT_WEIGHT_REGULAR, &w, &h);
    CHECK(w > 20.0f && h > 10.0f);

    // Custom measure callback forwarding.
    MockMeasureState ms{};
    cap.reset(1920.0f, 1080.0f, &mock_measure_text, &ms);
    cap.measure_text("VISE", 22.0f, 1.0f, VISE_TEXT_WEIGHT_BOLD, &w, &h);
    CHECK(ms.calls == 1);
    CHECK(ms.last_size_px == 22.0f);
    CHECK(ms.last_weight == VISE_TEXT_WEIGHT_BOLD);
    CHECK(w == 40.0f && h == 22.0f);

    // Outdated watermark emits 2 right-aligned lines near bottom-right.
    record_external_outdated_watermark(cap, "Outdated VISE", 13u, "Update to: v1.1.0", 17u);
    cap.finish_frame();
    CHECK(cap.commands().size() == 2u);
    CHECK(cap.commands()[0].kind == VISE_EXT_HUD_CMD_TEXT);
    CHECK(cap.commands()[0].flags == VISE_TEXT_ALIGN_RIGHT);
    CHECK(cap.commands()[0].x == 1920.0f - 24.0f);
    CHECK(cap.commands()[1].kind == VISE_EXT_HUD_CMD_TEXT);
    CHECK(cap.commands()[1].y > cap.commands()[0].y);
}

void test_multithreaded_double_buffering()
{
    using namespace vise::core;

    ExternalHudBuffer buf;
    buf.set_mode(ExternalHudMode::external_active);
    std::atomic<bool> done{false};
    std::atomic<int> consistency_errors{0};

    auto reader = [&]() {
        std::vector<vise_external_hud_cmd_v1_t> cmds(64);
        std::vector<char> text(2048);
        while (!done.load(std::memory_order_acquire)) {
            vise_external_hud_poll_v1_t p{};
            p.size = static_cast<std::uint32_t>(sizeof(p));
            p.out_cmds = cmds.data();
            p.cmd_capacity = static_cast<std::uint32_t>(cmds.size());
            p.out_text = text.data();
            p.text_capacity = static_cast<std::uint32_t>(text.size());
            if (buf.read_snapshot(&p) != 1 || p.out_active != 1 || p.out_truncated != 0) {
                consistency_errors.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            if (p.out_cmd_count != 0u && p.out_cmd_count != 3u && p.out_cmd_count != 16u) {
                consistency_errors.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            for (std::uint32_t i = 0u; i < p.out_cmd_count; ++i) {
                if (cmds[i].kind == VISE_EXT_HUD_CMD_TEXT) {
                    if (cmds[i].text_offset > p.out_text_bytes ||
                        cmds[i].text_len > p.out_text_bytes - cmds[i].text_offset) {
                        consistency_errors.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        }
    };

    std::thread t1(reader);
    std::thread t2(reader);

    ExternalHudCaptureContext cap;
    for (int iter = 0; iter < 1500; ++iter) {
        const int variant = iter % 3;
        cap.reset(1920.0f, 1080.0f);
        if (variant == 0) {
            for (int i = 0; i < 8; ++i) {
                cap.record_rect(static_cast<float>(i * 10), 10.0f, 8.0f, 8.0f, 1.0f, 1.0f, 1.0f, 1.0f, 2.0f);
                cap.record_text(static_cast<float>(i * 10), 20.0f, "FrameA", 16.0f, 1.0f, 0,
                                1.0f, 1.0f, 1.0f, 1.0f, 0);
            }
        } else if (variant == 1) {
            for (int i = 0; i < 3; ++i)
                cap.record_line(0.0f, static_cast<float>(i), 100.0f, static_cast<float>(i),
                                0.2f, 0.8f, 1.0f, 1.0f, 1.0f);
        }
        buf.publish(cap);
    }

    done.store(true, std::memory_order_release);
    t1.join();
    t2.join();

    CHECK(consistency_errors.load(std::memory_order_relaxed) == 0);
}

} // namespace

int main()
{
    test_image_transfer_and_capture();
    test_live_canvases();
    test_mode_routing_and_dx12_decisions();
    test_present_watch_sequences();
    test_primitives_and_sanitization();
    test_zero_stale_frames_and_dx12_suppression();
    test_truncation_and_retry();
    test_measure_text_and_watermark();
    test_multithreaded_double_buffering();

    if (g_failures != 0) {
        std::fprintf(stderr, "external_hud_tests: %d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("external_hud_tests: PASS\n");
    return EXIT_SUCCESS;
}
