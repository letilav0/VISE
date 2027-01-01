#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vise_menu {

// Verified GTA VI 1.0.2.1 inventory constants for weapon attachment items.
inline constexpr uint32_t kWeaponSlotIdNone = 0xA1212100u;           // SLOTID_NONE
inline constexpr uint32_t kWeaponReceiverSlotHash = 0x8FC3C407u;     // Base receiver/frame child slot under weapon GUID
inline constexpr uint32_t kWeaponUnarmedSpecHash = 0x5595784Fu;      // Unarmed weaponspec key
inline constexpr uint32_t kWeaponUnarmedHash = 0xA2719263u;          // WEAPON_UNARMED
inline constexpr uint32_t kWeaponAttachmentAddReason = 0xE5191663u;  // Weapon acquire/equip reason
inline constexpr uint32_t kGunShopAttachmentSetHash = 0x782D43DBu;   // Gun shop attachment item-set root in *0x0ABB8E50
inline constexpr std::size_t kMaxWeaponAttachments = 16u;
inline constexpr std::size_t kMaxSavedWeaponLoadout = 6u;
// Rate cap protecting the fixed-size CInventory transaction fwPools (0x07ED15A8 / 0x07ED15E8).
inline constexpr std::size_t kMaxWeaponAttachmentGrantsPerTick = 4u;

// Converts a 16-byte RAGE 9 script GUID ([dw0, dw1, dw2, dw3] produced by
// 0x01079700 / INVENTORY::* / WEAPON::* natives) into internal CInventory
// GUID word order (matching 0x010FF7B0: lo=(dw0<<32)|dw1, hi=(dw2<<32)|dw3).
inline void unpack_script_guid(const uint64_t script_guid[2], uint64_t out_internal[2]) noexcept {
    if (script_guid == nullptr || out_internal == nullptr) {
        return;
    }
    uint32_t dw[4]{};
    std::memcpy(dw, script_guid, sizeof(dw));
    out_internal[0] = (static_cast<uint64_t>(dw[0]) << 32) | static_cast<uint64_t>(dw[1]);
    out_internal[1] = (static_cast<uint64_t>(dw[2]) << 32) | static_cast<uint64_t>(dw[3]);
}

// Inverse of unpack_script_guid (matching 0x01079700).
inline void pack_script_guid(const uint64_t internal_guid[2], uint64_t out_script[2]) noexcept {
    if (internal_guid == nullptr || out_script == nullptr) {
        return;
    }
    const uint32_t dw[4]{
        static_cast<uint32_t>(internal_guid[0] >> 32),
        static_cast<uint32_t>(internal_guid[0] & 0xFFFFFFFFu),
        static_cast<uint32_t>(internal_guid[1] >> 32),
        static_cast<uint32_t>(internal_guid[1] & 0xFFFFFFFFu),
    };
    std::memcpy(out_script, dw, sizeof(dw));
}

struct WeaponAttachment {
    uint32_t item_hash = 0u;
    uint32_t slot_hash = 0u; // 0 or kWeaponSlotIdNone when unspecified

    bool operator==(const WeaponAttachment&) const noexcept = default;
};

struct ObservedInventoryChild {
    uint32_t item_hash = 0u;
    uint32_t slot_hash = 0u;
    bool worn = false;
    bool is_ammo = false;
};

struct SavedWeaponEntry {
    uint32_t weapon_key = 0u;
    std::vector<WeaponAttachment> attachments{};

    bool operator==(const SavedWeaponEntry&) const noexcept = default;
};

[[nodiscard]] inline constexpr uint32_t effective_attachment_slot(uint32_t slot_hash) noexcept {
    return slot_hash != 0u ? slot_hash : kWeaponSlotIdNone;
}

[[nodiscard]] inline constexpr bool is_specific_attachment_slot(uint32_t slot_hash) noexcept {
    return slot_hash != 0u && slot_hash != kWeaponSlotIdNone;
}

// Removes invalid/self hashes, deduplicates by item_hash and specific slot_hash,
// and enforces the per-weapon attachment cap.
[[nodiscard]] inline std::vector<WeaponAttachment> sanitize_weapon_attachments(
    uint32_t weapon_key,
    std::vector<WeaponAttachment> raw) {
    std::vector<WeaponAttachment> out;
    out.reserve(std::min<std::size_t>(raw.size(), kMaxWeaponAttachments));

    for (const WeaponAttachment& att : raw) {
        if (out.size() >= kMaxWeaponAttachments) {
            break;
        }
        if (att.item_hash == 0u || att.item_hash == weapon_key) {
            continue;
        }
        const uint32_t norm_slot = (att.slot_hash == kWeaponSlotIdNone) ? 0u : att.slot_hash;
        bool duplicate = false;
        for (const WeaponAttachment& existing : out) {
            if (existing.item_hash == att.item_hash) {
                duplicate = true;
                break;
            }
            if (is_specific_attachment_slot(norm_slot) && existing.slot_hash == norm_slot) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            out.push_back(WeaponAttachment{att.item_hash, norm_slot});
        }
    }
    return out;
}

// Combines CInventory child records under a weapon GUID with optional CWeaponObject
// mounted-mod hashes so that:
//  1. Ammo children are always excluded.
//  2. If any child is marked worn, OR object_inspected is true (we confirmed the live
//     CWeaponObject's mounted mods, even if empty), OR object_mounted_mods is non-empty,
//     only mounted/worn attachments are kept (excluding unworn shop purchases),
//     preserving exact CInventory slot_hash metadata where available.
//  3. Otherwise (e.g. a holstered weapon whose children do not set the worn byte and has
//     no inspectable CWeaponObject), all non-ammo children are retained.
[[nodiscard]] inline std::vector<WeaponAttachment> select_captured_attachments(
    uint32_t weapon_key,
    const std::vector<ObservedInventoryChild>& inv_children,
    const std::vector<uint32_t>& object_mounted_mods,
    bool object_inspected = false) {
    auto in_object_mods = [&](uint32_t hash) noexcept -> bool {
        return std::find(object_mounted_mods.begin(), object_mounted_mods.end(), hash) !=
               object_mounted_mods.end();
    };

    bool any_worn_non_ammo = false;
    for (const ObservedInventoryChild& child : inv_children) {
        if (child.item_hash != 0u && child.item_hash != weapon_key && !child.is_ammo && child.worn) {
            any_worn_non_ammo = true;
            break;
        }
    }

    const bool filter_to_active =
        any_worn_non_ammo || object_inspected || !object_mounted_mods.empty();
    std::vector<WeaponAttachment> selected;
    selected.reserve(std::min<std::size_t>(
        inv_children.size() + object_mounted_mods.size(), kMaxWeaponAttachments));

    for (const ObservedInventoryChild& child : inv_children) {
        if (child.item_hash == 0u || child.item_hash == weapon_key || child.is_ammo) {
            continue;
        }
        if (!filter_to_active || child.worn || in_object_mods(child.item_hash)) {
            selected.push_back(WeaponAttachment{child.item_hash, child.slot_hash});
        }
    }

    for (uint32_t mod_hash : object_mounted_mods) {
        if (mod_hash == 0u || mod_hash == weapon_key) {
            continue;
        }
        const bool already = std::any_of(selected.begin(), selected.end(),
                                         [&](const WeaponAttachment& a) { return a.item_hash == mod_hash; });
        if (!already) {
            selected.push_back(WeaponAttachment{mod_hash, 0u});
        }
    }

    return sanitize_weapon_attachments(weapon_key, std::move(selected));
}

[[nodiscard]] inline std::size_t count_saved_attachments(
    const std::vector<SavedWeaponEntry>& entries) noexcept {
    std::size_t total = 0u;
    for (const SavedWeaponEntry& e : entries) {
        total += e.attachments.size();
    }
    return total;
}

// ---------------------------------------------------------------------------
// Live Weapon Customizer (Weapons -> Customize Current Weapon)
// ---------------------------------------------------------------------------
struct WeaponModOption {
    uint32_t item_hash = 0u;
    uint32_t slot_hash = 0u;
    uint32_t category_hash = 0u;
    std::string name{};
    std::string category_name{};
    bool owned = false;
    bool worn = false;
    bool mounted = false;

    [[nodiscard]] constexpr bool active() const noexcept { return worn || mounted; }
    bool operator==(const WeaponModOption&) const noexcept = default;
};

struct WeaponCustomizerSnapshot {
    uint32_t weapon_key = 0u;
    uint32_t receiver_key = 0u;
    uint64_t weapon_guid[2]{};
    uint64_t attach_parent_guid[2]{}; // Receiver child GUID (slot 0x8FC3C407) when present, else weapon_guid
    bool has_weapon = false;
    bool has_guid = false;
    bool has_attach_parent_guid = false;
    bool has_object = false;
    std::string weapon_name{};
    std::vector<WeaponModOption> options{};
};

[[nodiscard]] inline constexpr bool is_customizable_weapon_key(uint32_t weapon_key) noexcept {
    return weapon_key != 0u &&
           weapon_key != kWeaponUnarmedSpecHash &&
           weapon_key != kWeaponUnarmedHash;
}

[[nodiscard]] inline std::size_t count_active_weapon_mods(
    const WeaponCustomizerSnapshot& snap) noexcept {
    std::size_t n = 0u;
    for (const auto& opt : snap.options) {
        if (opt.active()) {
            ++n;
        }
    }
    return n;
}

// Returns currently active sibling attachments that occupy the same specific slot
// as target_item_hash, so 1-click toggling cleanly swaps conflicting parts (e.g.
// Suppressor vs Compensator, Red Dot vs Holo).
[[nodiscard]] inline std::vector<WeaponAttachment> collect_conflicting_slot_mods(
    const WeaponCustomizerSnapshot& snap,
    uint32_t target_item_hash,
    uint32_t target_slot_hash) {
    std::vector<WeaponAttachment> out;
    if (!is_specific_attachment_slot(target_slot_hash)) {
        return out;
    }
    for (const auto& opt : snap.options) {
        if (opt.item_hash == 0u || opt.item_hash == target_item_hash) {
            continue;
        }
        if (opt.active() && opt.slot_hash == target_slot_hash) {
            out.push_back(WeaponAttachment{opt.item_hash, opt.slot_hash});
        }
    }
    return out;
}

struct WeaponModCategoryGroup {
    uint32_t category_hash = 0u;
    std::string title{};
    std::vector<std::size_t> option_indices{};
};

// Counts UTF-8 codepoints (ignoring continuation bytes 10xxxxxx).
[[nodiscard]] inline std::size_t utf8_codepoint_count(std::string_view text) noexcept {
    std::size_t count = 0u;
    for (unsigned char c : text) {
        if ((c & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

// Truncates UTF-8 text to at most max_chars codepoints without ever splitting
// a multibyte character, preferring a word boundary for ASCII phrases.
[[nodiscard]] inline std::string truncate_utf8_display(std::string_view text,
                                                       std::size_t max_chars) {
    if (max_chars < 5u || utf8_codepoint_count(text) <= max_chars) {
        return std::string(text);
    }
    const std::size_t keep_cp = max_chars - 3u;
    std::size_t cp = 0u;
    std::size_t cut_byte = 0u;
    std::size_t last_space_byte = std::string_view::npos;
    std::size_t last_space_cp = 0u;
    while (cut_byte < text.size() && cp < keep_cp) {
        const unsigned char b = static_cast<unsigned char>(text[cut_byte]);
        std::size_t char_len = 1u;
        if ((b & 0xE0u) == 0xC0u) {
            char_len = 2u;
        } else if ((b & 0xF0u) == 0xE0u) {
            char_len = 3u;
        } else if ((b & 0xF8u) == 0xF0u) {
            char_len = 4u;
        }
        if (cut_byte + char_len > text.size()) {
            break;
        }
        if (char_len == 1u && text[cut_byte] == ' ') {
            last_space_byte = cut_byte;
            last_space_cp = cp;
        }
        cut_byte += char_len;
        ++cp;
    }
    if (!(cut_byte < text.size() && text[cut_byte] == ' ') &&
        last_space_byte != std::string_view::npos && last_space_cp >= keep_cp / 2u) {
        cut_byte = last_space_byte;
    }
    std::string out(text.substr(0u, cut_byte));
    while (!out.empty() && (out.back() == ' ' || out.back() == '-' || out.back() == '/')) {
        out.pop_back();
    }
    out += "...";
    return out;
}

// Sanitizes a game-resolved weapon attachment or category label for compact menu
// rows and section headers:
//   - Rejects control prompts / help text (e.g. "Toggle view with ~INPUT_...~").
//   - Strips benign Rockstar inline markup tags (~s~, ~w~, ~n~, etc.).
//   - Collapses whitespace and truncates cleanly at a UTF-8 / word boundary.
// Returns empty string when the raw string is not a valid display name.
[[nodiscard]] inline std::string sanitize_weapon_mod_label(std::string_view raw,
                                                           std::size_t max_chars = 26u) {
    if (raw.empty()) {
        return {};
    }

    auto contains_ci = [](std::string_view hay, std::string_view needle) noexcept -> bool {
        if (needle.empty() || hay.size() < needle.size()) {
            return false;
        }
        auto lower = [](char c) noexcept -> char {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        };
        for (std::size_t i = 0u; i + needle.size() <= hay.size(); ++i) {
            bool match = true;
            for (std::size_t j = 0u; j < needle.size(); ++j) {
                if (lower(hay[i + j]) != lower(needle[j])) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return true;
            }
        }
        return false;
    };

    // Reject HUD button prompts, input hints, and keybind tooltips.
    if (contains_ci(raw, "~input_") || contains_ci(raw, "~pad_") ||
        contains_ci(raw, "~blip_") || contains_ci(raw, "toggle view with")) {
        return {};
    }

    std::string cleaned;
    cleaned.reserve(raw.size());
    bool prev_space = true;
    for (std::size_t i = 0u; i < raw.size();) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == '~') {
            const std::size_t close = raw.find('~', i + 1u);
            if (close != std::string_view::npos && (close - i) <= 24u) {
                const std::string_view tag = raw.substr(i + 1u, close - i - 1u);
                if ((tag == "n" || tag == "N") && !prev_space && !cleaned.empty()) {
                    cleaned.push_back(' ');
                    prev_space = true;
                }
                i = close + 1u;
                continue;
            }
            // Unclosed '~' (likely truncated input token like "~INPUT_ACQUIRE...") -> reject.
            return {};
        }
        if (c < 0x20u || c == 0x7Fu) {
            if (!prev_space && !cleaned.empty()) {
                cleaned.push_back(' ');
                prev_space = true;
            }
            ++i;
            continue;
        }
        if (c == ' ') {
            if (!prev_space) {
                cleaned.push_back(' ');
                prev_space = true;
            }
            ++i;
            continue;
        }
        cleaned.push_back(static_cast<char>(c));
        prev_space = false;
        ++i;
    }
    while (!cleaned.empty() && cleaned.back() == ' ') {
        cleaned.pop_back();
    }
    if (cleaned.empty()) {
        return {};
    }

    // Reject instructional prompt sentences masquerading as item labels.
    auto starts_ci = [&](std::string_view prefix) noexcept -> bool {
        if (cleaned.size() < prefix.size()) {
            return false;
        }
        return contains_ci(std::string_view(cleaned).substr(0u, prefix.size()), prefix);
    };
    if (starts_ci("press ") || starts_ci("hold ") || starts_ci("use ") ||
        starts_ci("toggle ") || cleaned.find(". ") != std::string::npos ||
        utf8_codepoint_count(cleaned) >= 56u) {
        return {};
    }

    return truncate_utf8_display(cleaned, max_chars);
}

// Compacts a weapon name for narrow right-side badges and headers so long gun
// names never squish row labels or breadcrumbs.
[[nodiscard]] inline std::string compact_weapon_badge(std::string_view weapon_name,
                                                      std::size_t max_chars = 16u) {
    std::string out = sanitize_weapon_mod_label(weapon_name, max_chars);
    if (!out.empty()) {
        return out;
    }
    // Fallback simple trim + UTF-8-safe cap if the weapon name was long but still valid.
    std::size_t lo = 0u;
    std::size_t hi = weapon_name.size();
    while (lo < hi && weapon_name[lo] == ' ') ++lo;
    while (hi > lo && weapon_name[hi - 1u] == ' ') --hi;
    return truncate_utf8_display(weapon_name.substr(lo, hi - lo), max_chars);
}

// Short human-friendly fallback category title from verified 1.0.2.1 slot hashes.
[[nodiscard]] inline std::string fallback_weapon_mod_category_name(uint32_t slot_hash) {
    switch (slot_hash) {
        case 0x386173CCu:
        case 0xCD6D48B3u: return "Muzzles";
        case 0x155872EBu: return "Magazines";
        case 0xFFA045CDu: return "Optics";
        case 0x02474CD2u: return "Finishes";
        default:          return "Mods";
    }
}

// Short fallback item name when no UI text label resolves for an attachment hash.
[[nodiscard]] inline std::string fallback_weapon_mod_item_name(uint32_t item_hash,
                                                               uint32_t slot_hash) {
    const char* prefix = "Mod";
    switch (slot_hash) {
        case 0x386173CCu:
        case 0xCD6D48B3u: prefix = "Muzzle"; break;
        case 0x155872EBu: prefix = "Mag"; break;
        case 0xFFA045CDu: prefix = "Optic"; break;
        case 0x02474CD2u: prefix = "Finish"; break;
        default: break;
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%s #%04X", prefix,
                  static_cast<unsigned>(item_hash & 0xFFFFu));
    return std::string(buf);
}

// Returns sort priority so functional attachments always appear above cosmetic
// colors, finishes, tints, and colorways in Customize Current Weapon.
//   0..9  : functional attachments (muzzles, optics, mags, barrels, grips, rails, stocks, slides, triggers)
//   50    : other / unknown attachments
//   100+  : cosmetic colors, finishes, colorways, coatings, engravings, styles
[[nodiscard]] inline int weapon_mod_category_sort_rank(uint32_t category_hash,
                                                       std::string_view title) noexcept {
    // Fast hash checks for verified 1.0.2.1 gun-shop subsets.
    switch (category_hash) {
        case 0xBF26DD9Fu: return 1;   // Muzzles & Suppressors
        case 0xE86BF909u: return 2;   // Close Range (Optics)
        case 0x7986A5A2u: return 3;   // Magwells
        case 0x3953CF29u: return 7;   // Slides
        case 0x0C790DEAu: return 8;   // Triggers
        case 0xD1289586u: return 100; // Classic (colorway/finish)
        case 0x8DD51487u: return 101; // Modern Tactical (colorway/finish)
        default: break;
    }

    auto contains_ci = [](std::string_view hay, std::string_view needle) noexcept -> bool {
        if (needle.empty() || hay.size() < needle.size()) {
            return false;
        }
        auto lower = [](char c) noexcept -> char {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        };
        for (std::size_t i = 0u; i + needle.size() <= hay.size(); ++i) {
            bool match = true;
            for (std::size_t j = 0u; j < needle.size(); ++j) {
                if (lower(hay[i + j]) != lower(needle[j])) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return true;
            }
        }
        return false;
    };

    // Functional attachments first
    if (contains_ci(title, "muzzle") || contains_ci(title, "suppressor") || contains_ci(title, "silencer")) return 1;
    if (contains_ci(title, "optic") || contains_ci(title, "sight") || contains_ci(title, "scope") ||
        contains_ci(title, "close range") || contains_ci(title, "medium range") || contains_ci(title, "long range")) return 2;
    if (contains_ci(title, "mag") || contains_ci(title, "clip") || contains_ci(title, "drum")) return 3;
    if (contains_ci(title, "barrel")) return 4;
    if (contains_ci(title, "grip") || contains_ci(title, "underbarrel") || contains_ci(title, "foregrip")) return 5;
    if (contains_ci(title, "light") || contains_ci(title, "laser") || contains_ci(title, "rail") || contains_ci(title, "tactical")) {
        // "Modern Tactical" is a colorway/finish preset — keep it in cosmetics.
        if (!contains_ci(title, "modern") && !contains_ci(title, "color") && !contains_ci(title, "finish")) {
            return 6;
        }
    }
    if (contains_ci(title, "stock") || contains_ci(title, "brace") || contains_ci(title, "slide")) return 7;
    if (contains_ci(title, "trigger") || contains_ci(title, "hammer") || contains_ci(title, "bolt") ||
        contains_ci(title, "action") || contains_ci(title, "receiver") || contains_ci(title, "frame")) return 8;

    // Cosmetic colors, finishes, tints, styles at the bottom
    if (contains_ci(title, "color") || contains_ci(title, "colour") || contains_ci(title, "finish") ||
        contains_ci(title, "paint") || contains_ci(title, "tint") || contains_ci(title, "camo") ||
        contains_ci(title, "metal") || contains_ci(title, "coat") || contains_ci(title, "wrap") ||
        contains_ci(title, "engrav") || contains_ci(title, "pattern") || contains_ci(title, "livery") ||
        contains_ci(title, "classic") || contains_ci(title, "modern") || contains_ci(title, "luxury") ||
        contains_ci(title, "pastel") || contains_ci(title, "neon") || contains_ci(title, "matte") ||
        contains_ci(title, "gloss") || contains_ci(title, "style") || contains_ci(title, "theme")) {
        return 100;
    }
    return 50;
}

// Groups weapon attachment options by category, placing functional attachments
// first and cosmetic finishes/colors/colorways at the bottom.
[[nodiscard]] inline std::vector<WeaponModCategoryGroup> group_weapon_mod_categories(
    const std::vector<WeaponModOption>& options) {
    std::vector<WeaponModCategoryGroup> groups;
    for (std::size_t i = 0u; i < options.size(); ++i) {
        const auto& opt = options[i];
        std::string title = sanitize_weapon_mod_label(opt.category_name, 22u);
        if (title.empty()) {
            title = fallback_weapon_mod_category_name(opt.slot_hash);
        }
        auto it = std::find_if(groups.begin(), groups.end(), [&](const WeaponModCategoryGroup& g) {
            if (opt.category_hash != 0u && g.category_hash != 0u) {
                return g.category_hash == opt.category_hash;
            }
            return g.title == title;
        });
        if (it == groups.end()) {
            groups.push_back(WeaponModCategoryGroup{opt.category_hash, title, {i}});
        } else {
            it->option_indices.push_back(i);
        }
    }

    // Check slot-level hint too: slot 0x02474CD2 is verified 1.0.2.1 weapon paint/colorway slot.
    auto group_rank = [&](const WeaponModCategoryGroup& g) noexcept -> int {
        int rank = weapon_mod_category_sort_rank(g.category_hash, g.title);
        if (rank == 50 && !g.option_indices.empty()) {
            const uint32_t sample_slot = options[g.option_indices.front()].slot_hash;
            if (sample_slot == 0x02474CD2u) {
                return 100;
            }
        }
        return rank;
    };

    std::stable_sort(groups.begin(), groups.end(),
                     [&](const WeaponModCategoryGroup& a, const WeaponModCategoryGroup& b) noexcept {
                         return group_rank(a) < group_rank(b);
                     });
    return groups;
}

} // namespace vise_menu
