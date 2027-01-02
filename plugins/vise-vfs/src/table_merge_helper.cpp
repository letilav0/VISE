#define VISE_TABLE_MERGE_EXPORTS 1
#include "vise_table_merge_abi.h"
#include "stock_entries.hpp"
#include "rpf9_write.hpp"
#include "table_merge.hpp"

#include <vise/mod_package.hpp>

#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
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
    int32_t archives_written = 0;  // VISE_TABLE_MERGE_ARCHIVE_* bits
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

// What goes in the rebuilt archives, hashed: the tints list, then each replaced entry's
// archive, key and bytes. With the tints alone it is their list's hash, as before `replace`.
std::uint64_t rebuild_hash(const tmg::LoadReport& report) {
    std::uint64_t h = report.tints ? fnv64(report.tints->bytes) : fnv64({});
    for (const tmg::ReplacedEntry& r : report.replaced) {
        std::vector<std::uint8_t> key(r.file.begin(), r.file.end());
        for (std::size_t i = 0; i < 8u; ++i) {
            key.push_back(static_cast<std::uint8_t>(r.entry >> (8u * i)));
        }
        h = fnv64(r.bytes, fnv64(key, h));
    }
    return h;
}

// The archives of the game folder vise-vfs rebuilds (tmg::kReplaceArchives), with their bit
// in vise_table_merge_result_v3.tints_archive_written.
struct RebuiltArchive {
    std::string_view name;
    int32_t bit;
};
constexpr std::array<RebuiltArchive, 2> kRebuiltArchives{{
    {"common.rpf", VISE_TABLE_MERGE_ARCHIVE_COMMON},
    {"audio.rpf", VISE_TABLE_MERGE_ARCHIVE_AUDIO},
}};

// Where a rebuilt archive goes: common.rpf is run.tints_archive, the others are beside it.
std::filesystem::path rebuilt_path(const Run& run, std::string_view name) {
    return name == "common.rpf" ? run.tints_archive : run.tints_archive.parent_path() / std::string(name);
}

// The stamp of a rebuilt archive, in mods/.vise_cache/archive-stamps/ (outside the folder
// served as g:/): what it was built from, so a later start can keep it.
std::filesystem::path stamps_dir(const Run& run) {
    return run.tints_archive.parent_path().parent_path().parent_path() / "archive-stamps";
}

std::filesystem::path stamp_path(const Run& run, std::string_view name) {
    return stamps_dir(run) / std::string(name);
}

// mods/.vise_cache, archives, g and archive-stamps: through a link, nothing is written nor
// removed.
bool archives_linked(const Run& run) {
    const std::filesystem::path& file = run.tints_archive;
    return vise::mod_package::is_link_or_reparse_point(file.parent_path().parent_path().parent_path()) ||
           vise::mod_package::is_link_or_reparse_point(file.parent_path().parent_path()) ||
           vise::mod_package::is_link_or_reparse_point(file.parent_path()) ||
           vise::mod_package::is_link_or_reparse_point(stamps_dir(run));
}

// Removes a rebuilt archive that is no longer written, a partial copy of it left by an
// interrupted write, and its stamp.
void remove_rebuilt(const Run& run, std::string_view name) {
    std::error_code ec;
    std::filesystem::path tmp = rebuilt_path(run, name);
    tmp += ".tmp";
    std::filesystem::remove(tmp, ec);
    std::filesystem::remove(rebuilt_path(run, name), ec);
    std::filesystem::remove(stamp_path(run, name), ec);
}

// The log tag and the "not served" words of a rebuilt archive: common.rpf keeps the tints'.
std::string rebuilt_tag(const Run& run, std::string_view name) {
    return name == "common.rpf" ? std::string("[vise-vfs] tints (") + run.label + "): "
                                : "[vise-vfs] " + std::string(name) + " (" + run.label + "): ";
}

// The game folder's `name` with `tints` (common.rpf's list, or null) and `entries` in place of
// the stock entries, one after the other (rpf9_write.hpp), written beside run.tints_archive.
// Only the TOC and the new entries are held in memory; the stock bytes are streamed. A
// replaced entry that does not go in is skipped with one log line. When the file there has
// the stamp this rebuild would give (same stock archive size and time, same TOC and new
// bytes), it is kept as it is. Returns false, with one log line, when it is not written.
bool write_archive(const Run& run, std::unique_ptr<vise_vfs::rpf9::Title>& title, std::string_view name,
                   const tmg::TintsBuild* tints, const std::vector<const tmg::ReplacedEntry*>& entries) {
    namespace rpf = vise_vfs::rpf9;
    const std::string tag = rebuilt_tag(run, name);
    const std::string not_served =
        name == "common.rpf" ? "the tints are not served" : std::string(name) + " is not served";
    const std::filesystem::path file = rebuilt_path(run, name);
    const std::filesystem::path stamp = stamp_path(run, name);
    const std::string shown = "mods/.vise_cache/archives/g/" + std::string(name);
    std::error_code ec;
    if (archives_linked(run)) {
        emit_log(run, 1,
                 tag + "mods/.vise_cache/archives/g, archive-stamps or a folder above them is a link; " + not_served);
        return false;
    }
    const auto not_written = [&](const std::string& why) {
        emit_log(run, 1, tag + why + "; " + not_served);
        remove_rebuilt(run, name);
        return false;
    };
    const std::filesystem::path stock = run.title_root / std::string(name);
    rpf::Rebuild r;
    std::vector<std::string> replaced_from;
    try {
        if (!title) {
            title = std::make_unique<rpf::Title>(run.title_root);
        }
        const auto size = std::filesystem::file_size(stock, ec);
        if (ec) {
            throw rpf::Error("no " + std::string(name) + " in the game folder");
        }
        const rpf::Reader reader = rpf::file_reader(stock);
        r = rpf::begin_rebuild(&title->exe_keys(), reader, size);
        std::vector<std::pair<std::uint64_t, rpf::View>> check;
        if (tints != nullptr) {
            const tmg::TableInfo& info = *tmg::find_table(tmg::Kind::Tints);
            rpf::rebuild_entry(r, info.entry, tints->bytes);
            check.emplace_back(info.entry, tints->bytes);
        }
        for (const tmg::ReplacedEntry* e : entries) {
            try {
                rpf::rebuild_entry(r, e->entry, e->bytes);
                check.emplace_back(e->entry, e->bytes);
                replaced_from.push_back(e->package);
            } catch (const std::exception& ex) {
                emit_log(run, 1, tag + e->label + ": not replaced in " + std::string(name) + " (" + ex.what() +
                                     "); skipped");
            }
        }
        if (check.empty()) {
            return not_written("no entry went in " + std::string(name));
        }
        rpf::check_rebuild(r, reader, check);
    } catch (const std::exception& ex) {
        return not_written("cannot rebuild " + std::string(name) + " (" + ex.what() + ")");
    }

    std::string with;
    if (tints != nullptr) {
        with = "the tints of " + tints->packages;
    }
    if (!replaced_from.empty()) {
        with += (with.empty() ? "" : " and ") + std::to_string(replaced_from.size()) + " replaced entr" +
                (replaced_from.size() == 1u ? "y" : "ies") + " of " + tmg::detail::join_packages(replaced_from);
    }
    const auto when = std::filesystem::last_write_time(stock, ec);
    const std::string want = "vise-rebuilt 1\n" + std::to_string(r.size) + "\n" +
                             (ec ? std::string("-") : std::to_string(static_cast<long long>(when.time_since_epoch().count()))) + "\n" +
                             tmg::detail::hex64(fnv64(r.tail, fnv64(r.toc))) + "\n" +
                             std::to_string(r.rebuilt_size()) + "\n";
    {
        std::ifstream in(stamp, std::ios::binary);
        const std::string have((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto now = std::filesystem::file_size(file, ec);
        if (!ec && now == r.rebuilt_size() && have == want && !vise::mod_package::is_link_or_reparse_point(file)) {
            emit_log(run, 0,
                     tag + std::string(name) + " rebuilt with " + with + ", kept from an earlier start (" +
                         std::to_string(now) + " bytes)");
            return true;
        }
    }
    // Written again: the old copy goes first, so its room counts as free.
    remove_rebuilt(run, name);
    std::filesystem::create_directories(file.parent_path(), ec);
    if (const auto room = std::filesystem::space(file.parent_path(), ec); !ec && room.available < r.rebuilt_size()) {
        return not_written("not enough free space for " + shown + " (" + std::to_string(r.rebuilt_size()) +
                           " bytes needed, " + std::to_string(room.available) + " free)");
    }
    std::filesystem::path tmp = file;
    tmp += ".tmp";
    try {
        rpf::write_rebuild(r, stock, tmp);
    } catch (const std::exception& ex) {
        std::filesystem::remove(tmp, ec);
        return not_written("cannot write " + shown + " (" + ex.what() + ")");
    }
    std::filesystem::rename(tmp, file, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return not_written("cannot write " + shown);
    }
    // Without its stamp, the next start writes it again.
    std::filesystem::create_directories(stamp.parent_path(), ec);
    {
        std::ofstream out(stamp, std::ios::binary | std::ios::trunc);
        out.write(want.data(), static_cast<std::streamsize>(want.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(stamp, ec);
        }
    }
    emit_log(run, 0,
             tag + std::string(name) + " rebuilt with " + with + " (" + std::to_string(r.rebuilt_size()) + " bytes)");
    return true;
}

// Every rebuilt archive of this run (ARCHIVE mode): the ones with tints or replaced entries
// written, the others removed. Returns the VISE_TABLE_MERGE_ARCHIVE_* bits of those written.
int32_t write_archives(const Run& run, std::unique_ptr<vise_vfs::rpf9::Title>& title,
                       const tmg::LoadReport& report) {
    int32_t written = 0;
    for (const RebuiltArchive& a : kRebuiltArchives) {
        const tmg::TintsBuild* tints = (a.name == "common.rpf" && report.tints) ? &*report.tints : nullptr;
        std::vector<const tmg::ReplacedEntry*> entries;
        for (const tmg::ReplacedEntry& r : report.replaced) {
            if (r.file == a.name) {
                entries.push_back(&r);
            }
        }
        if (tints == nullptr && entries.empty()) {
            if (!archives_linked(run)) {
                remove_rebuilt(run, a.name);
            }
            continue;
        }
        if (write_archive(run, title, a.name, tints, entries)) {
            written |= a.bit;
        }
    }
    return written;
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
    // The tints and common.rpf's replaced entries go in one rebuilt common.rpf, audio.rpf's
    // in a rebuilt audio.rpf.
    if (report.tints || !report.replaced.empty()) {
        out.tints_built = true;
        out.tints_hash = rebuild_hash(report);
    }
    if (run.tints_mode == VISE_TABLE_MERGE_TINTS_ARCHIVE && !run.tints_archive.empty()) {
        out.archives_written = write_archives(run, title, report);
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
    out_result->tints_archive_written = out.archives_written;
    out_result->tints_hash = out.tints_hash;
    return 1;
}
