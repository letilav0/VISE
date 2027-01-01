#define VISE_TABLE_MERGE_EXPORTS 1
#include "vise_table_merge_abi.h"
#include "stock_entries.hpp"
#include "table_merge.hpp"

#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace tmg = vise_vfs::table_merge;

struct CachedStockState {
    std::mutex mu{};
    std::filesystem::path title_root{};
    bool stock_source_logged = false;
    std::map<std::string, std::pair<std::vector<std::uint8_t>, std::string>> stock_entries{};
};

CachedStockState& cache_state() {
    static CachedStockState state{};
    return state;
}

std::filesystem::path path_from_utf8(const char* utf8) {
    if (utf8 == nullptr || utf8[0] == '\0') {
        return {};
    }
    const std::string_view sv(utf8);
    std::u8string u8(reinterpret_cast<const char8_t*>(sv.data()), sv.size());
    return std::filesystem::path(u8);
}

bool has_title_exe(const std::filesystem::path& dir) {
    std::error_code ec;
    return dir.is_absolute() &&
           std::filesystem::is_regular_file(dir / vise_vfs::rpf9::Title::kExeName, ec);
}

// One run's request, from a v1 or a v2 struct. The v2 fields are empty for a v1 request.
struct Run {
    std::filesystem::path title_root{};
    std::filesystem::path out_dir{};
    std::filesystem::path table_paths_dir{};
    const char* label = "scan";
    std::vector<tmg::PackageTables> tables{};
    bool enable_table_merge = false;
    bool had_tables_served = false;
    vise_table_merge_log_fn log_fn = nullptr;
    void* log_user = nullptr;
    std::vector<tmg::PackageTables> entries{};
    std::filesystem::path entries_out_dir{};
    bool enable_stock_entries = false;
    bool had_entries_served = false;
};

struct Outcome {
    bool tables_served = false;
    bool table_paths_served = false;
    bool published_ok = false;
    bool entries_served = false;
};

void emit_log(const Run& run, int32_t level, const std::string& msg) {
    if (run.log_fn != nullptr) {
        run.log_fn(run.log_user, level, msg.c_str());
    }
}

std::vector<tmg::PackageTables> package_list(const vise_table_merge_pkg_v1* items, size_t count) {
    std::vector<tmg::PackageTables> pkgs;
    if (items == nullptr) {
        return pkgs;
    }
    pkgs.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& p = items[i];
        if (p.package_id_utf8 == nullptr || p.tables_dir_utf8 == nullptr) continue;
        pkgs.push_back(tmg::PackageTables{
            std::string(p.package_id_utf8),
            path_from_utf8(p.tables_dir_utf8),
        });
    }
    return pkgs;
}

// The v1 fields, the same in a v1 and a v2 request.
template <typename Request>
Run run_from(const Request& request) {
    Run run;
    run.title_root = path_from_utf8(request.title_root_utf8);
    run.out_dir = path_from_utf8(request.out_dir_utf8);
    run.table_paths_dir = path_from_utf8(request.table_paths_dir_utf8);
    if (request.label_utf8 != nullptr && request.label_utf8[0] != '\0') {
        run.label = request.label_utf8;
    }
    run.tables = package_list(request.packages, request.package_count);
    run.enable_table_merge = request.enable_table_merge != 0;
    run.had_tables_served = request.had_tables_served != 0;
    run.log_fn = request.log_fn;
    run.log_user = request.log_user;
    return run;
}

// Logs once per game folder where the stock entries come from; `what` names the feature.
void log_stock_source(const Run& run, CachedStockState& state, const char* what) {
    if (run.title_root.empty() || state.stock_source_logged) {
        return;
    }
    state.stock_source_logged = true;
    if (has_title_exe(run.title_root)) {
        emit_log(run, 0,
                 std::string("[vise-vfs] ") + what + ": stock entries from " + tmg::detail::path_utf8(run.title_root));
    } else {
        emit_log(run, 1,
                 std::string("[vise-vfs] ") + what + ": no game_scarlett_master.exe in " +
                     tmg::detail::path_utf8(run.title_root));
    }
}

// Reads stock entries from the title's archives, opened on first use through `title`.
// With `keep`, an entry read once is kept for later runs (the tables are few and reread on
// every Rescan; the entries/ models are not).
tmg::StockReader stock_reader(const Run& run, CachedStockState& state,
                              std::unique_ptr<vise_vfs::rpf9::Title>& title, bool keep) {
    return [&run, &state, &title, keep](const tmg::StockRef& ref, tmg::Bytes& loose, std::string& ext,
                                        std::string& why) {
        const std::string key = ref.describe() + "/0x" + tmg::detail::hex64(ref.entry);
        if (const auto it = state.stock_entries.find(key); it != state.stock_entries.end()) {
            loose = it->second.first;
            ext = it->second.second;
            return true;
        }
        if (!has_title_exe(run.title_root)) {
            why = "game folder not found";
            return false;
        }
        if (!title) {
            title = std::make_unique<vise_vfs::rpf9::Title>(run.title_root);
        }
        if (!tmg::title_reader(*title, tmg::kMaxFileBytes)(ref, loose, ext, why)) {
            return false;
        }
        if (keep) {
            state.stock_entries.emplace(key, std::make_pair(loose, ext));
        }
        return true;
    };
}

// packages/<id>/entries/: the stock entries their entries.json names, written under their
// new keys to entries_out_dir. Returns true when that folder serves anything.
bool serve_stock_entries(const Run& run, CachedStockState& state, std::unique_ptr<vise_vfs::rpf9::Title>& title,
                         bool& published_ok) {
    namespace se = vise_vfs::stock_entries;
    std::vector<tmg::BuiltEntry> built;
    se::LoadReport report;
    if (run.enable_stock_entries && !run.entries.empty()) {
        log_stock_source(run, state, "stock entries");
        try {
            built = se::load(run.entries, stock_reader(run, state, title, false), report);
        } catch (const std::exception& ex) {
            emit_log(run, 1,
                     std::string("[vise-vfs] stock entries (") + run.label + "): failed (" + ex.what() +
                         "); none served");
            built.clear();
        }
    }
    std::string error;
    bool published = false;
    try {
        published = tmg::publish(run.entries_out_dir, built, error);
    } catch (const std::exception& ex) {
        error = ex.what();
    }
    if (!published) {
        published_ok = false;
        emit_log(run, 1,
                 std::string("[vise-vfs] stock entries (") + run.label +
                     "): cannot write mods/.vise_cache/entries/addon (" + error + "); none served");
        built.clear();
    }
    if (report.manifests > 0u || run.had_entries_served) {
        const bool problems = report.skipped > 0u || report.bad_manifests > 0u;
        emit_log(run, problems ? 1 : 0, se::format_summary(report, run.label));
        for (const std::string& message : report.messages) {
            emit_log(run, 1, "[vise-vfs] stock entries: " + message);
        }
        if (report.dropped_messages > 0u) {
            emit_log(run, 1,
                     "[vise-vfs] stock entries: " + std::to_string(report.dropped_messages) +
                         " more line(s) not shown");
        }
    }
    return !built.empty();
}

Outcome run_merge(const Run& run, bool with_entries) {
    std::vector<tmg::BuiltEntry> built;
    tmg::LoadReport report;

    auto& state = cache_state();
    std::lock_guard lock(state.mu);
    if (!run.title_root.empty() && state.title_root != run.title_root) {
        state.title_root = run.title_root;
        state.stock_source_logged = false;
        state.stock_entries.clear();
    }

    // The title's archives are opened only for entries not read before.
    std::unique_ptr<vise_vfs::rpf9::Title> title;
    if (run.enable_table_merge && !run.tables.empty()) {
        log_stock_source(run, state, "table merge");
        try {
            built = tmg::load(run.tables, stock_reader(run, state, title, true), report);
        } catch (const std::exception& ex) {
            emit_log(run, 1,
                     std::string("[vise-vfs] table merge (") + run.label + "): failed (" + ex.what() +
                         "); no merged tables served");
            built.clear();
        }
    }

    // Tables the title opens by path go to a Layer 1 root, the others to a stream root.
    std::vector<tmg::BuiltEntry> by_path;
    for (auto it = built.begin(); it != built.end();) {
        if (it->by_path()) {
            by_path.push_back(std::move(*it));
            it = built.erase(it);
        } else {
            ++it;
        }
    }

    std::string error;
    bool published = false;
    try {
        published = tmg::publish(run.out_dir, built, error) &&
                    (run.table_paths_dir.empty() || tmg::publish(run.table_paths_dir, by_path, error));
    } catch (const std::exception& ex) {
        error = ex.what();
    }
    if (!published) {
        emit_log(run, 1,
                 std::string("[vise-vfs] table merge (") + run.label + "): cannot write mods/.vise_cache (" + error +
                     "); no merged tables served");
        built.clear();
        by_path.clear();
    }

    if (report.manifests > 0u || run.had_tables_served) {
        const bool problems = report.skipped > 0u || report.bad_manifests > 0u;
        emit_log(run, problems ? 1 : 0, tmg::format_summary(report, run.label));
        for (const std::string& line : report.built) {
            emit_log(run, 0, "[vise-vfs] table merge: " + line);
        }
        for (const std::string& message : report.messages) {
            emit_log(run, 1, "[vise-vfs] table merge: " + message);
        }
        if (report.dropped_messages > 0u) {
            emit_log(run, 1,
                     "[vise-vfs] table merge: " + std::to_string(report.dropped_messages) + " more line(s) not shown");
        }
    }

    Outcome out;
    out.tables_served = !built.empty();
    out.table_paths_served = !by_path.empty();
    out.published_ok = published;
    if (with_entries && !run.entries_out_dir.empty()) {
        out.entries_served = serve_stock_entries(run, state, title, out.published_ok);
    }
    return out;
}

} // namespace

extern "C" VISE_TMG_API void VISE_TMG_CALL vise_table_merge_reset_cache_v1(void) {
    auto& state = cache_state();
    std::lock_guard lock(state.mu);
    state.title_root.clear();
    state.stock_source_logged = false;
    state.stock_entries.clear();
}

extern "C" VISE_TMG_API int32_t VISE_TMG_CALL vise_table_merge_run_v1(
    const vise_table_merge_request_v1* request,
    vise_table_merge_result_v1* out_result) {
    if (request == nullptr || out_result == nullptr ||
        request->struct_size < sizeof(vise_table_merge_request_v1) ||
        request->abi_version != VISE_TABLE_MERGE_ABI_VERSION ||
        out_result->struct_size < sizeof(vise_table_merge_result_v1)) {
        return 0;
    }

    out_result->tables_served = 0;
    out_result->table_paths_served = 0;
    out_result->published_ok = 0;

    const Outcome out = run_merge(run_from(*request), false);
    out_result->tables_served = out.tables_served ? 1 : 0;
    out_result->table_paths_served = out.table_paths_served ? 1 : 0;
    out_result->published_ok = out.published_ok ? 1 : 0;
    return 1;
}

extern "C" VISE_TMG_API int32_t VISE_TMG_CALL vise_table_merge_run_v2(
    const vise_table_merge_request_v2* request,
    vise_table_merge_result_v2* out_result) {
    if (request == nullptr || out_result == nullptr ||
        request->struct_size < sizeof(vise_table_merge_request_v2) ||
        request->abi_version != VISE_TABLE_MERGE_ABI_VERSION_2 ||
        out_result->struct_size < sizeof(vise_table_merge_result_v2)) {
        return 0;
    }

    out_result->tables_served = 0;
    out_result->table_paths_served = 0;
    out_result->published_ok = 0;
    out_result->entries_served = 0;

    Run run = run_from(*request);
    run.entries = package_list(request->entry_packages, request->entry_package_count);
    run.entries_out_dir = path_from_utf8(request->entries_out_dir_utf8);
    run.enable_stock_entries = request->enable_stock_entries != 0;
    run.had_entries_served = request->had_entries_served != 0;

    const Outcome out = run_merge(run, true);
    out_result->tables_served = out.tables_served ? 1 : 0;
    out_result->table_paths_served = out.table_paths_served ? 1 : 0;
    out_result->published_ok = out.published_ok ? 1 : 0;
    out_result->entries_served = out.entries_served ? 1 : 0;
    return 1;
}
