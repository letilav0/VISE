#define VISE_TABLE_MERGE_EXPORTS 1
#include "vise_table_merge_abi.h"
#include "stock_entries.hpp"
#include "rpf9_write.hpp"
#include "table_merge.hpp"

#include <vise/mod_package.hpp>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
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

// One run's request, from a v1, v2 or v3 struct. The fields a version lacks are empty.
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
    int32_t tints_mode = VISE_TABLE_MERGE_TINTS_SKIP;
    std::filesystem::path tints_archive{};
};

struct Outcome {
    bool tables_served = false;
    bool table_paths_served = false;
    bool published_ok = false;
    bool entries_served = false;
    bool tints_built = false;
    bool tints_archive_written = false;
    std::uint64_t tints_hash = 0u;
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
        // entries_out_dir is <mods>/.vise_cache/entries/addon: nothing is written or removed
        // through a linked .vise_cache or entries/ either.
        published = tmg::publish(run.entries_out_dir, built, error, true,
                                 run.entries_out_dir.parent_path().parent_path());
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

// FNV-1a (64-bit) of `d`, from `h`: whether a Rescan's tints differ from the ones served.
std::uint64_t fnv64(const std::vector<std::uint8_t>& d, std::uint64_t h = 0xcbf29ce484222325ull) noexcept {
    for (const std::uint8_t b : d) {
        h = (h ^ b) * 0x100000001b3ull;
    }
    return h;
}

// What goes in the rebuilt common.rpf, hashed: the tints list, then each replaced entry's key
// and bytes. With the tints alone it is their list's hash, as before `replace`.
std::uint64_t rebuild_hash(const tmg::LoadReport& report) {
    std::uint64_t h = report.tints ? fnv64(report.tints->bytes) : fnv64({});
    for (const tmg::ReplacedEntry& r : report.replaced) {
        std::vector<std::uint8_t> key(8u);
        for (std::size_t i = 0; i < 8u; ++i) {
            key[i] = static_cast<std::uint8_t>(r.entry >> (8u * i));
        }
        h = fnv64(r.bytes, fnv64(key, h));
    }
    return h;
}

// The game folder's common.rpf with the report's tints in place of its list and its replaced
// entries in place of theirs, one after the other (rpf9_write.hpp), written to
// run.tints_archive. A replaced entry that does not go in is skipped with one log line.
// Returns false, with one log line, when it is not written.
bool write_tints_archive(const Run& run, std::unique_ptr<vise_vfs::rpf9::Title>& title,
                         const tmg::LoadReport& report) {
    namespace rpf = vise_vfs::rpf9;
    const std::string tag = std::string("[vise-vfs] tints (") + run.label + "): ";
    const std::filesystem::path& file = run.tints_archive;
    std::error_code ec;
    // mods/.vise_cache, archives and g: through a link, nothing is written nor removed.
    if (vise::mod_package::is_link_or_reparse_point(file.parent_path().parent_path().parent_path()) ||
        vise::mod_package::is_link_or_reparse_point(file.parent_path().parent_path()) ||
        vise::mod_package::is_link_or_reparse_point(file.parent_path())) {
        emit_log(run, 1, tag + "mods/.vise_cache/archives/g or a folder above it is a link; the tints are not served");
        return false;
    }
    const auto not_written = [&](const std::string& why) {
        emit_log(run, 1, tag + why + "; the tints are not served");
        std::filesystem::remove(file, ec);
        return false;
    };
    const tmg::TableInfo& info = *tmg::find_table(tmg::Kind::Tints);
    std::vector<std::uint8_t> rebuilt;
    std::vector<std::string> replaced_from;
    try {
        if (!title) {
            title = std::make_unique<rpf::Title>(run.title_root);
        }
        const std::filesystem::path stock = run.title_root / std::string(info.archive);
        const auto size = std::filesystem::file_size(stock, ec);
        if (ec || size > (std::uint64_t{256} << 20u)) {
            throw rpf::Error("no common.rpf of at most 256 MiB in the game folder");
        }
        rebuilt = rpf::file_reader(stock)(0u, static_cast<std::size_t>(size));
        if (report.tints) {
            rebuilt = rpf::replace_entry(&title->exe_keys(), rebuilt, info.entry, report.tints->bytes);
        }
        for (const tmg::ReplacedEntry& r : report.replaced) {
            try {
                rebuilt = rpf::replace_entry(&title->exe_keys(), rebuilt, r.entry, r.bytes);
                replaced_from.push_back(r.package);
            } catch (const std::exception& ex) {
                emit_log(run, 1, tag + r.label + ": not replaced in common.rpf (" + ex.what() + "); skipped");
            }
        }
    } catch (const std::exception& ex) {
        return not_written(std::string("cannot rebuild common.rpf (") + ex.what() + ")");
    }
    if (!report.tints && replaced_from.empty()) {
        return not_written("no entry went in common.rpf");
    }
    std::filesystem::create_directories(file.parent_path(), ec);
    std::filesystem::path tmp = file;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(rebuilt.data()), static_cast<std::streamsize>(rebuilt.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(tmp, ec);
            return not_written("cannot write mods/.vise_cache/archives/g/common.rpf");
        }
    }
    std::filesystem::rename(tmp, file, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return not_written("cannot write mods/.vise_cache/archives/g/common.rpf");
    }
    std::string with;
    if (report.tints) {
        with = "the tints of " + report.tints->packages;
    }
    if (!replaced_from.empty()) {
        with += (with.empty() ? "" : " and ") + std::to_string(replaced_from.size()) + " replaced entr" +
                (replaced_from.size() == 1u ? "y" : "ies") + " of " + tmg::detail::join_packages(replaced_from);
    }
    emit_log(run, 0, tag + "common.rpf rebuilt with " + with + " (" + std::to_string(rebuilt.size()) + " bytes)");
    return true;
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
            built = tmg::load(run.tables, stock_reader(run, state, title, true), report,
                              run.tints_mode != VISE_TABLE_MERGE_TINTS_SKIP);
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
    // The tints and the replaced entries go in one rebuilt common.rpf.
    if (report.tints || !report.replaced.empty()) {
        out.tints_built = true;
        out.tints_hash = rebuild_hash(report);
        if (run.tints_mode == VISE_TABLE_MERGE_TINTS_ARCHIVE && !run.tints_archive.empty()) {
            out.tints_archive_written = write_tints_archive(run, title, report);
        }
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

extern "C" VISE_TMG_API int32_t VISE_TMG_CALL vise_table_merge_run_v3(
    const vise_table_merge_request_v3* request,
    vise_table_merge_result_v3* out_result) {
    if (request == nullptr || out_result == nullptr ||
        request->struct_size < sizeof(vise_table_merge_request_v3) ||
        request->abi_version != VISE_TABLE_MERGE_ABI_VERSION_3 ||
        out_result->struct_size < sizeof(vise_table_merge_result_v3)) {
        return 0;
    }

    out_result->tables_served = 0;
    out_result->table_paths_served = 0;
    out_result->published_ok = 0;
    out_result->entries_served = 0;
    out_result->tints_built = 0;
    out_result->tints_archive_written = 0;
    out_result->tints_hash = 0u;

    Run run = run_from(*request);
    run.entries = package_list(request->entry_packages, request->entry_package_count);
    run.entries_out_dir = path_from_utf8(request->entries_out_dir_utf8);
    run.enable_stock_entries = request->enable_stock_entries != 0;
    run.had_entries_served = request->had_entries_served != 0;
    run.tints_mode = request->tints_mode;
    run.tints_archive = path_from_utf8(request->tints_archive_utf8);

    const Outcome out = run_merge(run, true);
    out_result->tables_served = out.tables_served ? 1 : 0;
    out_result->table_paths_served = out.table_paths_served ? 1 : 0;
    out_result->published_ok = out.published_ok ? 1 : 0;
    out_result->entries_served = out.entries_served ? 1 : 0;
    out_result->tints_built = out.tints_built ? 1 : 0;
    out_result->tints_archive_written = out.tints_archive_written ? 1 : 0;
    out_result->tints_hash = out.tints_hash;
    return 1;
}
