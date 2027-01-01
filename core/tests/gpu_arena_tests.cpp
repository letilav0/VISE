// The upload arena's bookkeeping (core/include/vise/gpu_arena.hpp): where a
// block goes, when the arena wraps, and when a completed copy frees its range.
// No device: `reclaim` is told which fence values completed.

#include <vise/gpu_arena.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void fail(const char* expr, int line)
{
    std::fprintf(stderr, "FAIL gpu_arena_tests.cpp:%d: %s\n", line, expr);
    ++g_failures;
}

#define CHECK(expr)                 \
    do {                            \
        if (!(expr))                \
            fail(#expr, __LINE__);  \
    } while (0)

using vise::core::GpuArena;

// `done(value)`: the copy with that fence value has completed.
bool completed_up_to(uint64_t done, uint64_t value) noexcept
{
    return value != 0u && value <= done;
}

} // namespace

int main()
{
    // 1. Blocks go at the tail in order; a block that does not fit at the end
    //    wraps to the start while the high-end copy is still in flight.
    {
        GpuArena a;
        a.reset(1000u);
        uint64_t off = 12345u;
        CHECK(a.try_reserve(200u, &off) && off == 0u && a.tail == 200u);
        a.commit(off, 200u, 1u);
        CHECK(a.try_reserve(500u, &off) && off == 200u && a.tail == 700u);
        a.commit(off, 500u, 2u);
        CHECK(a.try_reserve(300u, &off) && off == 700u && a.tail == 1000u);
        a.commit(off, 300u, 3u);
        // The copy at [0, 200) completed: the start is free while the copies
        // at [200, 700) and [700, 1000) are still in flight. A 200-byte block
        // does not fit at the tail (it is at the end) and wraps to 0.
        a.reclaim([](uint64_t v) noexcept { return completed_up_to(1u, v); });
        CHECK(a.blocks.size() == 2u && a.blocks[0].fence_value == 2u);
        CHECK(a.try_reserve(200u, &off) && off == 0u && a.tail == 200u);
        a.commit(off, 200u, 4u);
        CHECK(a.blocks.size() == 3u);
    }

    // 2. A full arena hands out nothing until a copy completes; a completed
    //    copy frees its range for the next block.
    {
        GpuArena a;
        a.reset(1000u);
        uint64_t off = 0u;
        CHECK(a.try_reserve(600u, &off) && off == 0u);
        a.commit(off, 600u, 1u);
        CHECK(a.try_reserve(400u, &off) && off == 600u && a.tail == 1000u);
        a.commit(off, 400u, 2u);
        // Tail is at the end, [0, 500) is read by copy 1: nothing fits.
        off = 777u;
        CHECK(!a.try_reserve(500u, &off) && off == 777u);
        CHECK(!a.try_reserve(100u, &off) && off == 777u);
        // Copy 1 completed: its range is free and the 500 bytes fit there.
        a.reclaim([](uint64_t v) noexcept { return completed_up_to(1u, v); });
        CHECK(a.blocks.size() == 1u && a.blocks[0].fence_value == 2u);
        CHECK(a.try_reserve(500u, &off) && off == 0u && a.tail == 500u);
        a.commit(off, 500u, 3u);
        // [500, 600) is copy 2 and [0, 500) is copy 3: 200 fits nowhere.
        CHECK(!a.try_reserve(200u, &off));
        a.reclaim([](uint64_t v) noexcept { return completed_up_to(2u, v); });
        CHECK(a.blocks.size() == 1u && a.blocks[0].fence_value == 3u);
        // The tail at 500 is free again (copy 3 is at [0, 500)).
        CHECK(a.try_reserve(200u, &off) && off == 500u && a.tail == 700u);
    }

    // 3. Only the leading completed blocks are dropped: a block in front of a
    //    completed one keeps it (the order copies were submitted in is kept).
    {
        GpuArena a;
        a.reset(1000u);
        uint64_t off = 0u;
        CHECK(a.try_reserve(100u, &off) && off == 0u);
        a.commit(off, 100u, 1u);
        CHECK(a.try_reserve(100u, &off) && off == 100u);
        a.commit(off, 100u, 2u);
        a.reclaim([](uint64_t v) noexcept { return v == 2u; });
        CHECK(a.blocks.size() == 2u && a.blocks[0].fence_value == 1u);
        a.reclaim([](uint64_t v) noexcept { return v == 1u || v == 2u; });
        CHECK(a.blocks.empty());
    }

    // 4. rollback gives back the last block (nothing was submitted) and
    //    leaves earlier blocks and other ranges alone; after a wrap the tail
    //    returns to the start.
    {
        GpuArena a;
        a.reset(1000u);
        uint64_t off = 0u;
        CHECK(a.try_reserve(300u, &off) && off == 0u);
        a.commit(off, 300u, 1u);
        CHECK(a.try_reserve(200u, &off) && off == 300u && a.tail == 500u);
        a.rollback(300u, 200u);
        CHECK(a.tail == 300u);
        CHECK(a.try_reserve(200u, &off) && off == 300u && a.tail == 500u);
        // Not the last block: nothing is given back.
        a.rollback(0u, 300u);
        CHECK(a.tail == 500u);

        GpuArena b;
        b.reset(1000u);
        CHECK(b.try_reserve(700u, &off) && off == 0u);
        b.commit(off, 700u, 1u);
        CHECK(b.try_reserve(300u, &off) && off == 700u && b.tail == 1000u);
        b.commit(off, 300u, 2u);
        b.reclaim([](uint64_t v) noexcept { return completed_up_to(1u, v); });
        // Tail is at the end, copy 2 reads [700, 1000): 200 wraps to 0.
        CHECK(b.try_reserve(200u, &off) && off == 0u && b.tail == 200u);
        b.rollback(0u, 200u);
        CHECK(b.tail == 0u);
    }

    // 5. Requests the arena cannot satisfy are refused.
    {
        GpuArena a;
        a.reset(1000u);
        uint64_t off = 0u;
        CHECK(!a.try_reserve(0u, &off));
        CHECK(!a.try_reserve(1001u, &off));
        CHECK(!a.try_reserve(100u, nullptr));
        CHECK(a.blocks.empty() && a.tail == 0u);
        GpuArena none;
        CHECK(!none.try_reserve(1u, &off));
    }

    // 6. A long run of allocations, wrap-arounds and reclaims: a range is
    //    never handed out over a copy in flight, nothing is lost (every byte
    //    is handed out again once every copy completed), and a full arena of
    //    copies in flight refuses the next block.
    {
        GpuArena a;
        a.reset(4096u);
        uint64_t next_value = 1u;
        uint64_t done = 0u;
        uint64_t seed = 0x9E3779B97F4A7C15ull;
        std::uint64_t reserved = 0u;
        for (int step = 0; step < 20000; ++step) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            const uint64_t len = 512u * (1u + ((seed >> 33) % 4u));
            uint64_t off = 0u;
            if (a.try_reserve(len, &off)) {
                CHECK(off + len <= a.size);
                CHECK(!a.overlaps(off, len));
                a.commit(off, len, next_value++);
                reserved += len;
            }
            if (step % 3 == 0 && done + 1u < next_value) {
                ++done;
                a.reclaim([done](uint64_t v) noexcept { return completed_up_to(done, v); });
                for (const auto& block : a.blocks)
                    CHECK(block.fence_value > done);
            }
        }
        CHECK(reserved > 0u);
        // Complete every copy: the whole arena is free again and fills
        // exactly (4096 / 512 = 8 blocks) before it refuses the ninth.
        a.reclaim([](uint64_t v) noexcept { return completed_up_to(UINT64_MAX, v); });
        CHECK(a.blocks.empty());
        std::size_t blocks = 0u;
        uint64_t off = 0u;
        for (;;) {
            if (!a.try_reserve(512u, &off))
                break;
            CHECK(off + 512u <= a.size);
            CHECK(!a.overlaps(off, 512u));
            a.commit(off, 512u, next_value++);
            ++blocks;
        }
        CHECK(blocks == 8u);
        CHECK(a.blocks.size() == 8u);
        CHECK(!a.try_reserve(512u, &off));
        // Two blocks of 512 bytes, both in flight: a third fits nowhere.
        GpuArena full;
        full.reset(1024u);
        CHECK(full.try_reserve(512u, &off) && off == 0u);
        full.commit(off, 512u, 1u);
        CHECK(full.try_reserve(512u, &off) && off == 512u);
        full.commit(off, 512u, 2u);
        CHECK(!full.try_reserve(512u, &off));
        CHECK(!full.try_reserve(1u, &off));
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("gpu_arena: all checks passed\n");
    return 0;
}
