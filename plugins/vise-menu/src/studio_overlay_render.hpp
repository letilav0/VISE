#pragma once

#include "menu_i18n.hpp"
#include "menu_ui.hpp"
#include "preset_preview_store.hpp"
#include "studio_overlay_bridge.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

namespace vise_menu {

// Shared renderer for the freeze-frame studio capture curtain + centered live
// progress card (used identically by both D3D11 DirectComposition and DX12
// overlay backends so the underlying camera/player switches are 100% hidden).
template <typename DrawCurtainFn, typename DrawThumbFn>
inline void render_studio_capture_curtain(
    ImDrawList* dl,
    float screen_w,
    float screen_h,
    ImFont* body_font,
    ImFont* bold_font,
    const StudioOverlaySnapshot& snap,
    DrawCurtainFn&& draw_curtain_tex,
    DrawThumbFn&& draw_thumb_tex,
    const FallbackGlyphProvider* fb = nullptr) {
    if (!dl || !snap.curtain_visible || screen_w < 64.0f || screen_h < 64.0f) {
        return;
    }

    // 1. Full-screen frosted freeze-frame curtain covering the entire game viewport.
    bool curtain_drawn = false;
    if (snap.curtain_rgba && snap.curtain_width > 0u && snap.curtain_height > 0u) {
        curtain_drawn = draw_curtain_tex(
            snap.curtain_revision, snap.curtain_width, snap.curtain_height,
            snap.curtain_rgba->data(), 0.0f, 0.0f, screen_w, screen_h);
    }
    if (!curtain_drawn) {
        dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(screen_w, screen_h),
                          IM_COL32(10, 14, 22, 255));
    } else {
        // Subtle vignette wash on top of the frosted game frame.
        dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(screen_w, screen_h),
                          IM_COL32(8, 12, 20, 115));
    }

    // 2. Centered sleek studio progress card with live captured 2D preview.
    const float scale = std::clamp(screen_h / 1080.0f, 0.75f, 2.0f);
    const float card_w = std::min(screen_w - 48.0f * scale, 560.0f * scale);
    const float pad = 20.0f * scale;
    const float thumb_w = card_w - 2.0f * pad;
    const float thumb_h = std::floor(thumb_w * 0.5f);
    const float header_h = 46.0f * scale;
    const float info_h = 122.0f * scale;
    const float card_h = header_h + pad + thumb_h + info_h + pad;
    const float cx = std::floor((screen_w - card_w) * 0.5f);
    const float cy = std::floor((screen_h - card_h) * 0.5f);

    // Drop shadow + card shell
    dl->AddRectFilled(ImVec2(cx + 6.0f * scale, cy + 8.0f * scale),
                      ImVec2(cx + card_w + 6.0f * scale, cy + card_h + 8.0f * scale),
                      IM_COL32(0, 0, 0, 130), 8.0f * scale);
    dl->AddRectFilled(ImVec2(cx, cy), ImVec2(cx + card_w, cy + card_h),
                      IM_COL32(16, 20, 30, 245), 8.0f * scale);
    dl->AddRectFilled(ImVec2(cx, cy), ImVec2(cx + card_w, cy + header_h),
                      IM_COL32(26, 33, 48, 255), 8.0f * scale, ImDrawFlags_RoundCornersTop);
    dl->AddRectFilled(ImVec2(cx, cy + header_h - 2.0f * scale),
                      ImVec2(cx + card_w, cy + header_h),
                      IM_COL32(238, 184, 72, 255));
    dl->AddRect(ImVec2(cx, cy), ImVec2(cx + card_w, cy + card_h),
                IM_COL32(255, 255, 255, 42), 8.0f * scale, 0, 1.0f);

    const float title_fs = 18.0f * scale;
    const float body_fs = 15.0f * scale;
    const float hint_fs = 13.0f * scale;
    ImFont* f_bold = bold_font ? bold_font : ImGui::GetFont();
    ImFont* f_body = body_font ? body_font : ImGui::GetFont();

    const std::string title_str = global_menu_i18n().translate("Studio 2D Preview Capture");
    draw_utf8_text_at(dl, f_bold, title_fs,
                      cx + pad, cy + (header_h - title_fs) * 0.5f,
                      IM_COL32(246, 248, 252, 255), title_str.c_str(), 0.0f, fb);

    char count_buf[48]{};
    std::snprintf(count_buf, sizeof(count_buf), "%u / %u",
                  static_cast<unsigned>(snap.completed),
                  static_cast<unsigned>(snap.total));
    float cnt_w = 60.0f;
    float cnt_h = title_fs;
    if (f_bold) {
        measure_utf8_text_size(f_bold, title_fs, count_buf, cnt_w, cnt_h, 0.0f, fb);
    }
    draw_utf8_text_at(dl, f_bold, title_fs,
                      cx + card_w - pad - cnt_w, cy + (header_h - title_fs) * 0.5f,
                      IM_COL32(238, 184, 72, 255), count_buf, 0.0f, fb);

    // Thumbnail viewport
    const float tx = cx + pad;
    const float ty = cy + header_h + pad;
    dl->AddRectFilled(ImVec2(tx, ty), ImVec2(tx + thumb_w, ty + thumb_h),
                      IM_COL32(22, 28, 40, 255), 4.0f * scale);
    bool thumb_drawn = false;
    if (snap.last_thumb_rgba &&
        snap.last_thumb_rgba->size() ==
            static_cast<std::size_t>(art::PresetPreviewStore::kWidth * art::PresetPreviewStore::kHeight)) {
        thumb_drawn = draw_thumb_tex(
            snap.thumb_revision,
            static_cast<std::uint32_t>(art::PresetPreviewStore::kWidth),
            static_cast<std::uint32_t>(art::PresetPreviewStore::kHeight),
            snap.last_thumb_rgba->data(), tx, ty, thumb_w, thumb_h);
    }
    if (!thumb_drawn) {
        const std::string prep = global_menu_i18n().translate("Preparing studio camera...");
        float prep_w = 140.0f;
        float prep_h = body_fs;
        if (f_body) {
            measure_utf8_text_size(f_body, body_fs, prep.c_str(), prep_w, prep_h, 0.0f, fb);
        }
        draw_utf8_text_at(dl, f_body, body_fs,
                          tx + (thumb_w - prep_w) * 0.5f, ty + (thumb_h - prep_h) * 0.5f,
                          IM_COL32(168, 182, 204, 220), prep.c_str(), 0.0f, fb);
    }
    dl->AddRect(ImVec2(tx, ty), ImVec2(tx + thumb_w, ty + thumb_h),
                IM_COL32(255, 255, 255, 36), 4.0f * scale);

    // Label + progress bar + hint
    float y = ty + thumb_h + 14.0f * scale;
    std::string label = snap.heading_text.empty()
                            ? std::string{}
                            : global_menu_i18n().translate(snap.heading_text);
    if (!snap.current_label.empty()) {
        if (!label.empty()) {
            label += " · ";
        }
        label += global_menu_i18n().translate(snap.current_label);
    }
    if (snap.cancelling) {
        label = global_menu_i18n().translate("Cancelling and restoring view...");
    }
    dl->PushClipRect(ImVec2(tx, y - 2.0f * scale), ImVec2(tx + thumb_w, y + body_fs + 4.0f * scale), true);
    draw_utf8_text_at(dl, f_bold, body_fs, tx, y, IM_COL32(238, 243, 250, 255), label.c_str(), 0.0f, fb);
    dl->PopClipRect();

    y += body_fs + 10.0f * scale;
    const float bar_h = 8.0f * scale;
    const float frac = (snap.total > 0u)
                           ? std::clamp(static_cast<float>(snap.completed) / static_cast<float>(snap.total),
                                        0.0f, 1.0f)
                           : 0.0f;
    dl->AddRectFilled(ImVec2(tx, y), ImVec2(tx + thumb_w, y + bar_h),
                      IM_COL32(36, 44, 62, 255), 4.0f * scale);
    if (frac > 0.001f) {
        dl->AddRectFilled(ImVec2(tx, y), ImVec2(tx + thumb_w * frac, y + bar_h),
                          IM_COL32(238, 184, 72, 255), 4.0f * scale);
    }

    y += bar_h + 10.0f * scale;
    const auto& i18n = global_menu_i18n();
    const std::string stats_sep = i18n.translate(" | ");
    std::string stats_line =
        i18n.translate("Saved") + " " + std::to_string(snap.saved) +
        stats_sep + i18n.translate("Skipped") + " " + std::to_string(snap.skipped);
    if (snap.failed > 0u) {
        stats_line += stats_sep + i18n.translate("Failed") + " " + std::to_string(snap.failed);
    }
    if (snap.eta_sec >= 0.5 && !snap.cancelling) {
        const unsigned eta_s = static_cast<unsigned>(std::ceil(snap.eta_sec));
        stats_line += stats_sep + i18n.translate("ETA ~");
        if (eta_s >= 60u) {
            stats_line += std::to_string(eta_s / 60u) + i18n.translate("m") + " " +
                          std::to_string(eta_s % 60u) + i18n.translate("s");
        } else {
            stats_line += std::to_string(eta_s) + i18n.translate("s");
        }
    }
    std::string stage_line;
    const std::string stage_prefix = i18n.translate("Stage: ");
    if (snap.cancelling) {
        stage_line = stage_prefix + i18n.translate("Restoring camera and studio state...");
    } else if (!snap.status_detail.empty()) {
        stage_line = stage_prefix + i18n.translate(snap.status_detail);
    }
    dl->PushClipRect(ImVec2(tx, y - 2.0f * scale), ImVec2(tx + thumb_w, y + hint_fs + 4.0f * scale), true);
    draw_utf8_text_at(dl, f_body, hint_fs, tx, y, IM_COL32(204, 216, 232, 238), stats_line.c_str(), 0.0f, fb);
    dl->PopClipRect();

    y += hint_fs + 7.0f * scale;
    if (!stage_line.empty()) {
        dl->PushClipRect(ImVec2(tx, y - 2.0f * scale), ImVec2(tx + thumb_w, y + hint_fs + 4.0f * scale), true);
        draw_utf8_text_at(dl, f_body, hint_fs, tx, y, IM_COL32(174, 198, 228, 230), stage_line.c_str(), 0.0f, fb);
        dl->PopClipRect();
    }

    y += hint_fs + 7.0f * scale;
    const std::string hint = global_menu_i18n().translate(
        "Press Esc or Gamepad B to cancel anytime (saved previews are kept).");
    dl->PushClipRect(ImVec2(tx, y - 2.0f * scale), ImVec2(tx + thumb_w, y + hint_fs + 4.0f * scale), true);
    draw_utf8_text_at(dl, f_body, hint_fs, tx, y, IM_COL32(148, 163, 184, 220), hint.c_str(), 0.0f, fb);
    dl->PopClipRect();

    global_studio_overlay_bridge().note_curtain_frame_rendered();
}

} // namespace vise_menu
