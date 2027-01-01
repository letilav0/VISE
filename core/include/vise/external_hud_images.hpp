#pragma once
#include <vise/core_runtime.h>
#include <filesystem>
#include <vector>

namespace vise::core
{
void external_hud_set_asset_roots(const std::vector<std::filesystem::path> &roots);
uint32_t external_hud_load_image(const char *path) noexcept;
bool external_hud_store_atlas(const uint8_t *rgba, uint32_t w, uint32_t h) noexcept;
uint32_t external_hud_atlas_id() noexcept;
// Set in every external canvas id, so it can never match one of the DX12 overlay's.
inline constexpr uint32_t kExternalCanvasIdBit = 0x80000000u;
// Call before each capture. A destroyed canvas stays readable until the capture after
// the next one starts: the published commands may still draw it.
void external_hud_begin_canvas_frame() noexcept;
uint32_t external_hud_create_canvas(uint32_t w, uint32_t h) noexcept;
bool external_hud_update_canvas(uint32_t id, const uint8_t *rgba, size_t byte_len,
                                uint32_t stride_bytes) noexcept;
bool external_hud_has_canvas(uint32_t id) noexcept;
bool external_hud_destroy_canvas(uint32_t id) noexcept;
int external_hud_read_image(vise_external_hud_image_v1_t *image) noexcept;
} // namespace vise::core
