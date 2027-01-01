#include "preview_cache.hpp"
#include "preset_preview_store.hpp"
#include "extra_catalog_data.hpp"
#include "preview_data.hpp"
#include "preview_paths.hpp"
#include "vehicle_catalog.hpp"
#include "ped_catalog_data.hpp"
#include "wardrobe_catalog_data.hpp"
#include "weapon_catalog.hpp"
#include "ttpf.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <cstdio>
#include <set>
#include <iterator>
#include <thread>
#include <vector>

// Keep the checks active in Release, including calls that exercise the reader.
#define CHECK(expr)                                                                                            \
    do {                                                                                                       \
        if (!(expr)) {                                                                                         \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                                            \
            std::exit(EXIT_FAILURE);                                                                           \
        }                                                                                                      \
    } while (false)

using namespace vise_menu;
namespace pic = vise_menu::art;
std::set<uint64_t> decoded;
template <size_t N> void verify(const pic::Key (&table)[N], bool read_store) {
    uint64_t last = 0;
    for (auto entry : table) {
        CHECK(entry.id > last && entry.texture && pic::lookup(table, entry.id) == entry.texture);
        last = entry.id;
        if (!decoded.insert(entry.texture).second || !read_store)
            continue;
        ttpf::Picture img;
        std::string why;
        if (!ttpf::decode(entry.texture, &img, 1, &why)) {
            std::printf("Fail %llx %s\n", entry.texture, why.c_str());
            std::abort();
        }
        CHECK(img.width <= 512 && img.height <= 256 && img.width > 0 && img.height > 0);
        CHECK(std::any_of(img.bgra.begin(), img.bgra.end(), [](auto c) { return (c >> 24) > 0; }));
    }
}

namespace {

std::vector<std::uint32_t> make_test_frame_512x256(std::uint8_t seed) {
    constexpr int kW = pic::PresetPreviewStore::kWidth;
    constexpr int kH = pic::PresetPreviewStore::kHeight;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(kW * kH));
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            const std::uint32_t r = static_cast<std::uint32_t>((x + seed * 17) & 0xFF);
            const std::uint32_t g = static_cast<std::uint32_t>((y + seed * 31) & 0xFF);
            const std::uint32_t b = static_cast<std::uint32_t>(((x ^ y) + seed * 47) & 0xFF);
            pixels[static_cast<std::size_t>(y * kW + x)] = 0xFF000000u | (b << 16u) | (g << 8u) | r;
        }
    }
    return pixels;
}

void test_scoped_wic_session_lifetime() {
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec) / L"vise_scoped_wic_session_test";
    std::filesystem::remove_all(tmp_dir, ec);

    auto& store = pic::global_preset_preview_store();
    store.set_directory_override(tmp_dir);

    const auto img_a = make_test_frame_512x256(1u);
    const auto img_b = make_test_frame_512x256(2u);
    constexpr std::uint32_t kWorkerBase = 0x11110001u;
    constexpr std::uint32_t kWorkerCount = 6u;
    constexpr std::uint32_t kMainPreset = 0x11110099u;

    std::atomic<int> worker_failures{0};
    std::thread worker([&]() {
        pic::ScopedWicSession wic_session;
#ifdef _WIN32
        if (!wic_session.ready()) {
            worker_failures.fetch_add(1, std::memory_order_relaxed);
            return;
        }
#endif
        // Exercise nested ScopedWicSession save/restore of thread-local session pointer.
        {
            pic::ScopedWicSession nested_session;
#ifdef _WIN32
            if (!nested_session.ready()) {
                worker_failures.fetch_add(1, std::memory_order_relaxed);
            }
#endif
            if (!store.save(kWorkerBase, pic::PresetCaptureTier::Studio, img_a.data())) {
                worker_failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
#ifdef _WIN32
        if (!wic_session.ready()) {
            worker_failures.fetch_add(1, std::memory_order_relaxed);
        }
#endif
        // Reuse the same stack-scoped WIC session across consecutive saves and cold-disk loads.
        for (std::uint32_t i = 1u; i < kWorkerCount; ++i) {
            if (!store.save(kWorkerBase + i, pic::PresetCaptureTier::Studio, img_a.data())) {
                worker_failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
        // Clear hot frames so subsequent load() calls decode JPEG files from disk via WIC.
        store.set_directory_override(tmp_dir);
        for (std::uint32_t i = 0u; i < kWorkerCount; ++i) {
            std::vector<std::uint32_t> loaded;
            pic::PresetCaptureTier tier = pic::PresetCaptureTier::None;
            if (!store.load(kWorkerBase + i, loaded, &tier) ||
                loaded.size() != 512u * 256u ||
                tier != pic::PresetCaptureTier::Studio) {
                worker_failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    worker.join();
    CHECK(worker_failures.load(std::memory_order_acquire) == 0);

    // Main thread has NO ScopedWicSession: verify one-shot fallback path can
    // decode worker-written JPEGs and encode/decode its own JPEG cleanly.
    store.set_directory_override(tmp_dir);
    for (std::uint32_t i = 0u; i < kWorkerCount; ++i) {
        std::vector<std::uint32_t> loaded;
        pic::PresetCaptureTier tier = pic::PresetCaptureTier::None;
        CHECK(store.load(kWorkerBase + i, loaded, &tier));
        CHECK(loaded.size() == 512u * 256u && tier == pic::PresetCaptureTier::Studio);
    }
    CHECK(store.save(kMainPreset, pic::PresetCaptureTier::Studio, img_b.data()));
#ifdef _WIN32
    ec.clear();
    CHECK(std::filesystem::is_regular_file(tmp_dir / "11110099.jpg", ec));
#endif
    store.set_directory_override(tmp_dir);
    {
        std::vector<std::uint32_t> loaded;
        pic::PresetCaptureTier tier = pic::PresetCaptureTier::None;
        CHECK(store.load(kMainPreset, loaded, &tier));
        CHECK(loaded.size() == 512u * 256u && tier == pic::PresetCaptureTier::Studio);
    }

    CHECK(store.clear_all() == kWorkerCount + 1u);
    store.clear_directory_override();
    std::filesystem::remove_all(tmp_dir, ec);
}

void test_concurrent_preset_store_stress() {
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec) / L"vise_concurrent_store_stress_test";
    std::filesystem::remove_all(tmp_dir, ec);

    auto& store = pic::global_preset_preview_store();
    store.set_directory_override(tmp_dir);

    constexpr std::uint32_t kPreStudio = 0xCAFE0001u;
    constexpr std::uint32_t kRaceUpgrade = 0xCAFE0002u;
    constexpr std::uint32_t kNumWriters = 4u;
    constexpr std::uint32_t kPresetsPerWriter = 3u;
    constexpr int kIterations = 8;

    std::vector<std::vector<std::uint32_t>> frames;
    frames.reserve(kNumWriters);
    for (std::uint32_t t = 0u; t < kNumWriters; ++t) {
        frames.push_back(make_test_frame_512x256(static_cast<std::uint8_t>(10u + t)));
    }

    // Pre-seed kPreStudio at Studio tier; concurrent AutoSnap writes must never downgrade it.
    CHECK(store.save(kPreStudio, pic::PresetCaptureTier::Studio, frames[0].data()));
    CHECK(store.tier(kPreStudio) == pic::PresetCaptureTier::Studio);

    std::atomic<bool> start_flag{false};
    std::atomic<bool> writers_done{false};
    std::atomic<int> failures{0};

    std::vector<std::thread> threads;
    threads.reserve(kNumWriters + 1u);

    for (std::uint32_t tid = 0u; tid < kNumWriters; ++tid) {
        threads.emplace_back([&, tid]() {
            // Half the threads hold a stack-scoped ScopedWicSession; the other half
            // exercise the one-shot fallback path under the same contention.
            std::optional<pic::ScopedWicSession> session;
            if ((tid & 1u) == 0u) {
                session.emplace();
            }
            while (!start_flag.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }

            const std::uint32_t* px = frames[tid].data();
            for (int iter = 0; iter < kIterations; ++iter) {
                // Contend on kPreStudio with both AutoSnap (must be ignored) and Studio.
                const auto pre_tier = ((tid + static_cast<std::uint32_t>(iter)) & 1u) == 0u
                                          ? pic::PresetCaptureTier::AutoSnap
                                          : pic::PresetCaptureTier::Studio;
                if (!store.save(kPreStudio, pre_tier, px)) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
                if (store.tier(kPreStudio) != pic::PresetCaptureTier::Studio) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }

                // Race AutoSnap vs Studio upgrade on kRaceUpgrade.
                const auto race_tier = (tid < kNumWriters / 2u)
                                           ? pic::PresetCaptureTier::AutoSnap
                                           : pic::PresetCaptureTier::Studio;
                if (!store.save(kRaceUpgrade, race_tier, px)) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }

                // Unique per-thread presets: AutoSnap -> load -> Studio -> AutoSnap downgrade attempt.
                const std::uint32_t own =
                    0xCAFE1000u + tid * 16u + static_cast<std::uint32_t>(iter % static_cast<int>(kPresetsPerWriter));
                if (!store.save(own, pic::PresetCaptureTier::AutoSnap, px)) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
                std::vector<std::uint32_t> loaded;
                pic::PresetCaptureTier got_tier = pic::PresetCaptureTier::None;
                if (!store.load(own, loaded, &got_tier) || loaded.size() != 512u * 256u) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
                if (!store.save(own, pic::PresetCaptureTier::Studio, px)) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
                if (!store.save(own, pic::PresetCaptureTier::AutoSnap, px)) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
                if (store.tier(own) != pic::PresetCaptureTier::Studio) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    // Dedicated concurrent reader thread exercising load() on contended presets.
    threads.emplace_back([&]() {
        pic::ScopedWicSession session;
        while (!start_flag.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        while (!writers_done.load(std::memory_order_acquire)) {
            std::vector<std::uint32_t> loaded;
            pic::PresetCaptureTier got_tier = pic::PresetCaptureTier::None;
            if (!store.load(kPreStudio, loaded, &got_tier) ||
                loaded.size() != 512u * 256u ||
                got_tier != pic::PresetCaptureTier::Studio) {
                failures.fetch_add(1, std::memory_order_relaxed);
            }
            loaded.clear();
            got_tier = pic::PresetCaptureTier::None;
            if (store.load(kRaceUpgrade, loaded, &got_tier)) {
                if (loaded.size() != 512u * 256u || got_tier == pic::PresetCaptureTier::None) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
            }
            std::this_thread::yield();
        }
    });

    start_flag.store(true, std::memory_order_release);
    for (std::uint32_t tid = 0u; tid < kNumWriters; ++tid) {
        threads[tid].join();
    }
    writers_done.store(true, std::memory_order_release);
    threads.back().join();

    CHECK(failures.load(std::memory_order_acquire) == 0);
    CHECK(store.tier(kPreStudio) == pic::PresetCaptureTier::Studio);
    CHECK(store.tier(kRaceUpgrade) == pic::PresetCaptureTier::Studio);

    // Verify zero leftover .tmp.* files and zero stale .auto.* files for Studio presets.
    ec.clear();
    for (const auto& entry : std::filesystem::directory_iterator(tmp_dir, ec)) {
        CHECK(!ec);
        const std::string name = entry.path().filename().string();
        CHECK(name.find(".tmp.") == std::string::npos);
        CHECK(name.find(".auto.") == std::string::npos);
    }

    // Cold rescan from disk must preserve Studio tier and decode every saved preset cleanly.
    store.set_directory_override(tmp_dir);
    auto check_studio_disk = [&](std::uint32_t preset) {
        CHECK(store.tier(preset) == pic::PresetCaptureTier::Studio);
        std::vector<std::uint32_t> loaded;
        pic::PresetCaptureTier got_tier = pic::PresetCaptureTier::None;
        CHECK(store.load(preset, loaded, &got_tier));
        CHECK(loaded.size() == 512u * 256u && got_tier == pic::PresetCaptureTier::Studio);
    };
    check_studio_disk(kPreStudio);
    check_studio_disk(kRaceUpgrade);
    for (std::uint32_t tid = 0u; tid < kNumWriters; ++tid) {
        for (std::uint32_t i = 0u; i < kPresetsPerWriter; ++i) {
            check_studio_disk(0xCAFE1000u + tid * 16u + i);
        }
    }

    CHECK(store.clear_all() == 2u + kNumWriters * kPresetsPerWriter);

    // Concurrent clear_all() vs save() race: after writers & clearer finish and one final
    // consistency check runs, every file on disk must match store.tier() (no orphan files
    // with tier()==None, and no leftover .tmp.* files).
    {
        std::atomic<bool> start_clear_race{false};
        std::vector<std::thread> race_threads;
        for (std::uint32_t tid = 0u; tid < 3u; ++tid) {
            race_threads.emplace_back([&, tid]() {
                while (!start_clear_race.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (std::uint32_t i = 0u; i < 8u; ++i) {
                    const std::uint32_t p = 0xBEEF2000u + tid * 16u + i;
                    (void)store.save(p, pic::PresetCaptureTier::Studio, frames[tid].data());
                }
            });
        }
        race_threads.emplace_back([&]() {
            while (!start_clear_race.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (int c = 0; c < 6; ++c) {
                (void)store.clear_all();
                std::this_thread::yield();
            }
        });
        start_clear_race.store(true, std::memory_order_release);
        for (auto& t : race_threads) {
            t.join();
        }
        ec.clear();
        for (const auto& entry : std::filesystem::directory_iterator(tmp_dir, ec)) {
            CHECK(!ec);
            const std::string name = entry.path().filename().string();
            CHECK(name.find(".tmp.") == std::string::npos);
            if (name.size() == 12u && (name.ends_with(".jpg") || name.ends_with(".bmp"))) {
                const std::uint32_t p = static_cast<std::uint32_t>(std::stoul(name.substr(0u, 8u), nullptr, 16));
                CHECK(store.tier(p) == pic::PresetCaptureTier::Studio);
            }
        }
        (void)store.clear_all();
        ec.clear();
        for (const auto& entry : std::filesystem::directory_iterator(tmp_dir, ec)) {
            CHECK(!ec);
            (void)entry;
            CHECK(false); // Zero orphan files may remain after clear_all()!
        }
    }

    store.clear_directory_override();
    std::filesystem::remove_all(tmp_dir, ec);
}

} // namespace
int main(int argc, char** argv) {
    const bool read_store = argc == 2 && std::string_view(argv[1]) == "--check-store";
    CHECK(argc == 1 || read_store);
    int vc = 0, va = 0, an = 0, inv = 0, cl = 0;
    for (const auto& e : kVehicleCatalog) {
        auto h = natives::model_hash64(e.model);
        CHECK(h == e.expected_mm3_lo64);
        vc += pic::vehicle(h).key != 0;
    }
    for (const auto& e : kVehicleVariants) {
        const auto p = pic::vehicle(natives::model_hash64(e.model), true);
        CHECK(p.badge);
        va += p.key != 0;
    }
    for (const auto& e : ped_catalog::kPedCatalog) {
        if (e.category_idx == 4) {
            CHECK(e.display_name && *e.display_name);
            CHECK(natives::model_hash64(e.name) == e.model_hash64);
            an += pic::animal(e.model_hash64).key != 0;
        } else
            CHECK(!pic::animal(e.model_hash64).key);
    }
    for (const auto& e : kWeaponCatalog)
        inv += pic::inventory_icon(e.key).key != 0;
    for (const auto& e : wardrobe_catalog::kWardrobeItems)
        cl += pic::clothing(e.item_hash).key != 0;
    printf("vehicles %d/329 + %d/80, animals %d/305, inventory %d/117, wardrobe %d/6311\n", vc, va, an, inv,
           cl);
    CHECK(vc == 279 && va == 80 && an == 270 && inv == 113 && cl == 1191);
    CHECK(!pic::vehicle(natives::model_hash64("wheelchair")).key);
    CHECK(pic::vehicle(natives::model_hash64("inflatableflamingo")).key ==
          ttpf::name64("GRID_SML_L_VEH_FLAMINGO"));
    CHECK(pic::object(natives::model_hash64("prop_am_basketball_01a")).key);
    std::set<uint64_t> ids;
    size_t pictured = 0, offset = 0;
    for (const auto& group : extra_catalog::groups) {
        CHECK(group.first == offset && group.count);
        offset += group.count;
    }
    CHECK(offset == std::size(extra_catalog::props));
    for (const auto& prop : extra_catalog::props) {
        CHECK(ids.insert(prop.hash).second && natives::model_hash64(prop.model) == prop.hash);
        if (pic::object(prop.hash).key)
            ++pictured;
    }
    CHECK(pictured == 26 && pictured == std::size(extra_catalog::pictured));
    for (const auto& variant : extra_catalog::variants)
        CHECK(pic::inventory_icon(variant.base).key);
    printf("props %zu/%zu, variants %zu with base art\n", pictured, ids.size(),
           std::size(extra_catalog::variants));
    if (read_store) {
        const auto dir = pic::env(L"VISE_GAME_DIR");
        CHECK(!dir.empty());
        const auto file = pic::under(dir);
        CHECK(!file.empty() && pic::storePath({}) == file);
        std::string why;
        CHECK(ttpf::open(file, &why));
    }
    verify(pic::cars, read_store);
    verify(pic::animals, read_store);
    verify(pic::props, read_store);
    verify(pic::inventory, read_store);
    verify(pic::styles, read_store);
    verify(pic::tattoos, read_store);
    verify(pic::categoryIcons, read_store);
    if (!read_store) {
        // The override prevents fallback to any actual game or launcher directory.
        CHECK(SetEnvironmentVariableW(L"VISE_GAME_DIR", L"VISE_INVALID_PATH?"));
        CHECK(pic::storePath({}).empty());
        {
            pic::PreviewCache empty;
            CHECK(!empty.get(pic::vehicle(pic::cars[0].id)));
        }
        // Verify local PresetPreviewStore crop/scale, curtain blur, save/upgrade/reload, and clear_all.
        {
            std::error_code ec;
            const auto tmp_dir = std::filesystem::temp_directory_path(ec) / L"vise_preset_store_unit_test";
            std::filesystem::remove_all(tmp_dir, ec);
            auto& store = pic::global_preset_preview_store();
            store.set_directory_override(tmp_dir);

            std::vector<std::uint8_t> src(640u * 360u * 4u, 0u);
            for (std::uint32_t y = 0u; y < 360u; ++y) {
                for (std::uint32_t x = 0u; x < 640u; ++x) {
                    const std::size_t off = (static_cast<std::size_t>(y) * 640u + x) * 4u;
                    src[off + 0u] = static_cast<std::uint8_t>((x * 255u) / 639u);
                    src[off + 1u] = static_cast<std::uint8_t>((y * 255u) / 359u);
                    src[off + 2u] = 180u;
                    src[off + 3u] = 255u;
                }
            }
            std::vector<std::uint32_t> scaled;
            CHECK(pic::crop_and_scale_rgba_to_512x256(
                src.data(), 640u, 360u, {0.20f, 0.20f, 0.80f, 0.80f}, scaled));
            CHECK(scaled.size() == 512u * 256u);

            std::vector<std::uint32_t> curtain;
            CHECK(pic::make_curtain_frame_rgba(src.data(), 640u, 360u, 160u, 90u, curtain));
            CHECK(curtain.size() == 160u * 90u);

            // Verify frame diff metrics and border-seeded studio cyclorama compositing
            // (outer sky replaced with studio silver-grey, interior sky-colored spot preserved!).
            std::vector<std::uint32_t> empty_bg(512u * 256u, 0xFFE6C8A0u); // uniform sky
            std::vector<std::uint32_t> car_fg = empty_bg;
            for (int y = 70; y < 190; ++y) {
                for (int x = 110; x < 400; ++x) {
                    car_fg[static_cast<std::size_t>(y * 512 + x)] = 0xFFAA20B0u; // purple car body
                }
            }
            // Place a sky-colored specular reflection strictly inside the car silhouette,
            // plus a top-left red FPS-graph smudge and isolated bottom rooftop specks.
            car_fg[static_cast<std::size_t>(130 * 512 + 256)] = 0xFFE6C8A0u;
            for (int y = 0; y < 12; ++y) {
                for (int x = 0; x < 30; ++x) {
                    car_fg[static_cast<std::size_t>(y * 512 + x)] = 0xFF2020EEu; // top-left overlay smudge
                }
            }
            for (int y = 235; y < 244; ++y) {
                for (int x = 180; x < 192; ++x) {
                    car_fg[static_cast<std::size_t>(y * 512 + x)] = 0xFF404040u; // isolated bottom speck
                }
            }
            const auto same_diff = pic::compute_frame_diff_512x256(car_fg.data(), car_fg.data());
            CHECK(same_diff.mean_abs_diff == 0.0f && same_diff.changed_fraction == 0.0f);
            const auto vs_empty = pic::compute_frame_diff_512x256(car_fg.data(), empty_bg.data());
            CHECK(vs_empty.mean_abs_diff > 10.0f && vs_empty.changed_fraction > 0.20f);
            std::vector<std::uint32_t> composited;
            CHECK(pic::composite_studio_cyclorama_512x256(car_fg.data(), empty_bg.data(), composited));
            CHECK(composited.size() == 512u * 256u);
            // Top-left FPS overlay smudge & bottom rooftop specks must be stripped to clean backdrop!
            CHECK(composited[0] != 0xFFE6C8A0u && composited[0] != 0xFF2020EEu);
            CHECK(composited[static_cast<std::size_t>(5 * 512 + 10)] != 0xFF2020EEu);
            CHECK(composited[static_cast<std::size_t>(240 * 512 + 185)] != 0xFF404040u);
            // Interior car pixel and interior sky-colored reflection preserved intact (no holes!).
            CHECK(composited[static_cast<std::size_t>(120 * 512 + 256)] == 0xFFAA20B0u);
            CHECK(composited[static_cast<std::size_t>(130 * 512 + 256)] == 0xFFE6C8A0u);

            constexpr std::uint32_t kEnforcer = 0xA5088879u;
            const std::uint64_t coq_model = natives::model_hash64("coquette4");
            CHECK(store.tier(kEnforcer) == pic::PresetCaptureTier::None);
            CHECK(store.save(kEnforcer, pic::PresetCaptureTier::AutoSnap, scaled.data()));
            CHECK(store.tier(kEnforcer) == pic::PresetCaptureTier::AutoSnap);
            const auto p_auto = pic::vehicle_preset(coq_model, kEnforcer);
            CHECK(p_auto.preset == kEnforcer && p_auto.badge != nullptr &&
                  std::string_view(p_auto.badge) == "AUTO SNAP");

            // Hot frame serves immediately even without ttdb_ui.ttpf open.
            {
                pic::PreviewCache local_cache;
                const auto hot = local_cache.get(p_auto);
                CHECK(hot != nullptr && hot->rgba.size() == 512u * 256u);
            }

            // Upgrading to Studio removes .auto.* and clears badge.
            const std::uint32_t rev_auto = p_auto.revision;
            CHECK(store.save(kEnforcer, pic::PresetCaptureTier::Studio, scaled.data()));
            CHECK(store.tier(kEnforcer) == pic::PresetCaptureTier::Studio);
            const auto p_studio = pic::vehicle_preset(coq_model, kEnforcer);
            CHECK(p_studio.preset == kEnforcer && p_studio.badge == nullptr &&
                  p_studio.revision > rev_auto);
            // Attempting to downgrade Studio -> AutoSnap is ignored.
            CHECK(store.save(kEnforcer, pic::PresetCaptureTier::AutoSnap, scaled.data()));
            CHECK(store.tier(kEnforcer) == pic::PresetCaptureTier::Studio);

            // Fresh rescan from disk preserves Studio tier and loads 512x256 pixels.
            store.set_directory_override(tmp_dir);
            CHECK(store.tier(kEnforcer) == pic::PresetCaptureTier::Studio);
            std::vector<std::uint32_t> loaded;
            pic::PresetCaptureTier loaded_tier = pic::PresetCaptureTier::None;
            CHECK(store.load(kEnforcer, loaded, &loaded_tier) &&
                  loaded.size() == 512u * 256u &&
                  loaded_tier == pic::PresetCaptureTier::Studio);
            const std::uint32_t list[1] = {kEnforcer};
            CHECK(store.count_studio(list) == 1u && store.count_any(list) == 1u);
            CHECK(store.clear_all() == 1u);
            CHECK(store.tier(kEnforcer) == pic::PresetCaptureTier::None);
            store.clear_directory_override();
            std::filesystem::remove_all(tmp_dir, ec);
        }
        test_scoped_wic_session_lifetime();
        test_concurrent_preset_store_stress();
        CHECK(!ttpf::isOpen());
        std::printf("PASS offline picture mappings and missing store\n");
        return 0;
    }
    printf("decoded %zu distinct textures\n", decoded.size());
    ttpf::close();
    {
        pic::PreviewCache cache;
        CHECK(!cache.get({}));
        for (auto c : pic::cars) {
            const auto current = cache.get(pic::vehicle(c.id));
            CHECK(!current || current->source.key == c.texture);
        }
        for (auto c : {pic::vehicle(natives::model_hash64("emerus")),
                       pic::animal(natives::model_hash64("crr_alligator_american_m_02")),
                       pic::clothing(static_cast<uint32_t>(pic::tattoos[0].id)),
                       pic::object(natives::model_hash64("prop_am_basketball_01a"))}) {
            std::shared_ptr<const pic::Frame> frame;
            for (int j = 0; j < 2000 && !frame; ++j) {
                frame = cache.get(c);
                if (!frame)
                    Sleep(1);
            }
            CHECK(frame && frame->source.key == c.key && frame->rgba.size() == 512 * 256);
            CHECK(frame == cache.get(c));
            CHECK(std::all_of(frame->rgba.begin(), frame->rgba.end(), [](auto p) { return p >> 24 == 255; }));
        }
    }
    CHECK(!ttpf::isOpen());
    printf("PASS cache, fast scrolling, missing models and shutdown\n");
}
