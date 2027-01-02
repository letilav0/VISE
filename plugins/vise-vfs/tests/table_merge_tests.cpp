#include "stream_index.hpp"
#include "stock_entries.hpp"
#include "table_merge.hpp"

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#ifndef _WIN32
#include <sys/resource.h>
#endif

namespace tmg = vise_vfs::table_merge;
using tmg::Bytes;

namespace {

int g_passes = 0;
int g_failures = 0;

void check(bool cond, const char* msg) {
    if (cond) {
        ++g_passes;
    } else {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

template <typename F>
bool throws(F&& f) {
    try {
        f();
    } catch (const tmg::MergeError&) {
        return true;
    }
    return false;
}

void put32(Bytes& d, std::size_t at, std::uint32_t v) {
    if (d.size() < at + 4u) {
        d.resize(at + 4u, 0u);
    }
    for (std::size_t i = 0; i < 4u; ++i) {
        d[at + i] = static_cast<std::uint8_t>(v >> (8u * i));
    }
}

void put64(Bytes& d, std::size_t at, std::uint64_t v) {
    if (d.size() < at + 8u) {
        d.resize(at + 8u, 0u);
    }
    for (std::size_t i = 0; i < 8u; ++i) {
        d[at + i] = static_cast<std::uint8_t>(v >> (8u * i));
    }
}

void put16(Bytes& d, std::size_t at, std::uint16_t v) {
    if (d.size() < at + 2u) {
        d.resize(at + 2u, 0u);
    }
    d[at] = static_cast<std::uint8_t>(v);
    d[at + 1u] = static_cast<std::uint8_t>(v >> 8u);
}

std::uint32_t get32(const Bytes& d, std::size_t at) {
    std::uint32_t v = 0u;
    for (std::size_t i = 0; i < 4u; ++i) {
        v |= static_cast<std::uint32_t>(d[at + i]) << (8u * i);
    }
    return v;
}

std::uint64_t get64(const Bytes& d, std::size_t at) {
    std::uint64_t v = 0u;
    for (std::size_t i = 0; i < 8u; ++i) {
        v |= static_cast<std::uint64_t>(d[at + i]) << (8u * i);
    }
    return v;
}

std::uint16_t get16(const Bytes& d, std::size_t at) {
    return static_cast<std::uint16_t>(d[at] | (d[at + 1u] << 8u));
}

std::uint32_t get_be32(const Bytes& d, std::size_t at) {
    return (static_cast<std::uint32_t>(d[at]) << 24u) | (static_cast<std::uint32_t>(d[at + 1u]) << 16u) |
           (static_cast<std::uint32_t>(d[at + 2u]) << 8u) | static_cast<std::uint32_t>(d[at + 3u]);
}

Bytes text(std::string_view s) {
    return Bytes(s.begin(), s.end());
}

constexpr std::uint64_t B = tmg::reg::B;

// ---- S21DIFF1 ----

Bytes make_diff(const Bytes& stock, const std::vector<std::pair<std::uint32_t, Bytes>>& changes) {
    Bytes d = text("S21DIFF1");
    put64(d, 8u, stock.size());
    put64(d, 16u, tmg::fnv1a64(stock));
    put32(d, 24u, static_cast<std::uint32_t>(changes.size()));
    put32(d, 28u, 0u);
    for (const auto& [o, bytes] : changes) {
        const std::size_t at = d.size();
        put32(d, at, o);
        put32(d, at + 4u, static_cast<std::uint32_t>(bytes.size()));
        d.insert(d.end(), bytes.begin(), bytes.end());
    }
    return d;
}

void test_fnv_and_diff() {
    check(tmg::fnv1a64(Bytes{}) == 0xcbf29ce484222325ull, "fnv1a64 of nothing");
    check(tmg::fnv1a64(text("a")) == 0xaf63dc4c8601ec8cull, "fnv1a64 of a");
    const Bytes stock = text("0123456789abcdef");
    const Bytes d = make_diff(stock, {{2u, text("XY")}, {10u, text("Z")}});
    const Bytes out = tmg::diff_apply(d, stock);
    check(std::string(out.begin(), out.end()) == "01XY456789Zbcdef", "diff_apply copies the changes");

    Bytes other = stock;
    other[0] = '9';
    check(throws([&] { (void)tmg::diff_apply(d, other); }), "a diff against another entry is refused");
    Bytes shorter(stock.begin(), stock.end() - 1);
    check(throws([&] { (void)tmg::diff_apply(d, shorter); }), "a diff against another size is refused");
    const Bytes outside = make_diff(stock, {{15u, text("XY")}});
    check(throws([&] { (void)tmg::diff_apply(outside, stock); }), "a change past the end is refused");
    Bytes trailing = d;
    trailing.push_back(0u);
    check(throws([&] { (void)tmg::diff_apply(trailing, stock); }), "a diff of the wrong length is refused");
    check(throws([&] { (void)tmg::diff_apply(text("S21DIFF"), stock); }), "a cut-short diff is refused");

    // Two diffs on one entry: each checked against the stock bytes, the later one wins.
    const Bytes d2 = make_diff(stock, {{3u, text("QQ")}});
    Bytes cur = stock;
    tmg::diff_check(d, stock);
    tmg::diff_overlay(d, cur);
    tmg::diff_check(d2, stock);
    tmg::diff_overlay(d2, cur);
    check(std::string(cur.begin(), cur.end()) == "01XQQ56789Zbcdef", "layered diffs, later wins");
}

// ---- the register ----

constexpr std::uint32_t kRecType = 0x1234u;
constexpr std::uint32_t kDataType = 0x10u;

// A 64 KiB register: root (ROOT, 0x40), record list (7), two records (0x1234, 16 bytes,
// a pointer at +8), a data block (0x10); the block table in the hole after them; the
// schemas (ROOT: an array at +0x28; 0x1234: a pointer at +8) as the closing tables.
Bytes make_register() {
    Bytes d(65536u, 0u);
    put64(d, 8u, B + 0x60u);     // root head
    put64(d, 0x28u, B + 0x200u); // schemas
    put64(d, 0x38u, B + 0xE0u);  // block table
    put16(d, 0x48u, 2u);
    put16(d, 0x4cu, 4u);
    // root: two records, list in block 2
    put32(d, 0x60u + 0x28u, 2u);
    put32(d, 0x60u + 0x2cu, 2u);
    put64(d, 0x60u + 0x30u, 2u);
    // record list
    put64(d, 0xA0u, 3u);
    put64(d, 0xA8u, 3u | (16ull << 20u));
    // records: pointer to the data block
    put64(d, 0xB0u + 8u, 4u);
    put64(d, 0xC0u + 8u, 4u);
    std::memcpy(d.data() + 0xD0u, "STOCKDATA-------", 16u);
    // block table
    const std::uint32_t types[4] = {tmg::reg::ROOT, 7u, kRecType, kDataType};
    const std::uint32_t sizes[4] = {0x40u, 16u, 32u, 16u};
    const std::uint32_t addrs[4] = {0x60u, 0xA0u, 0xB0u, 0xD0u};
    for (std::size_t k = 0; k < 4u; ++k) {
        put32(d, 0xE0u + 16u * k, types[k]);
        put32(d, 0xE0u + 16u * k + 4u, sizes[k]);
        put64(d, 0xE0u + 16u * k + 8u, B + addrs[k]);
    }
    // schemas and their fields
    put32(d, 0x200u, tmg::reg::ROOT);
    put64(d, 0x210u, B + 0x240u);
    put32(d, 0x218u, 0x40u);
    put32(d, 0x21Cu, 1u << 16u);
    put32(d, 0x220u, kRecType);
    put64(d, 0x230u, B + 0x250u);
    put32(d, 0x238u, 16u);
    put32(d, 0x23Cu, 1u << 16u);
    put32(d, 0x240u, 0x1111u);
    put32(d, 0x244u, 0x28u);
    put32(d, 0x248u, 0x5cu);
    put32(d, 0x250u, 0x2222u);
    put32(d, 0x254u, 8u);
    put32(d, 0x258u, 7u);
    return d;
}

// One record (0x1234) whose pointer goes to the fragment's own data block (0x10).
Bytes make_fragment(std::string_view data16) {
    Bytes f = text("S21REG01");
    put32(f, 8u, 2u);   // types
    put32(f, 12u, 1u);  // records
    put32(f, 16u, 1u);  // fixups
    put32(f, 20u, 0u);
    put32(f, 24u, kRecType);
    put32(f, 28u, 16u);
    Bytes rec(16u, 0u);
    put64(rec, 8u, 2u);  // fragment block 2
    f.insert(f.end(), rec.begin(), rec.end());
    const std::size_t at = f.size();
    put32(f, at, kDataType);
    put32(f, at + 4u, 16u);
    f.insert(f.end(), data16.begin(), data16.end());
    const std::size_t r = f.size();
    put32(f, r, 0u);  // record: type block 0, offset 0
    put32(f, r + 4u, 0u);
    put32(f, r + 8u, 0u);  // fixup: block 0, offset 8
    put32(f, r + 12u, 8u);
    return f;
}

std::size_t loc(const Bytes& d, std::uint64_t v) {
    const auto r = tmg::reg::rows(d);
    return static_cast<std::size_t>(r[(v & 0xfffffu) - 1u].addr - B + (v >> 20u));
}

void test_register_merge() {
    const Bytes reg = make_register();
    check(tmg::reg::count(reg) == 2u, "stock register has two records");
    const auto frag = tmg::reg::fragment(make_fragment("CAR1DATA--------"));
    check(frag.types.size() == 2u && frag.recs.size() == 1u && frag.fix.size() == 1u, "fragment parses");

    Bytes merged;
    try {
        merged = tmg::reg::merge(reg, {make_fragment("CAR1DATA--------"), make_fragment("CAR2DATA--------")});
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "  merge: %s\n", ex.what());
    }
    check(merged.size() == 65536u, "merged register keeps its 64 KiB size");
    if (merged.size() != 65536u) {
        return;
    }
    check(tmg::reg::count(merged) == 4u, "merged register has four records");
    const auto rows = tmg::reg::rows(merged);
    check(rows.size() == 4u, "one block per type");
    check(rows[0].type == tmg::reg::ROOT && rows[1].type == 7u && rows[2].type == kRecType &&
              rows[3].type == kDataType,
          "blocks keep their order");
    check(rows[2].size == 64u && rows[3].size == 48u && rows[1].size == 32u, "added rows go to their type's block");
    const std::size_t root = static_cast<std::size_t>(get64(merged, 8u) - B);
    const std::size_t list = loc(merged, get64(merged, root + 0x30u));
    std::vector<std::string> data;
    for (std::size_t i = 0; i < 4u; ++i) {
        const std::size_t rec = loc(merged, get64(merged, list + 8u * i));
        const std::size_t at = loc(merged, get64(merged, rec + 8u));
        data.emplace_back(merged.begin() + static_cast<std::ptrdiff_t>(at),
                          merged.begin() + static_cast<std::ptrdiff_t>(at + 8u));
    }
    check(data == std::vector<std::string>{"STOCKDAT", "STOCKDAT", "CAR1DATA", "CAR2DATA"},
          "every record reaches its data through the rewritten pointers");
    const std::size_t schemas = static_cast<std::size_t>(get64(merged, 0x28u) - B);
    check(schemas % 16u == 0u && schemas >= 0x2000u, "closing tables moved to a page of their own");
    check(get64(merged, schemas + 0x10u) - B == schemas + 0x40u, "schema field pointer moved with them");

    check(throws([&] { (void)tmg::reg::merge(reg, {text("S21REG00")}); }), "a bad fragment is refused");
    Bytes unknown = make_fragment("CAR1DATA--------");
    put32(unknown, 24u, 0x9999u);
    check(throws([&] { tmg::reg::check_fragment(reg, unknown); }), "a type unknown to the register is refused");
    Bytes bad_fix = make_fragment("CAR1DATA--------");
    put32(bad_fix, bad_fix.size() - 4u, 12u);
    check(throws([&] { tmg::reg::check_fragment(reg, bad_fix); }), "a fixup outside the fragment is refused");
    check(!throws([&] { tmg::reg::check_fragment(reg, make_fragment("CAR1DATA--------")); }), "a good fragment passes");
    Bytes partial = make_fragment("CAR1DATA--------");
    put32(partial, 28u, 20u);
    partial.insert(partial.begin() + 48, 16u, std::uint8_t{0u});  // 4 bytes and the padding to 16
    check(throws([&] { tmg::reg::check_fragment(reg, partial); }), "a block of part of a struct is refused");
    Bytes far_ref = make_fragment("CAR1DATA--------");
    put64(far_ref, 40u, 2u | (16ull << 20u));
    check(throws([&] { tmg::reg::check_fragment(reg, far_ref); }), "a reference past its block's end is refused");
    put64(far_ref, 40u, 2u | (8ull << 20u));
    check(!throws([&] { tmg::reg::check_fragment(reg, far_ref); }), "a reference inside its block passes");
    Bytes far_block = make_fragment("CAR1DATA--------");
    put32(far_block, far_block.size() - 16u, 9u);
    check(throws([&] { tmg::reg::check_fragment(reg, far_block); }),
          "a record in a block the fragment lacks is refused");
    Bytes far_rec = make_fragment("CAR1DATA--------");
    put32(far_rec, far_rec.size() - 12u, 16u);
    check(throws([&] { tmg::reg::check_fragment(reg, far_rec); }), "a record past its block's end is refused");
    Bytes twice = make_fragment("CAR1DATA--------");
    put32(twice, 16u, 2u);
    put32(twice, twice.size(), 0u);  // fixup: block 0, offset 8, again
    put32(twice, twice.size(), 8u);
    check(throws([&] { tmg::reg::check_fragment(reg, twice); }), "a fixup given twice is refused");
    Bytes odd = reg;
    odd.resize(65536u + 16u);
    check(throws([&] { (void)tmg::reg::merge(odd, {}); }), "a register not a multiple of 64 KiB is refused");
}

// ---- the walk list ----

Bytes walk_entry(std::uint64_t name, std::uint64_t value) {
    Bytes e;
    put64(e, 0u, name);
    put64(e, 8u, value);
    return e;
}

Bytes make_walk() {
    Bytes d(0x200u, 0u);
    put64(d, 8u, B + 0x80u);
    put64(d, 0x28u, B + 0x100u);
    put64(d, 0x38u, B + 0xA0u);
    put16(d, 0x48u, 0u);
    put16(d, 0x4cu, 2u);
    const Bytes e1 = walk_entry(10u, 0xA1u);
    const Bytes e2 = walk_entry(30u, 0xA3u);
    std::copy(e1.begin(), e1.end(), d.begin() + 0x60);
    std::copy(e2.begin(), e2.end(), d.begin() + 0x70);
    put64(d, 0x80u, 1u);
    put64(d, 0x88u, 1u);
    put16(d, 0x90u, 2u);
    put16(d, 0x92u, 2u);
    put32(d, 0xA0u, 0x100u);
    put32(d, 0xA4u, 32u);
    put64(d, 0xA8u, B + 0x60u);
    put32(d, 0xB0u, 0x2bf76252u);
    put32(d, 0xB4u, 0x20u);
    put64(d, 0xB8u, B + 0x80u);
    std::fill(d.begin() + 0x100, d.begin() + 0x110, std::uint8_t{0xEEu});
    return d;
}

void test_walk_merge() {
    const Bytes walk = make_walk();
    check(tmg::reg::walk_merge(walk, {walk_entry(10u, 0xFFu)}) == walk, "a name it has already leaves it as is");
    Bytes out;
    try {
        out = tmg::reg::walk_merge(walk, {walk_entry(20u, 0xA2u), walk_entry(5u, 0xA0u)});
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "  walk_merge: %s\n", ex.what());
    }
    check(!out.empty() && out.size() % 16u == 0u, "walk list merged");
    if (out.empty()) {
        return;
    }
    const auto rows = tmg::reg::rows(out);
    check(rows.size() == 2u && rows[0].type == 0x100u && rows[0].size == 64u, "entries block holds four");
    const std::size_t root = static_cast<std::size_t>(rows[1].addr - B);
    check(get16(out, root + 16u) == 4u && get16(out, root + 18u) == 4u, "root count and capacity");
    const std::size_t at = loc(out, get64(out, root + 8u));
    check(at == static_cast<std::size_t>(rows[0].addr - B), "root points at the entries");
    std::vector<std::uint64_t> names;
    for (std::size_t i = 0; i < 4u; ++i) {
        names.push_back(get64(out, at + 16u * i));
    }
    check(names == std::vector<std::uint64_t>{5u, 10u, 20u, 30u}, "entries sorted by name");
    check(out[static_cast<std::size_t>(get64(out, 0x28u) - B)] == 0xEEu, "closing tables kept");
    check(throws([&] { (void)tmg::reg::walk_merge(walk, {Bytes(15u, 0u)}); }), "a walk entry is 16 bytes");
}

// ---- clones ----

constexpr std::uint32_t kInner = 0x7777u;
constexpr std::uint32_t kEnum = 0x8888u;
constexpr std::uint32_t kVc = 0x9999u;  // the hashes this test names its schema's other fields by

std::uint32_t jo(std::string_view s) {
    return tmg::vc::joaat(s);
}

std::uint64_t key64(std::string_view s) {
    return vise_vfs::stem_hash64(s);
}

// A register reference: offset << 20 | block, 1-based.
std::uint64_t ref1(std::size_t block, std::size_t offset) {
    return static_cast<std::uint64_t>(block) | (static_cast<std::uint64_t>(offset) << 20u);
}

// A 64 KiB register with two vehicles, "akane" and "other": their groups, appearances
// (two and one), presets, models (name, dependency keys, handling id, a class enum), the
// schemas of those rows as the title's register has them, and one enum.
Bytes make_vehicle_register() {
    Bytes d(65536u, 0u);
    // blocks: 1 root, 2 records, 3 groups, 4 appearances, 5 presets, 6 models, 7 names, 8 keys
    const std::uint32_t types[8] = {tmg::reg::ROOT, 7u, tmg::reg::kGroup, tmg::reg::kAppearance,
                                    tmg::reg::kPreset, tmg::reg::kModel, tmg::reg::kStrings, tmg::reg::kKeys};
    const std::uint32_t sizes[8] = {0x40u, 72u, 416u, 432u, 480u, 2304u, 12u, 32u};
    const std::uint32_t addrs[8] = {0x60u, 0xA0u, 0xF0u, 0x290u, 0x440u, 0x620u, 0xF20u, 0xF30u};
    put64(d, 8u, B + 0x60u);      // root head
    put64(d, 0x28u, B + 0x2000u); // schemas
    put64(d, 0x30u, B + 0x20C0u); // enums
    put64(d, 0x38u, B + 0xF50u);  // block table
    put16(d, 0x48u, 6u);
    put16(d, 0x4au, 1u);
    put16(d, 0x4cu, 8u);
    for (std::size_t k = 0; k < 8u; ++k) {
        put32(d, 0xF50u + 16u * k, types[k]);
        put32(d, 0xF50u + 16u * k + 4u, sizes[k]);
        put64(d, 0xF50u + 16u * k + 8u, B + addrs[k]);
    }
    // root: nine records, their list in block 2
    put32(d, 0x60u + 0x28u, 9u);
    put32(d, 0x60u + 0x2cu, 9u);
    put64(d, 0x60u + 0x30u, 2u);
    const std::uint64_t records[9] = {ref1(3u, 0u),   ref1(3u, 208u), ref1(4u, 0u),    ref1(4u, 144u), ref1(4u, 288u),
                                      ref1(5u, 0u),   ref1(5u, 240u), ref1(6u, 0u),    ref1(6u, 1152u)};
    for (std::size_t k = 0; k < 9u; ++k) {
        put64(d, 0xA0u + 8u * k, records[k]);
    }
    // groups: family key, model key
    put32(d, 0xF0u + 8u, 0xF0000001u);
    put64(d, 0xF0u + 24u, key64("akane"));
    put32(d, 0xF0u + 208u + 8u, 0xF0000002u);
    put64(d, 0xF0u + 208u + 24u, key64("other"));
    // appearances: key, family, handling id; two of akane, one of other
    const std::uint32_t app[3][3] = {{0xA0000001u, 0xF0000001u, jo("akane")},
                                     {0xA0000002u, 0xF0000001u, jo("akane")},
                                     {0xA0000003u, 0xF0000002u, jo("other")}};
    for (std::size_t k = 0; k < 3u; ++k) {
        put32(d, 0x290u + 144u * k + 8u, app[k][0]);
        put32(d, 0x290u + 144u * k + 16u, app[k][1]);
        put32(d, 0x290u + 144u * k + 20u, app[k][2]);
        put32(d, 0x290u + 144u * k + 28u, 2001u);  // year
    }
    // presets: key, family, handling id, model key, parent
    put32(d, 0x440u + 8u, 0xB0000001u);
    put32(d, 0x440u + 12u, 0xF0000001u);
    put32(d, 0x440u + 16u, jo("akane"));
    put64(d, 0x440u + 24u, key64("akane"));
    put32(d, 0x440u + 124u, 0xB0000001u);
    put32(d, 0x440u + 240u + 8u, 0xB0000002u);
    put32(d, 0x440u + 240u + 12u, 0xF0000002u);
    put32(d, 0x440u + 240u + 16u, jo("other"));
    put64(d, 0x440u + 240u + 24u, key64("other"));
    // models: name, dependency arrays { capacity, count, reference }, handling id, class
    const std::size_t m0 = 0x620u;
    const std::size_t m1 = 0x620u + 1152u;
    put64(d, m0 + 8u, ref1(7u, 0u));
    put32(d, m0 + 64u, 2u);
    put32(d, m0 + 68u, 2u);
    put64(d, m0 + 72u, ref1(8u, 0u));
    put32(d, m0 + 80u, 1u);
    put32(d, m0 + 84u, 1u);
    put64(d, m0 + 88u, ref1(8u, 8u));
    put32(d, m0 + 128u, 1u);
    put32(d, m0 + 132u, 1u);
    put64(d, m0 + 136u, ref1(8u, 12u));
    put32(d, m0 + 172u, jo("akane"));
    put32(d, m0 + 176u, 5u);
    put64(d, m1 + 8u, ref1(7u, 6u));
    put32(d, m1 + 64u, 1u);
    put32(d, m1 + 68u, 1u);
    put64(d, m1 + 72u, ref1(8u, 16u));
    put32(d, m1 + 172u, jo("other"));
    std::memcpy(d.data() + 0xF20u, "akane\0other\0", 12u);
    put32(d, 0xF30u, jo("akane/vehicleinfostr"));
    put32(d, 0xF34u, jo("akane/hullinfo"));
    put32(d, 0xF38u, jo("akane/handlinginfo"));
    put32(d, 0xF3Cu, 0x11111111u);
    put32(d, 0xF40u, jo("other/vehicleinfostr"));
    put32(d, 0xF44u, 0x22222222u);  // keys of no model, to the block's end
    put32(d, 0xF48u, 0x33333333u);
    put32(d, 0xF4Cu, 0x44444444u);
    // schemas: { type, ..., +16 fields, +24 size, +30 field count }; fields { name, offset, type, extra }
    struct Field {
        std::uint32_t name, offset, type, extra;
    };
    const std::vector<Field> root_f{{0x1111u, 0x28u, 0x5cu, 0u}};
    const std::vector<Field> group_f{{kVc + 1u, 8u, 0x4au, 0u}, {kVc + 2u, 24u, 0x54fu, 0u}};
    const std::vector<Field> app_f{{kVc + 1u, 8u, 0x4au, 0u},
                                   {kVc + 3u, 16u, 0x4au, 0u},
                                   {kVc + 4u, 20u, 0x4au, 0u},
                                   {tmg::detail::joaat_exact("paint"), 24u, 0x15u, 0u},
                                   {tmg::detail::joaat_exact("year"), 28u, 0x14u, 0u}};
    const std::vector<Field> preset_f{{kVc + 1u, 8u, 0x4au, 0u},
                                      {kVc + 3u, 12u, 0x4au, 0u},
                                      {kVc + 4u, 16u, 0x4au, 0u},
                                      {kVc + 2u, 24u, 0x54fu, 0u},
                                      {kVc + 5u, 124u, 0x4au, 0u},
                                      {tmg::detail::joaat_exact("year"), 32u, 0x14u, 0u}};
    const std::vector<Field> model_f{{0x100u, 0u, 0x4au, 0u},
                                     {kVc + 6u, 8u, 0x42u, 0u},
                                     {kVc + 7u, 64u, 0x5cu, 0u},
                                     {kVc + 8u, 80u, 0x5cu, 0u},
                                     {kVc + 9u, 96u, 0x5cu, 0u},
                                     {kVc + 10u, 120u, 0x05u, kInner},
                                     {kVc + 4u, 172u, 0x4au, 0u},
                                     {tmg::detail::joaat_exact("vehicleClass"), 176u, 0x62u, kEnum},
                                     {tmg::detail::joaat_exact("mass"), 392u, 0x21u, 0u},
                                     {tmg::detail::joaat_exact("engineKey"), 400u, 0x54fu, 0u}};
    const std::vector<Field> inner_f{{0x100u, 0u, 0x4au, 0u},
                                     {tmg::detail::joaat_exact("scale"), 4u, 0x21u, 0u},
                                     {kVc + 11u, 8u, 0x5cu, 0u},
                                     {kVc + 12u, 24u, 0x5cu, 0u}};
    struct Schema {
        std::uint32_t type;
        std::uint32_t size;
        const std::vector<Field>* fields;
    };
    const Schema schemas[6] = {{tmg::reg::ROOT, 0x40u, &root_f},        {tmg::reg::kGroup, 208u, &group_f},
                               {tmg::reg::kAppearance, 144u, &app_f},    {tmg::reg::kPreset, 240u, &preset_f},
                               {tmg::reg::kModel, 1152u, &model_f},      {kInner, 40u, &inner_f}};
    std::size_t at = 0x2100u;
    for (std::size_t k = 0; k < 6u; ++k) {
        const std::size_t row = 0x2000u + 32u * k;
        put32(d, row, schemas[k].type);
        put64(d, row + 16u, B + at);
        put32(d, row + 24u, schemas[k].size);
        put32(d, row + 28u, static_cast<std::uint32_t>(schemas[k].fields->size()) << 16u);
        for (const Field& f : *schemas[k].fields) {
            put32(d, at, f.name);
            put32(d, at + 4u, f.offset);
            put32(d, at + 8u, f.type);
            put32(d, at + 12u, f.extra);
            at += 16u;
        }
    }
    // one enum: { tag, +8 entries, +16 count }; entries { value, +8 name }
    put32(d, 0x20C0u, kEnum);
    put64(d, 0x20C8u, B + at);
    put16(d, 0x20D0u, 2u);
    put32(d, at, 3u);
    put32(d, at + 8u, tmg::detail::joaat_exact("VC_COMPACT"));
    put32(d, at + 16u, 5u);
    put32(d, at + 24u, tmg::detail::joaat_exact("VC_SPORT"));
    return d;
}

// The offsets of every row of `type` in `d`.
std::vector<std::size_t> rows_of(const Bytes& d, std::uint32_t type, std::size_t size) {
    std::vector<std::size_t> out;
    for (const auto& r : tmg::reg::rows(d)) {
        if (r.type == type) {
            for (std::size_t k = 0; k + size <= r.size; k += size) {
                out.push_back(static_cast<std::size_t>(r.addr - B) + k);
            }
        }
    }
    return out;
}

std::string name_at(const Bytes& d, std::uint64_t v) {
    const std::size_t at = loc(d, v);
    return std::string(reinterpret_cast<const char*>(d.data() + at));
}

tmg::CloneSpec golf_spec() {
    tmg::CloneSpec spec;
    spec.from = "akane";
    spec.as = "golfgti";
    tmg::SetValue cls;
    cls.name = "VC_COMPACT";
    tmg::SetValue paint;
    paint.type = tmg::SetValue::Type::Rgb;
    paint.rgb = {10u, 20u, 30u};
    tmg::SetValue year;
    year.type = tmg::SetValue::Type::Number;
    year.number = 1983;
    spec.set = {{"vehicleClass", cls}, {"paint", paint}, {"year", year}};
    spec.sheets = {"vehicleinfostr", "handlinginfo"};
    return spec;
}

void test_register_clone() {
    const Bytes reg = make_vehicle_register();
    check(tmg::reg::count(reg) == 9u, "the vehicle register has nine records");
    std::set<std::uint32_t> reserved;
    Bytes frag;
    Bytes merged;
    try {
        frag = tmg::reg::clone_fragment(reg, golf_spec(), reserved);
        tmg::reg::check_fragment(reg, frag);
        merged = tmg::reg::merge(reg, {frag});
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "  clone: %s\n", ex.what());
    }
    check(merged.size() == 65536u, "the cloned rows merge into the register");
    if (merged.size() != 65536u) {
        return;
    }
    check(reserved.size() == 4u, "four new keys: the family, two appearances, a preset");
    check(tmg::reg::count(merged) == 14u, "five records added: two appearances, a preset, a group, a model");

    // The new model: its name, class, handling id and dependency keys.
    std::optional<std::size_t> model;
    for (const std::size_t m : rows_of(merged, tmg::reg::kModel, 1152u)) {
        if (name_at(merged, get64(merged, m + 8u)) == "golfgti") {
            model = m;
        }
    }
    check(model.has_value(), "a model named golfgti");
    if (!model) {
        return;
    }
    check(get32(merged, *model + 176u) == 3u, "set: vehicleClass is VC_COMPACT's value");
    check(get32(merged, *model + 172u) == jo("golfgti"), "sheets handlinginfo: the model's handling id");
    const std::size_t keys = loc(merged, get64(merged, *model + 72u));
    check(get32(merged, keys) == jo("golfgti_vehicleinfostr") && get32(merged, keys + 4u) == jo("akane/hullinfo"),
          "its vehicleinfostr is its own, its hullinfo the donor's");
    check(get32(merged, loc(merged, get64(merged, *model + 88u))) == jo("golfgti_handlinginfo"),
          "its handlinginfo is its own");
    check(get32(merged, loc(merged, get64(merged, *model + 136u))) == 0x11111111u,
          "the array in the inner structure is copied");
    check(get32(merged, *model + 96u) == 0u && get64(merged, *model + 104u) == 0u, "an empty array stays empty");

    // The new group, appearances and preset.
    std::optional<std::uint32_t> family;
    for (const std::size_t g : rows_of(merged, tmg::reg::kGroup, 208u)) {
        if (get64(merged, g + 24u) == key64("golfgti")) {
            family = get32(merged, g + 8u);
        }
    }
    check(family.has_value() && reserved.count(*family) == 1u, "a group of golfgti with a new family key");
    if (!family) {
        return;
    }
    std::size_t apps = 0u;
    for (const std::size_t a : rows_of(merged, tmg::reg::kAppearance, 144u)) {
        if (get32(merged, a + 16u) != *family) {
            continue;
        }
        ++apps;
        check(reserved.count(get32(merged, a + 8u)) == 1u && get32(merged, a + 20u) == jo("golfgti") &&
                  merged[a + 24u] == 10u && merged[a + 25u] == 20u && merged[a + 26u] == 30u &&
                  get32(merged, a + 28u) == 1983u,
              "an appearance with a new key, handling id, paint and year");
    }
    check(apps == 2u, "both appearances of the donor's family are copied");
    std::size_t presets = 0u;
    for (const std::size_t p : rows_of(merged, tmg::reg::kPreset, 240u)) {
        if (get32(merged, p + 12u) != *family) {
            continue;
        }
        ++presets;
        check(get64(merged, p + 24u) == key64("golfgti") && get32(merged, p + 16u) == jo("golfgti") &&
                  get32(merged, p + 124u) == get32(merged, p + 8u) && reserved.count(get32(merged, p + 8u)) == 1u,
              "the preset with the model key, handling id and its parent renamed");
    }
    check(presets == 1u, "the donor's preset is copied");
    // The donor is left as it was.
    bool donor = false;
    for (const std::size_t m : rows_of(merged, tmg::reg::kModel, 1152u)) {
        if (name_at(merged, get64(merged, m + 8u)) == "akane") {
            donor = get32(merged, m + 172u) == jo("akane") && get32(merged, m + 176u) == 5u &&
                    get32(merged, loc(merged, get64(merged, m + 72u))) == jo("akane/vehicleinfostr");
        }
    }
    check(donor, "the donor's model is unchanged");

    // A second clone takes other keys; refusals.
    tmg::CloneSpec second = golf_spec();
    second.as = "golf2";
    std::set<std::uint32_t> more = reserved;
    check(!throws([&] { (void)tmg::reg::clone_fragment(reg, second, more); }) && more.size() == 8u,
          "a second clone takes four keys of its own");
    tmg::CloneSpec plain;
    plain.from = "akane";
    plain.as = "plain";
    Bytes plain_frag;
    check(!throws([&] { plain_frag = tmg::reg::clone_fragment(reg, plain, reserved); }) && !plain_frag.empty(),
          "a clone with no set and no sheets");
    const auto refused = [&reg](tmg::CloneSpec spec, const char* msg) {
        std::set<std::uint32_t> r;
        check(throws([&] { (void)tmg::reg::clone_fragment(reg, spec, r); }) && r.empty(), msg);
    };
    tmg::CloneSpec bad = plain;
    bad.from = "nope";
    refused(bad, "a donor the register lacks");
    bad = plain;
    bad.as = "other";
    refused(bad, "a name the register has");
    bad = golf_spec();
    bad.set.emplace_back("noSuchField", tmg::SetValue{});
    refused(bad, "a field neither row has");
    bad = golf_spec();
    bad.set[0].second.name = "VC_NOPE";
    refused(bad, "an enum entry the enum lacks");
    bad = golf_spec();
    bad.set[2].second.type = tmg::SetValue::Type::Name;
    refused(bad, "a name for a number field");
    bad = plain;
    bad.sheets = {"vehicleinfostr"};
    bad.from = "other";
    check(!throws([&] {
              std::set<std::uint32_t> r;
              (void)tmg::reg::clone_fragment(reg, bad, r);
          }),
          "other's vehicleinfostr is found");
    bad.sheets = {"hullinfo"};
    refused(bad, "a sheet the donor's model does not name");
    bad = plain;
    tmg::SetValue stock_key;
    stock_key.name = "0xf0000001";
    bad.set.emplace_back("0x0000999a", stock_key);
    refused(bad, "a set of a key the clone writes itself");
    // A name a package's own fragment adds is taken: `context` is the register with it.
    const Bytes context = tmg::reg::merge(reg, {plain_frag});
    check(throws([&] {
              std::set<std::uint32_t> r;
              (void)tmg::reg::clone_fragment(reg, plain, r, context);
          }),
          "a name a package's own fragment adds is refused");
    tmg::CloneSpec beside = plain;
    beside.as = "beside";
    std::set<std::uint32_t> beside_keys;
    Bytes beside_frag;
    check(!throws([&] { beside_frag = tmg::reg::clone_fragment(reg, beside, beside_keys, context); }) &&
              !throws([&] { (void)tmg::reg::merge(context, {beside_frag}); }),
          "a clone beside a package's own fragment takes other keys");
    Bytes moved = reg;
    put32(moved, 0x2000u + 32u * 4u + 24u, 1160u);
    check(throws([&] {
              std::set<std::uint32_t> r;
              (void)tmg::reg::clone_fragment(moved, plain, r);
          }),
          "a register whose model rows have another size is refused");
}

float f32_at(const Bytes& d, std::size_t at) {
    const std::uint32_t bits = get32(d, at);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

std::uint32_t f32_bits(float f) {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

tmg::SetValue real(double v) {
    tmg::SetValue x;
    x.type = tmg::SetValue::Type::Real;
    x.real = v;
    return x;
}

tmg::SetValue whole(std::int64_t v) {
    tmg::SetValue x;
    x.type = tmg::SetValue::Type::Number;
    x.number = v;
    return x;
}

tmg::SetValue named(std::string v) {
    tmg::SetValue x;
    x.name = std::move(v);
    return x;
}

// `set` on floats, 64-bit keys, fields of an inline structure and the preset rows.
// ---- own body ----

struct TField {
    std::uint32_t name, offset, type, extra;
};
struct TSchema {
    std::uint32_t type, size;
    std::vector<TField> fields;
};

// A 64 KiB register of `blocks` (the first the root, the second its record list), laid out
// from 0x60 with the block table after them and the schemas at 0x8000.
Bytes build_register(const std::vector<std::pair<std::uint32_t, Bytes>>& blocks, const std::vector<TSchema>& schemas) {
    Bytes d(65536u, 0u);
    std::size_t at = 0x60u;
    std::vector<std::size_t> addrs;
    for (const auto& [type, data] : blocks) {
        addrs.push_back(at);
        std::copy(data.begin(), data.end(), d.begin() + static_cast<std::ptrdiff_t>(at));
        at += (data.size() + 15u) / 16u * 16u;
    }
    const std::size_t table = at;
    for (std::size_t k = 0; k < blocks.size(); ++k) {
        put32(d, table + 16u * k, blocks[k].first);
        put32(d, table + 16u * k + 4u, static_cast<std::uint32_t>(blocks[k].second.size()));
        put64(d, table + 16u * k + 8u, B + addrs[k]);
    }
    put64(d, 8u, B + addrs[0]);
    put64(d, 0x28u, B + 0x8000u);
    put64(d, 0x38u, B + table);
    put16(d, 0x48u, static_cast<std::uint16_t>(schemas.size()));
    put16(d, 0x4cu, static_cast<std::uint16_t>(blocks.size()));
    std::size_t fields = 0x8000u + 32u * schemas.size();
    for (std::size_t k = 0; k < schemas.size(); ++k) {
        const std::size_t row = 0x8000u + 32u * k;
        put32(d, row, schemas[k].type);
        put64(d, row + 16u, B + fields);
        put32(d, row + 24u, schemas[k].size);
        put32(d, row + 28u, static_cast<std::uint32_t>(schemas[k].fields.size()) << 16u);
        for (const TField& f : schemas[k].fields) {
            put32(d, fields, f.name);
            put32(d, fields + 4u, f.offset);
            put32(d, fields + 8u, f.type);
            put32(d, fields + 12u, f.extra);
            fields += 16u;
        }
    }
    return d;
}

std::uint32_t fx(std::string_view s) {
    return tmg::detail::joaat_exact(s);
}

void put_array(Bytes& row, std::size_t at, std::uint32_t n, std::uint64_t ref) {
    put32(row, at, n);
    put32(row, at + 4u, n);
    put64(row, at + 8u, ref);
}

// Visual, part and preset keys of the body register.
constexpr std::uint32_t kV1 = 0xC0000001u;  // akane's body
constexpr std::uint32_t kV2 = 0xC0000002u;  // akane_spoiler, on the body part
constexpr std::uint32_t kV3 = 0xC0000003u;  // akane_roof
constexpr std::uint32_t kV4 = 0xC0000004u;  // akane_plate
constexpr std::uint32_t kV5 = 0xC0000005u;  // other's body
constexpr std::uint32_t kP1 = 0xD0000001u;  // body part: V1, V2
constexpr std::uint32_t kP2 = 0xD0000002u;  // roof: V3
constexpr std::uint32_t kP3 = 0xD0000003u;  // plate: V4
constexpr std::uint32_t kP4 = 0xD0000004u;  // other's body part: V5

// Two vehicles with body visuals, parts and preset choices. akane: appearances A1 (P1, P3)
// and A2 (P1, P2, P3); presets B1 (chooses P1, roof P2 or nothing, plate P3), B2 (roof P2
// only), B3 (chooses P1, parent B2), B5 (roof only, its own parent). other: P4, one preset
// with no choices. The weighted parts hold { null, 100 } first.
Bytes make_body_register(bool with_null = true) {
    const std::uint32_t body = jo("body");
    const std::uint32_t roof = jo("roof");
    const std::uint32_t plate = jo("plate");
    const std::uint32_t null = jo("null");
    const std::uint32_t full = f32_bits(100.0f);
    const std::uint32_t half = f32_bits(50.0f);
    // blocks: 1 root, 2 records, 3 groups, 4 appearances, 5 presets, 6 models, 7 names,
    // 8 keys, 9 visuals, 10 parts, 11 choices, 12 weights
    Bytes keys;
    for (const std::uint32_t k : {jo("akane/vehicleinfostr"), jo("akane/hullinfo"), jo("other/vehicleinfostr"),
                                  kV1, kV2, kV3, kV4, kV5, kP1, kP2, kP3, kP4, kP1, kP3, kP1, kP2, kP3, kP4}) {
        put32(keys, keys.size(), k);
    }
    // key offsets: 0 akane deps (2), 8 other deps, 12 P1 (2), 20 P2, 24 P3, 28 P4, 32 group akane (3),
    // 44 group other, 48 A1 (2), 56 A2 (3), 68 A3
    Bytes weights;
    for (const auto& [k, w] : std::vector<std::pair<std::uint32_t, std::uint32_t>>{
             {with_null ? null : 0x12345678u, full}, {kP1, full}, {kP2, half}, {null, half}, {kP3, full}, {kP2, full},
             {kP1, full}}) {
        const std::size_t at = weights.size();
        put32(weights, at, k);
        put32(weights, at + 4u, w);
    }
    // weight offsets: 0 nothing, 8 P1, 16 P2 or nothing (2), 32 P3, 40 P2, 48 P1
    Bytes choices(320u, 0u);
    const std::pair<std::uint32_t, std::pair<std::uint32_t, std::size_t>> picks[5] = {
        {body, {1u, 8u}}, {roof, {2u, 16u}}, {plate, {1u, 32u}}, {roof, {1u, 40u}}, {body, {1u, 48u}}};
    for (std::size_t j = 0; j < 5u; ++j) {
        put32(choices, 64u * j, picks[j].first);
        put_array(choices, 64u * j + 8u, picks[j].second.first, ref1(12u, picks[j].second.second));
    }
    // choice offsets: 0 B1 (3), 192 B2, 256 B3
    Bytes visuals(240u, 0u);
    const std::pair<std::uint32_t, const char*> vis[5] = {
        {kV1, "akane"}, {kV2, "akane_spoiler"}, {kV3, "akane_roof"}, {kV4, "akane_plate"}, {kV5, "other"}};
    for (std::size_t k = 0; k < 5u; ++k) {
        put32(visuals, 48u * k + 8u, vis[k].first);
        put64(visuals, 48u * k + 32u, key64(vis[k].second));
    }
    Bytes parts(288u, 0u);
    const std::uint32_t part_keys[4] = {kP1, kP2, kP3, kP4};
    const std::uint32_t part_slots[4] = {body, roof, plate, body};
    const std::pair<std::uint32_t, std::size_t> part_elements[4] = {{2u, 12u}, {1u, 20u}, {1u, 24u}, {1u, 28u}};
    for (std::size_t k = 0; k < 4u; ++k) {
        put32(parts, 72u * k + 8u, part_keys[k]);
        put32(parts, 72u * k + 12u, part_slots[k]);
        put_array(parts, 72u * k + 32u, part_elements[k].first, ref1(8u, part_elements[k].second));
    }
    Bytes groups(416u, 0u);
    put32(groups, 8u, 0xF0000001u);
    put64(groups, 24u, key64("akane"));
    put_array(groups, 40u, 3u, ref1(8u, 32u));
    put32(groups, 208u + 8u, 0xF0000002u);
    put64(groups, 208u + 24u, key64("other"));
    put_array(groups, 208u + 40u, 1u, ref1(8u, 44u));
    Bytes apps(432u, 0u);
    const std::uint32_t app_keys[3] = {0xA0000001u, 0xA0000002u, 0xA0000003u};
    const std::uint32_t app_families[3] = {0xF0000001u, 0xF0000001u, 0xF0000002u};
    const std::pair<std::uint32_t, std::size_t> installed[3] = {{2u, 48u}, {3u, 56u}, {1u, 68u}};
    for (std::size_t k = 0; k < 3u; ++k) {
        put32(apps, 144u * k + 8u, app_keys[k]);
        put32(apps, 144u * k + 16u, app_families[k]);
        put32(apps, 144u * k + 20u, k < 2u ? jo("akane") : jo("other"));
        put_array(apps, 144u * k + 32u, installed[k].first, ref1(8u, installed[k].second));
    }
    Bytes presets(1200u, 0u);
    struct P {
        std::uint32_t key, family, parent, n;
        std::size_t at;
        const char* model;
    };
    const P ps[5] = {{0xB0000001u, 0xF0000001u, 0xB0000001u, 3u, 0u, "akane"},
                     {0xB0000002u, 0xF0000001u, 0xB0000002u, 1u, 192u, "akane"},
                     {0xB0000003u, 0xF0000001u, 0xB0000002u, 1u, 256u, "akane"},
                     {0xB0000005u, 0xF0000001u, 0xB0000005u, 1u, 192u, "akane"},
                     {0xB0000004u, 0xF0000002u, 0xB0000004u, 0u, 0u, "other"}};
    for (std::size_t k = 0; k < 5u; ++k) {
        const std::size_t o = 240u * k;
        put32(presets, o + 8u, ps[k].key);
        put32(presets, o + 12u, ps[k].family);
        put32(presets, o + 16u, jo(ps[k].model));
        put64(presets, o + 24u, key64(ps[k].model));
        put32(presets, o + 124u, ps[k].parent);
        if (ps[k].n != 0u) {
            put_array(presets, o + 48u, ps[k].n, ref1(11u, ps[k].at));
        }
    }
    Bytes models(2304u, 0u);
    put64(models, 8u, ref1(7u, 0u));
    put_array(models, 64u, 2u, ref1(8u, 0u));
    put32(models, 172u, jo("akane"));
    put64(models, 1152u + 8u, ref1(7u, 6u));
    put_array(models, 1152u + 64u, 1u, ref1(8u, 8u));
    put32(models, 1152u + 172u, jo("other"));
    const Bytes names = text(std::string_view("akane\0other\0", 12u));
    // records: 2 groups, 3 appearances, 5 presets, 2 models, 5 visuals, 4 parts
    Bytes records;
    const auto record = [&records](std::size_t block, std::size_t count, std::size_t size) {
        for (std::size_t k = 0; k < count; ++k) {
            put64(records, records.size(), ref1(block, size * k));
        }
    };
    record(3u, 2u, 208u);
    record(4u, 3u, 144u);
    record(5u, 5u, 240u);
    record(6u, 2u, 1152u);
    record(9u, 5u, 48u);
    record(10u, 4u, 72u);
    Bytes root(0x40u, 0u);
    put_array(root, 0x28u, static_cast<std::uint32_t>(records.size() / 8u), 2u);
    const std::uint32_t el = 0x100u;
    const std::vector<TSchema> schemas{
        {tmg::reg::ROOT, 0x40u, {{0x1111u, 0x28u, 0x5cu, 0u}}},
        {tmg::reg::kGroup, 208u, {{el, 0u, 0x4au, 0u}, {fx("key"), 8u, 0x4au, 0u}, {fx("model"), 24u, 0x54fu, 0u},
                                  {fx("parts"), 40u, 0x5cu, 0u}}},
        {tmg::reg::kAppearance, 144u, {{el, 0u, 0x4au, 0u}, {fx("key"), 8u, 0x4au, 0u}, {fx("family"), 16u, 0x4au, 0u},
                                       {fx("handling"), 20u, 0x4au, 0u}, {fx("paint"), 24u, 0x15u, 0u},
                                       {fx("parts"), 32u, 0x5cu, 0u}}},
        {tmg::reg::kPreset, 240u, {{el, 0u, 0x05u, tmg::reg::kChoice}, {fx("key"), 8u, 0x4au, 0u},
                                   {fx("family"), 12u, 0x4au, 0u}, {fx("handling"), 16u, 0x4au, 0u},
                                   {fx("model"), 24u, 0x54fu, 0u}, {fx("choices"), 48u, 0x5cu, 0u},
                                   {fx("parent"), 124u, 0x4au, 0u}}},
        {tmg::reg::kModel, 1152u, {{el, 0u, 0x4au, 0u}, {fx("name"), 8u, 0x42u, 0u}, {fx("d1"), 64u, 0x5cu, 0u},
                                   {fx("d2"), 80u, 0x5cu, 0u}, {fx("d3"), 96u, 0x5cu, 0u},
                                   {fx("inner"), 120u, 0x05u, kInner}, {fx("handling"), 172u, 0x4au, 0u}}},
        {kInner, 40u, {{el, 0u, 0x4au, 0u}, {fx("d4"), 8u, 0x5cu, 0u}, {fx("d5"), 24u, 0x5cu, 0u}}},
        {tmg::reg::kVisual, 48u, {{fx("key"), 8u, 0x4au, 0u}, {fx("model"), 32u, 0x54fu, 0u}}},
        {tmg::reg::kPart, 72u, {{el, 0u, 0x4au, 0u}, {fx("key"), 8u, 0x4au, 0u}, {fx("slot"), 12u, 0x4au, 0u},
                                {fx("elements"), 32u, 0x5cu, 0u}}},
        {tmg::reg::kChoice, 64u, {{el, 0u, 0x05u, tmg::reg::kWeight}, {fx("slot"), 0u, 0x4au, 0u},
                                  {fx("weights"), 8u, 0x5cu, 0u}}},
        {tmg::reg::kWeight, 8u, {{fx("part"), 0u, 0x4au, 0u}, {fx("weight"), 4u, 0x21u, 0u}}}};
    return build_register({{tmg::reg::ROOT, root},
                           {7u, records},
                           {tmg::reg::kGroup, groups},
                           {tmg::reg::kAppearance, apps},
                           {tmg::reg::kPreset, presets},
                           {tmg::reg::kModel, models},
                           {tmg::reg::kStrings, names},
                           {tmg::reg::kKeys, keys},
                           {tmg::reg::kVisual, visuals},
                           {tmg::reg::kPart, parts},
                           {tmg::reg::kChoice, choices},
                           {tmg::reg::kWeight, weights}},
                          schemas);
}

// The keys of the key array at `at` in `d`.
std::vector<std::uint32_t> keys_at(const Bytes& d, std::size_t at) {
    std::vector<std::uint32_t> out;
    const std::uint32_t n = get32(d, at + 4u);
    if (n == 0u) {
        return out;
    }
    const std::size_t a = loc(d, get64(d, at + 8u));
    for (std::uint32_t k = 0; k < n; ++k) {
        out.push_back(get32(d, a + 4u * k));
    }
    return out;
}

// The weighted parts (part, weight bits) of choice `j` of the preset at `p`.
std::vector<std::pair<std::uint32_t, std::uint32_t>> weights_of(const Bytes& d, std::size_t p, std::size_t j) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    const std::size_t c = loc(d, get64(d, p + 56u)) + 64u * j;
    const std::uint32_t n = get32(d, c + 12u);
    const std::size_t w = n == 0u ? 0u : loc(d, get64(d, c + 16u));
    for (std::uint32_t k = 0; k < n; ++k) {
        out.emplace_back(get32(d, w + 8u * k), get32(d, w + 8u * k + 4u));
    }
    return out;
}

void test_register_clone_body() {
    const Bytes reg = make_body_register();
    tmg::CloneSpec spec;
    spec.from = "akane";
    spec.as = "mycar";
    spec.body = tmg::BodySpec{{"akane_spoiler"}, {"plate"}, {"akane_roof"}};
    tmg::SetValue paint;
    paint.type = tmg::SetValue::Type::Rgb;
    paint.rgb = {1u, 2u, 3u};
    spec.set = {{"paint", paint}};
    std::set<std::uint32_t> reserved;
    Bytes merged;
    try {
        const Bytes frag = tmg::reg::clone_fragment(reg, spec, reserved);
        tmg::reg::check_fragment(reg, frag);
        merged = tmg::reg::merge(reg, {frag});
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "  body clone: %s\n", ex.what());
    }
    check(merged.size() == 65536u, "a clone with its own body merges into the register");
    if (merged.size() != 65536u) {
        return;
    }
    check(tmg::reg::count(merged) == 29u,
          "eight records added: a group, one appearance, three presets, a model, a body visual, a body part");
    check(reserved.size() == 7u, "seven new keys: family, appearance, three presets, visual, part");
    const std::uint32_t null = jo("null");
    const std::uint32_t full = f32_bits(100.0f);

    std::optional<std::uint32_t> visual;
    for (const std::size_t v : rows_of(merged, tmg::reg::kVisual, 48u)) {
        if (get64(merged, v + 32u) == key64("mycar")) {
            check(!visual.has_value(), "one body visual of mycar");
            visual = get32(merged, v + 8u);
        }
    }
    check(visual.has_value() && reserved.count(*visual) == 1u, "a body visual drawing mycar, with a new key");
    std::optional<std::uint32_t> part;
    for (const std::size_t p : rows_of(merged, tmg::reg::kPart, 72u)) {
        if (visual && keys_at(merged, p + 32u) == std::vector<std::uint32_t>{*visual}) {
            part = get32(merged, p + 8u);
            check(get32(merged, p + 12u) == jo("body"), "the body part keeps its slot");
        }
    }
    check(part.has_value() && reserved.count(*part) == 1u, "a body part of the new visual alone (the spoiler omitted)");
    if (!visual || !part) {
        return;
    }
    std::optional<std::uint32_t> family;
    for (const std::size_t g : rows_of(merged, tmg::reg::kGroup, 208u)) {
        if (get64(merged, g + 24u) == key64("mycar")) {
            family = get32(merged, g + 8u);
            check(keys_at(merged, g + 40u) == std::vector<std::uint32_t>{*part, kP2, kP3},
                  "the group's parts name the new body part");
        }
    }
    check(family.has_value(), "a group of mycar");
    if (!family) {
        return;
    }
    std::size_t apps = 0u;
    for (const std::size_t a : rows_of(merged, tmg::reg::kAppearance, 144u)) {
        if (get32(merged, a + 16u) == *family) {
            ++apps;
            check(keys_at(merged, a + 32u) == std::vector<std::uint32_t>{*part} && merged[a + 24u] == 1u &&
                      merged[a + 26u] == 3u,
                  "the appearance with the fewest other parts: the new body part, the plate cleared, painted");
        }
    }
    check(apps == 1u, "one appearance kept");
    std::map<std::uint32_t, std::size_t> presets;  // new key -> row
    for (const std::size_t p : rows_of(merged, tmg::reg::kPreset, 240u)) {
        if (get32(merged, p + 12u) == *family) {
            presets[get32(merged, p + 8u)] = p;
        }
    }
    check(presets.size() == 3u, "three presets kept: the two that choose the body, the parent of one");
    const auto pick = [](std::uint32_t part_key, std::uint32_t weight) {
        return std::vector<std::pair<std::uint32_t, std::uint32_t>>{{part_key, weight}};
    };
    // The copies of B1 (three choices), B3 (the body only) and B2 (the roof only, cleared).
    std::optional<std::uint32_t> b1;
    std::optional<std::uint32_t> b2;
    std::optional<std::uint32_t> b3;
    for (const auto& [k, p] : presets) {
        if (get32(merged, p + 52u) == 3u) {
            b1 = k;
        } else if (weights_of(merged, p, 0u) == pick(*part, full)) {
            b3 = k;
        } else if (weights_of(merged, p, 0u) == pick(null, full)) {
            b2 = k;
        }
    }
    check(b1 && b2 && b3, "the copies of B1, B2 (kept as B3's parent, its roof choice cleared) and B3");
    if (!b1 || !b2 || !b3) {
        return;
    }
    const std::size_t p1 = presets[*b1];
    check(get32(merged, p1 + 124u) == *b1, "B1's copy is its own parent");
    check(weights_of(merged, p1, 0u) == pick(*part, full), "B1's body choice names the new part");
    check(weights_of(merged, p1, 1u) == pick(null, full), "B1's roof choice (only cleared parts) is nothing");
    check(weights_of(merged, p1, 2u) == pick(null, full), "B1's plate choice (a cleared slot) is nothing");
    check(get32(merged, presets[*b3] + 124u) == *b2, "B3's copy names B2's copy as its parent");
    check(get32(merged, presets[*b2] + 124u) == *b2, "B2's copy is its own parent");
    // The donor is left as it was: each of its rows once, as it was.
    const auto once = [&merged](std::uint32_t type, std::size_t size, std::uint32_t key) -> std::optional<std::size_t> {
        std::vector<std::size_t> found;
        for (const std::size_t row : rows_of(merged, type, size)) {
            if (get32(merged, row + 8u) == key) {
                found.push_back(row);
            }
        }
        check(found.size() == 1u, "a donor row is there once");
        return found.size() == 1u ? std::optional<std::size_t>(found.front()) : std::nullopt;
    };
    const auto donor_parent = once(tmg::reg::kPreset, 240u, 0xB0000002u);
    check(donor_parent && weights_of(merged, *donor_parent, 0u) == pick(kP2, full),
          "the donor's B2 still chooses its roof");
    const auto donor_preset = once(tmg::reg::kPreset, 240u, 0xB0000001u);
    check(donor_preset && weights_of(merged, *donor_preset, 0u) == pick(kP1, full) &&
              weights_of(merged, *donor_preset, 2u) == pick(kP3, full),
          "the donor's preset still chooses its own body part and plate");
    const auto donor_app = once(tmg::reg::kAppearance, 144u, 0xA0000001u);
    check(donor_app && keys_at(merged, *donor_app + 32u) == std::vector<std::uint32_t>{kP1, kP3},
          "the donor's appearance unchanged");
    const auto donor_part = once(tmg::reg::kPart, 72u, kP1);
    check(donor_part && keys_at(merged, *donor_part + 32u) == std::vector<std::uint32_t>{kV1, kV2},
          "the donor's body part unchanged");
    const auto donor_visual = once(tmg::reg::kVisual, 48u, kV1);
    check(donor_visual && get64(merged, *donor_visual + 32u) == key64("akane"), "the donor's body visual unchanged");

    // Refusals.
    const auto refused = [](const Bytes& d, const tmg::CloneSpec& s, const char* msg) {
        std::set<std::uint32_t> r;
        check(throws([&] { (void)tmg::reg::clone_fragment(d, s, r); }) && r.empty(), msg);
    };
    tmg::CloneSpec bad = spec;
    bad.body = tmg::BodySpec{{"akane_roof"}, {}, {}};
    refused(reg, bad, "omit: a visual not on the body part");
    bad.body = tmg::BodySpec{{"nope"}, {}, {}};
    refused(reg, bad, "omit: a visual the register lacks");
    bad.body = tmg::BodySpec{{"akane"}, {}, {}};
    refused(reg, bad, "omit: the body visual itself");
    bad.body = tmg::BodySpec{{}, {}, {"nope"}};
    refused(reg, bad, "clear_visuals: a visual the register lacks");
    bad.body = tmg::BodySpec{{}, {"body"}, {}};
    refused(reg, bad, "clear_slots: the body part's slot");
    bad.body = tmg::BodySpec{};
    bad.from = "other";
    refused(reg, bad, "a donor with no preset that chooses its body part");
    bad = spec;
    refused(make_body_register(false), bad, "a choice to clear with no weighted part {null, 100}");
    bad.body = tmg::BodySpec{};
    std::set<std::uint32_t> r;
    check(!throws([&] { (void)tmg::reg::clone_fragment(make_body_register(false), bad, r); }),
          "nothing to clear needs no {null, 100}");
    tmg::CloneSpec plain = spec;
    plain.body.reset();
    r.clear();
    Bytes plain_frag;
    check(!throws([&] { plain_frag = tmg::reg::clone_fragment(reg, plain, r); }) &&
              tmg::reg::fragment(plain_frag).types.size() == 6u,
          "a clone without a body adds no body rows");
    // A package's own fragment with a visual drawing mycar: the name is taken.
    Bytes visual_frag = text("S21REG01");
    put32(visual_frag, 8u, 1u);   // blocks
    put32(visual_frag, 12u, 1u);  // records
    put32(visual_frag, 16u, 0u);  // fixups
    put32(visual_frag, 20u, 0u);
    put32(visual_frag, 24u, tmg::reg::kVisual);
    put32(visual_frag, 28u, 48u);
    Bytes visual_row(48u, 0u);
    put32(visual_row, 8u, 0xC00000FFu);
    put64(visual_row, 32u, key64("mycar"));
    visual_frag.insert(visual_frag.end(), visual_row.begin(), visual_row.end());
    put64(visual_frag, visual_frag.size(), 0u);  // record: block 0, offset 0
    Bytes with_visual;
    check(!throws([&] { with_visual = tmg::reg::merge(reg, {visual_frag}); }), "a fragment with a visual merges");
    r.clear();
    check(throws([&] { (void)tmg::reg::clone_fragment(reg, spec, r, with_visual); }) && r.empty(),
          "a body visual of that name in a package's own fragment is refused");
    Bytes old = make_vehicle_register();
    r.clear();
    const tmg::CloneSpec on_old{"akane", "mycar", {}, {}, tmg::BodySpec{}};
    check(throws([&] { (void)tmg::reg::clone_fragment(old, on_old, r); }),
          "a register without the body rows refuses a body");
}

void test_register_clone_typed_set() {
    const Bytes reg = make_vehicle_register();
    tmg::CloneSpec spec;
    spec.from = "akane";
    spec.as = "typed";
    char inner_hex[16];
    std::snprintf(inner_hex, sizeof inner_hex, "0x%08x", static_cast<unsigned>(kVc + 10u));
    const std::string inner = inner_hex;
    spec.set = {{"mass", real(1234.5)},
                {"engineKey", named("v8engine")},
                {inner + ".scale", whole(2)},
                {"year", whole(1983)},
                {"preset/year", whole(1999)}};
    Bytes merged;
    try {
        std::set<std::uint32_t> reserved;
        merged = tmg::reg::merge(reg, {tmg::reg::clone_fragment(reg, spec, reserved)});
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "  typed clone: %s\n", ex.what());
    }
    check(!merged.empty(), "a clone with typed sets merges");
    if (merged.empty()) {
        return;
    }
    std::optional<std::size_t> model;
    for (const std::size_t m : rows_of(merged, tmg::reg::kModel, 1152u)) {
        if (name_at(merged, get64(merged, m + 8u)) == "typed") {
            model = m;
        }
    }
    check(model.has_value() && f32_at(merged, *model + 392u) == 1234.5f && get64(merged, *model + 400u) == key64("v8engine") &&
              f32_at(merged, *model + 124u) == 2.0f,
          "set: a float, a 64-bit key (mm3 of the name) and a float of the inline structure");
    std::uint32_t family = 0u;
    for (const std::size_t g : rows_of(merged, tmg::reg::kGroup, 208u)) {
        if (get64(merged, g + 24u) == key64("typed")) {
            family = get32(merged, g + 8u);
        }
    }
    std::size_t presets = 0u;
    for (const std::size_t p : rows_of(merged, tmg::reg::kPreset, 240u)) {
        if (get32(merged, p + 12u) == family) {
            ++presets;
            check(get32(merged, p + 32u) == 1999u, "preset/year: set on the preset, not by the plain year");
        }
    }
    std::size_t apps = 0u;
    for (const std::size_t a : rows_of(merged, tmg::reg::kAppearance, 144u)) {
        if (get32(merged, a + 16u) == family) {
            ++apps;
            check(get32(merged, a + 28u) == 1983u, "year without a row: the appearances");
        }
    }
    check(presets == 1u && apps == 2u, "the clone's preset and appearances");
    for (const std::size_t p : rows_of(merged, tmg::reg::kPreset, 240u)) {
        if (get32(merged, p + 12u) == 0xF0000001u) {
            check(get32(merged, p + 32u) == 0u, "the donor's preset is unchanged");
        }
    }
    const auto with = [&](std::string name, tmg::SetValue v) {
        tmg::CloneSpec x;
        x.from = "akane";
        x.as = "typed2";
        x.set = {{std::move(name), std::move(v)}};
        return x;
    };
    const auto refused = [&reg](const tmg::CloneSpec& x, const char* msg) {
        std::set<std::uint32_t> r;
        check(throws([&] { (void)tmg::reg::clone_fragment(reg, x, r); }), msg);
    };
    std::set<std::uint32_t> r;
    Bytes exact;
    check(!throws([&] { exact = tmg::reg::clone_fragment(reg, with("engineKey", named("0x0123456789ABCDEF")), r); }),
          "a 64-bit key given as 0x and 16 hex digits");
    refused(with("mass", named("heavy")), "a name for a float");
    refused(with("mass", real(1e300)), "a float out of range");
    refused(with("engineKey", whole(5)), "a number for a 64-bit key");
    refused(with("year", real(1.5)), "a fraction for a 32-bit whole number");
    refused(with("year.x", whole(1)), "a path through a field that is not a structure");
    refused(with(inner + ".nope", whole(1)), "a path to a field the structure lacks");
    refused(with("preset/paint", whole(1)), "a field the preset rows lack");
    char parent_hex[16];
    std::snprintf(parent_hex, sizeof parent_hex, "0x%08x", static_cast<unsigned>(kVc + 5u));
    refused(with(std::string("preset/") + parent_hex, named("x")), "preset/: the parent the clone writes");
    refused(with("model/year", whole(1)), "model/: a field the model lacks");
}

void test_walk_clone() {
    Bytes walk = make_walk();
    put64(walk, 0x60u, key64("akane"));
    const Bytes e = tmg::reg::walk_clone(walk, "akane", "golfgti");
    check(e.size() == 16u && get64(e, 0u) == key64("golfgti") && get64(e, 8u) == 0xA1u,
          "the donor's walk entry under the new name");
    check(throws([&] { (void)tmg::reg::walk_clone(walk, "nope", "golfgti"); }), "no walk entry of the donor");
    put64(walk, 0x70u, key64("golfgti"));
    check(throws([&] { (void)tmg::reg::walk_clone(walk, "akane", "golfgti"); }), "the new name has an entry");
}

// ---- PSIN lists ----

Bytes inline_name(std::string_view s) {
    Bytes v(s.begin(), s.end());
    v.resize(15u, 0u);
    v.push_back(static_cast<std::uint8_t>(0x80u | s.size()));
    return v;
}

std::uint64_t ref(std::size_t block, std::size_t offset) {
    return (static_cast<std::uint64_t>(block) + 1u) | (static_cast<std::uint64_t>(offset) << 20u);
}

// Five blocks: hash list (block 1 +8), lights list (block 2 +32), vehicles list (block 5
// +64); one stock vehicle, its name inline in block 3; a moving array at block 2 +0.
tmg::vc::Psin make_psin_parts() {
    tmg::vc::Psin p;
    p.head = text("PSIN");
    p.head.resize(8u, 0u);
    for (std::size_t k = 0; k < 5u; ++k) {
        const std::size_t at = p.head.size();
        put32(p.head, at, 0x42000000u + static_cast<std::uint32_t>(k));
        put32(p.head, at + 4u, 0u);
        put64(p.head, at + 8u, k + 1u < 5u ? 0xAAAAAAAAAAAAAAAAull : 0u);
    }
    p.blocks.resize(5u);
    p.blocks[0].assign(28u, 0u);
    put32(p.blocks[0], 8u, 1u);
    put32(p.blocks[0], 12u, 1u);
    put64(p.blocks[0], 16u, ref(0u, 24u));
    put32(p.blocks[0], 24u, tmg::vc::joaat("stock1"));
    p.blocks[1].assign(48u, 0u);
    put64(p.blocks[1], 0u, ref(3u, 0u));
    put16(p.blocks[1], 8u, 1u);
    put16(p.blocks[1], 10u, 1u);
    put32(p.blocks[1], 32u, 1u);
    put32(p.blocks[1], 36u, 1u);
    put64(p.blocks[1], 40u, ref(2u, 0u));
    p.blocks[2] = inline_name("stock1");
    p.blocks[3] = text("MOVINGARRAYITEM0");
    p.blocks[3].resize(32u, 0u);
    p.blocks[4].assign(80u, 0u);
    put32(p.blocks[4], 64u, 1u);
    put32(p.blocks[4], 68u, 1u);
    put64(p.blocks[4], 72u, ref(2u, 0u));
    p.rest = text("CHKS");
    p.rest.insert(p.rest.end(), {0u, 0u, 0u, 20u});
    p.rest.resize(20u, 0u);
    return p;
}

// A handling list as the title's is laid out: a root with the list of items (not at its
// block's end), the items (name, parent, records), two record types (one with an inline
// structure, an enum and a key) and their layout in LSCH, LENM and LRSC chunks. Items: base
// (records: body, engine), akane (parent base; record: body), other (no records).
constexpr std::uint32_t kHRoot = 0xc182020bu;
constexpr std::uint32_t kHItem = 0x90779a14u;

std::uint32_t jx(std::string_view s) {
    return tmg::detail::joaat_exact(s);
}

tmg::vc::Psin make_handling() {
    tmg::vc::Psin p;
    p.head = text("PSIN");
    p.head.resize(8u, 0u);
    const std::uint32_t types[5] = {kHRoot, 7u, kHItem, jx("CBodyData"), jx("CEngineData")};
    for (std::size_t k = 0; k < 5u; ++k) {
        const std::size_t at = p.head.size();
        put32(p.head, at, types[k]);
        put32(p.head, at + 4u, 0u);
        put64(p.head, at + 8u, k + 1u < 5u ? 0xAAAAAAAAAAAAAAAAull : 0u);
    }
    p.blocks.resize(5u);
    p.blocks[0].assign(16u, 0u);
    put64(p.blocks[0], 0u, ref(1u, 0u));
    put16(p.blocks[0], 8u, 3u);
    put16(p.blocks[0], 10u, 3u);
    p.blocks[1].assign(48u, 0u);
    for (std::size_t k = 0; k < 3u; ++k) {
        put64(p.blocks[1], 8u * k, ref(2u, 72u * k));
    }
    put64(p.blocks[1], 24u, ref(3u, 0u));
    put64(p.blocks[1], 32u, ref(4u, 0u));
    put64(p.blocks[1], 40u, ref(3u, 24u));
    p.blocks[2].assign(216u, 0u);
    put32(p.blocks[2], 8u, jo("base"));
    put32(p.blocks[2], 16u, 2u);
    put32(p.blocks[2], 20u, 2u);
    put64(p.blocks[2], 24u, ref(1u, 24u));
    put32(p.blocks[2], 72u + 8u, jo("akane"));
    put32(p.blocks[2], 72u + 12u, jo("base"));
    put32(p.blocks[2], 72u + 16u, 1u);
    put32(p.blocks[2], 72u + 20u, 1u);
    put64(p.blocks[2], 72u + 24u, ref(1u, 40u));
    put32(p.blocks[2], 144u + 8u, jo("other"));
    // body: fMass, inner { fScale, nGears }, drive (enum), audio (key), fShared
    p.blocks[3].assign(48u, 0u);
    for (std::size_t k = 0; k < 2u; ++k) {
        put32(p.blocks[3], 24u * k, f32_bits(k == 0u ? 1000.0f : 1295.0f));
        put32(p.blocks[3], 24u * k + 4u, f32_bits(1.0f));
        put32(p.blocks[3], 24u * k + 8u, 4u);
        put32(p.blocks[3], 24u * k + 16u, jo("stock_audio"));
    }
    // engine: fForce, fShared
    p.blocks[4].assign(8u, 0u);
    put32(p.blocks[4], 0u, f32_bits(0.25f));
    const auto be32 = [](Bytes& d, std::uint32_t v) {
        for (int i = 3; i >= 0; --i) {
            d.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
        }
    };
    const auto chunk = [&](const char* tag, const Bytes& payload) {
        Bytes c = text(tag);
        be32(c, static_cast<std::uint32_t>(payload.size() + 8u));
        c.insert(c.end(), payload.begin(), payload.end());
        return c;
    };
    struct M {
        std::uint32_t name, offset;
        std::uint8_t type;
        std::uint32_t extra;
    };
    struct S {
        std::uint32_t name, size;
        std::vector<M> members;
    };
    const std::vector<S> structs{
        {kHRoot, 16u, {{0x100u, 0u, 0x07u, 0u}, {tmg::handling::kList, 0u, 0x52u, 0u}}},
        {kHItem, 72u, {{tmg::handling::kName, 8u, 0x4au, 0u}, {tmg::handling::kParent, 12u, 0x4au, 0u},
                       {0x100u, 0u, 0x07u, 0u}, {tmg::handling::kRecords, 16u, 0x5cu, 0u}}},
        {jx("CBodyData"), 24u, {{jx("fMass"), 0u, 0x21u, 0u}, {jx("inner"), 4u, 0x05u, jx("CInner")},
                                {jx("drive"), 12u, 0x62u, jx("eDrive")}, {jx("audio"), 16u, 0x4au, 0u},
                                {jx("fShared"), 20u, 0x21u, 0u}}},
        {jx("CInner"), 8u, {{jx("fScale"), 0u, 0x21u, 0u}, {jx("nGears"), 4u, 0x14u, 0u}}},
        {jx("CEngineData"), 8u, {{jx("fForce"), 0u, 0x21u, 0u}, {jx("fShared"), 4u, 0x21u, 0u}}}};
    Bytes lsch;
    Bytes members;
    for (const S& st : structs) {
        const std::size_t at = lsch.size();
        lsch.resize(at + 0x20u, 0u);
        put32(lsch, at, st.name);
        put32(lsch, at + 0x18u, st.size);
        put16(lsch, at + 0x1eu, static_cast<std::uint16_t>(st.members.size()));
        for (const M& m : st.members) {
            const std::size_t mat = members.size();
            members.resize(mat + 16u, 0u);
            put32(members, mat, m.name);
            put32(members, mat + 4u, m.offset);
            members[mat + 8u] = m.type;
            put32(members, mat + 12u, m.extra);
        }
    }
    lsch.insert(lsch.end(), members.begin(), members.end());
    Bytes lenm(0x18u, 0u);
    put32(lenm, 0u, jx("eDrive"));
    put16(lenm, 0x10u, 2u);
    lenm.resize(0x18u + 32u, 0u);
    put64(lenm, 0x18u, 4u);
    put32(lenm, 0x18u + 8u, jx("DRIVE_RWD"));
    put64(lenm, 0x28u, 6u);
    put32(lenm, 0x28u + 8u, jx("DRIVE_AWD"));
    Bytes lrsc(80u, 0u);
    put16(lrsc, 0x38u, static_cast<std::uint16_t>(structs.size()));
    put16(lrsc, 0x3au, 1u);
    for (const Bytes& c : {chunk("LSCH", lsch), chunk("LENM", lenm), chunk("LRSC", lrsc)}) {
        p.rest.insert(p.rest.end(), c.begin(), c.end());
    }
    const Bytes chks = chunk("CHKS", Bytes(12u, 0u));
    p.rest.insert(p.rest.end(), chks.begin(), chks.end());
    return p;
}

// The item named `name` of a handling list and its records' references.
struct HItem {
    const Bytes* block = nullptr;
    std::size_t at = 0u;
};

std::optional<HItem> handling_item(const tmg::vc::Psin& p, std::string_view name) {
    const std::uint64_t q = get64(p.blocks[0], 0u);
    const std::size_t n = get16(p.blocks[0], 8u);
    const Bytes& list = p.blocks[(q & 0xfffffu) - 1u];
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint64_t v = get64(list, static_cast<std::size_t>(q >> 20u) + 8u * k);
        const Bytes& b = p.blocks[(v & 0xfffffu) - 1u];
        if (get32(b, static_cast<std::size_t>(v >> 20u) + 8u) == jo(name)) {
            return HItem{&b, static_cast<std::size_t>(v >> 20u)};
        }
    }
    return std::nullopt;
}

// The record `i` of an item: its block (0-based) and offset.
std::pair<std::size_t, std::size_t> handling_record(const tmg::vc::Psin& p, const HItem& it, std::size_t i) {
    const std::uint64_t q = get64(*it.block, it.at + 24u);
    const std::uint64_t v = get64(p.blocks[(q & 0xfffffu) - 1u], static_cast<std::size_t>(q >> 20u) + 8u * i);
    return {(v & 0xfffffu) - 1u, static_cast<std::size_t>(v >> 20u)};
}

void test_handling_clone() {
    const Bytes file = tmg::vc::build(make_handling());
    tmg::vc::Psin p = tmg::vc::parse(file);
    tmg::handling::Layout layout;
    check(!throws([&] { layout = tmg::handling::layout(p); }) && layout.structs.size() == 5u && layout.enums.size() == 1u,
          "the handling list's structures and enum are read");
    tmg::CloneSpec spec;
    spec.from = "akane";
    spec.as = "mycar";
    spec.set = {{"fMass", real(1500.5)},
                {"inner.nGears", whole(6)},
                {"drive", named("DRIVE_AWD")},
                {"audio", named("v8")},
                {"CEngineData/fForce", real(0.3)}};
    bool ok = false;
    try {
        tmg::handling::clone(p, layout, spec);
        ok = true;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "  handling clone: %s\n", ex.what());
    }
    check(ok, "akane cloned as mycar");
    if (!ok) {
        return;
    }
    const Bytes out = tmg::vc::build(p);
    const tmg::vc::Psin q = tmg::vc::parse(out);
    check(get16(q.blocks[0], 8u) == 4u && get16(q.blocks[0], 10u) == 4u, "the list has four items");
    check((get64(q.blocks[0], 0u) >> 20u) != 0u, "the list was moved to its block's end");
    const auto mine = handling_item(q, "mycar");
    const auto akane = handling_item(q, "akane");
    check(mine.has_value() && akane.has_value(), "mycar and akane are listed");
    if (!mine || !akane) {
        return;
    }
    check(get32(*mine->block, mine->at + 12u) == jo("base") && get32(*mine->block, mine->at + 16u) == 2u &&
              get32(*mine->block, mine->at + 20u) == 2u,
          "mycar: akane's parent, its body and the engine taken from base");
    const auto body = handling_record(q, *mine, 0u);
    const auto engine = handling_record(q, *mine, 1u);
    const Bytes& bb = q.blocks[body.first];
    check(body.first == 3u && body.second == 48u && f32_at(bb, body.second) == 1500.5f &&
              f32_at(bb, body.second + 4u) == 1.0f && get32(bb, body.second + 8u) == 6u &&
              get32(bb, body.second + 12u) == 6u && get32(bb, body.second + 16u) == jo("v8"),
          "body copied with fMass, inner.nGears, drive (DRIVE_AWD's value) and a key set");
    check(engine.first == 4u && engine.second == 8u && get32(q.blocks[4], engine.second) == f32_bits(0.3f),
          "base's engine record copied for mycar with fForce set");
    const auto akane_body = handling_record(q, *akane, 0u);
    check(f32_at(q.blocks[3], akane_body.second) == 1295.0f && get32(q.blocks[3], akane_body.second + 8u) == 4u &&
              get32(q.blocks[4], 0u) == f32_bits(0.25f),
          "akane's and base's records are unchanged");
    check(get32(*akane->block, akane->at + 16u) == 1u, "akane keeps one record");
    tmg::vc::Psin again = q;
    check(throws([&] { tmg::handling::clone(again, layout, spec); }), "a name the list has already is refused");

    const auto refused = [&](tmg::CloneSpec x, const char* msg) {
        tmg::vc::Psin z = tmg::vc::parse(file);
        check(throws([&] { tmg::handling::clone(z, layout, x); }), msg);
    };
    const auto with = [](std::string from, std::string name, tmg::SetValue v) {
        tmg::CloneSpec x;
        x.from = std::move(from);
        x.as = "new";
        if (!name.empty()) {
            x.set = {{std::move(name), std::move(v)}};
        }
        return x;
    };
    check(throws([] { (void)tmg::handling::detail::reference(1u << 20u, 0u); }) &&
              throws([] { (void)tmg::handling::detail::reference((1u << 20u) - 1u, 0u); }) &&
              throws([] { (void)tmg::handling::detail::reference(0u, 1ull << 44u); }),
          "handling references reject oversized offsets and one-based block ids");
    for (const auto value : {2147483648ll, -2147483649ll}) {
        auto h = make_handling();
        auto invalid = layout;
        for (auto& entry : invalid.enums.begin()->second) {
            entry.first = value;
        }
        check(throws([&] { tmg::handling::clone(h, invalid, with("akane", "drive", named("DRIVE_AWD"))); }),
              "handling enum outside int32");
    }
    {
        auto h = make_handling();
        h.rest.insert(h.rest.begin(), {76u, 83u, 67u, 72u, 0u, 0u, 0u, 8u});
        check(throws([&] { (void)tmg::handling::layout(h); }), "duplicate LSCH");
    }
    refused(with("nope", "", {}), "a donor the list lacks");
    tmg::CloneSpec taken = with("akane", "", {});
    taken.as = "other";
    refused(taken, "a name the list has");
    refused(with("base", "fShared", real(1.0)), "a field in two of the donor's record types");
    tmg::vc::Psin named_row = tmg::vc::parse(file);
    check(!throws([&] { tmg::handling::clone(named_row, layout, with("base", "CBodyData/fShared", real(1.0))); }),
          "the record type named picks one");
    refused(with("akane", "noField", real(1.0)), "a field no record has");
    refused(with("other", "fMass", real(1.0)), "a donor with no records and no parent");
    refused(with("akane", "fMass", named("x")), "a name for a float");
    refused(with("akane", "inner", whole(1)), "an inline structure as a value");
    refused(with("akane", "inner.nope", whole(1)), "a path to a field the structure lacks");
    refused(with("akane", "drive", named("DRIVE_FWD")), "an enum entry the enum lacks");
    refused(with("akane", "inner.nGears", real(6.5)), "a fraction for a whole number");
    // Each set is looked up in the file's records, not in what an earlier set copied: with
    // other's parent akane, fShared is akane's body's (nearest), whichever set comes first.
    {
        tmg::vc::Psin h = make_handling();
        put32(h.blocks[2], 144u + 12u, jo("akane"));
        const Bytes f = tmg::vc::build(h);
        for (const bool engine_first : {true, false}) {
            tmg::CloneSpec x;
            x.from = "other";
            x.as = "new";
            x.set = {{"CEngineData/fForce", real(0.5)}, {"fShared", real(2.0)}};
            if (!engine_first) {
                std::swap(x.set[0], x.set[1]);
            }
            tmg::vc::Psin z = tmg::vc::parse(f);
            bool done = false;
            try {
                tmg::handling::clone(z, layout, x);
                done = true;
            } catch (const std::exception& ex) {
                std::fprintf(stderr, "  order: %s\n", ex.what());
            }
            const auto it = done ? handling_item(z, "new") : std::nullopt;
            bool right = it.has_value() && get32(*it->block, it->at + 16u) == 2u;
            std::size_t bodies = 0u;
            std::size_t engines = 0u;
            for (std::size_t i = 0; right && i < 2u; ++i) {
                const auto rec = handling_record(z, *it, i);
                bodies += rec.first == 3u ? 1u : 0u;
                engines += rec.first == 4u ? 1u : 0u;
                right = rec.first == 3u ? f32_at(z.blocks[3], rec.second + 20u) == 2.0f &&
                                              f32_at(z.blocks[3], rec.second) == 1295.0f
                                        : rec.first == 4u && f32_at(z.blocks[4], rec.second) == 0.5f &&
                                              f32_at(z.blocks[4], rec.second + 4u) == 0.0f;
            }
            right = right && bodies == 1u && engines == 1u;
            check(right, engine_first ? "engine first: akane's body gets fShared, base's engine fForce"
                                      : "fShared first: the same records and values");
        }
    }
    tmg::vc::Psin bare = tmg::vc::parse(file);
    check(!throws([&] { tmg::handling::clone(bare, layout, with("other", "", {})); }) &&
              get32(*handling_item(bare, "new")->block, handling_item(bare, "new")->at + 16u) == 0u,
          "a donor with no records gives an item with none");
    // Another layout: the item has no records list.
    tmg::handling::Layout other = layout;
    other.structs[kHItem].members.pop_back();
    tmg::vc::Psin z = tmg::vc::parse(file);
    check(throws([&] { tmg::handling::clone(z, other, with("akane", "", {})); }),
          "a list laid out otherwise is refused");
}

void test_psin_roundtrip_and_checksum() {
    const Bytes file = tmg::vc::build(make_psin_parts());
    check(file.size() % 16u == 20u % 16u, "PSIN file built");
    check(get_be32(file, 4u) == file.size() - 20u, "PSIN size field");
    const tmg::vc::Psin p = tmg::vc::parse(file);
    check(p.blocks.size() == 5u && p.blocks[2] == inline_name("stock1"), "PSIN parses back");
    check(tmg::vc::build(p) == file, "parse then build is the same file");
    const std::size_t c = file.size() - 20u;
    Bytes zeroed = file;
    std::fill(zeroed.begin() + static_cast<std::ptrdiff_t>(c + 8u), zeroed.begin() + static_cast<std::ptrdiff_t>(c + 16u),
              std::uint8_t{0u});
    check(get_be32(file, c + 8u) == file.size() && get_be32(file, c + 12u) == tmg::vc::checksum(zeroed),
          "CHKS length and fold");
    check(tmg::vc::joaat("ADDER") == tmg::vc::joaat("adder"), "joaat folds ASCII case");
    check(tmg::vc::joaat("a") == 0xca2e9442u, "joaat of a");
    check(throws([] { (void)tmg::vc::parse(text("NOPE0123456789abcdef")); }), "not a PSIN file");
}

void test_content_merge() {
    const Bytes file = tmg::vc::build(make_psin_parts());
    check(tmg::vc::names(file) == std::vector<std::string>{"stock1"}, "stock content list names one vehicle");
    check(tmg::vc::content_merge(file, {"stock1"}) == file, "a name it has already leaves it as is");
    const Bytes out = tmg::vc::content_merge(file, {"stock1", "newcar"});
    check(tmg::vc::names(out) == std::vector<std::string>{"stock1", "newcar"}, "vehicle added to the list");
    const tmg::vc::Psin p = tmg::vc::parse(out);
    check(get32(p.blocks[1], 32u) == 2u && get32(p.blocks[1], 36u) == 2u, "lights list grown");
    const std::uint64_t q = get64(p.blocks[0], 16u);
    const Bytes& hb = p.blocks[(q & 0xfffffu) - 1u];
    check(get32(p.blocks[0], 8u) == 2u && get32(hb, static_cast<std::size_t>(q >> 20u) + 4u) == tmg::vc::joaat("newcar"),
          "hash list grown with the name's joaat");
    check(throws([&] { (void)tmg::vc::content_merge(file, {"sixteen_chars_xx"}); }), "a name over 15 bytes");
}

Bytes make_psin_fragment(bool good_array) {
    Bytes f = text("S21PSIN1");
    put32(f, 8u, 1u);   // blocks
    put32(f, 12u, 1u);  // fixups
    put32(f, 16u, 1u);  // arrays
    put32(f, 20u, 1u);  // moving arrays
    std::size_t at = 24u;
    // block part: 16 bytes appended to block 3, its first 8 bytes a pointer fixed below
    put32(f, at, 3u);
    put32(f, at + 4u, 16u);
    at += 8u;
    Bytes part = text("--------PARTDATA");
    f.insert(f.end(), part.begin(), part.end());
    at += 16u;
    // fixup: block 3, offset 0 -> block 3, offset 8 of the part
    put32(f, at, 3u);
    put32(f, at + 4u, 0u);
    put32(f, at + 8u, 3u);
    put32(f, at + 12u, 8u);
    at += 16u;
    // array: the hash list (block 1 +8), one 4-byte item, no fixups
    put32(f, at, good_array ? 0u : 4u);
    put32(f, at + 4u, good_array ? 8u : 64u);
    put32(f, at + 8u, 4u);
    put32(f, at + 12u, 1u);
    at += 16u;
    put32(f, at, 0x11223344u);
    put32(f, at + 4u, 0u);
    at += 8u;
    // moving array: block 2 +0, one 16-byte item aligned on 16, no fixups
    put32(f, at, 1u);
    put32(f, at + 4u, 0u);
    put32(f, at + 8u, 16u);
    put32(f, at + 12u, 1u);
    put32(f, at + 16u, 16u);
    at += 20u;
    Bytes item = text("MOVINGARRAYITEM1");
    f.insert(f.end(), item.begin(), item.end());
    at += 16u;
    put32(f, at, 0u);
    return f;
}

void test_psin_append() {
    const Bytes file = tmg::vc::build(make_psin_parts());
    Bytes out;
    try {
        out = tmg::vc::psin_append(file, {make_psin_fragment(true)});
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "  psin_append: %s\n", ex.what());
    }
    check(!out.empty(), "fragment appended");
    if (out.empty()) {
        return;
    }
    const tmg::vc::Psin p = tmg::vc::parse(out);
    check(get32(p.blocks[0], 8u) == 2u && get32(p.blocks[0], 28u) == 0x11223344u, "array item appended at its end");
    check(get64(p.blocks[3], 32u) == ref(3u, 40u), "part's fixup points into the part");
    const std::uint64_t moved = get64(p.blocks[1], 0u);
    check((moved & 0xfffffu) == 4u && (moved >> 20u) == 48u && get16(p.blocks[1], 8u) == 2u &&
              get16(p.blocks[1], 10u) == 2u,
          "moving array moved to its block's end with the item");
    check(std::string(p.blocks[3].begin() + 48, p.blocks[3].begin() + 80) == "MOVINGARRAYITEM0MOVINGARRAYITEM1",
          "moved array keeps its old item first");
    // The vehicles list (block 5 +64) is not at its block's end: refused.
    check(throws([&] { (void)tmg::vc::psin_append(file, {make_psin_fragment(false)}); }),
          "an array not at its block's end is refused");
    Bytes past = make_psin_fragment(true);
    put32(past, 60u, 16u);  // the fixup's target offset: the end of the 16-byte part
    check(throws([&] { (void)tmg::vc::psin_append(file, {past}); }), "a fixup to past its part is refused");
    put32(past, 60u, 15u);
    check(!throws([&] { (void)tmg::vc::psin_append(file, {past}); }), "a fixup to the part's last byte passes");
    check(throws([&] { (void)tmg::vc::psin_append(file, {text("S21PSIN0........................")}); }),
          "not a PSIN fragment");
}

void test_tints_and_rig() {
    const Bytes tints = text("<x>\r\n  <data>\r\n    <Item><a>1</a></Item>\r\n    <Item />\r\n    <Item>b</Item>\r\n  "
                             "</data>\r\n</x>\r\n");
    const Bytes merged = tmg::vc::tints_merge(tints, {text("<Item>c</Item>\r\n")});
    const std::string s(merged.begin(), merged.end());
    check(s.find("<Item>b</Item>\r\n<Item>c</Item>\r\n  </data>") != std::string::npos, "tints item after the last one");
    const Bytes table = tmg::vc::tints_table(tints, {text("<Item>c</Item>\r\n")});
    const std::string t(table.begin(), table.end());
    check(t.find("\n<Item>b</Item>\r\n<Item>c</Item>\r\n</data>") != std::string::npos && table.size() <= tints.size(),
          "tints table drops indentation and fits");
    check(throws([&] { (void)tmg::vc::tints_table(tints, {Bytes(200u, 'x')}); }), "tints that do not fit");
    check(throws([] { (void)tmg::vc::tints_merge(text("<data></data>"), {}); }), "a list with no item");

    Bytes rig = text("RBF0body");
    rig.insert(rig.end(), {0xffu, 0xffu, 0xffu, 0xffu});
    const Bytes r = tmg::vc::rig_merge(rig, {text("AA"), text("BB")});
    check(std::string(r.begin(), r.end() - 4) == "RBF0bodyAABB" && r.back() == 0xffu, "rig parts before the end mark");
    check(throws([] { (void)tmg::vc::rig_merge(text("RBF0body0000"), {}); }), "not the rig set manager");
}

void test_loose_rsc8() {
    Bytes file = text("RSC8");
    put32(file, 4u, 0x2Au);
    put32(file, 8u, 0x20u | 0x2u);
    put32(file, 12u, 0xAu);
    Bytes page(32u, 7u);
    file.insert(file.end(), page.begin(), page.end());
    const tmg::LooseEntry e = tmg::split_loose(file);
    check(e.resource && e.body == page, "RSC8 system page split off");
    const Bytes joined = tmg::join_loose(e, Bytes(48u, 9u));
    check(joined.size() == 64u && get32(joined, 8u) == (0x30u | 0x2u) && get32(joined, 12u) == 0xAu,
          "RSC8 header keeps its version nibbles with the new size");
    check(throws([&] { (void)tmg::join_loose(e, Bytes(40u, 0u)); }), "an RSC8 page not a multiple of 16");
    Bytes gfx = file;
    put32(gfx, 12u, 0x100u);
    check(throws([&] { (void)tmg::split_loose(gfx); }), "graphics pages are refused");
    const tmg::LooseEntry plain = tmg::split_loose(text("PSIN...."));
    check(!plain.resource && tmg::join_loose(plain, text("abc")) == text("abc"), "plain entries pass through");
}

// ---- manifest ----

void test_manifest() {
    const auto ok = tmg::parse_manifest(R"({"schema":"vise.table_merge.v1","description":"d",
        "vehicles":["mycar","mycar","car2"],"register":"reg\\mycar.s21reg",
        "parts":[{"table":"models","data":"parts/models.s21psin","note":"n"},{"table":"walk","data":"walk.bin"}],
        "diffs":[{"entry":"0x00000000000000AB","file":"x\\data.rpf","archive":"0x00000000000000CD","data":"a.s21diff"},
                 {"entry":"handling","ext":"zmt","data":"h.s21diff"}]})");
    check(ok.ok, "valid manifest parses");
    if (!ok.ok) {
        std::fprintf(stderr, "  error: %s\n", ok.error.c_str());
        return;
    }
    const tmg::Manifest& m = ok.manifest;
    check(m.vehicles == std::vector<std::string>{"mycar", "car2"}, "vehicles deduplicated in order");
    check(m.reg == "reg/mycar.s21reg", "register path uses slashes");
    check(m.parts.size() == 2u && m.parts[0].kind == tmg::Kind::Models && m.parts[1].kind == tmg::Kind::Walk,
          "parts and their tables");
    check(m.diffs.size() == 2u && m.diffs[0].entry == 0xABu && m.diffs[0].ext == "zmt" &&
              m.diffs[1].entry == tmg::find_table(tmg::Kind::Handling)->entry,
          "diff entries by number and by table name");
    check(m.diffs[0].file == "x/data.rpf" && m.diffs[0].nested == 0xCDu && m.diffs[1].file.empty() &&
              m.diffs[1].nested == 0u,
          "a diff's archive, none for a table");

    const auto rejects = [](std::string_view body, const char* msg) {
        const auto r = tmg::parse_manifest(std::string(R"({"schema":"vise.table_merge.v1",)") + std::string(body) + "}");
        check(!r.ok, msg);
    };
    check(!tmg::parse_manifest(R"({"schema":"vise.byte_ranges.v1","vehicles":["a"]})").ok, "wrong schema");
    check(!tmg::parse_manifest(R"({"schema":"vise.table_merge.v1"})").ok, "nothing to merge");
    rejects(R"("vehicles":["a"],"extra":1)", "unknown key");
    rejects(R"("vehicles":["sixteen_chars_xx"])", "vehicle name too long");
    rejects(R"("vehicles":["two words"])", "vehicle name with a space");
    rejects(R"("register":"../x")", "register path with ..");
    rejects(R"("register":"C:/x")", "register path with a drive");
    rejects(R"("parts":[{"table":"register","data":"x"}])", "register is not a part table");
    rejects(R"("parts":[{"table":"wheels","data":"x"}])", "unknown part table");
    rejects(R"("parts":[{"table":"rig"}])", "part without data");
    rejects(R"("diffs":[{"entry":"0x0","file":"a.rpf","data":"x"}])", "short entry number");
    rejects(R"("diffs":[{"entry":"0x0000000000000000","file":"a.rpf","data":"x"}])", "zero entry number");
    rejects(R"("diffs":[{"entry":"0x00000000000000ab","file":"a.rpf","ext":"ZMT","data":"x"}])", "uppercase ext");
    rejects(R"("diffs":[{"entry":"0x00000000000000ab","file":"a.rpf","data":"x","size":1}])", "unknown diff key");
    rejects(R"("diffs":[{"entry":"0x00000000000000ab","data":"x"}])", "an entry that is not a table needs its file");
    rejects(R"("diffs":[{"entry":"0x00000000000000ab","file":"a.zip","data":"x"}])", "file not an archive");
    rejects(R"("diffs":[{"entry":"0x00000000000000ab","file":"../a.rpf","data":"x"}])", "file outside the title");
    rejects(R"("diffs":[{"entry":"0x00000000000000ab","file":"a.rpf","archive":"cd","data":"x"}])", "bad archive");
    rejects(R"("diffs":[{"entry":"handling","file":"data.rpf","data":"x"}])", "a table's file is known");
    rejects(R"("diffs":[{"entry":"0xffa84d3f6db63be3","archive":"0x00000000000000cd","data":"x"}])",
            "a table's archive is known, by number too");

    const auto clones = tmg::parse_manifest(R"({"schema":"vise.table_merge.v1",
        "clone":[{"table":"register","from":"akane","as":"golfgti","note":"n",
                  "set":{"vehicleClass":"VC_COMPACT","year":1983,"paint":[1,2,3],"0x0000abcd":"x"},
                  "sheets":["vehicleinfostr","handlinginfo"]},
                 {"table":"walk","from":"akane","as":"golfgti"}]})");
    check(clones.ok, "a manifest with only clones parses");
    if (clones.ok) {
        const auto& c = clones.manifest.clones;
        check(c.size() == 2u && c[0].kind == tmg::Kind::Register && c[1].kind == tmg::Kind::Walk &&
                  c[0].spec.from == "akane" && c[0].spec.as == "golfgti" && c[0].spec.sheets.size() == 2u,
              "clones and their tables");
        check(c[0].spec.set.size() == 4u && c[0].spec.set[0].second.type == tmg::SetValue::Type::Name &&
                  c[0].spec.set[1].second.type == tmg::SetValue::Type::Number &&
                  c[0].spec.set[1].second.number == 1983 && c[0].spec.set[2].second.type == tmg::SetValue::Type::Rgb &&
                  c[0].spec.set[2].second.rgb[2] == 3u,
              "set values: a name, a number, a colour");
    }
    rejects(R"("clone":[{"table":"models","from":"akane","as":"golfgti"}])", "a table clone does not take");
    {
        const auto h = tmg::parse_manifest(
            R"({"schema":"vise.table_merge.v1","clone":[{"table":"handling","from":"akane","as":"golfgti",
                "set":{"fMass":1500.5,"CCarHandlingData/inner.nGears":6,"x":1}},
                {"table":"register","from":"akane","as":"golfgti","set":{"preset/year":1,"model/a.b":2.0,"paint":1}}]})");
        check(h.ok && h.manifest.clones.size() == 2u && h.manifest.clones[0].kind == tmg::Kind::Handling,
              "a handling clone with set, and register sets with rows and paths");
        if (h.ok) {
            const auto& set = h.manifest.clones[0].spec.set;
            check(set[0].second.type == tmg::SetValue::Type::Real && set[0].second.real == 1500.5 &&
                      set[1].second.type == tmg::SetValue::Type::Number,
                  "set values: a number with a fraction, a whole number");
        }
    }
    rejects(R"("clone":[{"table":"handling","from":"akane","as":"a","sheets":["hullinfo"]}])", "sheets on the handling list");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","set":{"wheel/x":1}}])", "a register row it lacks");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","set":{"preset/":1}}])", "a row without a field");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","set":{"a..b":1}}])", "an empty path part");
    rejects(R"("clone":[{"table":"handling","from":"akane","as":"a","set":{"a/b/c":1}}])", "two rows");
    rejects(R"("clone":[{"table":"handling","from":"akane","as":"a","set":{"/x":1}}])", "an empty record type");
    rejects(R"("clone":[{"table":"register","from":"akane"}])", "a clone with no new name");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"Golfgti"}])", "an uppercase name");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"sixteen_chars_xx"}])", "a name over 15 characters");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"akane"}])", "a clone of itself");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a"},{"table":"register","from":"other","as":"a"}])",
            "one name cloned twice into a table");
    rejects(R"("clone":[{"table":"walk","from":"akane","as":"a","set":{"x":1}}])", "set on the walk list");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","set":{"x":true}}])", "a boolean");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","set":{"x":[1,2,256]}}])", "a colour past 255");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","sheets":["lights"]}])", "an unknown sheet");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","sheets":["hullinfo","hullinfo"]}])",
            "a sheet twice");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","extra":1}])", "an unknown clone key");

    // An own body.
    const auto body = tmg::parse_manifest(R"({"schema":"vise.table_merge.v1","clone":[
        {"table":"register","from":"akane","as":"a","body":{"omit":["akane_spoiler","0x00000000000000AB"],
         "clear_slots":["plate","0xa239ac32"],"clear_visuals":["akane_roof"]}},
        {"table":"register","from":"akane","as":"b","body":{}},
        {"table":"register","from":"akane","as":"c"}]})");
    check(body.ok && body.manifest.clones.size() == 3u, "clones with a body parse");
    if (body.ok && body.manifest.clones.size() == 3u) {
        const auto& b = body.manifest.clones[0].spec.body;
        check(b.has_value() && b->omit == std::vector<std::string>{"akane_spoiler", "0x00000000000000AB"} &&
                  b->clear_slots == std::vector<std::string>{"plate", "0xa239ac32"} &&
                  b->clear_visuals == std::vector<std::string>{"akane_roof"},
              "body: omit, clear_slots, clear_visuals");
        check(body.manifest.clones[1].spec.body.has_value() && body.manifest.clones[1].spec.body->omit.empty() &&
                  !body.manifest.clones[2].spec.body.has_value(),
              "an empty body, and none");
    }
    rejects(R"("clone":[{"table":"walk","from":"akane","as":"a","body":{}}])", "a body on the walk list");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":true}])", "a body that is not an object");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":{"wheels":[]}}])", "an unknown body key");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":{"omit":"akane_spoiler"}}])",
            "omit not an array");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":{"omit":["x","x"]}}])", "a visual twice");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":{"omit":["a b"]}}])", "a name with a space");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":{"omit":[""]}}])", "an empty name");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":{"omit":[1]}}])", "a number");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":{"omit":["0xa239ac32"]}}])",
            "a visual by 8 hex digits");
    rejects(R"("clone":[{"table":"register","from":"akane","as":"a","body":{"clear_slots":["0x00000000000000ab"]}}])",
            "a slot by 16 hex digits");
}


// ---- loader ----

std::filesystem::path make_root(const char* name) {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "vise-vfs-table-merge-fixtures" / name;
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    return root;
}

void write_file(const std::filesystem::path& path, const Bytes& body) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
}

void write_text(const std::filesystem::path& path, std::string_view body) {
    write_file(path, Bytes(body.begin(), body.end()));
}

Bytes read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

Bytes as_rsc8(const Bytes& page) {
    Bytes file = text("RSC8");
    put32(file, 4u, 0x05u);
    put32(file, 8u, static_cast<std::uint32_t>(page.size()) | 0x0u);
    put32(file, 12u, 0x5u);
    file.insert(file.end(), page.begin(), page.end());
    return file;
}

void test_load() {
    const auto root = make_root("load");
    const Bytes content = tmg::vc::build(make_psin_parts());
    const Bytes reg = make_register();
    const Bytes sheet = text("SHEET-STOCK-0123");
    // The title, as the stock reader gives it: entry -> (where, loose form, extension).
    struct Stock {
        tmg::StockRef ref;
        Bytes loose;
        std::string ext;
    };
    const auto table_ref = [](tmg::Kind kind) {
        const tmg::TableInfo* t = tmg::find_table(kind);
        return tmg::StockRef{std::string(t->archive), t->nested, t->entry};
    };
    const std::vector<Stock> title{
        {table_ref(tmg::Kind::Vehicles), content, "zmt"},
        {table_ref(tmg::Kind::Register), as_rsc8(reg), "zmt"},
        {tmg::StockRef{"x.rpf", 0u, 0xABu}, sheet, "zmt"},
        {table_ref(tmg::Kind::Handling), content, "zmt"},
    };
    std::vector<tmg::StockRef> asked;
    const tmg::StockReader reader = [&](const tmg::StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        asked.push_back(ref);
        for (const Stock& s : title) {
            if (s.ref == ref) {
                loose = s.loose;
                ext = s.ext;
                return true;
            }
        }
        why = "no such entry";
        return false;
    };

    const auto a = root / "packages" / "aaa" / "tables";
    write_text(a / "tables.json", R"({"schema":"vise.table_merge.v1","vehicles":["cara"],"register":"a.s21reg",
        "diffs":[{"entry":"0x00000000000000ab","file":"x.rpf","data":"sheet.s21diff"}],
        "parts":[{"table":"handling","data":"h.s21psin"}]})");
    write_file(a / "a.s21reg", make_fragment("CARADATA--------"));
    write_file(a / "sheet.s21diff", make_diff(sheet, {{0u, text("A")}}));
    write_file(a / "h.s21psin", make_psin_fragment(true));

    const auto b = root / "packages" / "bbb" / "tables";
    write_text(b / "tables.json", R"({"schema":"vise.table_merge.v1","vehicles":["carb","cara"],"register":"b.s21reg",
        "diffs":[{"entry":"0x00000000000000ab","file":"x.rpf","data":"sheet.s21diff"},
                 {"entry":"0x00000000000000ab","file":"x.rpf","data":"old.s21diff"},
                 {"entry":"0x00000000000000ab","file":"y.rpf","data":"sheet.s21diff"}],
        "parts":[{"table":"handling","data":"bad.s21psin"},{"table":"rims","data":"missing.s21psin"},
                 {"table":"tints","data":"t.xml"}]})");
    write_file(b / "b.s21reg", make_fragment("CARBDATA--------"));
    write_file(b / "sheet.s21diff", make_diff(sheet, {{15u, text("B")}}));
    write_file(b / "old.s21diff", make_diff(text("SHEET-OLDER-0123"), {{1u, text("X")}}));
    write_file(b / "bad.s21psin", make_psin_fragment(false));
    write_text(b / "t.xml", "<Item>c</Item>");

    const auto c = root / "packages" / "ccc" / "tables";
    write_text(c / "tables.json", R"({"schema":"vise.table_merge.v1","vehicles":["x"],"extra":true})");

    tmg::LoadReport report;
    const std::vector<tmg::PackageTables> order{{"aaa", a}, {"bbb", b}, {"ccc", c}};
    const auto built = tmg::load(order, reader, report);

    check(report.manifests == 3u && report.bad_manifests == 1u, "three manifests, one rejected");
    check(built.size() == 4u, "four entries merged");
    for (const std::string& line : report.messages) {
        std::printf("  note: %s\n", line.c_str());
    }
    const auto find = [&built](std::uint64_t entry) -> const tmg::BuiltEntry* {
        for (const auto& e : built) {
            if (e.entry == entry) {
                return &e;
            }
        }
        return nullptr;
    };
    const tmg::BuiltEntry* sheet_out = find(0xABu);
    check(sheet_out != nullptr && std::string(sheet_out->bytes.begin(), sheet_out->bytes.end()) == "AHEET-STOCK-012B",
          "both packages' diffs on one entry");
    const tmg::BuiltEntry* vehicles = find(tmg::find_table(tmg::Kind::Vehicles)->entry);
    check(vehicles != nullptr && tmg::vc::names(vehicles->bytes) == std::vector<std::string>{"stock1", "cara", "carb"},
          "vehicle names from both packages, once each");
    const tmg::BuiltEntry* registry = find(tmg::find_table(tmg::Kind::Register)->entry);
    check(registry != nullptr && registry->bytes.size() == 16u + 65536u &&
              std::memcmp(registry->bytes.data(), "RSC8", 4u) == 0,
          "register served as an RSC8 resource");
    if (registry != nullptr) {
        const Bytes page(registry->bytes.begin() + 16, registry->bytes.end());
        check(tmg::reg::count(page) == 4u, "register has both packages' records");
    }
    const tmg::BuiltEntry* handling = find(tmg::find_table(tmg::Kind::Handling)->entry);
    check(handling != nullptr && get32(tmg::vc::parse(handling->bytes).blocks[0], 8u) == 2u,
          "good handling part applied, bad one skipped");
    check(report.skipped == 5u, "old diff, diff from another archive, bad part, missing part, tints part skipped");
    check(registry != nullptr && registry->file_name() == "lights_and_vehicleinfo.zmt" && !registry->by_path() &&
              vehicles != nullptr && vehicles->file_name() == "vehiclecontent.zmt" && handling != nullptr &&
              handling->by_path() && handling->file_name() == "platform/data/vehiclehandling.zmt" &&
              sheet_out != nullptr && sheet_out->file_name() == "0x00000000000000ab.zmt",
          "tables served under the name or path the title finds them by, other entries by number");
    const auto was_asked = [&asked](const tmg::StockRef& ref) {
        return std::find(asked.begin(), asked.end(), ref) != asked.end();
    };
    check(asked.size() == 4u && was_asked(table_ref(tmg::Kind::Register)) &&
              was_asked(tmg::StockRef{"x.rpf", 0u, 0xABu}),
          "stock entries read where the tables and the diffs say, tints not read");
    check(report.applied == 8u, "applied: 2 diffs, 2 fragments, 3 vehicle names, 1 part");
    const std::string summary = tmg::format_summary(report, "initial scan");
    check(summary.find("4 entries merged") != std::string::npos &&
              summary.find("1 manifest(s) rejected") != std::string::npos,
          "summary line");

    // No stock entry: every contribution to that entry is skipped with one message.
    tmg::LoadReport none;
    const tmg::StockReader nothing = [](const tmg::StockRef&, Bytes&, std::string&, std::string& why) {
        why = "the title has no x.rpf";
        return false;
    };
    const auto empty = tmg::load(order, nothing, none);
    check(empty.empty() && none.applied == 0u && none.skipped == 13u, "no stock entries, nothing served");
    // A stock entry of another type than the diff says.
    tmg::LoadReport typed;
    const tmg::StockReader other_type = [&](const tmg::StockRef& ref, Bytes& loose, std::string& ext,
                                            std::string& why) {
        const bool ok = reader(ref, loose, ext, why);
        if (ref.entry == 0xABu) {
            ext = "ztd";
        }
        return ok;
    };
    const auto typed_built = tmg::load(order, other_type, typed);
    check(typed_built.size() == 3u && !typed.messages.empty(), "a stock entry of another type is not merged");

    // A diff in an archive the title lacks, given first, does not hide the right one.
    const auto d = root / "packages" / "ddd" / "tables";
    write_text(d / "tables.json", R"({"schema":"vise.table_merge.v1",
        "diffs":[{"entry":"0x00000000000000ab","file":"nope.rpf","data":"a.s21diff"},
                 {"entry":"0x00000000000000ab","file":"x.rpf","data":"a.s21diff"},
                 {"entry":"0x00000000000000ab","file":"X.rpf","data":"b.s21diff"}]})");
    write_file(d / "a.s21diff", make_diff(sheet, {{0u, text("A")}}));
    write_file(d / "b.s21diff", make_diff(sheet, {{15u, text("B")}}));
    tmg::LoadReport placed;
    const auto placed_built = tmg::load({{"ddd", d}}, reader, placed);
#ifdef _WIN32
    check(placed_built.size() == 1u && placed.applied == 2u && placed.skipped == 1u &&
              std::string(placed_built[0].bytes.begin(), placed_built[0].bytes.end()) == "AHEET-STOCK-012B",
          "a wrong archive given first is skipped alone, X.rpf is x.rpf");
#else
    check(placed_built.size() == 1u && placed.applied == 1u && placed.skipped == 2u &&
              std::string(placed_built[0].bytes.begin(), placed_built[0].bytes.end()) == "AHEET-STOCK-0123",
          "a wrong archive given first is skipped alone, X.rpf is not x.rpf");
#endif
    for (const std::string& line : placed.messages) {
        std::printf("  note: %s\n", line.c_str());
    }

    // The extension comes from the stock entry: diffs given first with another one, in an
    // archive the title lacks or in the right one, do not hide the .zmt diff after them.
    const auto e = root / "packages" / "eee" / "tables";
    write_text(e / "tables.json", R"({"schema":"vise.table_merge.v1",
        "diffs":[{"entry":"0x00000000000000ab","file":"nope.rpf","ext":"ztd","data":"a.s21diff"},
                 {"entry":"0x00000000000000ab","file":"x.rpf","ext":"ztd","data":"a.s21diff"},
                 {"entry":"0x00000000000000ab","file":"x.rpf","ext":"zmt","data":"b.s21diff"}]})");
    write_file(e / "a.s21diff", make_diff(sheet, {{0u, text("A")}}));
    write_file(e / "b.s21diff", make_diff(sheet, {{15u, text("B")}}));
    tmg::LoadReport typed_late;
    const auto typed_late_built = tmg::load({{"eee", e}}, reader, typed_late);
    check(typed_late_built.size() == 1u && typed_late.applied == 1u && typed_late.skipped == 2u &&
              typed_late_built[0].file_name() == "0x00000000000000ab.zmt" &&
              std::string(typed_late_built[0].bytes.begin(), typed_late_built[0].bytes.end()) == "SHEET-STOCK-012B",
          "a .ztd diff given first does not hide a .zmt one");
    for (const std::string& line : typed_late.messages) {
        std::printf("  note: %s\n", line.c_str());
    }

    // Publish, then publish less: the stale file goes.
    const auto out = root / "mods" / ".vise_cache" / "tables";
    std::vector<tmg::BuiltEntry> streamed;
    std::vector<tmg::BuiltEntry> opened;
    for (const tmg::BuiltEntry& one : built) {
        (one.by_path() ? opened : streamed).push_back(one);
    }
    std::string error;
    const auto paths = root / "mods" / ".vise_cache" / "table-paths";
    check(tmg::publish(paths, opened, error) && opened.size() == 1u &&
              read_file(paths / "platform" / "data" / "vehiclehandling.zmt") == opened[0].bytes,
          "a table opened by path is written under its path");
    check(tmg::publish(paths, {}, error) &&
              !std::filesystem::exists(paths / "platform" / "data" / "vehiclehandling.zmt"),
          "publishing nothing removes it");
#ifndef _WIN32
    // A linked folder under the cache: the stale file behind it is not removed.
    {
        const auto outside = root / "outside";
        write_text(outside / "vehiclehandling.zmt", "NOT OURS");
        std::error_code lec;
        std::filesystem::remove_all(paths / "platform" / "data", lec);
        std::filesystem::create_directories(paths / "platform", lec);
        std::filesystem::create_directory_symlink(outside, paths / "platform" / "data", lec);
        if (!lec) {
            error.clear();
            check(!tmg::publish(paths, {}, error) && !error.empty() &&
                      std::filesystem::exists(outside / "vehiclehandling.zmt"),
                  "a stale path table behind a linked folder is not removed");
            check(!tmg::publish(paths, opened, error) && read_file(outside / "vehiclehandling.zmt") == text("NOT OURS"),
                  "nor written through it");
            std::filesystem::remove(paths / "platform" / "data", lec);
        }
    }
#endif
    check(tmg::publish(out, streamed, error), "publish writes the entries");
    check(read_file(out / sheet_out->file_name()) == sheet_out->bytes, "published bytes");
    write_text(out / "keep.txt", "not ours");
    check(tmg::publish(out, {*sheet_out}, error), "publish again");
    std::size_t files = 0u;
    for (const auto& item : std::filesystem::directory_iterator(out)) {
        (void)item;
        ++files;
    }
    check(files == 2u && std::filesystem::exists(out / "keep.txt"), "stale entries removed, other files kept");
    check(tmg::publish(out, {}, error) && std::filesystem::exists(out / "keep.txt") &&
              !std::filesystem::exists(out / sheet_out->file_name()),
          "publishing nothing clears the entries");
#ifndef _WIN32
    // A write whose tail fails only when the stream is flushed: a 10-byte file size limit
    // under the 16 buffered bytes.
    rlimit was{};
    if (getrlimit(RLIMIT_FSIZE, &was) == 0) {
        const auto old_handler = std::signal(SIGXFSZ, SIG_IGN);
        rlimit small = was;
        small.rlim_cur = 10u;
        if (setrlimit(RLIMIT_FSIZE, &small) == 0) {
            error.clear();
            const bool written = tmg::publish(out, {*sheet_out}, error);
            setrlimit(RLIMIT_FSIZE, &was);
            check(!written && !error.empty() && !std::filesystem::exists(out / sheet_out->file_name()),
                  "an entry not written in full is not published");
        }
        std::signal(SIGXFSZ, old_handler);
    }
    // A stale entry that cannot be removed: the folder is not served.
    const auto stale = out / "0x00000000000000cd.zmt";
    write_text(stale, "STALE");
    std::filesystem::permissions(out, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
    error.clear();
    const bool cleared = tmg::publish(out, {}, error);
    std::filesystem::permissions(out, std::filesystem::perms::owner_all);
    check(std::filesystem::exists(stale) ? !cleared && !error.empty() : cleared,
          "a stale entry that stays fails the publish");
#endif

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

void test_load_clones() {
    const auto root = make_root("clones");
    Bytes walk = make_walk();
    put64(walk, 0x60u, key64("akane"));
    const auto table_ref = [](tmg::Kind kind) {
        const tmg::TableInfo* t = tmg::find_table(kind);
        return tmg::StockRef{std::string(t->archive), t->nested, t->entry};
    };
    const tmg::StockReader reader = [&](const tmg::StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        ext = "zmt";
        if (ref == table_ref(tmg::Kind::Register)) {
            loose = as_rsc8(make_vehicle_register());
            return true;
        }
        if (ref == table_ref(tmg::Kind::Walk)) {
            loose = as_rsc8(walk);
            return true;
        }
        if (ref == table_ref(tmg::Kind::Handling)) {
            loose = tmg::vc::build(make_handling());
            return true;
        }
        why = "no such entry";
        return false;
    };
    const auto a = root / "packages" / "aaa" / "tables";
    write_text(a / "tables.json", R"({"schema":"vise.table_merge.v1",
        "clone":[{"table":"register","from":"akane","as":"golfgti","set":{"vehicleClass":"VC_COMPACT"},
                  "sheets":["handlinginfo"]},
                 {"table":"walk","from":"akane","as":"golfgti"},
                 {"table":"handling","from":"akane","as":"golfgti","set":{"fMass":1500.5}}]})");
    const auto b = root / "packages" / "bbb" / "tables";
    write_text(b / "tables.json", R"({"schema":"vise.table_merge.v1",
        "clone":[{"table":"register","from":"akane","as":"golfgti"},
                 {"table":"register","from":"other","as":"golf2"},
                 {"table":"register","from":"nope","as":"golf3"},
                 {"table":"walk","from":"akane","as":"golfgti"},
                 {"table":"handling","from":"akane","as":"golfgti"}]})");
    // A package's own walk entry keeps its name: a clone of that name is skipped.
    const auto c = root / "packages" / "ccc" / "tables";
    write_text(c / "tables.json", R"({"schema":"vise.table_merge.v1",
        "parts":[{"table":"walk","data":"w.bin"}],
        "clone":[{"table":"walk","from":"akane","as":"golf4"}]})");
    Bytes own(16u, std::uint8_t{0});
    put64(own, 0u, key64("golf4"));
    write_file(c / "w.bin", own);
    tmg::LoadReport report;
    const auto built = tmg::load({{"aaa", a}, {"bbb", b}, {"ccc", c}}, reader, report);
    for (const std::string& line : report.messages) {
        std::printf("  note: %s\n", line.c_str());
    }
    check(built.size() == 3u, "register, walk list and handling list served");
    check(report.applied == 5u && report.skipped == 5u,
          "applied: two register clones, one walk clone, one walk part, one handling clone; skipped: a name cloned "
          "twice (three times), a donor not there, a name a walk part holds");
    const auto noted = [&report](std::string_view s) {
        return std::any_of(report.messages.begin(), report.messages.end(),
                           [s](const std::string& m) { return m.find(s) != std::string::npos; });
    };
    check(noted("bbb clone[4] handling akane as golfgti: the handling list has a row named 'golfgti' already"),
          "a handling row cloned twice: the earlier package keeps it");
    for (const tmg::BuiltEntry& e : built) {
        if (e.entry == tmg::find_table(tmg::Kind::Handling)->entry) {
            check(e.by_path() && e.file_name() == "platform/data/vehiclehandling.zmt", "the handling list served by path");
            const tmg::vc::Psin h = tmg::vc::parse(e.bytes);
            const auto golf = handling_item(h, "golfgti");
            check(get16(h.blocks[0], 8u) == 4u && golf.has_value() &&
                      f32_at(h.blocks[3], handling_record(h, *golf, 0u).second) == 1500.5f,
                  "golfgti's handling row, with its fMass");
            continue;
        }
        const Bytes page(e.bytes.begin() + 16, e.bytes.end());
        if (e.entry == tmg::find_table(tmg::Kind::Register)->entry) {
            check(tmg::reg::count(page) == 9u + 5u + 4u, "golfgti (five rows) and golf2 (four rows) added");
        } else {
            const auto rows = tmg::reg::rows(page);
            check(rows.size() == 2u && rows[0].size == 64u, "the walk list has golfgti's and golf4's entries");
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

void test_stock_entries() {
    namespace se = vise_vfs::stock_entries;
    const auto ok = se::parse_manifest(R"({"schema":"vise.stock_entries.v1","description":"d","entries":[
        {"key":"0x0123456789ABCDEF","ext":"zdr","from":"0x00000000000000aa","file":"x\\levels.rpf",
         "archive":"0x00000000000000bb","note":"n"},
        {"key":"0x0000000000000002","ext":"zmt","from":"0x00000000000000cc","file":"data.rpf"}]})");
    check(ok.ok, "an entries manifest parses");
    if (ok.ok) {
        check(ok.entries.size() == 2u && ok.entries[0].key == 0x0123456789abcdefull && ok.entries[0].ext == "zdr" &&
                  ok.entries[0].from == 0xAAu && ok.entries[0].file == "x/levels.rpf" && ok.entries[0].nested == 0xBBu &&
                  ok.entries[1].nested == 0u,
              "entries: keys, archives, nested archives");
    }
    const auto rejects = [](std::string_view items, const char* msg) {
        const auto r = se::parse_manifest(std::string(R"({"schema":"vise.stock_entries.v1","entries":[)") +
                                          std::string(items) + "]}");
        check(!r.ok, msg);
    };
    check(!se::parse_manifest(R"({"schema":"vise.stock_entries.v1","entries":[]})").ok, "no entries");
    check(!se::parse_manifest(R"({"schema":"vise.table_merge.v1","entries":[]})").ok, "wrong schema");
    rejects(R"({"key":"0x01","ext":"zdr","from":"0x00000000000000aa","file":"a.rpf"})", "a short key");
    rejects(R"({"key":"0x00000000000000aa","ext":"zdr","from":"0x00000000000000aa","file":"a.rpf"})",
            "a key the same as from");
    rejects(R"({"key":"0x0000000000000001","ext":"ZDR","from":"0x00000000000000aa","file":"a.rpf"})", "uppercase ext");
    rejects(R"({"key":"0x0000000000000001","from":"0x00000000000000aa","file":"a.rpf"})", "no ext");
    rejects(R"({"key":"0x0000000000000001","ext":"zdr","from":"0x00000000000000aa"})", "no file");
    rejects(R"({"key":"0x0000000000000001","ext":"zdr","from":"0x00000000000000aa","file":"../a.rpf"})",
            "a file outside the title");
    rejects(R"({"key":"0x0000000000000001","ext":"zdr","from":"0x00000000000000aa","file":"a.zip"})", "not an archive");
    rejects(R"({"key":"0x0000000000000001","ext":"zdr","from":"0x00000000000000aa","file":"a.rpf","size":1})",
            "an unknown key");
    rejects(R"({"key":"0x0000000000000001","ext":"zdr","from":"0x00000000000000aa","file":"a.rpf"},
               {"key":"0x0000000000000001","ext":"zdr","from":"0x00000000000000bb","file":"a.rpf"})",
            "one key twice");

    const auto root = make_root("entries");
    const Bytes model = as_rsc8(Bytes(32u, 7u));
    const tmg::StockReader reader = [&](const tmg::StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        if (ref == tmg::StockRef{"levels.rpf", 0xBBu, 0xAAu}) {
            loose = model;
            ext = "zdr";
            return true;
        }
        why = "no such entry";
        return false;
    };
    const auto a = root / "packages" / "aaa" / "entries";
    write_text(a / "entries.json", R"({"schema":"vise.stock_entries.v1","entries":[
        {"key":"0x0000000000000001","ext":"zdr","from":"0x00000000000000aa","file":"levels.rpf","archive":"0x00000000000000bb"},
        {"key":"0x0000000000000002","ext":"zft","from":"0x00000000000000aa","file":"levels.rpf","archive":"0x00000000000000bb"},
        {"key":"0x0000000000000003","ext":"zdr","from":"0x00000000000000cc","file":"levels.rpf"}]})");
    const auto b = root / "packages" / "bbb" / "entries";
    write_text(b / "entries.json", R"({"schema":"vise.stock_entries.v1","entries":[
        {"key":"0x0000000000000001","ext":"zdr","from":"0x00000000000000aa","file":"levels.rpf","archive":"0x00000000000000bb"},
        {"key":"0x0000000000000004","ext":"zdr","from":"0x00000000000000aa","file":"levels.rpf","archive":"0x00000000000000bb"}]})");
    const auto c = root / "packages" / "ccc" / "entries";
    write_text(c / "entries.json", R"({"schema":"vise.stock_entries.v1"})");
    se::LoadReport report;
    const auto built = se::load({{"aaa", a}, {"bbb", b}, {"ccc", c}}, reader, report);
    for (const std::string& line : report.messages) {
        std::printf("  note: %s\n", line.c_str());
    }
    check(report.manifests == 3u && report.bad_manifests == 1u, "three manifests, one rejected");
    check(built.size() == 2u && built[0].entry == 1u && built[1].entry == 4u && built[0].bytes == model &&
              built[0].file_name() == "0x0000000000000001.zdr" && built[0].like == "0x00000000000000aa\n",
          "two entries under their new keys, the stock bytes as they are, a model with from's texture list");
    check(report.added == 2u && report.skipped == 3u && report.bytes == 2u * model.size(),
          "skipped: another type, a stock entry not there, a key taken by an earlier package");
    check(se::format_summary(report, "initial scan").find("2 added, 3 skipped") != std::string::npos, "summary line");
    const auto out = root / "mods" / ".vise_cache" / "entries" / "addon";
    std::string error;
    check(tmg::publish(out, built, error) && read_file(out / "0x0000000000000004.zdr") == model,
          "published under addon/ for the stream index");
    check(vise_vfs::is_early_addon_path(tmg::detail::path_utf8(out / "0x0000000000000004.zdr")),
          "an addon/ path, registered by its number");
    check(!tmg::linked_folder(root / "mods" / ".vise_cache", out) && !tmg::linked_folder(out, out) &&
              tmg::linked_folder(out, root / "packages") == root / "packages",
          "no linked folder on the way; a folder outside the root counts as linked");
#ifndef _WIN32
    // A linked mods/.vise_cache (above the folder's parent): nothing is removed or written through it.
    {
        const auto cache = root / "mods" / ".vise_cache";
        const auto outside = root / "outside";
        const auto stale = outside / "entries" / "addon" / "0x0000000000000009.zdr";
        write_text(stale, "NOT OURS");
        std::error_code lec;
        std::filesystem::remove_all(cache, lec);
        std::filesystem::create_directory_symlink(outside, cache, lec);
        if (!lec) {
            check(tmg::linked_folder(cache, out) == cache, "the linked .vise_cache is found");
            error.clear();
            check(!tmg::publish(out, {}, error, true, cache) && !error.empty() && std::filesystem::exists(stale),
                  "a stale entry behind a linked .vise_cache is not removed");
            error.clear();
            check(!tmg::publish(out, built, error, true, cache) &&
                      !std::filesystem::exists(outside / "entries" / "addon" / "0x0000000000000004.zdr"),
                  "nor an entry written through it");
            std::filesystem::remove(cache, lec);
        }
    }
#endif
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// Entries named instead of numbered (a sheet is looked up by the hash of its name), with a
// S21DIFF1 over the stock bytes.
void test_stock_entries_by_name() {
    namespace se = vise_vfs::stock_entries;
    const auto ok = se::parse_manifest(R"({"schema":"vise.stock_entries.v1","entries":[
        {"name":"mycar_hullinfo","ext":"zmt","from":"0x00000000000000aa","file":"packs.rpf","diff":"d\\hull.s21diff"},
        {"key":"0x0000000000000002","ext":"zmt","from":"0x00000000000000aa","file":"packs.rpf"}]})");
    check(ok.ok, "an entries manifest with a name and a diff parses");
    if (ok.ok) {
        check(ok.entries[0].name == "mycar_hullinfo" &&
                  ok.entries[0].key == vise_vfs::stem_hash64("mycar_hullinfo") && ok.entries[0].diff == "d/hull.s21diff" &&
                  ok.entries[0].file_name() == "mycar_hullinfo.zmt" && ok.entries[1].name.empty() &&
                  ok.entries[1].diff.empty() && ok.entries[1].file_name() == "0x0000000000000002.zmt",
              "entries: a name is served under it and keyed by its hash, a diff path normalized");
    }
    const auto rejects = [](std::string_view items, const char* msg) {
        const auto r = se::parse_manifest(std::string(R"({"schema":"vise.stock_entries.v1","entries":[)") +
                                          std::string(items) + "]}");
        check(!r.ok, msg);
    };
    rejects(R"({"key":"0x0000000000000001","name":"a","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"})",
            "a key and a name");
    rejects(R"({"ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"})", "neither a key nor a name");
    rejects(R"({"name":"MyCar","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"})", "an uppercase name");
    rejects(R"({"name":"my/car","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"})", "a name with a slash");
    rejects(R"({"name":"0x0000000000000001","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"})",
            "a name that is a key");
    rejects(R"({"name":"0x0000000000000000","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"})",
            "a name that is the zero key");
    for (const char* device : {"con", "nul", "com1", "lpt9"}) {
        rejects(std::string(R"({"name":")") + device + R"(","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"})",
                "a Windows device name");
    }
    check(se::valid_name("com0") && se::valid_name("console") && se::valid_name("nul_x"),
          "names that only start like a device name");
    rejects(std::string(R"({"name":")") + std::string(81u, 'a') + R"(","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"})",
            "a name over 80 bytes");
    check(se::parse_manifest(std::string(R"({"schema":"vise.stock_entries.v1","entries":[{"name":")") +
                             std::string(80u, 'a') +
                             R"(","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"}]})")
              .ok,
          "a name of 80 bytes");
    rejects(R"({"name":"mycar","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"},
               {"name":"mycar","ext":"zmt","from":"0x00000000000000bb","file":"a.rpf"})",
            "one name twice");
    rejects(R"({"name":"mycar","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"},
               {"key":"0x)" + tmg::detail::hex64(vise_vfs::stem_hash64("mycar")) +
                R"(","ext":"zmt","from":"0x00000000000000bb","file":"a.rpf"})",
            "a name and the key of its hash");
    rejects(R"({"name":"stock","ext":"zmt","from":"0x)" + tmg::detail::hex64(vise_vfs::stem_hash64("stock")) +
                R"(","file":"a.rpf"})",
            "a name whose hash is from");
    rejects(R"({"name":"mycar","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf","diff":"../x.s21diff"})",
            "a diff outside entries/");
    rejects(R"({"name":"mycar","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf","diff":1})", "a diff not a path");

    const auto root = make_root("entries-by-name");
    const Bytes plain = text("PSIN-sheet-of-32-bytes..........");
    const Bytes page(32u, 7u);
    const Bytes resource = as_rsc8(page);
    const tmg::StockReader reader = [&](const tmg::StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        if (ref == tmg::StockRef{"packs.rpf", 0u, 0xAAu}) {
            loose = plain;
            ext = "zmt";
            return true;
        }
        if (ref == tmg::StockRef{"levels.rpf", 0u, 0xBBu}) {
            loose = resource;
            ext = "zft";
            return true;
        }
        why = "no such entry";
        return false;
    };
    const auto a = root / "packages" / "aaa" / "entries";
    write_text(a / "entries.json", R"({"schema":"vise.stock_entries.v1","entries":[
        {"name":"mycar_hullinfo","ext":"zmt","from":"0x00000000000000aa","file":"packs.rpf","diff":"hull.s21diff"},
        {"name":"mycar_body","ext":"zft","from":"0x00000000000000bb","file":"levels.rpf","diff":"body.s21diff"},
        {"name":"mycar_vehicleinfostr","ext":"zmt","from":"0x00000000000000aa","file":"packs.rpf","diff":"old.s21diff"},
        {"name":"mycar_lights","ext":"zmt","from":"0x00000000000000aa","file":"packs.rpf","diff":"missing.s21diff"},
        {"name":"mycar_plain","ext":"zmt","from":"0x00000000000000aa","file":"packs.rpf"}]})");
    write_file(a / "hull.s21diff", make_diff(plain, {{4u, text("HULL")}}));
    write_file(a / "body.s21diff", make_diff(page, {{0u, text("BODY")}}));
    write_file(a / "old.s21diff", make_diff(text("another game version's sheet..."), {{0u, text("X")}}));
    const auto b = root / "packages" / "bbb" / "entries";
    write_text(b / "entries.json", R"({"schema":"vise.stock_entries.v1","entries":[
        {"name":"mycar_hullinfo","ext":"zmt","from":"0x00000000000000aa","file":"packs.rpf"}]})");
    se::LoadReport report;
    const auto built = se::load({{"aaa", a}, {"bbb", b}}, reader, report);
    for (const std::string& line : report.messages) {
        std::printf("  note: %s\n", line.c_str());
    }
    Bytes hull = plain;
    std::copy_n("HULL", 4u, hull.begin() + 4);
    Bytes body = page;
    std::copy_n("BODY", 4u, body.begin());
    check(built.size() == 3u && report.added == 3u && report.skipped == 3u, "three added; skipped: a diff for "
                                                                           "another entry, a missing diff, a name taken");
    if (built.size() == 3u) {
        check(built[0].file_name() == "mycar_hullinfo.zmt" && built[0].entry == vise_vfs::stem_hash64("mycar_hullinfo") &&
                  built[0].bytes == hull,
              "a named entry with its diff applied");
        check(built[1].file_name() == "mycar_body.zft" && built[1].bytes == as_rsc8(body),
              "a resource's diff applies to its page, the RSC8 header kept");
        check(built[2].file_name() == "mycar_plain.zmt" && built[2].bytes == plain, "a named entry without a diff");
    }
    const auto has = [&report](std::string_view s) {
        return std::any_of(report.messages.begin(), report.messages.end(),
                           [s](const std::string& m) { return m.find(s) != std::string::npos; });
    };
    check(has("aaa entries[2] mycar_vehicleinfostr.zmt: diff old.s21diff: not the expected game entry"),
          "a diff for other stock bytes is skipped with its reason");
    check(has("aaa entries[3] mycar_lights.zmt: diff missing.s21diff is missing"), "a missing diff is skipped");
    check(has("bbb entries[0] mycar_hullinfo.zmt: the name is aaa's already"), "a name taken by an earlier package");

    const auto out = root / "mods" / ".vise_cache" / "entries" / "addon";
    std::string error;
    check(tmg::publish(out, built, error, true) && read_file(out / "mycar_hullinfo.zmt") == hull &&
              read_file(out / "mycar_body.zft") == as_rsc8(body),
          "published under addon/ by name");
    check(vise_vfs::is_early_addon_path(tmg::detail::path_utf8(out / "mycar_hullinfo.zmt")),
          "an addon/ path, registered by its name");
    const std::vector<tmg::BuiltEntry> fewer(built.begin(), built.begin() + 1);
    check(tmg::publish(out, fewer, error, true) && std::filesystem::exists(out / "mycar_hullinfo.zmt") &&
              !std::filesystem::exists(out / "mycar_body.zft") && !std::filesystem::exists(out / "mycar_plain.zmt"),
          "a Rescan that serves fewer named entries removes the others");
    write_text(root / "tables-out" / "keep.zmt", "a package's own file");
    check(tmg::publish(root / "tables-out", {}, error) && std::filesystem::exists(root / "tables-out" / "keep.zmt"),
          "without own_folder, a named file that is not a table stays");
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// A model served under a new key or name takes a texture list: `from`'s, or the donor its
// `like` names, through a `.like` sidecar written next to it.
void test_stock_entries_like() {
    namespace se = vise_vfs::stock_entries;
    const auto ok = se::parse_manifest(R"({"schema":"vise.stock_entries.v1","entries":[
        {"key":"0x0000000000000001","ext":"zft","from":"0x00000000000000aa","file":"a.rpf"},
        {"key":"0x0000000000000002","ext":"zdr","from":"0x00000000000000aa","file":"a.rpf","like":"Blista"},
        {"key":"0x0000000000000003","ext":"zdd","from":"0x00000000000000aa","file":"a.rpf","like":"0x00000000000000BB"},
        {"key":"0x0000000000000004","ext":"zft","from":"0x00000000000000aa","file":"a.rpf","like":false},
        {"key":"0x0000000000000005","ext":"zmt","from":"0x00000000000000aa","file":"a.rpf"},
        {"name":"mycar","ext":"zft","from":"0x00000000000000aa","file":"a.rpf","like":"car-2.hi"}]})");
    check(ok.ok, "an entries manifest with like parses");
    if (ok.ok) {
        check(ok.entries[0].like == "0x00000000000000aa" && ok.entries[1].like == "blista" &&
                  ok.entries[2].like == "0x00000000000000bb" && ok.entries[3].like.empty() &&
                  ok.entries[4].like.empty() && ok.entries[5].like == "car-2.hi",
              "like: from by default for a model, a name lowercased, a key, false for none, none for a sheet");
    }
    const auto rejects = [](std::string_view like, const char* ext, const char* msg) {
        const auto r = se::parse_manifest(
            std::string(R"({"schema":"vise.stock_entries.v1","entries":[{"key":"0x0000000000000001","ext":")") + ext +
            R"(","from":"0x00000000000000aa","file":"a.rpf","like":)" + std::string(like) + "}]}");
        check(!r.ok, msg);
    };
    rejects(R"("blista")", "zmt", "like on an entry that is not a model");
    rejects("false", "zmt", "like false on an entry that is not a model");
    rejects(R"("")", "zft", "an empty like");
    rejects("true", "zft", "like true");
    rejects("1", "zft", "like a number");
    rejects(R"("a b")", "zft", "like with a space");
    rejects(R"("blista # x")", "zft", "like with a comment");
    rejects(R"("a\nb")", "zft", "like with two lines");
    rejects(R"("a/b")", "zft", "like with a slash");
    rejects(R"("0x12")", "zft", "like with a short key");
    rejects(std::string("\"") + std::string(256u, 'a') + "\"", "zft", "like over 255 bytes");
    check(se::like_donor(std::string(255u, 'A')) == std::string(255u, 'a'), "a donor name of 255 bytes");

    const auto root = make_root("entries-like");
    const Bytes model = as_rsc8(Bytes(32u, 7u));
    const Bytes sheet = text("PSIN-sheet");
    const tmg::StockReader reader = [&](const tmg::StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        if (ref == tmg::StockRef{"levels.rpf", 0u, 0xAAu}) {
            loose = model;
            ext = "zft";
            return true;
        }
        if (ref == tmg::StockRef{"packs.rpf", 0u, 0xCCu}) {
            loose = sheet;
            ext = "zmt";
            return true;
        }
        why = "no such entry";
        return false;
    };
    const auto a = root / "packages" / "aaa" / "entries";
    write_text(a / "entries.json", R"({"schema":"vise.stock_entries.v1","entries":[
        {"key":"0x0000000000000001","ext":"zft","from":"0x00000000000000aa","file":"levels.rpf"},
        {"name":"mycar","ext":"zft","from":"0x00000000000000aa","file":"levels.rpf","like":"blista"},
        {"key":"0x0000000000000002","ext":"zft","from":"0x00000000000000aa","file":"levels.rpf","like":false},
        {"name":"mycar_hullinfo","ext":"zmt","from":"0x00000000000000cc","file":"packs.rpf"}]})");
    se::LoadReport report;
    const auto built = se::load({{"aaa", a}}, reader, report);
    check(built.size() == 4u && report.added == 4u && report.skipped == 0u, "four entries added");
    if (built.size() == 4u) {
        check(built[0].like == "0x00000000000000aa\n" && built[1].like == "blista\n" && built[2].like.empty() &&
                  built[3].like.empty(),
              "the sidecar text of each entry");
    }
    const auto entries = root / "mods" / ".vise_cache" / "entries";
    const auto out = entries / "addon";
    std::string error;
    check(tmg::publish(out, built, error, true) && read_file(out / "0x0000000000000001.zft") == model &&
              read_file(out / "0x0000000000000001.zft.like") == text("0x00000000000000aa\n") &&
              read_file(out / "mycar.zft.like") == text("blista\n") &&
              !std::filesystem::exists(out / "0x0000000000000002.zft.like") &&
              !std::filesystem::exists(out / "mycar_hullinfo.zmt.like"),
          "a .like sidecar next to each model that takes a list, none next to the others");

    // The stream scan of the entries folder finds the sidecars, and the models take the donors.
    const auto loose = root / "mods" / "stream";
    std::filesystem::create_directories(loose);
    vise_vfs::StreamIndex index;
    const auto st = index.scan(loose, 65536u, {entries});
    std::vector<std::string> messages;
    const auto donors = vise_vfs::load_like(st.like_sidecars, index.snapshot_entries(), messages);
    for (const std::string& line : messages) {
        std::printf("  note: %s\n", line.c_str());
    }
    check(st.like_sidecars.size() == 2u && donors.size() == 2u && messages.empty(), "both sidecars used");
    const auto donor_of = [&donors](std::string_view leaf) -> const vise_vfs::TextureDonor* {
        for (const auto& d : donors) {
            if (std::filesystem::path(d.stream_path).filename().string() == leaf) {
                return &d;
            }
        }
        return nullptr;
    };
    const auto* by_key = donor_of("0x0000000000000001.zft");
    const auto* by_name = donor_of("mycar.zft");
    check(by_key != nullptr && by_key->hash64 == 0xAAu && by_key->hash32 == 0u && by_key->label == "0x00000000000000aa",
          "a model under a new key takes from's list, by its number");
    check(by_name != nullptr && by_name->hash64 == vise_vfs::stem_hash64("blista") &&
              by_name->hash32 == vise_vfs::like_joaat("blista") && by_name->label == "blista",
          "a model under a new name takes the list of the donor its like names");

    // A Rescan where the model takes no list any more removes its sidecar.
    std::vector<tmg::BuiltEntry> fewer = built;
    fewer[0].like.clear();
    check(tmg::publish(out, fewer, error, true) && std::filesystem::exists(out / "0x0000000000000001.zft") &&
              !std::filesystem::exists(out / "0x0000000000000001.zft.like") &&
              std::filesystem::exists(out / "mycar.zft.like"),
          "a Rescan removes a sidecar no longer written");
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// A model served from `entries/entries.json` can also declare extra 64-bit texture keys
// via `"textures"`, published as a sibling `<file>.textures` sidecar (#784).
void test_stock_entries_textures() {
    namespace se = vise_vfs::stock_entries;
    const auto ok = se::parse_manifest(R"({"schema":"vise.stock_entries.v1","entries":[
        {"key":"0x0000000000000001","ext":"zft","from":"0x00000000000000aa","file":"a.rpf",
         "textures":["0xfffaaf03d8994415","0x24F99B4113561B3F","0xfffaaf03d8994415"]},
        {"name":"mycar","ext":"zdr","from":"0x00000000000000aa","file":"a.rpf","like":false,
         "textures":["0x1122334455667788"]}]})");
    check(ok.ok, "entries manifest with textures parses");
    if (ok.ok) {
        check(ok.entries[0].textures.size() == 2u &&
                  ok.entries[0].textures[0] == 0xFFFAAF03D8994415ull &&
                  ok.entries[0].textures[1] == 0x24F99B4113561B3Full,
              "textures keys parsed and deduplicated");
        check(ok.entries[1].like.empty() && ok.entries[1].textures.size() == 1u &&
                  ok.entries[1].textures[0] == 0x1122334455667788ull,
              "textures works with like:false");
    }

    const auto rejects = [](std::string_view textures_json, const char* ext, const char* msg) {
        const auto r = se::parse_manifest(
            std::string(R"({"schema":"vise.stock_entries.v1","entries":[{"key":"0x0000000000000001","ext":")") + ext +
            R"(","from":"0x00000000000000aa","file":"a.rpf","textures":)" + std::string(textures_json) + "}]}");
        check(!r.ok, msg);
    };
    rejects(R"(["0x1122334455667788"])", "zmt", "textures rejected on non-model ext");
    rejects(R"([])", "zft", "empty textures array rejected");
    rejects(R"("0x1122334455667788")", "zft", "non-array textures rejected");
    rejects(R"([123])", "zft", "numeric texture entry rejected");
    rejects(R"(["0x1234"])", "zft", "short texture key rejected");
    rejects(R"(["0x0000000000000000"])", "zft", "zero texture key rejected");

    const auto root = make_root("entries-textures");
    const Bytes model = as_rsc8(Bytes(32u, 9u));
    const tmg::StockReader reader = [&](const tmg::StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        if (ref == tmg::StockRef{"levels.rpf", 0u, 0xAAu}) {
            loose = model;
            ext = "zft";
            return true;
        }
        why = "no such entry";
        return false;
    };
    const auto a = root / "packages" / "aaa" / "entries";
    write_text(a / "entries.json", R"({"schema":"vise.stock_entries.v1","entries":[
        {"name":"badgecar","ext":"zft","from":"0x00000000000000aa","file":"levels.rpf",
         "like":"blista","textures":["0xfffaaf03d8994415","0x24f99b4113561b3f"]}]})");
    se::LoadReport report;
    const auto built = se::load({{"aaa", a}}, reader, report);
    check(built.size() == 1u && report.added == 1u && report.skipped == 0u, "entry with textures built");
    const auto entries = root / "mods" / ".vise_cache" / "entries";
    const auto out = entries / "addon";
    std::string error;
    check(tmg::publish(out, built, error, true) &&
              read_file(out / "badgecar.zft.like") == text("blista\n") &&
              read_file(out / "badgecar.zft.textures") ==
                  text("0xfffaaf03d8994415\n0x24f99b4113561b3f\n"),
          "publish writes both .like and .textures sidecars");

    const auto loose = root / "mods" / "stream";
    std::filesystem::create_directories(loose);
    vise_vfs::StreamIndex index;
    const auto st = index.scan(loose, 65536u, {entries});
    std::vector<std::string> messages;
    const auto additions = vise_vfs::load_textures(st.textures_sidecars, index.snapshot_entries(), messages);
    check(st.textures_sidecars.size() == 1u && additions.size() == 1u && messages.empty() &&
              additions[0].keys == std::vector<uint64_t>{0xFFFAAF03D8994415ull, 0x24F99B4113561B3Full},
          "stream scan loads published .textures sidecar");

    // Rescan without textures removes the stale .textures sidecar.
    std::vector<tmg::BuiltEntry> stripped = built;
    stripped[0].textures.clear();
    check(tmg::publish(out, stripped, error, true) &&
              std::filesystem::exists(out / "badgecar.zft.like") &&
              !std::filesystem::exists(out / "badgecar.zft.textures"),
          "rescan removes stale .textures sidecar");

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// The served table and a package's copy of it by name are one asset: the table wins,
// a loose copy wins over the table.
void test_served_over_named_copy() {
    static_assert(vise_vfs::stem_hash64("vehiclecontent") == 0xfbdbcf412c1e487full);
    static_assert(vise_vfs::stem_hash64("lights_and_vehicleinfo") == 0x6c515f365f7bdf08ull);
    static_assert(vise_vfs::stem_hash64("vehicles_cars_compact") == 0x92769c3150ab96c9ull);
    // data.rpf keys its entries by their path: the title opens this one as platform:/data/vehiclehandling.zmt.
    static_assert(vise_vfs::stem_hash64("data/vehiclehandling") == 0xffa84d3f6db63be3ull);
    const auto root = make_root("served");
    const auto loose = root / "mods" / "stream";
    const auto cache = root / "mods" / ".vise_cache" / "tables";
    const auto pkg = root / "packages" / "aaa" / "stream";
    std::filesystem::create_directories(loose);
    write_text(cache / "vehiclecontent.zmt", "MERGED");
    write_text(pkg / "vehiclecontent.zmt", "WHOLE COPY");
    write_text(pkg / "other.zmt", "OTHER");
    const auto kept = [base = std::filesystem::weakly_canonical(root)](const vise_vfs::StreamIndex& index) {
        std::vector<std::string> out;
        for (const auto& e : index.snapshot_entries()) {
            out.push_back(std::filesystem::path(e.local_utf8_path).lexically_relative(base).generic_string());
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    vise_vfs::StreamIndex index;
    const auto st = index.scan(loose, 65536u, {cache, pkg});
    check(st.skipped_stem_collisions == 1u &&
              kept(index) == std::vector<std::string>{"mods/.vise_cache/tables/vehiclecontent.zmt",
                                                      "packages/aaa/stream/other.zmt"},
          "the merged table wins over a package's copy by name");
    write_text(loose / "vehiclecontent.zmt", "LOOSE");
    const auto st2 = index.scan(loose, 65536u, {cache, pkg});
    check(st2.skipped_stem_collisions == 2u &&
              kept(index) == std::vector<std::string>{"mods/stream/vehiclecontent.zmt",
                                                      "packages/aaa/stream/other.zmt"},
          "a loose copy by name wins over the merged table");
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// The tints list: built only when asked (allow_unsigned_archives), given in the report.
void test_load_tints() {
    const auto root = make_root("tints");
    std::string stock_text = "<x>\r\n  <data>\r\n";
    for (int i = 0; i < 8; ++i) {
        stock_text += "    <Item>a</Item>\r\n";
    }
    stock_text += "  </data>\r\n</x>\r\n";
    const Bytes stock = text(stock_text);
    const tmg::TableInfo* t = tmg::find_table(tmg::Kind::Tints);
    const tmg::StockRef tints_ref{std::string(t->archive), t->nested, t->entry};
    std::string stock_ext;
    const tmg::StockReader reader = [&](const tmg::StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        if (ref == tints_ref) {
            loose = stock;
            ext = stock_ext;
            return true;
        }
        why = "no such entry";
        return false;
    };
    const auto a = root / "packages" / "aaa" / "tables";
    write_text(a / "tables.json", R"({"schema":"vise.table_merge.v1","parts":[{"table":"tints","data":"c.xml"}]})");
    write_text(a / "c.xml", "<Item>c</Item>\r\n");
    const auto b = root / "packages" / "bbb" / "tables";
    write_text(b / "tables.json", R"({"schema":"vise.table_merge.v1",
        "parts":[{"table":"tints","data":"bad.xml"},{"table":"tints","data":"d.xml"}]})");
    write_text(b / "bad.xml", "<Item>e</Item>junk");
    write_text(b / "d.xml", "<Item>d</Item>\r\n");
    const std::vector<tmg::PackageTables> order{{"aaa", a}, {"bbb", b}};

    tmg::LoadReport off;
    const auto none = tmg::load(order, reader, off);
    check(none.empty() && !off.tints && off.skipped == 3u, "tints not built unless asked");

    tmg::LoadReport on;
    const auto built = tmg::load(order, reader, on, true);
    for (const std::string& line : on.messages) {
        std::printf("  note: %s\n", line.c_str());
    }
    check(built.empty() && on.tints.has_value(), "tints given in the report, not served as an entry");
    if (on.tints) {
        const std::string out(on.tints->bytes.begin(), on.tints->bytes.end());
        check(out.find("\n<Item>a</Item>\r\n<Item>c</Item>\r\n<Item>d</Item>\r\n</data>") != std::string::npos &&
                  on.tints->bytes.size() <= stock.size() && on.tints->packages == "aaa, bbb",
              "tints items after the last one, in the stock list's size");
    }
    check(on.applied == 2u && on.skipped == 1u, "a part that is not a list of items skipped");

    stock_ext = "zmt";
    tmg::LoadReport typed;
    (void)tmg::load(order, reader, typed, true);
    check(!typed.tints && typed.skipped == 3u, "a typed stock entry is not the tints list");

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// Untyped entries of common.rpf and audio.rpf replaced whole (`replace`): parsed, checked
// against the stock entry and given in the report only when the rebuilt archives are asked for.
void test_load_replace() {
    const auto parse = [](std::string_view body) {
        return tmg::parse_manifest(std::string(R"({"schema":"vise.table_merge.v1","replace":)") + std::string(body) +
                                   "}");
    };
    const tmg::ParseResult ok =
        parse(R"([{"entry":"0x00000000000000a1","file":"Common.rpf","data":"a.xml","note":"n"}])");
    check(ok.ok && ok.manifest.replaces.size() == 1u && ok.manifest.replaces[0].entry == 0xa1u &&
              ok.manifest.replaces[0].file == "common.rpf" && ok.manifest.replaces[0].data == "a.xml",
          "replace parsed, the archive named in any case");
    check(!parse(R"([{"entry":"0x00000000000000a1","file":"data.rpf","data":"a.xml"}])").ok,
          "replace: common.rpf or audio.rpf only");
    const tmg::ParseResult audio = parse(R"([{"entry":"0x247939e0c7e03c72","file":"AUDIO.rpf","data":"a.txt"},
                                             {"entry":"0x00000000000000a1","file":"audio.rpf","data":"b.txt"},
                                             {"entry":"0x00000000000000a1","file":"common.rpf","data":"c.xml"}])");
    check(audio.ok && audio.manifest.replaces.size() == 3u && audio.manifest.replaces[0].file == "audio.rpf" &&
              audio.manifest.replaces[1].file == "audio.rpf" && audio.manifest.replaces[2].file == "common.rpf",
          "replace: audio.rpf in any case, the tints list's key outside common.rpf, one key in both archives");
    check(!parse(R"([{"entry":"0x00000000000000a1","file":"audio.rpf","data":"a.txt"},
                     {"entry":"0x00000000000000A1","file":"Audio.rpf","data":"b.txt"}])").ok,
          "replace: an entry once per archive per manifest");
    check(!parse(R"([{"entry":"0x247939e0c7e03c72","file":"common.rpf","data":"a.xml"}])").ok,
          "replace: not the tints list");
    check(!parse(R"([{"entry":"tints","file":"common.rpf","data":"a.xml"}])").ok, "replace: a key, not a table name");
    check(!parse(R"([{"entry":"0x00000000000000a1","file":"common.rpf","data":"a.xml"},
                     {"entry":"0x00000000000000A1","file":"common.rpf","data":"b.xml"}])").ok,
          "replace: an entry once per manifest");
    check(!parse(R"([{"entry":"0x00000000000000a1","file":"common.rpf","data":"a.xml","ext":"xml"}])").ok,
          "replace: unknown key");
    check(!parse(R"([{"entry":"0x00000000000000a1","file":"common.rpf","data":"../a.xml"}])").ok,
          "replace: data inside tables/");
    check(!parse(R"({"entry":"0x00000000000000a1"})").ok, "replace: an array");

    const auto root = make_root("replace");
    const tmg::StockReader reader = [](const tmg::StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        if (ref.file == "audio.rpf" && ref.nested == 0u && ref.entry == 0xa1u) {
            loose = text("BaseCommon:game_common:GameObjects\n");
            ext.clear();
            return true;
        }
        if (ref.file != "common.rpf" || ref.nested != 0u) {
            why = "not common.rpf";
            return false;
        }
        if (ref.entry == 0xa1u) {
            loose = text("<a>stock</a>");
            ext.clear();
            return true;
        }
        if (ref.entry == 0xb2u) {
            loose = text("typed");
            ext = "zmt";
            return true;
        }
        why = "no such entry";
        return false;
    };
    const auto a = root / "packages" / "aaa" / "tables";
    write_text(a / "tables.json", R"({"schema":"vise.table_merge.v1","replace":[
        {"entry":"0x00000000000000a1","file":"common.rpf","data":"a.xml"},
        {"entry":"0x00000000000000b2","file":"common.rpf","data":"b.bin"},
        {"entry":"0x00000000000000c3","file":"common.rpf","data":"c.xml"},
        {"entry":"0x00000000000000d4","file":"common.rpf","data":"missing.xml"},
        {"entry":"0x00000000000000a1","file":"audio.rpf","data":"names.txt"}]})");
    write_text(a / "a.xml", "<a>a longer list than the stock one</a>");
    write_text(a / "b.bin", "bytes");
    write_text(a / "c.xml", "<c/>");
    write_text(a / "names.txt", "BaseCommon:game_common:GameObjects\nBaseCommon:my_sounds:GameObjects\n");
    const auto b = root / "packages" / "bbb" / "tables";
    write_text(b / "tables.json", R"({"schema":"vise.table_merge.v1","replace":[
        {"entry":"0x00000000000000a1","file":"common.rpf","data":"a.xml"}]})");
    write_text(b / "a.xml", "<a>bbb</a>");
    const std::vector<tmg::PackageTables> order{{"aaa", a}, {"bbb", b}};

    tmg::LoadReport off;
    const auto none = tmg::load(order, reader, off);
    check(none.empty() && off.replaced.empty() && off.skipped == 6u && off.bad_manifests == 0u,
          "replaced entries skipped unless the rebuilt common.rpf is asked for");

    tmg::LoadReport on;
    const auto built = tmg::load(order, reader, on, true);
    for (const std::string& line : on.messages) {
        std::printf("  note: %s\n", line.c_str());
    }
    check(built.empty() && !on.tints && on.replaced.size() == 2u, "two entries replaced, not served as entries");
    if (on.replaced.size() == 2u) {
        const tmg::ReplacedEntry& r = on.replaced[0];
        check(r.entry == 0xa1u && r.file == "common.rpf" && r.package == "aaa" &&
                  r.bytes == text("<a>a longer list than the stock one</a>"),
              "the earlier package keeps an entry two replace, whatever its size");
        const tmg::ReplacedEntry& n = on.replaced[1];
        check(n.entry == 0xa1u && n.file == "audio.rpf" && n.package == "aaa" &&
                  n.bytes == text("BaseCommon:game_common:GameObjects\nBaseCommon:my_sounds:GameObjects\n") &&
                  n.label.find("audio.rpf/0x00000000000000a1") != std::string::npos,
              "an untyped audio.rpf entry with the key of a common.rpf one replaced too, for audio.rpf");
    }
    const auto noted = [&on](std::string_view what) {
        return std::any_of(on.messages.begin(), on.messages.end(),
                           [what](const std::string& m) { return m.find(what) != std::string::npos; });
    };
    check(std::any_of(on.built.begin(), on.built.end(),
                      [](const std::string& m) { return m.find("in the rebuilt audio.rpf") != std::string::npos; }),
          "an audio.rpf entry goes in the rebuilt audio.rpf");
    check(on.applied == 2u && on.skipped == 4u && noted("replaced by aaa already") && noted(".zmt entry") &&
              noted("no such entry") && noted("missing.xml"),
          "a duplicate, a typed entry, a missing entry and a missing file skipped, each with a line");

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

}  // namespace

int main() {
    test_fnv_and_diff();
    test_register_merge();
    test_walk_merge();
    test_psin_roundtrip_and_checksum();
    test_content_merge();
    test_psin_append();
    test_tints_and_rig();
    test_loose_rsc8();
    test_register_clone();
    test_register_clone_typed_set();
    test_register_clone_body();
    test_handling_clone();
    test_walk_clone();
    test_manifest();
    test_load();
    test_load_clones();
    test_stock_entries();
    test_stock_entries_by_name();
    test_stock_entries_like();
    test_stock_entries_textures();
    test_served_over_named_copy();
    test_load_tints();
    test_load_replace();
    std::printf("vise_vfs_table_merge_tests: %d passed, %d failed\n", g_passes, g_failures);
    return g_failures == 0 ? 0 : 1;
}
