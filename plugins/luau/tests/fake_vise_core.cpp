// Stand-in vise_core.dll / libvise_core.so for offline Luau tests of the
// size-checked ModShop, durability, story, TimeCycle and weapon tuning APIs.

#include <vise/modshop_tables.hpp>
#include <vise/timecycle.hpp>
#include <vise/vehicle_durability.hpp>
#include <vise/weapon_tuning.hpp>
#include <vise_story_script.h>
#include <vise_vehicle_audio.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#define FAKE_CORE_EXPORT __declspec(dllexport)
#else
#define FAKE_CORE_EXPORT __attribute__((visibility("default")))
#endif

namespace {

void copy_cstr(char* dst, std::size_t cap, std::string_view src) noexcept
{
    if (!dst || cap == 0u)
        return;
    const std::size_t n = std::min(src.size(), cap - 1u);
    if (n > 0u)
        std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

struct MockPart {
    std::string id;
    std::string mod_id;
    uint64_t owner_tag = 0u;
    uint32_t item_hash = 0u;
    uint32_t part_hash = 0u;
    uint32_t slot_hash = 0u;
    uint32_t shop_hash = vise::core::kModShopCarShop;
    uint32_t list_hash = 0u;
    uint32_t price = 0u;
    bool has_price = false;
    float strength = 0.0f;
    bool has_strength = false;
    float dent_scale = 1.0f;
    float coverage = 1.0f;
    bool installed = false;
    std::string reason;
};

struct MockRule {
    uint64_t owner_tag = 0u;
    std::string id;
    float min_strength = 0.0f;
    float max_strength = 0.0f;
    float dent_scale = 1.0f;
};

struct MockVehicleOverride {
    uint64_t owner_tag = 0u;
    uint64_t guid_lo = 0u;
    uint64_t guid_hi = 0u;
    float scale = 1.0f;
};

struct FakeCoreState {
    std::mutex mutex;

    bool modshop_enabled = true;
    bool modshop_available = true;
    uint32_t modshop_api_size = static_cast<uint32_t>(sizeof(vise_modshop_api_v1));
    uint32_t modshop_version = VISE_MODSHOP_API_VERSION;
    std::string modshop_status = "ready";
    std::vector<MockPart> parts;
    std::vector<std::pair<uint32_t, uint32_t>> live_prices;
    uint32_t modshop_clear_owner_calls = 0u;

    bool durability_enabled = true;
    bool durability_available = true;
    uint32_t durability_api_size = static_cast<uint32_t>(sizeof(vise_vehicle_durability_api_v1));
    uint32_t durability_version = VISE_VEHICLE_DURABILITY_API_VERSION;
    int vehicle_dent_mode = 0; // 0 = OK, 1 = NOT_SUPPORTED, 2 = NOT_FOUND
    std::vector<MockRule> rules;
    std::set<uint64_t> glass_owners;
    std::set<uint64_t> windscreen_owners;
    std::vector<MockVehicleOverride> vehicle_overrides;
    uint32_t durability_clear_owner_calls = 0u;

    uint64_t crashes = 0u;
    uint64_t dents_applied = 0u;
    uint64_t dents_suppressed = 0u;
    uint64_t glass_hits = 0u;
    uint64_t glass_kept = 0u;
    uint64_t ejections = 0u;
    uint64_t ejections_blocked = 0u;

    bool timecycle_enabled = true;
    bool timecycle_available = true;
    uint32_t timecycle_api_size = static_cast<uint32_t>(sizeof(vise_timecycle_api_v1));
    uint32_t timecycle_version = VISE_TIMECYCLE_API_VERSION;
    std::string timecycle_status = "ready";
    struct TcModifier {
        std::string name;
        uint32_t hash = 0u;
        int32_t index = 0;
        float strength_scale = 1.0f;
    };
    struct TcVar {
        std::string name;
        uint32_t hash = 0u;
        uint32_t index = 0u;
        float game_value = 0.0f;
    };
    struct TcLayer {
        uint64_t owner = 0u;
        std::string id;
        std::string modifier;
        uint32_t hash = 0u;
        float strength = 0.0f;
    };
    struct TcOverride {
        uint64_t owner = 0u;
        std::string id;
        uint32_t hash = 0u;
        float value = 0.0f;
        float alpha = 1.0f;
        uint32_t blend = VISE_TC_BLEND_REPLACE;
    };
    struct TcPreset {
        uint64_t owner = 0u;
        std::string json;
    };
    std::vector<TcModifier> tc_modifiers;
    std::vector<TcVar> tc_vars;
    std::vector<TcLayer> tc_layers;
    std::vector<TcOverride> tc_overrides;
    std::vector<TcPreset> tc_presets;
    vise_timecycle_script_state_v1 tc_script{};
    uint32_t timecycle_clear_owner_calls = 0u;

    bool weapon_tuning_enabled = true;
    bool weapon_tuning_available = true;
    uint32_t weapon_tuning_api_size = static_cast<uint32_t>(sizeof(vise_weapon_tuning_api_v1));
    uint32_t weapon_tuning_version = VISE_WEAPON_TUNING_API_VERSION;
    std::vector<uint32_t> weapon_hashes;
    struct WtOverride {
        uint64_t owner = 0u;
        uint32_t weapon = 0u;
        uint32_t field = 0u;
        double value = 0.0;
    };
    std::vector<WtOverride> weapon_overrides;
    uint32_t weapon_tuning_clear_owner_calls = 0u;

    bool story_enabled = true;
    uint32_t story_api_size = static_cast<uint32_t>(sizeof(vise_story_script_api_v1));
    uint32_t story_version = VISE_STORY_SCRIPT_API_VERSION;
    struct StoryProgram {
        std::vector<vise_story_entry_v1> entries;
        std::vector<vise_story_type_v1> types;
    };
    std::vector<std::pair<uint32_t, StoryProgram>> programs;
    vise_story_result launch_result = VISE_STORY_QUEUED;
    vise_story_result status_result = VISE_STORY_STARTED;
    uint32_t status_thread = 77u;
    uint32_t next_request = 0u;
    uint32_t last_request = 0u;
    uint32_t last_script = 0u;
    uint32_t last_payload = 0u;
    uint32_t last_stage = 0u;

    bool veh_audio_enabled = true;
    bool veh_audio_available = true;
    uint32_t veh_audio_api_size = static_cast<uint32_t>(sizeof(vise_vehicle_audio_api_v1));
    uint32_t veh_audio_version = VISE_VEHICLE_AUDIO_API_VERSION;
    uint32_t veh_audio_caps = VISE_VEH_AUDIO_CAP_BOOT_STORAGE | VISE_VEH_AUDIO_CAP_ENGINE_ALIAS |
                              VISE_VEH_AUDIO_CAP_ENGINE_MUTE;
    uint32_t veh_audio_hooks = 0u;
    struct VaBootVehicle {
        uint64_t guid_lo = 0u;
        uint64_t guid_hi = 0u;
        bool enabled = false;
        uint32_t layout = 0u;
    };
    struct VaBootRule {
        uint64_t owner = 0u;
        uint64_t model = 0u;
        bool enabled = false;
        uint32_t layout = 0u;
    };
    struct VaAlias {
        uint64_t owner = 0u;
        uint64_t model = 0u;
        uint32_t sound = 0u;
    };
    struct VaMute {
        uint64_t owner = 0u;
        uint64_t guid_lo = 0u;
        uint64_t guid_hi = 0u;
    };
    std::vector<VaBootVehicle> va_boot_vehicles;
    std::vector<VaBootRule> va_boot_rules;
    std::vector<VaAlias> va_aliases;
    std::vector<VaMute> va_mutes;
    uint32_t veh_audio_clear_owner_calls = 0u;
    uint64_t va_boot_applied = 0u;
};

FakeCoreState& state()
{
    static FakeCoreState s;
    return s;
}

void fill_part_status(const MockPart& p, bool available, vise_modshop_part_status_v1& out) noexcept
{
    const uint32_t caller_size = out.size;
    std::memset(&out, 0, sizeof(out));
    out.size = caller_size >= sizeof(out) ? static_cast<uint32_t>(sizeof(out)) : caller_size;
    out.item_hash = p.item_hash;
    out.part_hash = p.part_hash;
    out.slot_hash = p.slot_hash;
    out.shop_hash = p.shop_hash;
    out.list_hash = p.list_hash;
    out.price = p.price;
    out.has_price = p.has_price ? 1 : 0;
    out.strength = p.strength;
    out.has_strength = p.has_strength ? 1 : 0;
    out.dent_scale = p.dent_scale;
    out.coverage = p.coverage;
    out.installed = p.installed ? 1 : 0;
    out.available = available ? 1 : 0;
    out.is_runtime = p.owner_tag != 0u ? 1 : 0;
    out.owner_tag = p.owner_tag;
    copy_cstr(out.id, sizeof(out.id), p.id);
    copy_cstr(out.mod_id, sizeof(out.mod_id), p.mod_id);
    copy_cstr(out.reason, sizeof(out.reason), p.reason);
}

int32_t VISE_CALL ms_is_available(void* ctx)
{
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    return st->modshop_available ? 1 : 0;
}

vise_status_t VISE_CALL ms_status(void* ctx, char* out_buf, uint32_t buf_cap)
{
    if (!ctx || !out_buf || buf_cap == 0u)
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    copy_cstr(out_buf, buf_cap, st->modshop_status);
    return VISE_OK;
}

vise_status_t VISE_CALL ms_list_shop_items(void* ctx, uint32_t shop_hash,
                                           vise_modshop_part_status_v1* out, uint32_t cap,
                                           uint32_t* out_count)
{
    if (!ctx || !out_count)
        return VISE_ERR_INVALID_ARG;
    if (cap == 0u) {
        *out_count = 0u;
        return VISE_OK;
    }
    if (!out)
        return VISE_ERR_INVALID_ARG;
    for (uint32_t i = 0u; i < cap; ++i) {
        if (out[i].size < sizeof(vise_modshop_part_status_v1))
            return VISE_ERR_INVALID_ARG;
    }
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    uint32_t written = 0u;
    for (const auto& p : st->parts) {
        if (written >= cap)
            break;
        if (shop_hash != 0u && p.shop_hash != shop_hash)
            continue;
        fill_part_status(p, st->modshop_available, out[written++]);
    }
    *out_count = written;
    return VISE_OK;
}

vise_status_t VISE_CALL ms_list_registered(void* ctx, vise_modshop_part_status_v1* out,
                                           uint32_t cap, uint32_t* out_count)
{
    return ms_list_shop_items(ctx, 0u, out, cap, out_count);
}

vise_status_t VISE_CALL ms_get_part_status(void* ctx, const char* id,
                                           vise_modshop_part_status_v1* out)
{
    if (!ctx || !id || !out || out->size < sizeof(vise_modshop_part_status_v1))
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    const std::string_view key(id);
    for (const auto& p : st->parts) {
        if (p.id == key) {
            fill_part_status(p, st->modshop_available, *out);
            return VISE_OK;
        }
    }
    std::memset(out, 0, sizeof(*out));
    out->size = static_cast<uint32_t>(sizeof(*out));
    out->available = st->modshop_available ? 1 : 0;
    copy_cstr(out->id, sizeof(out->id), key);
    copy_cstr(out->reason, sizeof(out->reason), "missing");
    return VISE_ERR_NOT_FOUND;
}

vise_status_t VISE_CALL ms_apply_declarative(void*, const char*, uint32_t, char* out_error,
                                             uint32_t error_cap)
{
    copy_cstr(out_error, error_cap, "startup PSO hooks already installed");
    return VISE_ERR_UNAVAILABLE;
}

vise_status_t VISE_CALL ms_register_part(void* ctx, uint64_t owner_tag,
                                         const vise_modshop_part_register_v1* part)
{
    if (!ctx || owner_tag == 0u || !part || part->size < sizeof(vise_modshop_part_register_v1) ||
        !part->id || part->id[0] == '\0') {
        return VISE_ERR_INVALID_ARG;
    }
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    const std::string_view key(part->id);
    for (auto& p : st->parts) {
        if (p.id == key) {
            if (p.owner_tag != owner_tag)
                return VISE_ERR_ALREADY_REGISTERED;
            p.item_hash = part->item_hash;
            p.part_hash = part->part_hash;
            p.slot_hash = part->slot_hash;
            p.shop_hash = part->shop_hash != 0u ? part->shop_hash : vise::core::kModShopCarShop;
            p.list_hash = part->list_hash;
            p.price = part->price;
            p.has_price = part->has_price != 0;
            p.strength = part->strength;
            p.has_strength = part->has_strength != 0;
            p.coverage = part->coverage;
            p.dent_scale = part->dent_scale;
            return VISE_OK;
        }
    }
    MockPart mp{};
    mp.id = std::string(key);
    mp.mod_id = part->mod_id ? std::string(part->mod_id) : "runtime";
    mp.owner_tag = owner_tag;
    mp.item_hash = part->item_hash;
    mp.part_hash = part->part_hash;
    mp.slot_hash = part->slot_hash;
    mp.shop_hash = part->shop_hash != 0u ? part->shop_hash : vise::core::kModShopCarShop;
    mp.list_hash = part->list_hash;
    mp.price = part->price;
    mp.has_price = part->has_price != 0;
    mp.strength = part->strength;
    mp.has_strength = part->has_strength != 0;
    mp.coverage = part->coverage;
    mp.dent_scale = part->dent_scale;
    mp.installed = false;
    mp.reason = "runtime_only";
    st->parts.push_back(std::move(mp));
    return VISE_OK;
}

vise_status_t VISE_CALL ms_remove_part(void* ctx, uint64_t owner_tag, const char* id)
{
    if (!ctx || owner_tag == 0u || !id || id[0] == '\0')
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    const std::string_view key(id);
    for (auto it = st->parts.begin(); it != st->parts.end(); ++it) {
        if (it->owner_tag == owner_tag && it->id == key) {
            st->parts.erase(it);
            return VISE_OK;
        }
    }
    return VISE_ERR_NOT_FOUND;
}

uint32_t VISE_CALL ms_clear_owner(void* ctx, uint64_t owner_tag)
{
    if (!ctx || owner_tag == 0u)
        return 0u;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    ++st->modshop_clear_owner_calls;
    const std::size_t before = st->parts.size();
    st->parts.erase(std::remove_if(st->parts.begin(), st->parts.end(),
                                   [owner_tag](const MockPart& p) {
                                       return p.owner_tag == owner_tag;
                                   }),
                    st->parts.end());
    return static_cast<uint32_t>(before - st->parts.size());
}

vise_status_t VISE_CALL ms_stats(void* ctx, vise_modshop_stats_v1* out)
{
    if (!ctx || !out || out->size < sizeof(vise_modshop_stats_v1))
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    std::memset(out, 0, sizeof(*out));
    out->size = static_cast<uint32_t>(sizeof(*out));
    out->mods_queued = 1u;
    out->parts_registered = static_cast<uint32_t>(st->parts.size());
    out->files_edited = 2u;
    out->live_price_sites = static_cast<uint32_t>(st->live_prices.size());
    out->edited_mask = VISE_MODSHOP_EDIT_BIT_PRICES | VISE_MODSHOP_EDIT_BIT_PARTS;
    return VISE_OK;
}

int32_t VISE_CALL ms_set_price(void* ctx, uint32_t item_hash, uint32_t price)
{
    if (!ctx || item_hash == 0u)
        return 0;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    for (auto& kv : st->live_prices) {
        if (kv.first == item_hash) {
            kv.second = price;
            return 1;
        }
    }
    return 0;
}

int32_t VISE_CALL ms_get_price(void* ctx, uint32_t item_hash, uint32_t* out_price)
{
    if (!ctx || !out_price || item_hash == 0u)
        return 0;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    for (const auto& kv : st->live_prices) {
        if (kv.first == item_hash) {
            *out_price = kv.second;
            return 1;
        }
    }
    return 0;
}

int32_t VISE_CALL ms_has_part(void* ctx, uint32_t part_hash)
{
    if (!ctx || part_hash == 0u)
        return 0;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    for (const auto& p : st->parts) {
        if (p.part_hash == part_hash)
            return 1;
    }
    return 0;
}

int32_t VISE_CALL dur_is_available(void* ctx)
{
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    return st->durability_available ? 1 : 0;
}

vise_status_t VISE_CALL dur_add_crumple_rule(void* ctx, uint64_t owner_tag,
                                             const vise_crumple_rule_v1* rule)
{
    if (!ctx || !rule || rule->size < sizeof(vise_crumple_rule_v1) || rule->id[0] == '\0')
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    const std::string_view key(rule->id);
    for (auto& existing : st->rules) {
        if (existing.id == key) {
            if (existing.owner_tag != owner_tag)
                return VISE_ERR_ALREADY_REGISTERED;
            existing.min_strength = rule->min_strength;
            existing.max_strength = rule->max_strength;
            existing.dent_scale = rule->dent_scale;
            return VISE_OK;
        }
    }
    st->rules.push_back(
        MockRule{owner_tag, std::string(key), rule->min_strength, rule->max_strength, rule->dent_scale});
    return VISE_OK;
}

vise_status_t VISE_CALL dur_remove_crumple_rule(void* ctx, uint64_t owner_tag, const char* rule_id)
{
    if (!ctx || !rule_id || rule_id[0] == '\0')
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    const std::string_view key(rule_id);
    for (auto it = st->rules.begin(); it != st->rules.end(); ++it) {
        if (it->owner_tag == owner_tag && it->id == key) {
            st->rules.erase(it);
            return VISE_OK;
        }
    }
    return VISE_ERR_NOT_FOUND;
}

uint32_t VISE_CALL dur_clear_owner_rules(void* ctx, uint64_t owner_tag)
{
    if (!ctx || owner_tag == 0u)
        return 0u;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    ++st->durability_clear_owner_calls;
    const std::size_t before = st->rules.size();
    st->rules.erase(std::remove_if(st->rules.begin(), st->rules.end(),
                                   [owner_tag](const MockRule& r) {
                                       return r.owner_tag == owner_tag;
                                   }),
                    st->rules.end());
    return static_cast<uint32_t>(before - st->rules.size());
}

vise_status_t VISE_CALL dur_set_vehicle_dent_scale(void* ctx, uint64_t owner_tag, uint64_t guid_lo,
                                                   uint64_t guid_hi, float scale)
{
    if (!ctx || (guid_lo == 0u && guid_hi == 0u))
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    if (st->vehicle_dent_mode == 1)
        return VISE_ERR_NOT_SUPPORTED;
    if (st->vehicle_dent_mode == 2)
        return VISE_ERR_NOT_FOUND;

    auto it = std::find_if(st->vehicle_overrides.begin(), st->vehicle_overrides.end(),
                           [&](const MockVehicleOverride& o) {
                               return o.owner_tag == owner_tag && o.guid_lo == guid_lo &&
                                      o.guid_hi == guid_hi;
                           });
    if (scale <= 0.0f) {
        if (it != st->vehicle_overrides.end())
            st->vehicle_overrides.erase(it);
        return VISE_OK;
    }
    if (it != st->vehicle_overrides.end()) {
        it->scale = scale;
    } else {
        st->vehicle_overrides.push_back(MockVehicleOverride{owner_tag, guid_lo, guid_hi, scale});
    }
    return VISE_OK;
}

vise_status_t VISE_CALL dur_set_glass_crash_safe(void* ctx, uint64_t owner_tag, int32_t enabled)
{
    if (!ctx)
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    if (enabled != 0)
        st->glass_owners.insert(owner_tag);
    else
        st->glass_owners.erase(owner_tag);
    return VISE_OK;
}

vise_status_t VISE_CALL dur_set_windscreen_eject_safe(void* ctx, uint64_t owner_tag,
                                                      int32_t enabled)
{
    if (!ctx)
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    if (enabled != 0)
        st->windscreen_owners.insert(owner_tag);
    else
        st->windscreen_owners.erase(owner_tag);
    return VISE_OK;
}

vise_status_t VISE_CALL dur_stats(void* ctx, vise_durability_stats_v1* out)
{
    if (!ctx || !out || out->size < sizeof(vise_durability_stats_v1))
        return VISE_ERR_INVALID_ARG;
    auto* st = static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st->mutex);
    const uint32_t caller_size = out->size;
    std::memset(out, 0, sizeof(*out));
    out->size = caller_size;
    out->rules = static_cast<uint32_t>(st->rules.size());
    out->glass_safe_owners = static_cast<uint32_t>(st->glass_owners.size());
    out->windscreen_safe_owners = static_cast<uint32_t>(st->windscreen_owners.size());
    out->hooks_mask = st->durability_available
                          ? (VISE_DURABILITY_HOOK_CRUMPLE | VISE_DURABILITY_HOOK_MAY_BE_HIT |
                             VISE_DURABILITY_HOOK_TAKE_HIT | VISE_DURABILITY_HOOK_GLASS_HIT |
                             VISE_DURABILITY_HOOK_THROWN)
                          : 0u;
    out->crashes = st->crashes;
    out->dents_applied = st->dents_applied;
    out->dents_suppressed = st->dents_suppressed;
    out->glass_hits = st->glass_hits;
    out->glass_kept = st->glass_kept;
    out->ejections = st->ejections;
    out->ejections_blocked = st->ejections_blocked;
    return VISE_OK;
}

FakeCoreState::StoryProgram* find_program(FakeCoreState& st, uint32_t script) noexcept
{
    for (auto& entry : st.programs) {
        if (entry.first == script)
            return &entry.second;
    }
    return nullptr;
}

int VISE_CALL story_inspect(void* ctx, uint32_t script, vise_story_entry_v1* out, uint32_t capacity,
                            uint32_t* count)
{
    if (!ctx || !count || (capacity && !out))
        return 0;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const auto* program = find_program(st, script);
    if (!program) {
        *count = 0u;
        return 0;
    }
    *count = static_cast<uint32_t>(program->entries.size());
    const uint32_t n = std::min<uint32_t>(capacity, *count);
    for (uint32_t i = 0; i < n; ++i)
        out[i] = program->entries[i];
    return 1;
}

int VISE_CALL story_inspect_type(void* ctx, uint32_t script, uint64_t hash, uint32_t index,
                                 vise_story_type_v1* out)
{
    if (!ctx || !out)
        return 0;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const auto* program = find_program(st, script);
    if (!program)
        return 0;
    if (hash == 0u) {
        if (index >= program->types.size())
            return 0;
        *out = program->types[index];
        return 1;
    }
    for (const auto& type : program->types) {
        if (type.type_hash == hash) {
            *out = type;
            return 1;
        }
    }
    return 0;
}

uint32_t VISE_CALL story_list_types(void* ctx, uint32_t script, vise_story_type_v1* out,
                                    uint32_t capacity)
{
    if (!ctx || !out || !capacity)
        return 0;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const auto* program = find_program(st, script);
    if (!program)
        return 0;
    const uint32_t n = std::min<uint32_t>(capacity, static_cast<uint32_t>(program->types.size()));
    for (uint32_t i = 0; i < n; ++i)
        out[i] = program->types[i];
    return n;
}

vise_story_result VISE_CALL story_launch(void* ctx, const vise_story_launch_v1* options,
                                         const void* bytes, uint32_t length, uint32_t* request_id)
{
    if (!ctx || !options || !request_id)
        return VISE_STORY_UNAVAILABLE;
    *request_id = 0u;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (length > UINT16_MAX || (length && !bytes))
        return VISE_STORY_SIZE_MISMATCH;
    if (!find_program(st, options->script_hash))
        return VISE_STORY_NOT_LOADED;
    if (!++st.next_request)
        ++st.next_request;
    st.last_request = st.next_request;
    st.last_script = options->script_hash;
    st.last_payload = length;
    st.last_stage = options->stage_hash;
    *request_id = st.last_request;
    return st.launch_result;
}

vise_story_result VISE_CALL story_status(void* ctx, uint32_t request_id, uint32_t* thread_id)
{
    if (!ctx || !thread_id)
        return VISE_STORY_UNAVAILABLE;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (request_id == 0u || request_id != st.last_request) {
        *thread_id = 0u;
        return VISE_STORY_IDLE;
    }
    *thread_id = st.status_result == VISE_STORY_STARTED || st.status_result == VISE_STORY_GC_CHANGED ||
                         st.status_result == VISE_STORY_SETUP_FAILED
                     ? st.status_thread
                     : 0u;
    return st.status_result;
}

std::size_t bounded_id_len(const char* id) noexcept;

const vise_weapon_tuning_field_desc_v1* tuning_fields(uint32_t& count) noexcept
{
    static const vise_weapon_tuning_field_desc_v1 kFields[] = {
        {static_cast<uint32_t>(sizeof(vise_weapon_tuning_field_desc_v1)),
         VISE_WEAPON_FIELD_DAMAGE, VISE_WEAPON_TUNING_SCALAR_F32,
         VISE_WEAPON_TUNING_TARGET_AMMO_SPEC, vise::core::kWeaponTuningAmmoSpecDamageOffset,
         VISE_WEAPON_TUNING_DESC_FLAG_OPTIONAL_SUBSTRUCT, 0.0, 100000.0,
         "damage"},
        {static_cast<uint32_t>(sizeof(vise_weapon_tuning_field_desc_v1)),
         VISE_WEAPON_FIELD_CLIP_SIZE, VISE_WEAPON_TUNING_SCALAR_I32,
         VISE_WEAPON_TUNING_TARGET_CLIP_ENTRY, vise::core::kWeaponTuningClipEntrySizeOffset,
         VISE_WEAPON_TUNING_DESC_FLAG_OPTIONAL_SUBSTRUCT, 0.0, 10000.0,
         "clip_size"},
        {static_cast<uint32_t>(sizeof(vise_weapon_tuning_field_desc_v1)),
         VISE_WEAPON_FIELD_FIRE_TYPE, VISE_WEAPON_TUNING_SCALAR_U32,
         VISE_WEAPON_TUNING_TARGET_AMMO_SPEC, vise::core::kWeaponTuningAmmoSpecFireTypeOffset,
         VISE_WEAPON_TUNING_DESC_FLAG_OPTIONAL_SUBSTRUCT, 0.0, 4.0,
         "fire_type"},
    };
    count = 3u;
    return kFields;
}

bool weapon_known(const FakeCoreState& st, uint32_t weapon)
{
    return std::find(st.weapon_hashes.begin(), st.weapon_hashes.end(), weapon) !=
           st.weapon_hashes.end();
}

double weapon_original(uint32_t field)
{
    if (field == VISE_WEAPON_FIELD_CLIP_SIZE)
        return 12.0;
    if (field == VISE_WEAPON_FIELD_FIRE_TYPE)
        return 1.0;
    return 12.5;
}

int32_t VISE_CALL tc_is_available(void* ctx)
{
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.timecycle_available ? 1 : 0;
}

vise_status_t VISE_CALL tc_status(void* ctx, char* out_buf, uint32_t buf_cap)
{
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    copy_cstr(out_buf, buf_cap, st.timecycle_status);
    return VISE_OK;
}

vise_status_t VISE_CALL tc_get_script_state(void* ctx, vise_timecycle_script_state_v1* out)
{
    if (!out || out->size < sizeof(vise_timecycle_script_state_v1))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const uint32_t size = out->size;
    *out = st.tc_script;
    out->size = size;
    return VISE_OK;
}

vise_status_t VISE_CALL tc_find_modifier(void* ctx, uint32_t name_hash, const char* name_or_null,
                                         vise_timecycle_modifier_info_v1* out)
{
    if (!out || out->size < sizeof(vise_timecycle_modifier_info_v1))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const std::string name = name_or_null ? name_or_null : "";
    for (const auto& mod : st.tc_modifiers) {
        if ((!name.empty() && mod.name == name) || (name.empty() && mod.hash == name_hash)) {
            const uint32_t size = out->size;
            *out = {};
            out->size = size;
            out->name_hash = mod.hash;
            out->index = mod.index;
            out->strength_scale = mod.strength_scale;
            out->var_count = 2u;
            return VISE_OK;
        }
    }
    return VISE_ERR_NOT_FOUND;
}

vise_status_t VISE_CALL tc_list_modifiers(void* ctx, vise_timecycle_modifier_info_v1* out,
                                          uint32_t cap, uint32_t* out_count)
{
    if (!out_count)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    *out_count = static_cast<uint32_t>(st.tc_modifiers.size());
    if (cap == 0u)
        return VISE_OK;
    if (!out)
        return VISE_ERR_INVALID_ARG;
    const uint32_t n = std::min(cap, *out_count);
    for (uint32_t i = 0u; i < n; ++i) {
        if (out[i].size < sizeof(vise_timecycle_modifier_info_v1))
            return VISE_ERR_INVALID_ARG;
        const uint32_t size = out[i].size;
        out[i] = {};
        out[i].size = size;
        out[i].name_hash = st.tc_modifiers[i].hash;
        out[i].index = st.tc_modifiers[i].index;
        out[i].strength_scale = st.tc_modifiers[i].strength_scale;
    }
    *out_count = n;
    return VISE_OK;
}

vise_status_t VISE_CALL tc_list_active(void* ctx, vise_timecycle_active_entry_v1* out, uint32_t cap,
                                       uint32_t* out_count)
{
    if (!out_count)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    *out_count = static_cast<uint32_t>(st.tc_layers.size());
    if (cap == 0u)
        return VISE_OK;
    if (!out)
        return VISE_ERR_INVALID_ARG;
    const uint32_t n = std::min(cap, *out_count);
    for (uint32_t i = 0u; i < n; ++i) {
        if (out[i].size < sizeof(vise_timecycle_active_entry_v1))
            return VISE_ERR_INVALID_ARG;
        const uint32_t size = out[i].size;
        out[i] = {};
        out[i].size = size;
        out[i].name_hash = st.tc_layers[i].hash;
        out[i].strength = st.tc_layers[i].strength;
        out[i].is_vise_layer = 1u;
        out[i].pass = 1u;
    }
    *out_count = n;
    return VISE_OK;
}

vise_status_t VISE_CALL tc_get_var(void* ctx, uint32_t var_hash, const char* name_or_null,
                                   vise_timecycle_var_info_v1* out)
{
    if (!out || out->size < sizeof(vise_timecycle_var_info_v1))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const std::string name = name_or_null ? name_or_null : "";
    const FakeCoreState::TcVar* found = nullptr;
    for (const auto& var : st.tc_vars) {
        if ((!name.empty() && var.name == name) || (name.empty() && var.hash == var_hash))
            found = &var;
    }
    if (!found)
        return VISE_ERR_NOT_FOUND;
    float effective = found->game_value;
    uint8_t overridden = 0u;
    for (const auto& ov : st.tc_overrides) {
        if (ov.hash != found->hash)
            continue;
        float target = ov.value;
        switch (ov.blend) {
        case VISE_TC_BLEND_ADD: target = effective + ov.value; break;
        case VISE_TC_BLEND_MULTIPLY: target = effective * ov.value; break;
        case VISE_TC_BLEND_MIN: target = std::min(effective, ov.value); break;
        case VISE_TC_BLEND_MAX: target = std::max(effective, ov.value); break;
        }
        effective += (target - effective) * ov.alpha;
        overridden = 1u;
    }
    const uint32_t size = out->size;
    *out = {};
    out->size = size;
    out->name_hash = found->hash;
    out->index = found->index;
    out->default_value = found->game_value;
    out->game_value = found->game_value;
    out->effective_value = effective;
    out->overridden = overridden;
    return VISE_OK;
}

vise_status_t VISE_CALL tc_push_modifier(void* ctx, uint64_t owner_tag,
                                         const vise_timecycle_modifier_push_v1* req)
{
    if (!req || req->size < sizeof(vise_timecycle_modifier_push_v1) || owner_tag == 0u)
        return VISE_ERR_INVALID_ARG;
    const std::size_t id_len = bounded_id_len(req->id);
    if (id_len == 0u)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const std::string modifier = req->modifier_name ? req->modifier_name : "";
    uint32_t hash = req->modifier_hash;
    bool known = false;
    for (const auto& mod : st.tc_modifiers) {
        if ((!modifier.empty() && mod.name == modifier) ||
            (modifier.empty() && mod.hash == req->modifier_hash)) {
            known = true;
            hash = mod.hash;
        }
    }
    if (!known)
        return VISE_ERR_NOT_FOUND;
    const std::string id(req->id, id_len);
    for (auto& layer : st.tc_layers) {
        if (layer.owner == owner_tag && layer.id == id) {
            layer.modifier = modifier;
            layer.hash = hash;
            layer.strength = req->strength;
            return VISE_OK;
        }
    }
    st.tc_layers.push_back(FakeCoreState::TcLayer{owner_tag, id, modifier, hash, req->strength});
    return VISE_OK;
}

vise_status_t VISE_CALL tc_remove_modifier(void* ctx, uint64_t owner_tag, const char* id,
                                           float)
{
    if (!id || id[0] == '\0' || owner_tag == 0u)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const auto before = st.tc_layers.size();
    st.tc_layers.erase(std::remove_if(st.tc_layers.begin(), st.tc_layers.end(),
                                      [&](const FakeCoreState::TcLayer& layer) {
                                          return layer.owner == owner_tag && layer.id == id;
                                      }),
                       st.tc_layers.end());
    return st.tc_layers.size() == before ? VISE_ERR_NOT_FOUND : VISE_OK;
}

vise_status_t VISE_CALL tc_set_var(void* ctx, uint64_t owner_tag,
                                   const vise_timecycle_var_override_v1* req)
{
    if (!req || req->size < sizeof(vise_timecycle_var_override_v1) || owner_tag == 0u)
        return VISE_ERR_INVALID_ARG;
    const std::size_t id_len = bounded_id_len(req->id);
    if (id_len == 0u)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const std::string var = req->var_name ? req->var_name : "";
    uint32_t hash = req->var_hash;
    bool known = false;
    for (const auto& row : st.tc_vars) {
        if ((!var.empty() && row.name == var) || (var.empty() && row.hash == req->var_hash)) {
            known = true;
            hash = row.hash;
        }
    }
    if (!known)
        return VISE_ERR_NOT_FOUND;
    const std::string id(req->id, id_len);
    for (auto& ov : st.tc_overrides) {
        if (ov.owner == owner_tag && ov.id == id && ov.hash == hash) {
            ov.value = req->value;
            ov.alpha = req->alpha;
            ov.blend = req->blend_mode;
            return VISE_OK;
        }
    }
    st.tc_overrides.push_back(
        {owner_tag, id, hash, req->value, req->alpha, req->blend_mode});
    return VISE_OK;
}

vise_status_t VISE_CALL tc_remove_var(void* ctx, uint64_t owner_tag, const char* id,
                                      uint32_t var_hash, const char* var_name_or_null, float)
{
    if (!id || id[0] == '\0' || owner_tag == 0u)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (var_name_or_null) {
        const auto row = std::find_if(st.tc_vars.begin(), st.tc_vars.end(),
                                      [&](const auto& v) { return v.name == var_name_or_null; });
        if (row == st.tc_vars.end())
            return VISE_ERR_NOT_FOUND;
        var_hash = row->hash;
    }
    const auto before = st.tc_overrides.size();
    std::erase_if(st.tc_overrides, [&](const auto& ov) {
        return ov.owner == owner_tag && ov.id == id && (var_hash == 0u || ov.hash == var_hash);
    });
    return st.tc_overrides.size() == before ? VISE_ERR_NOT_FOUND : VISE_OK;
}

vise_status_t VISE_CALL tc_apply_preset(void* ctx, uint64_t owner_tag, const char* json_utf8,
                                        uint32_t json_len, float, char* out_error,
                                        uint32_t error_cap)
{
    if (!json_utf8 || json_len == 0u || owner_tag == 0u)
        return VISE_ERR_INVALID_ARG;
    if (json_utf8[0] != '{' || json_utf8[json_len - 1u] != '}') {
        copy_cstr(out_error, error_cap, "invalid_json");
        return VISE_ERR_INVALID_ARG;
    }
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    st.tc_presets.push_back(
        FakeCoreState::TcPreset{owner_tag, std::string(json_utf8, json_utf8 + json_len)});
    return VISE_OK;
}

uint32_t VISE_CALL tc_clear_owner(void* ctx, uint64_t owner_tag)
{
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    ++st.timecycle_clear_owner_calls;
    uint32_t removed = 0u;
    const auto drop = [&](auto& rows) {
        const auto before = rows.size();
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [&](const auto& row) { return row.owner == owner_tag; }),
                   rows.end());
        removed += static_cast<uint32_t>(before - rows.size());
    };
    drop(st.tc_layers);
    drop(st.tc_overrides);
    drop(st.tc_presets);
    return removed;
}

vise_status_t VISE_CALL tc_stats(void* ctx, vise_timecycle_stats_v1* out)
{
    if (!out || out->size < sizeof(vise_timecycle_stats_v1))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const uint32_t size = out->size;
    *out = {};
    out->size = size;
    out->loaded_modifiers = static_cast<uint32_t>(st.tc_modifiers.size());
    out->loaded_vars = static_cast<uint32_t>(st.tc_vars.size());
    out->active_vise_modifiers = static_cast<uint32_t>(st.tc_layers.size());
    out->active_var_overrides = static_cast<uint32_t>(st.tc_overrides.size());
    // Script presets do not count toward owner-zero declarative presets.
    out->hook_installed = 1u;
    return VISE_OK;
}

int32_t VISE_CALL wt_is_available(void* ctx)
{
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.weapon_tuning_available ? 1 : 0;
}

vise_status_t VISE_CALL wt_list_fields(void* ctx, vise_weapon_tuning_field_desc_v1* out,
                                       uint32_t cap, uint32_t* out_count)
{
    (void)ctx;
    if (!out_count)
        return VISE_ERR_INVALID_ARG;
    uint32_t total = 0u;
    const auto* fields = tuning_fields(total);
    *out_count = total;
    if (cap == 0u)
        return VISE_OK;
    if (!out)
        return VISE_ERR_INVALID_ARG;
    const uint32_t n = std::min(cap, total);
    for (uint32_t i = 0u; i < n; ++i) {
        if (out[i].size < sizeof(vise_weapon_tuning_field_desc_v1))
            return VISE_ERR_INVALID_ARG;
        const uint32_t size = out[i].size;
        out[i] = fields[i];
        out[i].size = size;
    }
    *out_count = n;
    return VISE_OK;
}

vise_status_t VISE_CALL wt_find_field(void* ctx, const char* name,
                                      vise_weapon_tuning_field_desc_v1* out)
{
    (void)ctx;
    if (!name || !out || out->size < sizeof(vise_weapon_tuning_field_desc_v1))
        return VISE_ERR_INVALID_ARG;
    uint32_t total = 0u;
    const auto* fields = tuning_fields(total);
    for (uint32_t i = 0u; i < total; ++i) {
        if (std::strcmp(fields[i].name, name) == 0) {
            const uint32_t size = out->size;
            *out = fields[i];
            out->size = size;
            return VISE_OK;
        }
    }
    return VISE_ERR_NOT_FOUND;
}

vise_status_t VISE_CALL wt_list_weapons(void* ctx, uint32_t* out_hashes, uint32_t cap,
                                        uint32_t* out_count)
{
    if (!out_count)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    *out_count = static_cast<uint32_t>(st.weapon_hashes.size());
    if (cap == 0u)
        return VISE_OK;
    if (!out_hashes)
        return VISE_ERR_INVALID_ARG;
    const uint32_t n = std::min(cap, *out_count);
    for (uint32_t i = 0u; i < n; ++i)
        out_hashes[i] = st.weapon_hashes[i];
    *out_count = n;
    return VISE_OK;
}

bool fill_tuning_out(uint32_t field, double number, vise_weapon_tuning_value_v1* out)
{
    uint32_t total = 0u;
    const auto* fields = tuning_fields(total);
    const vise_weapon_tuning_field_desc_v1* desc = nullptr;
    for (uint32_t i = 0u; i < total; ++i) {
        if (fields[i].field_id == field)
            desc = &fields[i];
    }
    if (!desc)
        return false;
    const uint32_t size = out->size;
    *out = {};
    out->size = size;
    out->scalar_type = desc->scalar_type;
    if (desc->scalar_type == VISE_WEAPON_TUNING_SCALAR_F32)
        out->f32_value = static_cast<float>(number);
    else if (desc->scalar_type == VISE_WEAPON_TUNING_SCALAR_I32)
        out->i32_value = static_cast<int32_t>(number);
    else
        out->u32_value = static_cast<uint32_t>(number);
    return true;
}

double effective_weapon_value(const FakeCoreState& st, uint32_t weapon, uint32_t field)
{
    double value = weapon_original(field);
    for (const auto& ov : st.weapon_overrides) {
        if (ov.weapon == weapon && ov.field == field)
            value = ov.value;
    }
    return value;
}

vise_status_t VISE_CALL wt_get_field(void* ctx, uint32_t weapon_hash, uint32_t field_id,
                                     vise_weapon_tuning_value_v1* out)
{
    if (!out || out->size < sizeof(vise_weapon_tuning_value_v1))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!weapon_known(st, weapon_hash))
        return VISE_ERR_NOT_FOUND;
    if (!fill_tuning_out(field_id, effective_weapon_value(st, weapon_hash, field_id), out))
        return VISE_ERR_NOT_FOUND;
    return VISE_OK;
}

vise_status_t VISE_CALL wt_get_original(void* ctx, uint32_t weapon_hash, uint32_t field_id,
                                        vise_weapon_tuning_value_v1* out)
{
    if (!out || out->size < sizeof(vise_weapon_tuning_value_v1))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!weapon_known(st, weapon_hash))
        return VISE_ERR_NOT_FOUND;
    if (!fill_tuning_out(field_id, weapon_original(field_id), out))
        return VISE_ERR_NOT_FOUND;
    return VISE_OK;
}

vise_status_t VISE_CALL wt_set_field(void* ctx, uint64_t owner_id, uint32_t weapon_hash,
                                     uint32_t field_id, const vise_weapon_tuning_value_v1* value,
                                     uint32_t flags)
{
    if (!value || value->size < sizeof(vise_weapon_tuning_value_v1) || owner_id == 0u)
        return VISE_ERR_INVALID_ARG;
    uint32_t total = 0u;
    const auto* fields = tuning_fields(total);
    const vise_weapon_tuning_field_desc_v1* desc = nullptr;
    for (uint32_t i = 0u; i < total; ++i) {
        if (fields[i].field_id == field_id)
            desc = &fields[i];
    }
    if (!desc)
        return VISE_ERR_NOT_FOUND;
    if (desc->scalar_type != value->scalar_type)
        return VISE_ERR_INVALID_ARG;
    double number = static_cast<double>(value->f32_value);
    if (desc->scalar_type == VISE_WEAPON_TUNING_SCALAR_I32)
        number = static_cast<double>(value->i32_value);
    else if (desc->scalar_type == VISE_WEAPON_TUNING_SCALAR_U32)
        number = static_cast<double>(value->u32_value);
    if (number < desc->min_value || number > desc->max_value) {
        if ((flags & VISE_WEAPON_TUNING_SET_CLAMP) == 0u)
            return VISE_ERR_INVALID_ARG;
        if (number < desc->min_value)
            number = desc->min_value;
        if (number > desc->max_value)
            number = desc->max_value;
    }
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!weapon_known(st, weapon_hash))
        return VISE_ERR_NOT_FOUND;
    // Core promotes a repeat writer to the top of the override stack.
    std::erase_if(st.weapon_overrides, [&](const auto& ov) {
        return ov.owner == owner_id && ov.weapon == weapon_hash && ov.field == field_id;
    });
    st.weapon_overrides.push_back(FakeCoreState::WtOverride{owner_id, weapon_hash, field_id, number});
    return VISE_OK;
}

vise_status_t VISE_CALL wt_reset_field(void* ctx, uint64_t owner_id, uint32_t weapon_hash,
                                       uint32_t field_id)
{
    if (owner_id == 0u)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const auto before = st.weapon_overrides.size();
    st.weapon_overrides.erase(
        std::remove_if(st.weapon_overrides.begin(), st.weapon_overrides.end(),
                       [&](const FakeCoreState::WtOverride& ov) {
                           return ov.owner == owner_id && ov.weapon == weapon_hash &&
                                  ov.field == field_id;
                       }),
        st.weapon_overrides.end());
    return st.weapon_overrides.size() == before ? VISE_ERR_NOT_FOUND : VISE_OK;
}

uint32_t VISE_CALL wt_clear_owner(void* ctx, uint64_t owner_id)
{
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    ++st.weapon_tuning_clear_owner_calls;
    const auto before = st.weapon_overrides.size();
    st.weapon_overrides.erase(
        std::remove_if(st.weapon_overrides.begin(), st.weapon_overrides.end(),
                       [&](const FakeCoreState::WtOverride& ov) { return ov.owner == owner_id; }),
        st.weapon_overrides.end());
    return static_cast<uint32_t>(before - st.weapon_overrides.size());
}

uint32_t VISE_CALL wt_reset_all(void* ctx)
{
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const auto n = static_cast<uint32_t>(st.weapon_overrides.size());
    st.weapon_overrides.clear();
    return n;
}

vise_status_t VISE_CALL wt_stats(void* ctx, vise_weapon_tuning_stats_v1* out)
{
    if (!out || out->size < sizeof(vise_weapon_tuning_stats_v1))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const uint32_t size = out->size;
    *out = {};
    out->size = size;
    out->available = st.weapon_tuning_available ? 1 : 0;
    out->weapons_discovered = static_cast<uint32_t>(st.weapon_hashes.size());
    out->active_overrides = static_cast<uint32_t>(st.weapon_overrides.size());
    std::set<std::pair<uint32_t, uint32_t>> slots;
    std::set<uint64_t> owners;
    for (const auto& ov : st.weapon_overrides) {
        slots.emplace(ov.weapon, ov.field);
        owners.insert(ov.owner);
    }
    out->tracked_slots = static_cast<uint32_t>(slots.size());
    out->active_owners = static_cast<uint32_t>(owners.size());
    return VISE_OK;
}

std::size_t bounded_id_len(const char* id) noexcept
{
    if (!id)
        return 0u;
    std::size_t len = 0u;
    while (len < VISE_TIMECYCLE_ID_MAX && id[len] != '\0')
        ++len;
    return len >= VISE_TIMECYCLE_ID_MAX ? 0u : len;
}

} // namespace

extern "C" {

FAKE_CORE_EXPORT int VISE_CALL vise_core_get_modshop_api_v1(void* out_api, uint32_t api_size)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.modshop_enabled || !out_api ||
        api_size < offsetof(vise_modshop_api_v1, ctx) + sizeof(void*)) {
        return 0;
    }
    vise_modshop_api_v1 live{};
    live.size = st.modshop_api_size;
    live.version = st.modshop_version;
    live.ctx = &st;
    live.is_available = &ms_is_available;
    live.status = &ms_status;
    live.list_registered = &ms_list_registered;
    live.list_shop_items = &ms_list_shop_items;
    live.get_part_status = &ms_get_part_status;
    live.apply_declarative = &ms_apply_declarative;
    live.register_part = &ms_register_part;
    live.remove_part = &ms_remove_part;
    live.clear_owner = &ms_clear_owner;
    live.stats = &ms_stats;
    live.set_price = &ms_set_price;
    live.get_price = &ms_get_price;
    live.has_part = &ms_has_part;

    const uint32_t max_copy = std::min<uint32_t>(api_size, static_cast<uint32_t>(sizeof(live)));
    const uint32_t copy_bytes = std::min<uint32_t>(max_copy, live.size);
    std::memcpy(out_api, &live, copy_bytes);
    std::memcpy(out_api, &copy_bytes, sizeof(copy_bytes));
    return 1;
}

FAKE_CORE_EXPORT int VISE_CALL vise_core_get_vehicle_durability_api_v1(void* out_api,
                                                                       uint32_t api_size)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.durability_enabled || !out_api ||
        api_size < offsetof(vise_vehicle_durability_api_v1, ctx) + sizeof(void*)) {
        return 0;
    }
    vise_vehicle_durability_api_v1 live{};
    live.size = st.durability_api_size;
    live.version = st.durability_version;
    live.ctx = &st;
    live.is_available = &dur_is_available;
    live.add_crumple_rule = &dur_add_crumple_rule;
    live.remove_crumple_rule = &dur_remove_crumple_rule;
    live.clear_owner_rules = &dur_clear_owner_rules;
    live.set_vehicle_dent_scale = &dur_set_vehicle_dent_scale;
    live.set_glass_crash_safe = &dur_set_glass_crash_safe;
    live.set_windscreen_eject_safe = &dur_set_windscreen_eject_safe;
    live.stats = &dur_stats;

    const uint32_t max_copy = std::min<uint32_t>(api_size, static_cast<uint32_t>(sizeof(live)));
    const uint32_t copy_bytes = std::min<uint32_t>(max_copy, live.size);
    std::memcpy(out_api, &live, copy_bytes);
    std::memcpy(out_api, &copy_bytes, sizeof(copy_bytes));
    return 1;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_reset(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.modshop_enabled = true;
    st.modshop_available = true;
    st.modshop_api_size = static_cast<uint32_t>(sizeof(vise_modshop_api_v1));
    st.modshop_version = VISE_MODSHOP_API_VERSION;
    st.modshop_status = "ready";
    st.parts.clear();
    st.live_prices.clear();
    st.modshop_clear_owner_calls = 0u;

    st.durability_enabled = true;
    st.durability_available = true;
    st.durability_api_size = static_cast<uint32_t>(sizeof(vise_vehicle_durability_api_v1));
    st.durability_version = VISE_VEHICLE_DURABILITY_API_VERSION;
    st.vehicle_dent_mode = 0;
    st.rules.clear();
    st.glass_owners.clear();
    st.windscreen_owners.clear();
    st.vehicle_overrides.clear();
    st.durability_clear_owner_calls = 0u;

    st.crashes = 0u;
    st.dents_applied = 0u;
    st.dents_suppressed = 0u;
    st.glass_hits = 0u;
    st.glass_kept = 0u;
    st.ejections = 0u;
    st.ejections_blocked = 0u;

    st.timecycle_enabled = true;
    st.timecycle_available = true;
    st.timecycle_api_size = static_cast<uint32_t>(sizeof(vise_timecycle_api_v1));
    st.timecycle_version = VISE_TIMECYCLE_API_VERSION;
    st.timecycle_status = "ready";
    st.tc_modifiers.clear();
    st.tc_vars.clear();
    st.tc_layers.clear();
    st.tc_overrides.clear();
    st.tc_presets.clear();
    st.tc_script = {};
    st.timecycle_clear_owner_calls = 0u;
    st.weapon_tuning_enabled = true;
    st.weapon_tuning_available = true;
    st.weapon_tuning_api_size = static_cast<uint32_t>(sizeof(vise_weapon_tuning_api_v1));
    st.weapon_tuning_version = VISE_WEAPON_TUNING_API_VERSION;
    st.weapon_hashes.clear();
    st.weapon_overrides.clear();
    st.weapon_tuning_clear_owner_calls = 0u;

    st.story_enabled = true;
    st.story_api_size = static_cast<uint32_t>(sizeof(vise_story_script_api_v1));
    st.story_version = VISE_STORY_SCRIPT_API_VERSION;
    st.programs.clear();
    st.launch_result = VISE_STORY_QUEUED;
    st.status_result = VISE_STORY_STARTED;
    st.status_thread = 77u;
    st.next_request = 0u;
    st.last_request = 0u;
    st.last_script = 0u;
    st.last_payload = 0u;
    st.last_stage = 0u;

    st.veh_audio_enabled = true;
    st.veh_audio_available = true;
    st.veh_audio_api_size = static_cast<uint32_t>(sizeof(vise_vehicle_audio_api_v1));
    st.veh_audio_version = VISE_VEHICLE_AUDIO_API_VERSION;
    st.veh_audio_caps = VISE_VEH_AUDIO_CAP_BOOT_STORAGE | VISE_VEH_AUDIO_CAP_ENGINE_ALIAS |
                        VISE_VEH_AUDIO_CAP_ENGINE_MUTE;
    st.veh_audio_hooks = 0u;
    st.va_boot_vehicles.clear();
    st.va_boot_rules.clear();
    st.va_aliases.clear();
    st.va_mutes.clear();
    st.veh_audio_clear_owner_calls = 0u;
    st.va_boot_applied = 0u;
}

FAKE_CORE_EXPORT int VISE_CALL vise_core_get_story_script_api_v1(void* out_api, uint32_t api_size)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.story_enabled || !out_api ||
        api_size < offsetof(vise_story_script_api_v1, ctx) + sizeof(void*)) {
        return 0;
    }
    vise_story_script_api_v1 live{};
    live.size = st.story_api_size;
    live.version = st.story_version;
    live.ctx = &st;
    live.inspect = &story_inspect;
    live.inspect_type = &story_inspect_type;
    live.list_types = &story_list_types;
    live.launch = &story_launch;
    live.status = &story_status;
    const uint32_t max_copy = std::min<uint32_t>(api_size, static_cast<uint32_t>(sizeof(live)));
    const uint32_t copy_bytes = std::min<uint32_t>(max_copy, live.size);
    std::memcpy(out_api, &live, copy_bytes);
    std::memcpy(out_api, &copy_bytes, sizeof(copy_bytes));
    return 1;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_story_config(int enabled, uint32_t api_size,
                                                           uint32_t version)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.story_enabled = enabled != 0;
    st.story_api_size = api_size;
    st.story_version = version;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_seed_story_program(uint32_t script, uint32_t entry_hash,
                                                             uint32_t pc, uint32_t argc,
                                                             uint64_t type_hash, uint32_t local_index,
                                                             uint32_t kind, uint32_t flags,
                                                             uint16_t payload_size, int has_ctor)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    FakeCoreState::StoryProgram* program = nullptr;
    for (auto& entry : st.programs) {
        if (entry.first == script)
            program = &entry.second;
    }
    if (!program) {
        st.programs.push_back({script, {}});
        program = &st.programs.back().second;
    }
    if (entry_hash != 0u)
        program->entries.push_back(vise_story_entry_v1{entry_hash, pc, argc});
    if (type_hash != 0u) {
        vise_story_type_v1 type{};
        type.type_hash = type_hash;
        type.program_hash = script;
        type.local_index = local_index;
        type.kind = kind;
        type.flags = flags;
        type.payload_size = payload_size;
        type.has_ctor = has_ctor ? 1 : 0;
        type.is_value = (flags & 0x1Cu) ? 1 : 0;
        program->types.push_back(type);
    }
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_story_outcome(int launch_result, int status_result,
                                                            uint32_t thread_id)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.launch_result = static_cast<vise_story_result>(launch_result);
    st.status_result = static_cast<vise_story_result>(status_result);
    st.status_thread = thread_id;
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_story_last_script(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.last_script;
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_story_last_payload(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.last_payload;
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_story_last_stage(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.last_stage;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_modshop_config(int enabled, int available,
                                                             uint32_t api_size, uint32_t version,
                                                             const char* status_text)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.modshop_enabled = enabled != 0;
    st.modshop_available = available != 0;
    st.modshop_api_size = api_size;
    st.modshop_version = version;
    st.modshop_status = status_text ? status_text : "ready";
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_durability_config(int enabled, int available,
                                                                uint32_t api_size, uint32_t version,
                                                                int vehicle_dent_mode)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.durability_enabled = enabled != 0;
    st.durability_available = available != 0;
    st.durability_api_size = api_size;
    st.durability_version = version;
    st.vehicle_dent_mode = vehicle_dent_mode;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_seed_declarative_part(
    const char* id, const char* mod_id, uint32_t item_hash, uint32_t part_hash, uint32_t shop_hash,
    uint32_t price, float strength, int installed)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    MockPart mp{};
    mp.id = id ? id : "";
    mp.mod_id = mod_id ? mod_id : "";
    mp.owner_tag = 0u;
    mp.item_hash = item_hash;
    mp.part_hash = part_hash;
    mp.shop_hash = shop_hash != 0u ? shop_hash : vise::core::kModShopCarShop;
    mp.price = price;
    mp.has_price = true;
    mp.strength = strength;
    mp.has_strength = strength > 0.0f;
    mp.dent_scale = 0.25f;
    mp.coverage = 0.6f;
    mp.installed = installed != 0;
    mp.reason = installed != 0 ? "" : "offline";
    st.parts.push_back(std::move(mp));
    if (item_hash != 0u)
        st.live_prices.emplace_back(item_hash, price);
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_seed_declarative_rule(const char* id, float min_s,
                                                                float max_s, float dent_scale)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.rules.push_back(MockRule{0u, id ? id : "", min_s, max_s, dent_scale});
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_durability_counters(
    uint64_t crashes, uint64_t dents_applied, uint64_t dents_suppressed, uint64_t glass_hits,
    uint64_t glass_kept, uint64_t ejections, uint64_t ejections_blocked)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.crashes = crashes;
    st.dents_applied = dents_applied;
    st.dents_suppressed = dents_suppressed;
    st.glass_hits = glass_hits;
    st.glass_kept = glass_kept;
    st.ejections = ejections;
    st.ejections_blocked = ejections_blocked;
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_modshop_part_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.parts.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_modshop_clear_owner_calls(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.modshop_clear_owner_calls;
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_durability_rule_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.rules.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_durability_glass_owners(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.glass_owners.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_durability_windscreen_owners(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.windscreen_owners.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_durability_vehicle_override_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.vehicle_overrides.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_durability_clear_owner_calls(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.durability_clear_owner_calls;
}

FAKE_CORE_EXPORT float VISE_CALL fake_core_durability_rule_dent_scale(const char* id)
{
    if (!id)
        return -1.0f;
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    const std::string_view key(id);
    for (const auto& r : st.rules) {
        if (r.id == key)
            return r.dent_scale;
    }
    return -1.0f;
}

FAKE_CORE_EXPORT int32_t VISE_CALL fake_core_modshop_part_price(const char* id)
{
    if (!id)
        return -1;
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    const std::string_view key(id);
    for (const auto& p : st.parts) {
        if (p.id == key && p.has_price)
            return static_cast<int32_t>(p.price);
    }
    return -1;
}

FAKE_CORE_EXPORT int VISE_CALL vise_core_get_timecycle_api_v1(void* out_api, uint32_t api_size)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.timecycle_enabled || !out_api ||
        api_size < offsetof(vise_timecycle_api_v1, ctx) + sizeof(void*)) {
        return 0;
    }
    vise_timecycle_api_v1 live{};
    live.size = st.timecycle_api_size;
    live.version = st.timecycle_version;
    live.ctx = &st;
    live.is_available = &tc_is_available;
    live.status = &tc_status;
    live.get_script_state = &tc_get_script_state;
    live.find_modifier = &tc_find_modifier;
    live.list_modifiers = &tc_list_modifiers;
    live.list_active_modifiers = &tc_list_active;
    live.get_var = &tc_get_var;
    live.push_modifier = &tc_push_modifier;
    live.remove_modifier = &tc_remove_modifier;
    live.set_var_override = &tc_set_var;
    live.remove_var_override = &tc_remove_var;
    live.apply_preset_json = &tc_apply_preset;
    live.clear_owner = &tc_clear_owner;
    live.stats = &tc_stats;
    const uint32_t max_copy = std::min<uint32_t>(api_size, static_cast<uint32_t>(sizeof(live)));
    const uint32_t copy_bytes = std::min<uint32_t>(max_copy, live.size);
    std::memcpy(out_api, &live, copy_bytes);
    std::memcpy(out_api, &copy_bytes, sizeof(copy_bytes));
    return 1;
}

FAKE_CORE_EXPORT int VISE_CALL vise_core_get_weapon_tuning_api_v1(void* out_api, uint32_t api_size)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.weapon_tuning_enabled || !out_api ||
        api_size < offsetof(vise_weapon_tuning_api_v1, ctx) + sizeof(void*)) {
        return 0;
    }
    vise_weapon_tuning_api_v1 live{};
    live.size = st.weapon_tuning_api_size;
    live.version = st.weapon_tuning_version;
    live.ctx = &st;
    live.is_available = &wt_is_available;
    live.list_fields = &wt_list_fields;
    live.find_field = &wt_find_field;
    live.list_weapons = &wt_list_weapons;
    live.get_field = &wt_get_field;
    live.get_original_field = &wt_get_original;
    live.set_field = &wt_set_field;
    live.reset_field = &wt_reset_field;
    live.clear_owner = &wt_clear_owner;
    live.reset_all = &wt_reset_all;
    live.stats = &wt_stats;
    const uint32_t max_copy = std::min<uint32_t>(api_size, static_cast<uint32_t>(sizeof(live)));
    const uint32_t copy_bytes = std::min<uint32_t>(max_copy, live.size);
    std::memcpy(out_api, &live, copy_bytes);
    std::memcpy(out_api, &copy_bytes, sizeof(copy_bytes));
    return 1;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_timecycle_config(int enabled, int available,
                                                               uint32_t api_size, uint32_t version,
                                                               const char* status_text)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.timecycle_enabled = enabled != 0;
    st.timecycle_available = available != 0;
    st.timecycle_api_size = api_size;
    st.timecycle_version = version;
    st.timecycle_status = status_text ? status_text : "ready";
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_seed_timecycle(const char* modifier, uint32_t mod_hash,
                                                         const char* var_name, uint32_t var_hash,
                                                         float game_value)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (modifier && modifier[0] != '\0') {
        FakeCoreState::TcModifier row{};
        row.name = modifier;
        row.hash = mod_hash;
        row.index = static_cast<int32_t>(st.tc_modifiers.size());
        st.tc_modifiers.push_back(std::move(row));
    }
    if (var_name && var_name[0] != '\0') {
        FakeCoreState::TcVar row{};
        row.name = var_name;
        row.hash = var_hash;
        row.index = static_cast<uint32_t>(st.tc_vars.size());
        row.game_value = game_value;
        st.tc_vars.push_back(std::move(row));
    }
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_timecycle_script(int32_t index, uint32_t hash,
                                                               float strength)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.tc_script.size = static_cast<uint32_t>(sizeof(st.tc_script));
    st.tc_script.script_modifier_index = index;
    st.tc_script.script_modifier_hash = hash;
    st.tc_script.script_modifier_strength = strength;
    st.tc_script.transition_modifier_index = -1;
    st.tc_script.global_modifier_scale = 1.0f;
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_timecycle_layer_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.tc_layers.size());
}

FAKE_CORE_EXPORT float VISE_CALL fake_core_timecycle_layer_strength(const char* id)
{
    if (!id)
        return -1.0f;
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    float strength = -1.0f;
    for (const auto& layer : st.tc_layers) {
        if (layer.id == id)
            strength = layer.strength;
    }
    return strength;
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_timecycle_override_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.tc_overrides.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_timecycle_preset_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.tc_presets.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_timecycle_clear_owner_calls(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.timecycle_clear_owner_calls;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_weapon_tuning_config(int enabled, int available,
                                                                    uint32_t api_size,
                                                                    uint32_t version)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.weapon_tuning_enabled = enabled != 0;
    st.weapon_tuning_available = available != 0;
    st.weapon_tuning_api_size = api_size;
    st.weapon_tuning_version = version;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_seed_weapon(uint32_t hash)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.weapon_hashes.push_back(hash);
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_weapon_override_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.weapon_overrides.size());
}

FAKE_CORE_EXPORT double VISE_CALL fake_core_weapon_field_value(uint32_t weapon, uint32_t field)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!weapon_known(st, weapon))
        return -1.0;
    return effective_weapon_value(st, weapon, field);
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_weapon_tuning_clear_owner_calls(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.weapon_tuning_clear_owner_calls;
}

} // extern "C"

namespace {

int32_t VISE_CALL va_is_available(void* ctx)
{
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.veh_audio_available ? 1 : 0;
}

uint32_t VISE_CALL va_capabilities(void* ctx)
{
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.veh_audio_available ? st.veh_audio_caps : static_cast<uint32_t>(VISE_VEH_AUDIO_CAP_NONE);
}

vise_status_t VISE_CALL va_set_boot_storage(void* ctx, uint64_t guid_lo, uint64_t guid_hi,
                                            int32_t enabled, uint32_t layout_hash)
{
    if (!ctx || (guid_lo == 0u && guid_hi == 0u))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.veh_audio_available || (st.veh_audio_caps & VISE_VEH_AUDIO_CAP_BOOT_STORAGE) == 0u)
        return VISE_ERR_UNAVAILABLE;
    for (auto& v : st.va_boot_vehicles) {
        if (v.guid_lo == guid_lo && v.guid_hi == guid_hi) {
            v.enabled = enabled != 0;
            if (enabled != 0 && v.layout == 0u)
                v.layout = layout_hash != 0u ? layout_hash : VISE_BOOT_STORAGE_DEFAULT_LAYOUT;
            ++st.va_boot_applied;
            return VISE_OK;
        }
    }
    FakeCoreState::VaBootVehicle row{};
    row.guid_lo = guid_lo;
    row.guid_hi = guid_hi;
    row.enabled = enabled != 0;
    row.layout = enabled != 0 ? (layout_hash != 0u ? layout_hash : VISE_BOOT_STORAGE_DEFAULT_LAYOUT) : 0u;
    st.va_boot_vehicles.push_back(row);
    ++st.va_boot_applied;
    return VISE_OK;
}

vise_status_t VISE_CALL va_get_boot_storage(void* ctx, uint64_t guid_lo, uint64_t guid_hi,
                                            int32_t* out_enabled, uint32_t* out_layout)
{
    if (!ctx || (guid_lo == 0u && guid_hi == 0u))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.veh_audio_available || (st.veh_audio_caps & VISE_VEH_AUDIO_CAP_BOOT_STORAGE) == 0u)
        return VISE_ERR_UNAVAILABLE;
    for (const auto& v : st.va_boot_vehicles) {
        if (v.guid_lo == guid_lo && v.guid_hi == guid_hi) {
            if (out_enabled)
                *out_enabled = v.enabled ? 1 : 0;
            if (out_layout)
                *out_layout = v.layout;
            return VISE_OK;
        }
    }
    if (out_enabled)
        *out_enabled = 0;
    if (out_layout)
        *out_layout = 0u;
    return VISE_OK;
}

vise_status_t VISE_CALL va_set_model_boot_storage(void* ctx, uint64_t owner, uint64_t model,
                                                  int32_t enabled, uint32_t layout_hash)
{
    if (!ctx || owner == 0u || model == 0u)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    for (auto& r : st.va_boot_rules) {
        if (r.owner == owner && r.model == model) {
            r.enabled = enabled != 0;
            r.layout = layout_hash;
            return VISE_OK;
        }
    }
    st.va_boot_rules.push_back(FakeCoreState::VaBootRule{owner, model, enabled != 0, layout_hash});
    return VISE_OK;
}

vise_status_t VISE_CALL va_clear_model_boot_storage(void* ctx, uint64_t owner, uint64_t model)
{
    if (!ctx || owner == 0u || model == 0u)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    for (auto it = st.va_boot_rules.begin(); it != st.va_boot_rules.end(); ++it) {
        if (it->owner == owner && it->model == model) {
            st.va_boot_rules.erase(it);
            return VISE_OK;
        }
    }
    return VISE_ERR_NOT_FOUND;
}

vise_status_t VISE_CALL va_set_engine_sound_alias(void* ctx, uint64_t owner, uint64_t model,
                                                  uint32_t sound_joaat32)
{
    if (!ctx || owner == 0u || model == 0u)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (sound_joaat32 == 0u) {
        for (auto it = st.va_aliases.begin(); it != st.va_aliases.end(); ++it) {
            if (it->owner == owner && it->model == model) {
                st.va_aliases.erase(it);
                return VISE_OK;
            }
        }
        return VISE_ERR_NOT_FOUND;
    }
    st.veh_audio_hooks |= VISE_VEH_AUDIO_HOOK_ENGINE_ALIAS;
    for (auto& a : st.va_aliases) {
        if (a.owner == owner && a.model == model) {
            a.sound = sound_joaat32;
            return VISE_OK;
        }
    }
    st.va_aliases.push_back(FakeCoreState::VaAlias{owner, model, sound_joaat32});
    return VISE_OK;
}

vise_status_t VISE_CALL va_clear_engine_sound_alias(void* ctx, uint64_t owner, uint64_t model)
{
    return va_set_engine_sound_alias(ctx, owner, model, 0u);
}

vise_status_t VISE_CALL va_get_engine_sound_alias(void* ctx, uint64_t model, uint32_t* out_sound)
{
    if (!ctx || model == 0u || !out_sound)
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    for (auto it = st.va_aliases.rbegin(); it != st.va_aliases.rend(); ++it) {
        if (it->model == model) {
            *out_sound = it->sound;
            return VISE_OK;
        }
    }
    *out_sound = 0u;
    return VISE_ERR_NOT_FOUND;
}

vise_status_t VISE_CALL va_set_stock_engine_muted(void* ctx, uint64_t owner, uint64_t guid_lo,
                                                  uint64_t guid_hi, int32_t muted)
{
    if (!ctx || owner == 0u || (guid_lo == 0u && guid_hi == 0u))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.veh_audio_available || (st.veh_audio_caps & VISE_VEH_AUDIO_CAP_ENGINE_MUTE) == 0u)
        return VISE_ERR_UNAVAILABLE;
    if (muted != 0) {
        st.veh_audio_hooks |= VISE_VEH_AUDIO_HOOK_ENGINE_MUTE;
        for (const auto& m : st.va_mutes) {
            if (m.owner == owner && m.guid_lo == guid_lo && m.guid_hi == guid_hi)
                return VISE_OK;
        }
        st.va_mutes.push_back(FakeCoreState::VaMute{owner, guid_lo, guid_hi});
        return VISE_OK;
    }
    st.va_mutes.erase(std::remove_if(st.va_mutes.begin(), st.va_mutes.end(),
                                     [owner, guid_lo, guid_hi](const FakeCoreState::VaMute& m) {
                                         return m.owner == owner && m.guid_lo == guid_lo &&
                                                m.guid_hi == guid_hi;
                                     }),
                      st.va_mutes.end());
    return VISE_OK;
}

vise_status_t VISE_CALL va_is_stock_engine_muted(void* ctx, uint64_t guid_lo, uint64_t guid_hi,
                                                 int32_t* out_muted)
{
    if (!ctx || !out_muted || (guid_lo == 0u && guid_hi == 0u))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    for (const auto& m : st.va_mutes) {
        if (m.guid_lo == guid_lo && m.guid_hi == guid_hi) {
            *out_muted = 1;
            return VISE_OK;
        }
    }
    *out_muted = 0;
    return VISE_OK;
}

uint32_t VISE_CALL va_clear_owner(void* ctx, uint64_t owner)
{
    if (!ctx || owner == 0u)
        return 0u;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    ++st.veh_audio_clear_owner_calls;
    const std::size_t before = st.va_boot_rules.size() + st.va_aliases.size() + st.va_mutes.size();
    st.va_boot_rules.erase(std::remove_if(st.va_boot_rules.begin(), st.va_boot_rules.end(),
                                          [owner](const FakeCoreState::VaBootRule& r) {
                                              return r.owner == owner;
                                          }),
                           st.va_boot_rules.end());
    st.va_aliases.erase(std::remove_if(st.va_aliases.begin(), st.va_aliases.end(),
                                       [owner](const FakeCoreState::VaAlias& a) {
                                           return a.owner == owner;
                                       }),
                        st.va_aliases.end());
    st.va_mutes.erase(std::remove_if(st.va_mutes.begin(), st.va_mutes.end(),
                                     [owner](const FakeCoreState::VaMute& m) {
                                         return m.owner == owner;
                                     }),
                      st.va_mutes.end());
    const std::size_t after = st.va_boot_rules.size() + st.va_aliases.size() + st.va_mutes.size();
    return static_cast<uint32_t>(before - after);
}

vise_status_t VISE_CALL va_stats(void* ctx, vise_vehicle_audio_stats_v1* out)
{
    if (!ctx || !out || out->size < sizeof(vise_vehicle_audio_stats_v1))
        return VISE_ERR_INVALID_ARG;
    auto& st = *static_cast<FakeCoreState*>(ctx);
    std::lock_guard<std::mutex> lock(st.mutex);
    const uint32_t caller_size = out->size;
    std::memset(out, 0, sizeof(*out));
    out->size = caller_size;
    out->caps_mask = st.veh_audio_available ? st.veh_audio_caps : 0u;
    out->hooks_mask = st.veh_audio_hooks;
    out->boot_storage_rules = static_cast<uint32_t>(st.va_boot_rules.size());
    out->engine_aliases = static_cast<uint32_t>(st.va_aliases.size());
    std::set<std::pair<uint64_t, uint64_t>> distinct;
    for (const auto& m : st.va_mutes)
        distinct.insert({m.guid_lo, m.guid_hi});
    out->muted_vehicles = static_cast<uint32_t>(distinct.size());
    out->boot_storage_applied = st.va_boot_applied;
    return VISE_OK;
}

} // namespace

extern "C" {

FAKE_CORE_EXPORT int VISE_CALL vise_core_get_vehicle_audio_api_v1(void* out_api, uint32_t api_size)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.veh_audio_enabled || !out_api ||
        api_size < offsetof(vise_vehicle_audio_api_v1, ctx) + sizeof(void*)) {
        return 0;
    }
    vise_vehicle_audio_api_v1 live{};
    live.size = st.veh_audio_api_size;
    live.version = st.veh_audio_version;
    live.ctx = &st;
    live.is_available = &va_is_available;
    live.capabilities = &va_capabilities;
    live.set_boot_storage = &va_set_boot_storage;
    live.get_boot_storage = &va_get_boot_storage;
    live.set_model_boot_storage = &va_set_model_boot_storage;
    live.clear_model_boot_storage = &va_clear_model_boot_storage;
    live.set_engine_sound_alias = &va_set_engine_sound_alias;
    live.clear_engine_sound_alias = &va_clear_engine_sound_alias;
    live.get_engine_sound_alias = &va_get_engine_sound_alias;
    live.set_stock_engine_muted = &va_set_stock_engine_muted;
    live.is_stock_engine_muted = &va_is_stock_engine_muted;
    live.clear_owner = &va_clear_owner;
    live.stats = &va_stats;
    const uint32_t max_copy = std::min<uint32_t>(api_size, static_cast<uint32_t>(sizeof(live)));
    const uint32_t copy_bytes = std::min<uint32_t>(max_copy, live.size);
    std::memcpy(out_api, &live, copy_bytes);
    std::memcpy(out_api, &copy_bytes, sizeof(copy_bytes));
    return 1;
}

FAKE_CORE_EXPORT void VISE_CALL fake_core_set_vehicle_audio_config(int enabled, int available,
                                                                   uint32_t api_size,
                                                                   uint32_t version)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.veh_audio_enabled = enabled != 0;
    st.veh_audio_available = available != 0;
    st.veh_audio_api_size = api_size;
    st.veh_audio_version = version;
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_vehicle_audio_alias_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.va_aliases.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_vehicle_audio_mute_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.va_mutes.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_vehicle_audio_boot_rule_count(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return static_cast<uint32_t>(st.va_boot_rules.size());
}

FAKE_CORE_EXPORT uint32_t VISE_CALL fake_core_vehicle_audio_clear_owner_calls(void)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.veh_audio_clear_owner_calls;
}

} // extern "C"
