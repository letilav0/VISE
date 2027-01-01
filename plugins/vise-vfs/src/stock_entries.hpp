#pragma once

// Stock entries under new keys (`packages/<id>/entries/entries.json`, schema
// `vise.stock_entries.v1`). Header-only, C++20, portable: a package names a stock entry of
// the title (by its key and the archive holding it) and a new key, and vise-vfs reads the
// entry from the player's own archives (rpf9.hpp, as the table merge does) and serves it as
// a new asset under that key (`addon/0x<16 hex>.<ext>`, see plugin_entry.cpp). A vehicle
// that reuses a stock model or sheet under its own key needs no copy of the title's bytes.

#include "table_merge.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace vise_vfs::stock_entries {

using table_merge::Bytes;

inline constexpr char kSchemaId[] = "vise.stock_entries.v1";
inline constexpr char kManifestName[] = "entries.json";
inline constexpr std::size_t kMaxManifestBytes = 1u << 20;
inline constexpr std::size_t kMaxItems = 256u;
// All entries served at once: the same budget as byte ranges.
inline constexpr std::uint64_t kMaxTotalBytes = 512ull << 20;

struct EntryDecl {
    std::uint64_t key = 0u;     // the new key
    std::string ext;            // the entry's file extension
    std::uint64_t from = 0u;    // the stock entry's key
    std::string file;           // the title archive holding it
    std::uint64_t nested = 0u;  // nested archive inside `file`, 0 for none
    std::size_t index = 0u;
};

struct ParseResult {
    bool ok = false;
    std::string error;
    std::vector<EntryDecl> entries;
};

[[nodiscard]] inline ParseResult parse_manifest(std::string_view text) {
    using JsonValue = table_merge::detail::JsonValue;
    ParseResult result;
    const auto fail = [&result](std::string message) {
        result.ok = false;
        result.error = std::move(message);
        result.entries.clear();
        return result;
    };
    if (text.size() > kMaxManifestBytes) {
        return fail("manifest larger than 1 MiB");
    }
    if (text.size() >= 3u && static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu && static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.remove_prefix(3u);
    }
    xml_patch::detail::JsonParser parser;
    parser.input = text;
    JsonValue root;
    if (!parser.parse_value(root, 0u)) {
        return fail(parser.error);
    }
    parser.skip_ws();
    if (parser.index != text.size()) {
        return fail("JSON: trailing characters");
    }
    if (root.type != JsonValue::Type::Object) {
        return fail("the manifest must be a JSON object");
    }
    std::string bad;
    if (!table_merge::detail::only_keys(root, {"schema", "description", "entries"}, bad)) {
        return fail("unknown key '" + bad + "'");
    }
    const JsonValue* schema = table_merge::detail::field(root, "schema");
    if (schema == nullptr || schema->type != JsonValue::Type::String || schema->text != kSchemaId) {
        return fail(std::string("schema must be \"") + kSchemaId + "\"");
    }
    if (const JsonValue* d = table_merge::detail::field(root, "description");
        d != nullptr && d->type != JsonValue::Type::String) {
        return fail("description: must be a string");
    }
    const JsonValue* entries = table_merge::detail::field(root, "entries");
    if (entries == nullptr || entries->type != JsonValue::Type::Array || entries->array.empty() ||
        entries->array.size() > kMaxItems) {
        return fail("entries: must be an array of 1 to 256 items");
    }
    std::string error;
    for (std::size_t i = 0; i < entries->array.size(); ++i) {
        const JsonValue& item = entries->array[i];
        const std::string where = "entries[" + std::to_string(i) + "]: ";
        if (item.type != JsonValue::Type::Object) {
            return fail(where + "must be an object");
        }
        if (!table_merge::detail::only_keys(item, {"key", "ext", "from", "file", "archive", "note"}, bad)) {
            return fail(where + "unknown key '" + bad + "'");
        }
        EntryDecl decl;
        decl.index = i;
        const JsonValue* key = table_merge::detail::field(item, "key");
        if (key == nullptr || key->type != JsonValue::Type::String ||
            !table_merge::parse_entry_number(key->text, decl.key)) {
            return fail(where + "key: must be \"0x\" and 16 hex digits");
        }
        const JsonValue* from = table_merge::detail::field(item, "from");
        if (from == nullptr || from->type != JsonValue::Type::String ||
            !table_merge::parse_entry_number(from->text, decl.from)) {
            return fail(where + "from: must be \"0x\" and 16 hex digits (the stock entry's key)");
        }
        if (decl.key == decl.from) {
            return fail(where + "key: another key than from");
        }
        const JsonValue* ext = table_merge::detail::field(item, "ext");
        if (ext == nullptr || ext->type != JsonValue::Type::String || !table_merge::valid_ext(ext->text)) {
            return fail(where + "ext: 1 to 8 lowercase letters or digits");
        }
        decl.ext = ext->text;
        const JsonValue* file = table_merge::detail::field(item, "file");
        if (file == nullptr || file->type != JsonValue::Type::String ||
            !table_merge::normalize_relative(file->text, decl.file, error)) {
            return fail(where + "file: the title archive holding the entry, e.g. \"levels.rpf\"" +
                        (file != nullptr && file->type == JsonValue::Type::String ? " (" + error + ")"
                                                                                  : std::string()));
        }
        if (!table_merge::detail::ends_with_rpf(decl.file)) {
            return fail(where + "file: must name an .rpf archive");
        }
        if (const JsonValue* archive = table_merge::detail::field(item, "archive"); archive != nullptr) {
            if (archive->type != JsonValue::Type::String ||
                !table_merge::parse_entry_number(archive->text, decl.nested)) {
                return fail(where + "archive: must be \"0x\" and 16 hex digits (the nested archive's key)");
            }
        }
        if (const JsonValue* note = table_merge::detail::field(item, "note");
            note != nullptr && note->type != JsonValue::Type::String) {
            return fail(where + "note: must be a string");
        }
        const bool twice = std::any_of(result.entries.begin(), result.entries.end(),
                                       [&decl](const EntryDecl& e) { return e.key == decl.key; });
        if (twice) {
            return fail(where + "key: given twice");
        }
        result.entries.push_back(std::move(decl));
    }
    result.ok = true;
    return result;
}

struct LoadReport {
    std::size_t manifests = 0u;
    std::size_t bad_manifests = 0u;
    std::size_t added = 0u;
    std::size_t skipped = 0u;
    std::uint64_t bytes = 0u;
    std::vector<std::string> messages;  // one per skip
    std::size_t dropped_messages = 0u;

    void note(std::string message) {
        if (messages.size() < table_merge::kMaxMessages) {
            messages.push_back(std::move(message));
        } else {
            ++dropped_messages;
        }
    }
};

// Reads `entries/entries.json` of every package in `packages` (package order, lowest
// first) and, for each entry, the stock entry `stock` reads from the title. A key given
// by an earlier package stays that package's: a later one is skipped with one message, as
// is an entry whose stock entry cannot be read or is of another type than `ext` says. A
// manifest that does not parse is skipped whole. Never writes.
[[nodiscard]] inline std::vector<table_merge::BuiltEntry> load(const std::vector<table_merge::PackageTables>& packages,
                                                               const table_merge::StockReader& stock,
                                                               LoadReport& report) {
    std::vector<table_merge::BuiltEntry> built;
    std::map<std::uint64_t, std::string> owner;  // new key -> package
    for (const table_merge::PackageTables& pkg : packages) {
        const std::filesystem::path manifest = pkg.dir / kManifestName;
        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::symlink_status(manifest, ec))) {
            continue;
        }
        ++report.manifests;
        Bytes raw;
        std::string why;
        if (!table_merge::detail::read_plain(manifest, kMaxManifestBytes, raw, why)) {
            ++report.bad_manifests;
            report.note(pkg.id + ": entries/entries.json is " + why + "; skipped");
            continue;
        }
        const ParseResult parsed =
            parse_manifest(std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()));
        if (!parsed.ok) {
            ++report.bad_manifests;
            report.note(pkg.id + ": entries/entries.json: " + parsed.error);
            continue;
        }
        for (const EntryDecl& e : parsed.entries) {
            const std::string where = pkg.id + " entries[" + std::to_string(e.index) + "] 0x" +
                                      table_merge::detail::hex64(e.key) + "." + e.ext;
            const auto skip = [&report, &where](const std::string& reason) {
                ++report.skipped;
                report.note(where + ": " + reason + "; skipped");
            };
            if (const auto it = owner.find(e.key); it != owner.end()) {
                skip("the key is " + it->second + "'s already");
                continue;
            }
            const table_merge::StockRef ref{e.file, e.nested, e.from};
            Bytes loose;
            std::string ext;
            std::string w;
            if (!stock || !stock(ref, loose, ext, w)) {
                skip("cannot read the stock entry 0x" + table_merge::detail::hex64(e.from) + " from " +
                     ref.describe() + " (" + (w.empty() ? std::string("no title archives") : w) + ")");
                continue;
            }
            if (ext != e.ext) {
                skip("the stock entry is " + (ext.empty() ? std::string("of a type with no extension") : "a ." + ext) +
                     " entry, not ." + e.ext);
                continue;
            }
            if (report.bytes + loose.size() > kMaxTotalBytes) {
                skip("past the 512 MiB budget of all entries");
                continue;
            }
            report.bytes += loose.size();
            owner.emplace(e.key, pkg.id);
            table_merge::BuiltEntry b;
            b.entry = e.key;
            b.ext = e.ext;
            b.bytes = std::move(loose);
            built.push_back(std::move(b));
            ++report.added;
        }
    }
    return built;
}

// One summary line, as `vise.log` shows it.
[[nodiscard]] inline std::string format_summary(const LoadReport& report, std::string_view label) {
    std::string line = "[vise-vfs] stock entries (" + std::string(label) + "): " + std::to_string(report.added) +
                       " added, " + std::to_string(report.skipped) + " skipped, " + std::to_string(report.bytes) +
                       " bytes from " + std::to_string(report.manifests) + " manifest(s)";
    if (report.bad_manifests > 0u) {
        line += ", " + std::to_string(report.bad_manifests) + " manifest(s) rejected";
    }
    return line;
}

}  // namespace vise_vfs::stock_entries
