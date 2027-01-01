#ifndef VISE_GPU_ARENA_HPP
#define VISE_GPU_ARENA_HPP

// Bookkeeping of the upload arena the D3D12 in-place picture path carves
// blocks from (core/src/game_ui.cpp). Pure data and arithmetic: the caller
// says whether a fence value completed, so the wrap, reclaim and rollback
// rules can be tested without a device.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vise::core {

struct GpuArenaBlock {
    uint64_t offset = 0u;
    uint64_t size = 0u;
    // Fence value of the copy that reads the block; 0 = no copy (free).
    uint64_t fence_value = 0u;
};

struct GpuArena {
    // Bytes of the buffer; 0 = no buffer yet.
    uint64_t size = 0u;
    // Where the next block goes.
    uint64_t tail = 0u;
    // Blocks handed out and not yet reclaimed, oldest first.
    std::vector<GpuArenaBlock> blocks;

    void reset(uint64_t bytes) noexcept
    {
        size = bytes;
        tail = 0u;
        blocks.clear();
    }

    // True when [start, start + len) touches a block still listed.
    bool overlaps(uint64_t start, uint64_t len) const noexcept
    {
        for (const auto& block : blocks) {
            if (block.offset < start + len && start < block.offset + block.size)
                return true;
        }
        return false;
    }

    // Drop the leading blocks whose copy completed (`done(value)` is true).
    // Blocks are listed in the order they were handed out, so a completed one
    // is always at the front.
    template <class Done>
    void reclaim(Done&& done) noexcept
    {
        std::size_t drop = 0u;
        while (drop < blocks.size() &&
               (blocks[drop].fence_value == 0u || done(blocks[drop].fence_value)))
            ++drop;
        if (drop > 0u)
            blocks.erase(blocks.begin(), blocks.begin() + static_cast<std::ptrdiff_t>(drop));
    }

    // Hand out `len` bytes without waiting: at `tail` when that fits and is
    // free, otherwise at the start of the arena as soon as that range is free
    // (copies still reading the high end are not waited for). False when
    // neither range is free; the caller decides whether to wait.
    bool try_reserve(uint64_t len, uint64_t* out_offset) noexcept
    {
        if (out_offset == nullptr || len == 0u || len > size)
            return false;
        if (tail <= size && tail + len <= size && !overlaps(tail, len)) {
            *out_offset = tail;
            tail += len;
            return true;
        }
        if (!overlaps(0u, len)) {
            *out_offset = 0u;
            tail = len;
            return true;
        }
        return false;
    }

    // Give back the last block `try_reserve` handed out when it is never
    // submitted: no fence value will ever free it.
    void rollback(uint64_t offset, uint64_t len) noexcept
    {
        if (tail == offset + len)
            tail = offset;
    }

    // Record a block `try_reserve` handed out: the copy that reads it has
    // fence value `value`.
    void commit(uint64_t offset, uint64_t len, uint64_t value)
    {
        blocks.push_back({offset, len, value});
    }
};

} // namespace vise::core

#endif
