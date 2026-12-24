#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace vise_textures {

// Identity of the matched game image reported by the VISE host (ABI 1.2 target_image).
struct TargetImage {
    bool available = false;
    std::uintptr_t base = 0;
    std::uint64_t image_size = 0;
    std::uint32_t timestamp = 0;
    std::string build;
};

// Scans <base_dir>/mods/textures for .dgtex files, plans each texture pool and (if any
// pool changes) starts the DirectStorage helper thread. Never throws.
//
// `before_game`: sets the hooks inside the game's own first DStorageGetFactory call. A later
// plain start() keeps them.
void start(const std::filesystem::path& base_dir, const TargetImage& target, bool before_game = false);

// Acquire base mip references on the script tick, after the pool is published.
void tick();

// Stops the helper thread and removes the DirectStorage vtable hooks. Safe to call twice.
void stop();

// Moves queued log lines (oldest first) into `out`; call from the plugin tick.
void drain_logs(std::vector<std::string>& out);

}  // namespace vise_textures
