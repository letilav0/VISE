#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace vise_textures {

// Internal key range used at 1.0.2.1 RVA 0x4FCECB7. The game copies the
// keys synchronously and returns a reference-counted 32-bit set handle.
struct TextureKeys {
    const std::uint64_t* data;
    std::uint32_t count;
};
static_assert(offsetof(TextureKeys, count) == 8);

// The start of TextureSetApi::find. Its thread-block load (`mov rax, gs:[0x58]`) becomes
// `call thunk; nop4` on runners that map the game as a library, such as VODKA.
inline constexpr std::size_t kFindEntryBytes = 23;
inline bool is_find_entry(const std::uint8_t* code) {
    constexpr std::uint8_t stock[kFindEntryBytes]{0x56, 0x48, 0x83, 0xEC, 0x20,
                                                  0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,  // the load
                                                  0x48, 0x89, 0xCE, 0x48, 0x8B, 0x00, 0x83, 0xB8, 0x20};
    constexpr std::uint8_t nop4[]{0x0F, 0x1F, 0x40, 0x00};
    const bool redirected = code[5] == 0xE8 && std::memcmp(code + 10, nop4, 4) == 0;
    return std::memcmp(code, stock, 5) == 0 && (redirected || std::memcmp(code + 5, stock + 5, 9) == 0) &&
           std::memcmp(code + 14, stock + 14, 9) == 0;
}

struct TextureSetApi {
    const void* (*find)(std::uint64_t);
    void (*request)(std::uint32_t*, const TextureKeys*, std::uint8_t, std::uint8_t, std::uint8_t);
    bool (*loaded)(std::uint32_t);
    void (*release)(std::uint32_t*);
};

struct BaseMipSet {
    // The game makes a stack copy and packs the count into 14 bits.
    static constexpr std::size_t max_keys = 256;
    static constexpr std::uint32_t invalid = 0x80000000u;
    std::span<const std::uint64_t> keys;
    std::uint32_t handle = invalid;
    bool resident = false;

    bool requested() const { return (handle & 0x1FFFFFFFu) != 0; }

    void update(const TextureSetApi& api) {
        if (resident || keys.empty()) {
            return;
        }
        if (requested()) {
            resident = api.loaded(handle);
            return;
        }
        // Enqueueing the keys precedes publication of the index. An early
        // lookup by the set builder would bind the game's fallback instead.
        for (const auto key : keys) {
            if (!api.find(key)) {
                return;
            }
        }
        // Tier zero owns the base group, including a one-mip texture.
        // Higher tiers can still be requested and dropped by the drawable.
        const TextureKeys range{keys.data(), static_cast<std::uint32_t>(keys.size())};
        api.request(&handle, &range, 0, 0, 0);
    }

    void release(const TextureSetApi& api) {
        if (requested()) {
            api.release(&handle);
            handle = invalid;
            resident = false;
        }
    }
};

}  // namespace vise_textures
