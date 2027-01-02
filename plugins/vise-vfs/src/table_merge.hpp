#pragma once

// Shared-table merges for add-on vehicles (`packages/<id>/tables/tables.json`,
// schema `vise.table_merge.v1`). Header-only, C++20, portable: the merge logic,
// manifest parsing and validation, and the loader that turns active packages into
// merged copies of stock table entries. The stock entries are read from the title's
// own archives (rpf9.hpp). Serving the copies goes through the Layer 2 entry-number
// path (`0x<16 hex>.zmt`), see plugin_entry.cpp.
//
// The merge logic is a port of the s21carloader builder (`src/builder/src/main.rs`
// diff_apply, `reg.rs`, `vc.rs`):
//   Copyright (c) 2026 S21
//   MIT License. The full notice is in docs/licenses/s21carloader.txt.
// Layouts are those the builder knows; nothing here goes beyond them.

#include "package_paths.hpp"
#include "rpf9.hpp"
#include "stream_index.hpp"
#include "xml_patch_engine.hpp"

#include <vise/mod_package.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vise_vfs::table_merge {

using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;

// A table or file that cannot be merged: the builder's `bail!` / `ensure!`.
struct MergeError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

namespace detail {

[[noreturn]] inline void fail(const std::string& message) {
    throw MergeError(message);
}

inline void ensure(bool condition, const char* message) {
    if (!condition) {
        fail(message);
    }
}

inline void need(View d, std::size_t at, std::size_t n) {
    if (at > d.size() || d.size() - at < n) {
        fail("cut short");
    }
}

[[nodiscard]] inline std::uint16_t u16(View d, std::size_t at) {
    need(d, at, 2u);
    return static_cast<std::uint16_t>(d[at] | (d[at + 1u] << 8u));
}

[[nodiscard]] inline std::uint32_t u32(View d, std::size_t at) {
    need(d, at, 4u);
    std::uint32_t v = 0u;
    for (std::size_t i = 0; i < 4u; ++i) {
        v |= static_cast<std::uint32_t>(d[at + i]) << (8u * i);
    }
    return v;
}

[[nodiscard]] inline std::uint64_t u64(View d, std::size_t at) {
    need(d, at, 8u);
    std::uint64_t v = 0u;
    for (std::size_t i = 0; i < 8u; ++i) {
        v |= static_cast<std::uint64_t>(d[at + i]) << (8u * i);
    }
    return v;
}

[[nodiscard]] inline std::uint32_t be32(View d, std::size_t at) {
    need(d, at, 4u);
    return (static_cast<std::uint32_t>(d[at]) << 24u) | (static_cast<std::uint32_t>(d[at + 1u]) << 16u) |
           (static_cast<std::uint32_t>(d[at + 2u]) << 8u) | static_cast<std::uint32_t>(d[at + 3u]);
}

inline void put16(Bytes& d, std::size_t at, std::uint16_t v) {
    need(d, at, 2u);
    d[at] = static_cast<std::uint8_t>(v);
    d[at + 1u] = static_cast<std::uint8_t>(v >> 8u);
}

inline void put32(Bytes& d, std::size_t at, std::uint32_t v) {
    need(d, at, 4u);
    for (std::size_t i = 0; i < 4u; ++i) {
        d[at + i] = static_cast<std::uint8_t>(v >> (8u * i));
    }
}

inline void put64(Bytes& d, std::size_t at, std::uint64_t v) {
    need(d, at, 8u);
    for (std::size_t i = 0; i < 8u; ++i) {
        d[at + i] = static_cast<std::uint8_t>(v >> (8u * i));
    }
}

inline void put_be32(Bytes& d, std::size_t at, std::uint32_t v) {
    need(d, at, 4u);
    d[at] = static_cast<std::uint8_t>(v >> 24u);
    d[at + 1u] = static_cast<std::uint8_t>(v >> 16u);
    d[at + 2u] = static_cast<std::uint8_t>(v >> 8u);
    d[at + 3u] = static_cast<std::uint8_t>(v);
}

inline void push32(Bytes& d, std::uint32_t v) {
    for (std::size_t i = 0; i < 4u; ++i) {
        d.push_back(static_cast<std::uint8_t>(v >> (8u * i)));
    }
}

inline void push64(Bytes& d, std::uint64_t v) {
    for (std::size_t i = 0; i < 8u; ++i) {
        d.push_back(static_cast<std::uint8_t>(v >> (8u * i)));
    }
}

inline void append(Bytes& d, View s) {
    d.insert(d.end(), s.begin(), s.end());
}

[[nodiscard]] inline Bytes slice(View d, std::size_t at, std::size_t n) {
    need(d, at, n);
    return Bytes(d.begin() + static_cast<std::ptrdiff_t>(at), d.begin() + static_cast<std::ptrdiff_t>(at + n));
}

[[nodiscard]] inline Bytes range(View d, std::size_t from, std::size_t to) {
    ensure(from <= to, "cut short");
    return slice(d, from, to - from);
}

inline void pad(Bytes& v, std::size_t al) {
    const std::size_t n = (al - v.size() % al) % al;
    v.resize(v.size() + n, 0u);
}

[[nodiscard]] inline std::size_t round_up(std::size_t v, std::size_t al) {
    return (v + al - 1u) / al * al;
}

[[nodiscard]] inline bool all_zero(View d, std::size_t from, std::size_t to) {
    ensure(from <= to && to <= d.size(), "cut short");
    return std::all_of(d.begin() + static_cast<std::ptrdiff_t>(from), d.begin() + static_cast<std::ptrdiff_t>(to),
                       [](std::uint8_t c) { return c == 0u; });
}

[[nodiscard]] inline std::string hex64(std::uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

[[nodiscard]] inline std::string hex32(std::uint32_t v) {
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%x", static_cast<unsigned>(v));
    return buf;
}

}  // namespace detail

// ---- S21DIFF1 (main.rs) --------------------------------------------------------------------

// 64-bit FNV-1a, as the builder checks a stock entry with.
[[nodiscard]] inline std::uint64_t fnv1a64(View b) noexcept {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const std::uint8_t x : b) {
        h ^= x;
        h *= 0x100000001b3ull;
    }
    return h;
}

// Checks a S21DIFF1 file against `stock` (its size and FNV-1a, every change inside it,
// the file's exact length). Throws MergeError with the builder's reason.
inline void diff_check(View d, View stock) {
    using namespace detail;
    ensure(d.size() >= 8u && std::memcmp(d.data(), "S21DIFF1", 8u) == 0, "not a S21DIFF1 file");
    ensure(u64(d, 8u) == stock.size() && u64(d, 16u) == fnv1a64(stock),
           "not the expected game entry (other game version?)");
    std::size_t at = 32u;
    const std::uint32_t n = u32(d, 24u);
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::size_t o = u32(d, at);
        const std::size_t l = u32(d, at + 4u);
        at += 8u;
        ensure(o + l <= stock.size() && at + l <= d.size(), "a change outside");
        at += l;
    }
    ensure(at == d.size(), "S21DIFF1 of the wrong length");
}

// Copies a checked S21DIFF1 file's changes over `z` (the stock entry, or the stock entry
// with earlier diffs on it: same size).
inline void diff_overlay(View d, Bytes& z) {
    using namespace detail;
    std::size_t at = 32u;
    const std::uint32_t n = u32(d, 24u);
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::size_t o = u32(d, at);
        const std::size_t l = u32(d, at + 4u);
        at += 8u;
        ensure(o + l <= z.size() && at + l <= d.size(), "a change outside");
        std::copy(d.begin() + static_cast<std::ptrdiff_t>(at), d.begin() + static_cast<std::ptrdiff_t>(at + l),
                  z.begin() + static_cast<std::ptrdiff_t>(o));
        at += l;
    }
}

// S21DIFF1: the game entry `donor` with the file's changes (diff_apply).
[[nodiscard]] inline Bytes diff_apply(View d, View donor) {
    diff_check(d, donor);
    Bytes z(donor.begin(), donor.end());
    diff_overlay(d, z);
    return z;
}

// ---- the vehicle register (reg.rs) ---------------------------------------------------------

namespace reg {

inline constexpr std::uint64_t B = 0x50000000ull;
inline constexpr std::size_t MOST = 0x100000u;
inline constexpr std::uint32_t ROOT = 0xd25ffb01u;

struct Row {
    std::uint32_t type = 0u;
    std::size_t size = 0u;
    std::uint64_t addr = 0u;
};

struct Schema {
    std::size_t size = 0u;
    std::vector<std::array<std::uint32_t, 4>> fields;
};

using Schemas = std::unordered_map<std::uint32_t, Schema>;

namespace detail {

using namespace table_merge::detail;

// An address in the file: B-based.
[[nodiscard]] inline std::size_t off(std::uint64_t v) {
    ensure(v >= B, "an address below the base");
    return static_cast<std::size_t>(v - B);
}

}  // namespace detail

// (type, size, address) of every block, in the table's order.
[[nodiscard]] inline std::vector<Row> rows(View d) {
    using namespace detail;
    const std::size_t t = off(u64(d, 0x38u));
    std::vector<Row> out;
    const std::size_t n = u16(d, 0x4cu);
    out.reserve(n);
    for (std::size_t k = 0; k < n; ++k) {
        out.push_back(Row{u32(d, t + 16u * k), u32(d, t + 16u * k + 4u), u64(d, t + 16u * k + 8u)});
    }
    return out;
}

// Struct size and fields (hash, offset, kind word, extra) of every schema.
[[nodiscard]] inline Schemas schemas(View d) {
    using namespace detail;
    const std::size_t t = off(u64(d, 0x28u));
    Schemas o;
    const std::size_t n = u16(d, 0x48u);
    for (std::size_t k = 0; k < n; ++k) {
        const std::size_t a = t + 32u * k;
        const std::uint32_t h = u32(d, a);
        const std::size_t p = off(u64(d, a + 16u));
        const std::size_t sz = u32(d, a + 24u);
        const std::uint32_t fl = u32(d, a + 28u);
        Schema s;
        s.size = sz;
        for (std::size_t i = 0; i < (fl >> 16u); ++i) {
            s.fields.push_back({u32(d, p + 16u * i), u32(d, p + 16u * i + 4u), u32(d, p + 16u * i + 8u),
                                u32(d, p + 16u * i + 12u)});
        }
        o[h] = std::move(s);
    }
    return o;
}

struct Rdp {
    std::vector<Row> rows;
    std::size_t root = 0u;
    std::vector<std::uint64_t> list;
};

[[nodiscard]] inline Rdp rdp(View d) {
    using namespace detail;
    Rdp out;
    out.rows = rows(d);
    const auto r = std::find_if(out.rows.begin(), out.rows.end(), [](const Row& x) { return x.type == ROOT; });
    ensure(r != out.rows.end(), "no root block");
    out.root = off(r->addr);
    const std::size_t n = u32(d, out.root + 0x28u);
    const std::uint64_t q = u64(d, out.root + 0x30u);
    const std::size_t i = static_cast<std::size_t>(q & 0xfffffu);
    ensure(i >= 1u && i <= out.rows.size(), "the record list is outside the blocks");
    const std::size_t at = off(out.rows[i - 1u].addr) + static_cast<std::size_t>(q >> 20u);
    out.list.reserve(n);
    for (std::size_t k = 0; k < n; ++k) {
        out.list.push_back(u64(d, at + 8u * k));
    }
    return out;
}

// The records of a register: how many.
[[nodiscard]] inline std::size_t count(View d) {
    return rdp(d).list.size();
}

struct Fragment {
    std::vector<std::pair<std::uint32_t, Bytes>> types;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> recs;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> fix;
};

// A register fragment (S21REG01): its blocks, records and fixups.
[[nodiscard]] inline Fragment fragment(View f) {
    using namespace detail;
    ensure(f.size() >= 24u && std::memcmp(f.data(), "S21REG01", 8u) == 0, "not a register fragment");
    const std::size_t nt = u32(f, 8u);
    const std::size_t nr = u32(f, 12u);
    const std::size_t nf = u32(f, 16u);
    std::size_t at = 24u;
    Fragment out;
    for (std::size_t i = 0; i < nt; ++i) {
        ensure(at + 8u <= f.size(), "fragment cut short");
        const std::uint32_t t = u32(f, at);
        const std::size_t n = u32(f, at + 4u);
        at += 8u;
        ensure(at + n <= f.size(), "fragment cut short");
        out.types.emplace_back(t, slice(f, at, n));
        at += n + (16u - n % 16u) % 16u;
    }
    ensure(at + 8u * (nr + nf) == f.size(), "fragment of the wrong length");
    for (std::size_t i = 0; i < nr; ++i) {
        out.recs.emplace_back(u32(f, at + 8u * i), u32(f, at + 8u * i + 4u));
    }
    at += 8u * nr;
    for (std::size_t i = 0; i < nf; ++i) {
        out.fix.emplace_back(u32(f, at + 8u * i), u32(f, at + 8u * i + 4u));
    }
    return out;
}

namespace detail {

inline void walk(std::uint32_t h, std::size_t o, const Schemas& s, View z, const std::vector<Row>& r, std::size_t nb,
                 std::set<std::size_t>& l, int depth) {
    ensure(depth < 64, "schemas nested too deep");
    const auto it = s.find(h);
    ensure(it != s.end(), "a field of an unknown schema");
    const auto ok = [&](std::size_t at) {
        const std::uint64_t v = u64(z, at);
        const std::size_t i = static_cast<std::size_t>(v & 0xfffffu);
        return nb < i && i <= r.size() && (v >> 20u) < std::max<std::size_t>(r[i - 1u].size, 1u);
    };
    for (const auto& f : it->second.fields) {
        if (f[0] == 0x100u) {
            continue;
        }
        const std::size_t at = o + f[1];
        switch (f[2] & 0xffu) {
        case 5u:
            walk(f[3], at, s, z, r, nb, l, depth + 1);
            break;
        case 0x5cu:
            if (ok(at + 8u)) {
                l.insert(at + 8u);
            }
            break;
        case 7u:
        case 0x42u:
        case 0x52u:
        case 0x50u:
            if (ok(at)) {
                l.insert(at);
            }
            break;
        default:
            break;
        }
    }
}

// Where the references to blocks added after the first `nb` lie (offsets in the file).
[[nodiscard]] inline std::set<std::size_t> refs(View z, const std::vector<Row>& r, const Schemas& s, std::size_t nb) {
    std::set<std::size_t> l;
    const auto ok = [&](std::size_t at) {
        const std::uint64_t v = u64(z, at);
        const std::size_t i = static_cast<std::size_t>(v & 0xfffffu);
        return nb < i && i <= r.size() && (v >> 20u) < std::max<std::size_t>(r[i - 1u].size, 1u);
    };
    for (const Row& row : r) {
        const std::size_t a = off(row.addr);
        const std::size_t k = row.size;
        if (const auto it = s.find(row.type); it != s.end()) {
            const std::size_t size = it->second.size;
            ensure(size != 0u, "a schema of size 0");
            for (std::size_t i = 0; i < k / size; ++i) {
                walk(row.type, a + i * size, s, z, r, nb, l, 0);
            }
        } else if (row.type == 7u) {
            for (std::size_t i = 0; i + 7u < k; i += 8u) {
                if (ok(a + i)) {
                    l.insert(a + i);
                }
            }
        } else if (row.type == 0x5cu) {
            for (std::size_t i = 0; i + 15u < k; i += 16u) {
                if (ok(a + i + 8u)) {
                    l.insert(a + i + 8u);
                }
            }
        }
    }
    return l;
}

// The builder's `Item`: Block(j) < Table < Meta.
struct Item {
    std::size_t a = 0u;
    std::size_t b = 0u;
    int kind = 0;  // 0 block, 1 table, 2 meta
    std::size_t j = 0u;

    friend bool operator<(const Item& x, const Item& y) {
        if (x.a != y.a) {
            return x.a < y.a;
        }
        if (x.b != y.b) {
            return x.b < y.b;
        }
        if (x.kind != y.kind) {
            return x.kind < y.kind;
        }
        return x.j < y.j;
    }
};

}  // namespace detail

// `out`: a stock file of `size` bytes, blocks added behind it and the whole block table
// last. `whole`: types whose added block replaces the stock one. Lays the file out the
// way the game's files are: one block per type, the block table in its place, the
// closing tables last on a page of their own.
[[nodiscard]] inline Bytes unify(View out, std::size_t size, const std::vector<std::size_t>& extra,
                                 const std::vector<std::uint32_t>& whole) {
    using namespace detail;
    const std::vector<Row> r = rows(out);
    const Schemas s = schemas(out);
    ensure(off(u64(out, 0x38u)) >= size && size % 16u == 0u, "not a register with blocks added");
    ensure(!r.empty(), "no blocks");
    std::size_t nb = r.size();
    for (std::size_t i = 0; i < r.size(); ++i) {
        if (off(r[i].addr) >= size) {
            nb = i;
            break;
        }
    }
    bool in_order = true;
    for (std::size_t i = 0; i < r.size(); ++i) {
        in_order = in_order && (i >= nb ? off(r[i].addr) >= size : off(r[i].addr) + r[i].size <= size);
    }
    ensure(in_order, "blocks out of order");
    std::set<std::size_t> l = refs(out, r, s, nb);
    l.insert(extra.begin(), extra.end());
    std::vector<Bytes> content;
    std::vector<std::uint32_t> types;
    for (std::size_t j = 0; j < nb; ++j) {
        content.push_back(slice(out, off(r[j].addr), r[j].size));
        types.push_back(r[j].type);
    }
    for (const std::uint32_t t : whole) {
        if (std::count(types.begin(), types.end(), t) != 1) {
            fail("type " + hex32(t) + ": not one block");
        }
        const auto j = static_cast<std::size_t>(std::find(types.begin(), types.end(), t) - types.begin());
        content[j].clear();
    }
    std::unordered_map<std::size_t, std::pair<std::size_t, std::size_t>> place;
    for (std::size_t i = nb; i < r.size(); ++i) {
        const std::uint32_t t = r[i].type;
        const std::size_t k = r[i].size;
        Bytes data = slice(out, off(r[i].addr), k);
        std::optional<std::size_t> home;
        for (std::size_t j = 0; j < nb; ++j) {
            if (types[j] == t && content[j].size() + 16u + k <= MOST) {
                home = j;
            }
        }
        if (home) {
            Bytes& c = content[*home];
            if (const auto it = s.find(t); it != s.end()) {
                ensure(it->second.size != 0u && c.size() % it->second.size == 0u, "block not whole structs");
            } else {
                pad(c, 16u);
            }
            place[i] = {*home, c.size()};
            append(c, data);
        } else {
            types.push_back(t);
            content.push_back(std::move(data));
            place[i] = {content.size() - 1u, 0u};
        }
    }
    std::vector<std::size_t> heads;
    for (const std::size_t o : {std::size_t{0x28u}, std::size_t{0x30u}, std::size_t{0x40u}}) {
        const std::uint64_t v = u64(out, o);
        if (B <= v && v < B + size) {
            heads.push_back(o);
        }
    }
    ensure(!heads.empty(), "no closing tables");
    std::size_t cut = std::numeric_limits<std::size_t>::max();
    for (const std::size_t o : heads) {
        cut = std::min(cut, off(u64(out, o)));
    }
    std::vector<Item> covered;
    for (std::size_t j = 0; j < nb; ++j) {
        if (r[j].size > 0u) {
            covered.push_back(Item{off(r[j].addr), off(r[j].addr) + r[j].size, 0, j});
        }
    }
    std::sort(covered.begin(), covered.end());
    const std::size_t m = off(u64(out, 8u));
    std::vector<std::pair<std::size_t, std::size_t>> holes;
    std::size_t at = 0x60u;
    for (const Item& c : covered) {
        if (c.a > at) {
            holes.emplace_back(at, c.a);
        }
        at = std::max(at, c.b);
    }
    if (cut > at) {
        holes.emplace_back(at, cut);
    }
    std::vector<Item> items = covered;
    std::optional<std::size_t> old_table;
    for (const auto& [a, b] : holes) {
        if (all_zero(out, a, b)) {
            continue;
        }
        Bytes x = range(out, a, b);
        const std::size_t lim = std::min<std::size_t>(16u, (b - a) >= 15u ? (b - a) - 15u : 0u);
        bool hit = false;
        for (std::size_t g = 0; g < lim; g += 8u) {
            if (u32(out, a + g) == r[0].type && u32(out, a + g + 4u) == r[0].size) {
                hit = true;
                break;
            }
        }
        if (hit) {
            std::size_t g = 0u;
            while (u32(out, a + g) != r[0].type) {
                g += 8u;
                ensure(g < 16u, "no block table found");
            }
            old_table = a + g;
            items.push_back(Item{a + g, a + g + 16u * nb, 1, 0u});
            x = range(out, a + g + 16u * nb, b);
            append(x, slice(out, a, g));
        }
        if (std::any_of(x.begin(), x.end(), [](std::uint8_t c) { return c != 0u; })) {
            if (m < a || m >= b) {
                fail("unknown data in a hole at 0x" + hex32(static_cast<std::uint32_t>(a)));
            }
            items.push_back(Item{m, std::min(b, m + 0x30u), 2, 0u});
            ensure(all_zero(out, a, m) || (old_table && a <= *old_table && *old_table < m),
                   "data before the root's head");
        }
    }
    ensure(old_table.has_value(), "no block table found");
    std::sort(items.begin(), items.end());
    const bool has_meta = std::any_of(items.begin(), items.end(), [](const Item& i) { return i.kind == 2; });
    if (!has_meta) {
        ensure(m == 0u || std::any_of(covered.begin(), covered.end(),
                                      [m](const Item& c) { return c.a <= m && m < c.b; }),
               "root head outside the blocks");
    }
    Bytes z = slice(out, 0u, 0x60u);
    std::vector<std::optional<std::size_t>> pos(types.size());
    std::optional<std::size_t> tab;
    std::optional<std::size_t> root;
    const bool big = size % 65536u != 0u;
    const auto put = [big](Bytes& zz, View data, std::size_t al) {
        pad(zz, al);
        if (big && !data.empty() && zz.size() / 65536u != (zz.size() + data.size() - 1u) / 65536u) {
            pad(zz, 65536u);
        }
        const std::size_t a = zz.size();
        append(zz, data);
        return a;
    };
    for (const Item& it : items) {
        if (it.kind == 0) {
            pos[it.j] = put(z, content[it.j], it.a % 16u == 0u ? 16u : 8u);
        } else if (it.kind == 1) {
            tab = put(z, Bytes(16u * types.size(), 0u), 16u);
        } else {
            root = put(z, range(out, it.a, it.b), 16u);
        }
    }
    for (std::size_t j = 0; j < types.size(); ++j) {
        if (!pos[j]) {
            pos[j] = put(z, content[j], 16u);
        }
    }
    ensure(tab.has_value(), "no block table found");
    if (!root) {
        const auto c = std::find_if(covered.begin(), covered.end(),
                                    [m](const Item& x) { return x.a <= m && m < x.b; });
        ensure(c != covered.end(), "root head");
        root = *pos[c->j] + m - off(r[c->j].addr);
    }
    for (std::size_t j = 0; j < types.size(); ++j) {
        put32(z, *tab + 16u * j, types[j]);
        put32(z, *tab + 16u * j + 4u, static_cast<std::uint32_t>(content[j].size()));
        put64(z, *tab + 16u * j + 8u, B + *pos[j]);
    }
    for (const std::size_t o : l) {
        const auto ri = std::find_if(r.begin(), r.end(), [o](const Row& x) {
            return off(x.addr) <= o && o < off(x.addr) + x.size;
        });
        ensure(ri != r.end(), "a reference outside the blocks");
        const auto i = static_cast<std::size_t>(ri - r.begin());
        std::pair<std::size_t, std::size_t> jb{i, 0u};
        if (const auto p = place.find(i); p != place.end()) {
            jb = p->second;
        }
        const std::uint64_t v = u64(out, o);
        const std::size_t target = static_cast<std::size_t>(v & 0xfffffu);
        ensure(target >= 1u, "a reference to a block not added");
        const auto tp = place.find(target - 1u);
        ensure(tp != place.end(), "a reference to a block not added");
        ensure(jb.first < pos.size() && pos[jb.first].has_value(), "a reference outside the blocks");
        const std::size_t at_ = *pos[jb.first] + jb.second + o - off(r[i].addr);
        put64(z, at_, (static_cast<std::uint64_t>(tp->second.first) + 1u) |
                          (((v >> 20u) + static_cast<std::uint64_t>(tp->second.second)) << 20u));
    }
    // The closing tables, from the next page but one at the earliest.
    const std::size_t last = z.size();
    std::size_t b = round_up(last, 4096u);
    b += size % 65536u == 0u ? 4096u : 0u;
    const std::int64_t diff = static_cast<std::int64_t>(cut) - static_cast<std::int64_t>(b);
    b += static_cast<std::size_t>(((diff % 16) + 16) % 16);
    std::size_t end = 0u;
    for (std::size_t p = std::min(size, out.size()); p > 0u; --p) {
        if (out[p - 1u] != 0u) {
            end = p;
            break;
        }
    }
    end = std::min(size, round_up(end, 16u) + 16u);
    z.resize(b, 0u);
    append(z, range(out, cut, end));
    const std::uint64_t mv = static_cast<std::uint64_t>(static_cast<std::int64_t>(b) - static_cast<std::int64_t>(cut));
    for (const std::size_t o : heads) {
        put64(z, o, u64(out, o) + mv);
    }
    put64(z, 0x38u, B + *tab);
    put16(z, 0x4cu, static_cast<std::uint16_t>(types.size()));
    put64(z, 8u, B + *root);
    struct Closing {
        std::size_t head, cnt, step, at;
    };
    for (const Closing c : {Closing{0x28u, 0x48u, 0x20u, 0x10u}, Closing{0x30u, 0x4au, 0x18u, 8u}}) {
        const std::uint64_t q = u64(z, c.head);
        if (B <= q && q < B + z.size()) {
            const std::size_t n = u16(z, c.cnt);
            for (std::size_t k = 0; k < n; ++k) {
                const std::size_t o = static_cast<std::size_t>(q - B) + c.step * k + c.at;
                const std::uint64_t v = u64(z, o);
                if (B <= v && v < B + size) {
                    ensure(static_cast<std::size_t>(v - B) >= cut, "a table pointing before the tables");
                    put64(z, o, v + mv);
                }
            }
        }
    }
    pad(z, size % 65536u == 0u ? 65536u : 16u);
    const std::vector<Row> rr = rows(z);
    bool laid = rr.size() == types.size();
    for (const Row& x : rr) {
        laid = laid && off(x.addr) + x.size <= b;
    }
    ensure(laid, "layout check failed");
    return z;
}

// `reg` with every fragment's records added after its own.
[[nodiscard]] inline Bytes merge(View reg, const std::vector<Bytes>& fragments) {
    using namespace detail;
    const Rdp b = rdp(reg);
    const Schemas s = schemas(reg);
    const std::size_t nb = b.rows.size();
    std::vector<Row> rws = b.rows;
    Bytes out(reg.begin(), reg.end());
    ensure(out.size() % 65536u == 0u, "a register whose size is not a multiple of 64 KB");
    std::vector<std::uint64_t> list = b.list;
    std::vector<std::pair<std::uint32_t, Bytes>> added;
    for (const Bytes& f : fragments) {
        const Fragment fr = fragment(f);
        const std::uint64_t base = nb + added.size();
        for (const auto& t : fr.types) {
            if (!s.contains(t.first) && t.first >= 0x100u) {
                fail("type " + hex32(t.first) + " unknown to this register");
            }
        }
        std::vector<Bytes> data;
        for (const auto& t : fr.types) {
            data.push_back(t.second);
        }
        for (const auto& [bt, bo] : fr.fix) {
            ensure(bt < data.size() && static_cast<std::size_t>(bo) + 8u <= data[bt].size(),
                   "a fixup outside the fragment");
            const std::uint64_t v = u64(data[bt], bo);
            ensure((v & 0xfffffu) >= 1u && (v & 0xfffffu) <= data.size(), "a reference outside the fragment");
            put64(data[bt], bo, ((v & 0xfffffu) + base) | ((v >> 20u) << 20u));
        }
        for (const auto& [ti, at] : fr.recs) {
            list.push_back((static_cast<std::uint64_t>(ti) + base + 1u) | (static_cast<std::uint64_t>(at) << 20u));
        }
        for (std::size_t i = 0; i < fr.types.size(); ++i) {
            added.emplace_back(fr.types[i].first, std::move(data[i]));
        }
    }
    Bytes l;
    l.reserve(8u * list.size());
    for (const std::uint64_t v : list) {
        push64(l, v);
    }
    ensure(l.size() < MOST, "too many records");
    added.emplace_back(7u, std::move(l));
    for (const auto& [t, d] : added) {
        pad(out, 16u);
        rws.push_back(Row{t, d.size(), B + out.size()});
        append(out, d);
    }
    pad(out, 16u);
    const std::size_t tab = out.size();
    for (const Row& x : rws) {
        push32(out, x.type);
        push32(out, static_cast<std::uint32_t>(x.size));
        push64(out, x.addr);
    }
    pad(out, 65536u);
    put64(out, 0x38u, B + tab);
    put16(out, 0x4cu, static_cast<std::uint16_t>(rws.size()));
    const auto n = static_cast<std::uint32_t>(list.size());
    put32(out, b.root + 0x28u, n);
    put32(out, b.root + 0x2cu, n);
    put64(out, b.root + 0x30u, static_cast<std::uint64_t>(nb + added.size()));
    return unify(out, reg.size(), {}, {7u});
}

// Checks one fragment against `reg` the way merge() does, without merging. Throws.
inline void check_fragment(View reg, View f) {
    using namespace detail;
    const Schemas s = schemas(reg);
    const Fragment fr = fragment(f);
    for (const auto& t : fr.types) {
        const auto it = s.find(t.first);
        if (it == s.end() && t.first >= 0x100u) {
            fail("type " + hex32(t.first) + " unknown to this register");
        }
        // unify() would find this only with every fragment merged, and refuse them all.
        if (it != s.end()) {
            ensure(it->second.size != 0u && t.second.size() % it->second.size == 0u, "block not whole structs");
        }
    }
    // A reference merge() cannot follow stays in the register as it is: refuse it here.
    const auto inside = [&fr](std::size_t block, std::uint64_t at) {
        return at < std::max<std::size_t>(fr.types[block].second.size(), 1u);
    };
    // merge() relocates a pointer once per fixup: a second fixup of it would point it elsewhere.
    std::set<std::pair<std::uint32_t, std::uint32_t>> seen;
    for (const auto& [bt, bo] : fr.fix) {
        ensure(bt < fr.types.size() && static_cast<std::size_t>(bo) + 8u <= fr.types[bt].second.size(),
               "a fixup outside the fragment");
        ensure(seen.emplace(bt, bo).second, "a fixup given twice");
        const std::uint64_t v = u64(fr.types[bt].second, bo);
        ensure((v & 0xfffffu) >= 1u && (v & 0xfffffu) <= fr.types.size(), "a reference outside the fragment");
        ensure(inside(static_cast<std::size_t>(v & 0xfffffu) - 1u, v >> 20u), "a reference outside its block");
    }
    for (const auto& [ti, at] : fr.recs) {
        ensure(ti < fr.types.size() && inside(ti, at), "a record outside the fragment");
    }
}

// The walk list (a sorted map of 16-byte entries, name64 first) with `entries` added.
[[nodiscard]] inline Bytes walk_merge(View d, const std::vector<Bytes>& entries) {
    using namespace detail;
    const std::vector<Row> b = rows(d);
    ensure(b.size() == 2u && b[0].type == 0x100u && b[1].type == 0x2bf76252u, "not the walk list");
    const std::size_t root = off(b[1].addr);
    const std::uint64_t one = u64(d, root);
    const std::size_t n = u16(d, root + 16u);
    const std::size_t c = u16(d, root + 18u);
    ensure(one == 1u && n == c && n * 16u == b[0].size, "walk list root");
    const std::size_t at0 = off(b[0].addr);
    std::vector<Bytes> e;
    for (std::size_t i = 0; i < n; ++i) {
        e.push_back(slice(d, at0 + 16u * i, 16u));
    }
    for (const Bytes& x : entries) {
        ensure(x.size() == 16u, "a walk entry is 16 bytes");
        const bool have = std::any_of(e.begin(), e.end(), [&x](const Bytes& y) {
            return std::equal(y.begin(), y.begin() + 8, x.begin());
        });
        if (!have) {
            e.push_back(x);
        }
    }
    std::stable_sort(e.begin(), e.end(), [](const Bytes& x, const Bytes& y) { return u64(x, 0u) < u64(y, 0u); });
    const std::size_t m = e.size();
    if (m == n) {
        return Bytes(d.begin(), d.end());
    }
    Bytes out(d.begin(), d.end());
    pad(out, 16u);
    const std::size_t at = out.size();
    for (const Bytes& x : e) {
        append(out, x);
    }
    const std::size_t tab = out.size();
    std::vector<Row> all = b;
    all.push_back(Row{0x100u, 16u * m, B + at});
    for (const Row& x : all) {
        push32(out, x.type);
        push32(out, static_cast<std::uint32_t>(x.size));
        push64(out, x.addr);
    }
    put64(out, 0x38u, B + tab);
    put16(out, 0x4cu, 3u);
    put64(out, root, 1u);
    put64(out, root + 8u, 3u);
    put16(out, root + 16u, static_cast<std::uint16_t>(m));
    put16(out, root + 18u, static_cast<std::uint16_t>(m));
    return unify(out, d.size(), {root + 8u}, {0x100u});
}

}  // namespace reg

// ---- the vehicle content list and the PSIN / RBF0 / XML lists (vc.rs) -----------------------

namespace vc {

// Jenkins one-at-a-time of the ASCII-lowercased name.
[[nodiscard]] inline std::uint32_t joaat(std::string_view s) noexcept {
    std::uint32_t h = 0u;
    for (char ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
        h += static_cast<std::uint8_t>(ch);
        h += h << 10u;
        h ^= h >> 6u;
    }
    h += h << 3u;
    h ^= h >> 11u;
    return h + (h << 15u);
}

// The PSIN CHKS fold (seed 0x3FAC7125, bytes sign-extended).
[[nodiscard]] inline std::uint32_t checksum(View d) noexcept {
    std::uint32_t h = 0x3FAC7125u;
    for (const std::uint8_t c : d) {
        h += static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(c)));
        h += h << 10u;
        h ^= h >> 6u;
    }
    h += h << 3u;
    h ^= h >> 11u;
    return h + (h << 15u);
}

struct Psin {
    Bytes head;
    std::vector<Bytes> blocks;
    Bytes rest;
};

[[nodiscard]] inline Psin parse(View d) {
    using namespace detail;
    ensure(d.size() > 16u && std::memcmp(d.data(), "PSIN", 4u) == 0, "not a PSIN file");
    const std::size_t size = be32(d, 4u);
    ensure(size <= d.size(), "PSIN size");
    std::size_t at = 8u;
    std::vector<std::size_t> sizes;
    for (;;) {
        ensure(at + 24u <= d.size(), "PSIN head");
        const std::size_t s = u32(d, at + 4u);
        const std::uint64_t pad_word = u64(d, at + 8u);
        sizes.push_back(s);
        at += 16u;
        bool seventy = true;
        for (std::size_t i = 0; i < 8u; ++i) {
            seventy = seventy && d[at + i] == 0x70u;
        }
        if (seventy || pad_word != 0xAAAAAAAAAAAAAAAAull) {
            break;
        }
    }
    Psin p;
    p.head = slice(d, 0u, at);
    for (const std::size_t s : sizes) {
        const std::size_t start = round_up(at, 16u);
        ensure(start + s <= size, "PSIN block");
        p.blocks.push_back(slice(d, start, s));
        at = start + s;
    }
    p.rest = range(d, size, d.size());
    return p;
}

[[nodiscard]] inline Bytes build(const Psin& p) {
    using namespace detail;
    Bytes out = p.head;
    for (std::size_t k = 0; k < p.blocks.size(); ++k) {
        put32(out, 8u + 16u * k + 4u, static_cast<std::uint32_t>(p.blocks[k].size()));
    }
    for (std::size_t k = 0; k < p.blocks.size(); ++k) {
        const std::size_t n = (16u - out.size() % 16u) % 16u;
        out.insert(out.end(), n, k == 0u ? std::uint8_t{0x70u} : std::uint8_t{0u});
        append(out, p.blocks[k]);
    }
    out.resize(round_up(out.size(), 16u), 0u);
    put_be32(out, 4u, static_cast<std::uint32_t>(out.size()));
    append(out, p.rest);
    std::optional<std::size_t> c;
    for (std::size_t i = out.size() >= 4u ? out.size() - 4u + 1u : 0u; i > 0u; --i) {
        if (std::memcmp(out.data() + i - 1u, "CHKS", 4u) == 0) {
            c = i - 1u;
            break;
        }
    }
    if (!c) {
        fail("no CHKS");
    }
    ensure(be32(out, *c + 4u) == 20u, "CHKS size");
    need(out, *c + 8u, 8u);
    std::fill(out.begin() + static_cast<std::ptrdiff_t>(*c + 8u), out.begin() + static_cast<std::ptrdiff_t>(*c + 16u),
              std::uint8_t{0u});
    const std::uint32_t total = checksum(out);
    const auto len = static_cast<std::uint32_t>(out.size());
    put_be32(out, *c + 8u, len);
    put_be32(out, *c + 12u, total);
    return out;
}

namespace detail {

using namespace table_merge::detail;

struct Arr {
    std::size_t n = 0u;
    std::size_t tb = 0u;
    std::size_t to = 0u;
};

[[nodiscard]] inline Arr arr(const Psin& p, std::size_t bi, std::size_t o) {
    ensure(bi >= 1u && bi <= p.blocks.size(), "no such PSIN block");
    const Bytes& b = p.blocks[bi - 1u];
    const std::size_t n = u32(b, o);
    const std::uint64_t q = u64(b, o + 8u);
    ensure((q & 0xfffffu) >= 1u && (q & 0xfffffu) <= p.blocks.size(), "a null array");
    return Arr{n, static_cast<std::size_t>(q & 0xfffffu) - 1u, static_cast<std::size_t>(q >> 20u)};
}

[[nodiscard]] inline std::vector<Bytes> items(const Psin& p, std::size_t bi, std::size_t o, std::size_t size) {
    const Arr a = arr(p, bi, o);
    std::vector<Bytes> out;
    for (std::size_t i = 0; i < a.n; ++i) {
        out.push_back(slice(p.blocks[a.tb], a.to + size * i, size));
    }
    return out;
}

[[nodiscard]] inline std::string text(const Psin& p, View raw) {
    need(raw, 0u, 16u);
    if (raw[15] >= 0x80u) {
        const std::size_t l = raw[15] & 0x7fu;
        const Bytes s = slice(raw, 0u, l);
        return std::string(s.begin(), s.end());
    }
    const std::uint64_t v = u64(raw, 0u);
    const std::size_t l = u16(raw, 8u);
    ensure((v & 0xfffffu) >= 1u && (v & 0xfffffu) <= p.blocks.size(), "a name outside the blocks");
    const Bytes s = slice(p.blocks[static_cast<std::size_t>(v & 0xfffffu) - 1u], static_cast<std::size_t>(v >> 20u), l);
    return std::string(s.begin(), s.end());
}

inline void grow(Psin& p, std::size_t bi, std::size_t o, std::size_t size, const std::vector<Bytes>& add) {
    if (add.empty()) {
        return;
    }
    const Arr a = arr(p, bi, o);
    const std::vector<Bytes> old = items(p, bi, o, size);
    Bytes& z = p.blocks[a.tb];
    z.resize(round_up(z.size(), 16u), 0u);
    const std::size_t at = z.size();
    for (const Bytes& x : old) {
        append(z, x);
    }
    for (const Bytes& x : add) {
        append(z, x);
    }
    const auto m = static_cast<std::uint32_t>(a.n + add.size());
    Bytes& b = p.blocks[bi - 1u];
    put32(b, o, m);
    put32(b, o + 4u, m);
    put64(b, o + 8u, (static_cast<std::uint64_t>(a.tb) + 1u) | (static_cast<std::uint64_t>(at) << 20u));
}

[[nodiscard]] inline Bytes inline_name(std::string_view s) {
    if (s.empty() || s.size() > 15u) {
        fail("vehicle name \"" + std::string(s) + "\": 1 to 15 characters");
    }
    Bytes v(s.begin(), s.end());
    v.resize(15u, 0u);
    v.push_back(static_cast<std::uint8_t>(0x80u | s.size()));
    return v;
}

}  // namespace detail

// The vehicles a content list names.
[[nodiscard]] inline std::vector<std::string> names(View data) {
    const Psin p = parse(data);
    std::vector<std::string> out;
    for (const Bytes& r : detail::items(p, 5u, 64u, 16u)) {
        out.push_back(detail::text(p, r));
    }
    return out;
}

// The content list `data` with `cars` added (those it names already are left alone):
// each is named in the vehicles list (block 5 +64), the lights/sheets list (block 2 +32)
// and the hash list (block 1 +8). Grown lists go to the end of their block.
[[nodiscard]] inline Bytes content_merge(View data, const std::vector<std::string>& cars_in) {
    using namespace detail;
    Psin p = parse(data);
    std::vector<std::string> have;
    for (const Bytes& r : items(p, 5u, 64u, 16u)) {
        have.push_back(text(p, r));
    }
    std::vector<std::string> cars;
    for (const std::string& c : cars_in) {
        if (std::find(have.begin(), have.end(), c) == have.end()) {
            cars.push_back(c);
        }
    }
    if (cars.empty()) {
        return Bytes(data.begin(), data.end());
    }
    std::vector<std::string> lights;
    for (const Bytes& r : items(p, 2u, 32u, 16u)) {
        lights.push_back(text(p, r));
    }
    std::vector<std::uint32_t> hashes;
    for (const Bytes& r : items(p, 1u, 8u, 4u)) {
        hashes.push_back(u32(r, 0u));
    }
    std::vector<Bytes> a;
    std::vector<Bytes> b;
    std::vector<Bytes> h;
    for (const std::string& c : cars) {
        a.push_back(inline_name(c));
    }
    for (const std::string& c : cars) {
        if (std::find(lights.begin(), lights.end(), c) == lights.end()) {
            b.push_back(inline_name(c));
        }
    }
    for (const std::string& c : cars) {
        const std::uint32_t x = joaat(c);
        if (std::find(hashes.begin(), hashes.end(), x) == hashes.end()) {
            Bytes v;
            push32(v, x);
            h.push_back(std::move(v));
        }
    }
    grow(p, 5u, 64u, 16u, a);
    grow(p, 2u, 32u, 16u, b);
    grow(p, 1u, 8u, 4u, h);
    return build(p);
}

namespace detail {

[[nodiscard]] inline std::size_t rd(View f, std::size_t& at) {
    ensure(at + 4u <= f.size(), "fragment cut short");
    const std::uint32_t v = u32(f, at);
    at += 4u;
    return v;
}

}  // namespace detail

// Adds one append fragment ("S21PSIN1") to `p`. Throws and leaves `p` unspecified on error;
// psin_append() applies it to a copy.
inline void psin_fragment(Psin& p, View f) {
    using namespace detail;
    ensure(f.size() >= 24u && std::memcmp(f.data(), "S21PSIN1", 8u) == 0, "not a PSIN fragment");
    std::size_t at = 8u;
    const std::size_t nb = rd(f, at);
    const std::size_t nf = rd(f, at);
    const std::size_t na = rd(f, at);
    const std::size_t nm = rd(f, at);
    std::vector<std::pair<std::size_t, Bytes>> parts;
    for (std::size_t i = 0; i < nb; ++i) {
        const std::size_t blk = rd(f, at);
        const std::size_t n = rd(f, at);
        ensure(blk < p.blocks.size() && at + n <= f.size(), "fragment block");
        parts.emplace_back(blk, slice(f, at, n));
        at += n;
    }
    // Where each given block's part starts, and how long it is.
    std::unordered_map<std::size_t, std::pair<std::size_t, std::size_t>> base;
    for (const auto& part : parts) {
        base[part.first] = {p.blocks[part.first].size(), part.second.size()};
    }
    const auto r = [&base](std::size_t tb, std::size_t to) -> std::uint64_t {
        const auto it = base.find(tb);
        ensure(it != base.end(), "fixup to a block not given");
        // The same bound check_fragment() puts on a register reference.
        ensure(to < std::max<std::size_t>(it->second.second, 1u), "fixup to past the part given");
        return (static_cast<std::uint64_t>(tb) + 1u) | (static_cast<std::uint64_t>(it->second.first + to) << 20u);
    };
    for (std::size_t i = 0; i < nf; ++i) {
        const std::size_t blk = rd(f, at);
        const std::size_t o = rd(f, at);
        const std::size_t tb = rd(f, at);
        const std::size_t to = rd(f, at);
        const std::uint64_t v = r(tb, to);
        const auto z = std::find_if(parts.begin(), parts.end(), [blk](const auto& x) { return x.first == blk; });
        ensure(z != parts.end(), "fixup in a block not given");
        ensure(o + 8u <= z->second.size(), "fixup outside");
        put64(z->second, o, v);
    }
    for (const auto& [blk, z] : parts) {
        append(p.blocks[blk], z);
    }
    const auto items_with_fixups = [&](std::size_t size, std::size_t n) {
        ensure(at + size * n <= f.size(), "fragment array");
        Bytes it = slice(f, at, size * n);
        at += size * n;
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t k = rd(f, at);
            for (std::size_t x = 0; x < k; ++x) {
                const std::size_t o = rd(f, at);
                const std::size_t tb = rd(f, at);
                const std::size_t to = rd(f, at);
                const std::uint64_t v = r(tb, to);
                ensure(i * size + o + 8u <= it.size(), "fixup outside");
                put64(it, i * size + o, v);
            }
        }
        return it;
    };
    for (std::size_t i = 0; i < na; ++i) {
        const std::size_t ab = rd(f, at);
        const std::size_t ao = rd(f, at);
        const std::size_t size = rd(f, at);
        const std::size_t n = rd(f, at);
        ensure(at + size * n <= f.size(), "fragment array");
        const Bytes it = items_with_fixups(size, n);
        const Arr a = arr(p, ab + 1u, ao);
        ensure(a.to + a.n * size == p.blocks[a.tb].size(), "the array is not at its block's end");
        append(p.blocks[a.tb], it);
        const auto m = static_cast<std::uint32_t>(a.n + n);
        Bytes& b = p.blocks[ab];
        put32(b, ao, m);
        put32(b, ao + 4u, m);
    }
    // Arrays (u64 pointer, u16 count, u16 capacity) moved to their block's end with the items.
    for (std::size_t i = 0; i < nm; ++i) {
        const std::size_t rb = rd(f, at);
        const std::size_t ro = rd(f, at);
        const std::size_t size = rd(f, at);
        const std::size_t n = rd(f, at);
        const std::size_t align = rd(f, at);
        ensure(rb < p.blocks.size() && ro + 12u <= p.blocks[rb].size() && at + size * n <= f.size() && align > 0u,
               "fragment moving array");
        const Bytes it = items_with_fixups(size, n);
        const std::uint64_t q = u64(p.blocks[rb], ro);
        const std::size_t c = u16(p.blocks[rb], ro + 8u);
        ensure((q & 0xfffffu) >= 1u, "a null array");
        const std::size_t tb = static_cast<std::size_t>(q & 0xfffffu) - 1u;
        std::size_t to = static_cast<std::size_t>(q >> 20u);
        ensure(tb < p.blocks.size() && to + c * size <= p.blocks[tb].size(), "moving array outside its block");
        if (to + c * size == p.blocks[tb].size()) {
            append(p.blocks[tb], it);  // already moved by another vehicle
        } else {
            const Bytes old = slice(p.blocks[tb], to, c * size);
            const std::size_t padding = (align - p.blocks[tb].size() % align) % align;
            p.blocks[tb].insert(p.blocks[tb].end(), padding, std::uint8_t{0u});
            to = p.blocks[tb].size();
            append(p.blocks[tb], old);
            append(p.blocks[tb], it);
        }
        const auto m = static_cast<std::uint16_t>(c + n);
        Bytes& b = p.blocks[rb];
        put64(b, ro, (static_cast<std::uint64_t>(tb) + 1u) | (static_cast<std::uint64_t>(to) << 20u));
        put16(b, ro + 8u, m);
        put16(b, ro + 10u, m);
    }
    ensure(at == f.size(), "fragment of the wrong length");
}

// A PSIN file with append fragments ("S21PSIN1") added (psin_append).
[[nodiscard]] inline Bytes psin_append(View data, const std::vector<Bytes>& frags) {
    Psin p = parse(data);
    for (const Bytes& f : frags) {
        psin_fragment(p, f);
    }
    return build(p);
}

// End of the last top-level <Item> of the XML list after <data> (and its line end).
[[nodiscard]] inline std::size_t last_item_end(View d) {
    using namespace detail;
    const auto starts = [&d](std::size_t i, std::string_view s) {
        return i <= d.size() && d.size() - i >= s.size() && std::memcmp(d.data() + i, s.data(), s.size()) == 0;
    };
    std::optional<std::size_t> s0;
    for (std::size_t i = 0; i + 6u <= d.size(); ++i) {
        if (starts(i, "<data>")) {
            s0 = i + 6u;
            break;
        }
    }
    if (!s0) {
        fail("no <data>");
    }
    int depth = 0;
    std::optional<std::size_t> end;
    std::size_t i = *s0;
    while (i < d.size()) {
        if (starts(i, "<Item />")) {
            i += 8u;
            continue;
        }
        if (starts(i, "<Item>")) {
            ++depth;
            i += 6u;
            continue;
        }
        if (starts(i, "</Item>")) {
            --depth;
            i += 7u;
            if (depth == 0) {
                std::size_t e = i;
                if (starts(e, "\r\n")) {
                    e += 2u;
                }
                end = e;
            }
            if (depth < 0) {
                break;
            }
            continue;
        }
        if (depth == 0 && starts(i, "</")) {
            break;
        }
        ++i;
    }
    if (!end) {
        fail("no item in the list");
    }
    return *end;
}

// The tints (XML) with the parts' items after the last one.
[[nodiscard]] inline Bytes tints_merge(View base, const std::vector<Bytes>& parts) {
    const std::size_t z = last_item_end(base);
    Bytes out(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(z));
    for (const Bytes& p : parts) {
        detail::append(out, p);
    }
    out.insert(out.end(), base.begin() + static_cast<std::ptrdiff_t>(z), base.end());
    return out;
}

// The builder's tints step: the stock list without its lines' indentation (room for the
// items in the same size), the parts added, and the result no larger than the stock list.
[[nodiscard]] inline Bytes tints_table(View game_own, const std::vector<Bytes>& parts) {
    Bytes base;
    std::size_t start = 0u;
    for (;;) {
        std::size_t stop = start;
        while (stop < game_own.size() && game_own[stop] != '\n') {
            ++stop;
        }
        std::size_t k = start;
        while (k < stop && (game_own[k] == ' ' || game_own[k] == '\t')) {
            ++k;
        }
        base.insert(base.end(), game_own.begin() + static_cast<std::ptrdiff_t>(k),
                    game_own.begin() + static_cast<std::ptrdiff_t>(stop));
        if (stop == game_own.size()) {
            break;
        }
        base.push_back('\n');
        start = stop + 1u;
    }
    Bytes out = tints_merge(base, parts);
    detail::ensure(out.size() <= game_own.size(), "tints: the items do not fit in the game's size");
    return out;
}

// The rig set manager (RBF0) with the parts' items before its last 4 bytes.
[[nodiscard]] inline Bytes rig_merge(View base, const std::vector<Bytes>& parts) {
    detail::ensure(base.size() > 8u && std::memcmp(base.data(), "RBF0", 4u) == 0 &&
                       base[base.size() - 4u] == 0xffu && base[base.size() - 3u] == 0xffu &&
                       base[base.size() - 2u] == 0xffu && base[base.size() - 1u] == 0xffu,
                   "not the rig set manager");
    const std::size_t n = base.size() - 4u;
    Bytes out(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(n));
    for (const Bytes& p : parts) {
        detail::append(out, p);
    }
    out.insert(out.end(), base.begin() + static_cast<std::ptrdiff_t>(n), base.end());
    return out;
}

}  // namespace vc

// ---- rows cloned from a stock vehicle ------------------------------------------------------
//
// Written for vise-vfs: a clone copies a stock vehicle's rows under a new name and builds
// them into the register fragment (S21REG01) or walk entry that the merges above take, so
// a package names a donor instead of shipping rows a builder made.

// A value a clone's `set` gives a field: a name (an enum entry, or a key), a whole number,
// a number with a fraction, or a colour (red, green, blue).
struct SetValue {
    enum class Type : std::uint8_t { Name, Number, Rgb, Real };
    Type type = Type::Name;
    std::string name;
    std::int64_t number = 0;
    double real = 0.0;
    std::array<std::uint8_t, 3> rgb{};
};

// A register clone's own body (`body`): the donor's body visual and body part copied under
// the new vehicle, instead of shared with the donor. `omit`: visuals (model names, or `0x`
// and 16 hex digits) taken off the body part. `clear_slots`: slots (names, or `0x` and 8 hex
// digits) whose choices are set to nothing and whose parts are taken off. `clear_visuals`:
// visuals whose parts (made only of them) are taken off, and a choice of only such parts is
// set to nothing.
struct BodySpec {
    std::vector<std::string> omit;
    std::vector<std::string> clear_slots;
    std::vector<std::string> clear_visuals;
};

// `as` gets a copy of `from`'s rows. `set` writes fields by the table's own field names
// (register and handling), `sheets` are the vehicle's own sheets (`<as>_<sheet>`), named
// in place of the donor's, and `body` gives it a body of its own (register only).
struct CloneSpec {
    std::string from;
    std::string as;
    std::vector<std::pair<std::string, SetValue>> set;
    std::vector<std::string> sheets;
    std::optional<BodySpec> body;
};

// The sheets of a model that a clone can name as the vehicle's own.
inline constexpr std::array<std::string_view, 3> kCloneSheets{"vehicleinfostr", "hullinfo", "handlinginfo"};

namespace detail {

// Jenkins one-at-a-time of `s` as it is: field and enum entry names keep their case.
[[nodiscard]] inline std::uint32_t joaat_exact(std::string_view s) noexcept {
    std::uint32_t h = 0u;
    for (const char ch : s) {
        h += static_cast<std::uint8_t>(ch);
        h += h << 10u;
        h ^= h >> 6u;
    }
    h += h << 3u;
    h ^= h >> 11u;
    return h + (h << 15u);
}

[[nodiscard]] inline std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

// A model's 64-bit name key: the low half of MurmurHash3 x64-128 of its lowercase name.
[[nodiscard]] inline std::uint64_t name64(std::string_view name) {
    return vise_vfs::stem_hash64(ascii_lower(name));
}

// `0x` and 8 hex digits (either case): a hash given as it is.
[[nodiscard]] inline bool parse_hash32(std::string_view s, std::uint32_t& out) noexcept {
    out = 0u;
    if (s.size() != 10u || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) {
        return false;
    }
    for (const char c : s.substr(2u)) {
        std::uint32_t digit = 0u;
        if (c >= '0' && c <= '9') {
            digit = static_cast<std::uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<std::uint32_t>(c - 'a') + 10u;
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<std::uint32_t>(c - 'A') + 10u;
        } else {
            return false;
        }
        out = (out << 4u) | digit;
    }
    return true;
}

// `0x` and 16 hex digits (either case): a 64-bit key given as it is.
[[nodiscard]] inline bool parse_hash64(std::string_view s, std::uint64_t& out) noexcept {
    std::uint32_t hi = 0u;
    std::uint32_t lo = 0u;
    if (s.size() != 18u || !parse_hash32(s.substr(0u, 10u), hi) ||
        !parse_hash32("0x" + std::string(s.substr(10u)), lo)) {
        return false;
    }
    out = (static_cast<std::uint64_t>(hi) << 32u) | lo;
    return true;
}

// A name in a clone's `body`: a slot (`slot`) or visual's name, 1 to 255 letters, digits,
// `_`, `-` or `.`, not starting with `0x`; or `0x` and 8 hex digits (a slot) or 16 (a visual).
[[nodiscard]] inline bool valid_body_name(std::string_view s, bool slot) {
    std::uint32_t h32 = 0u;
    std::uint64_t h64 = 0u;
    if (slot ? parse_hash32(s, h32) : parse_hash64(s, h64)) {
        return true;
    }
    const bool hex_prefix = s.size() >= 2u && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    return !s.empty() && s.size() <= 255u && !hex_prefix && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
               c == '.';
    });
}

// The hash a field or enum entry is named by: `0x` and 8 hex digits as it is, else the name's.
[[nodiscard]] inline std::uint32_t schema_name(std::string_view name) noexcept {
    std::uint32_t h = 0u;
    return parse_hash32(name, h) ? h : joaat_exact(name);
}

// A `set` name: `<row>/<path>` or `<path>`, the path a field name or names joined by `.`
// (a field of an inline structure). For the register the row is `appearance`, `preset` or
// `model`; for the handling list a record type.
struct SetName {
    std::string row;  // empty: not given
    std::vector<std::string> path;
};

[[nodiscard]] inline SetName split_set_name(std::string_view name) {
    SetName out;
    if (const auto slash = name.find('/'); slash != std::string_view::npos) {
        out.row = std::string(name.substr(0u, slash));
        name.remove_prefix(slash + 1u);
    }
    for (;;) {
        const auto dot = name.find('.');
        out.path.emplace_back(name.substr(0u, dot));
        if (dot == std::string_view::npos) {
            break;
        }
        name.remove_prefix(dot + 1u);
    }
    return out;
}

// A `set` name is well formed: no empty part, at most one `/`, a row only from `rows` (any
// row when `rows` is empty).
[[nodiscard]] inline bool valid_set_name(std::string_view name, std::initializer_list<std::string_view> rows) {
    if (std::count(name.begin(), name.end(), '/') > 1) {
        return false;
    }
    const SetName n = split_set_name(name);
    if (name.find('/') != std::string_view::npos &&
        (n.row.empty() || (rows.size() != 0u && std::find(rows.begin(), rows.end(), n.row) == rows.end()))) {
        return false;
    }
    return std::none_of(n.path.begin(), n.path.end(), [](const std::string& p) { return p.empty(); });
}

// A `set` number as a 32-bit float: a whole number or one with a fraction, in range.
[[nodiscard]] inline std::optional<std::uint32_t> f32_bits(const SetValue& v) {
    double x = 0.0;
    if (v.type == SetValue::Type::Real) {
        x = v.real;
    } else if (v.type == SetValue::Type::Number) {
        x = static_cast<double>(v.number);
    } else {
        return std::nullopt;
    }
    if (!std::isfinite(x) || std::fabs(x) > static_cast<double>(std::numeric_limits<float>::max())) {
        return std::nullopt;
    }
    const auto f = static_cast<float>(x);
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

}  // namespace detail

namespace reg {

// The register's rows a vehicle needs, by schema type: its group, the appearances and
// presets of the group's family, and its model.
inline constexpr std::uint32_t kGroup = 0x78814510u;
inline constexpr std::uint32_t kAppearance = 0x51019114u;
inline constexpr std::uint32_t kPreset = 0xfc1c7000u;
inline constexpr std::uint32_t kModel = 0xe59aa857u;
// The rows an own body (`body`) copies or rewrites: body visuals (a key and the model they
// draw), parts (a key, a slot, the visuals they are made of), a preset's choices per slot
// and the weighted parts of a choice.
inline constexpr std::uint32_t kVisual = 0x77f2b89eu;
inline constexpr std::uint32_t kPart = 0x0caef606u;
inline constexpr std::uint32_t kChoice = 0x3aace08du;
inline constexpr std::uint32_t kWeight = 0x6442e507u;
// Blocks of plain values: NUL-ended strings, 32-bit keys.
inline constexpr std::uint32_t kStrings = 0x10u;
inline constexpr std::uint32_t kKeys = 0x4au;

namespace detail {

using namespace table_merge::detail;

// Field type words of the register's schema.
inline constexpr std::uint32_t kTypeStruct = 0x05u;
inline constexpr std::uint32_t kTypeI32 = 0x14u;
inline constexpr std::uint32_t kTypeColour = 0x15u;
inline constexpr std::uint32_t kTypeF32 = 0x21u;
inline constexpr std::uint32_t kTypeString = 0x42u;
inline constexpr std::uint32_t kTypeHash = 0x4au;
inline constexpr std::uint32_t kTypeArray = 0x5cu;
inline constexpr std::uint32_t kTypeEnum = 0x62u;
inline constexpr std::uint32_t kTypeHash64 = 0x54fu;

// Where the fields a clone rewrites are, checked against the schema before use.
inline constexpr std::size_t kKey = 8u;  // a group's key is its family's
inline constexpr std::size_t kGroupModel = 24u;
inline constexpr std::size_t kAppearanceFamily = 16u;
inline constexpr std::size_t kAppearanceHandling = 20u;
inline constexpr std::size_t kPresetFamily = 12u;
inline constexpr std::size_t kPresetHandling = 16u;
inline constexpr std::size_t kPresetModel = 24u;
inline constexpr std::size_t kPresetParent = 124u;
inline constexpr std::size_t kModelName = 8u;
inline constexpr std::size_t kModelInner = 120u;
inline constexpr std::size_t kModelHandling = 172u;
// An own body's fields.
inline constexpr std::size_t kVisualModel = 32u;
inline constexpr std::size_t kPartSlot = 12u;
inline constexpr std::size_t kPartElements = 32u;
inline constexpr std::size_t kGroupParts = 40u;
inline constexpr std::size_t kAppearanceParts = 32u;
inline constexpr std::size_t kPresetChoices = 48u;
inline constexpr std::size_t kChoiceWeights = 8u;
inline constexpr std::size_t kVisualSize = 48u;
inline constexpr std::size_t kPartSize = 72u;
inline constexpr std::size_t kChoiceSize = 64u;
inline constexpr std::size_t kWeightSize = 8u;
// The model's arrays of dependency keys ({ u32 capacity, u32 count, u64 reference }): three
// of its own, two in the structure at +120.
inline constexpr std::array<std::size_t, 5> kDependencies{64u, 80u, 96u, 128u, 144u};
inline constexpr std::size_t kKeyTries = 256u;

struct Want {
    std::size_t offset;
    std::uint32_t type;  // kTypeArray: an array of kTypeHash
};

// The field of `type`'s schema at `offset` (not an array's element record, which may sit
// at offset 0 too), when there is exactly one.
[[nodiscard]] inline const std::array<std::uint32_t, 4>* field_at(const Schema& s, std::size_t offset) {
    const std::array<std::uint32_t, 4>* hit = nullptr;
    std::size_t n = 0u;
    for (const auto& f : s.fields) {
        if (f[0] == 0x100u || f[1] != offset || (offset == 0u && f[2] == kTypeHash)) {
            continue;
        }
        hit = &f;
        ++n;
    }
    return n == 1u ? hit : nullptr;
}

[[nodiscard]] inline bool has_fields(const Schemas& s, std::uint32_t type, std::initializer_list<Want> want) {
    const auto it = s.find(type);
    if (it == s.end()) {
        return false;
    }
    for (const Want& w : want) {
        const auto* f = field_at(it->second, w.offset);
        if (f == nullptr) {
            return false;
        }
        if (w.type == kTypeArray) {
            const std::size_t element = (*f)[2] >> 16u;
            if (((*f)[2] & 0xffffu) != kTypeArray || element >= it->second.fields.size() ||
                (it->second.fields[element][2] & 0xffffu) != kTypeHash) {
                return false;
            }
        } else if ((*f)[2] != w.type) {
            return false;
        }
    }
    return true;
}

// The register has the rows and fields a clone rewrites, where it rewrites them.
inline void check_layout(const Schemas& s) {
    const auto sized = [&s](std::uint32_t type, std::size_t size) {
        const auto it = s.find(type);
        return it != s.end() && it->second.size == size;
    };
    const auto inner = [&s]() {
        const auto it = s.find(kModel);
        const auto* f = it == s.end() ? nullptr : field_at(it->second, kModelInner);
        return f != nullptr && (*f)[2] == kTypeStruct && has_fields(s, (*f)[3], {{8u, kTypeArray}, {24u, kTypeArray}});
    };
    const bool ok =
        sized(kGroup, 208u) && sized(kAppearance, 144u) && sized(kPreset, 240u) && sized(kModel, 1152u) &&
        has_fields(s, kGroup, {{kKey, kTypeHash}, {kGroupModel, kTypeHash64}}) &&
        has_fields(s, kAppearance, {{kKey, kTypeHash}, {kAppearanceFamily, kTypeHash}, {kAppearanceHandling, kTypeHash}}) &&
        has_fields(s, kPreset,
                   {{kKey, kTypeHash},
                    {kPresetFamily, kTypeHash},
                    {kPresetHandling, kTypeHash},
                    {kPresetModel, kTypeHash64},
                    {kPresetParent, kTypeHash}}) &&
        has_fields(s, kModel,
                   {{kModelName, kTypeString}, {64u, kTypeArray}, {80u, kTypeArray}, {96u, kTypeArray},
                    {kModelHandling, kTypeHash}}) &&
        inner();
    ensure(ok, "the register's vehicle rows are laid out otherwise (another game version?)");
}

// The file offset `v` (a reference: offset << 20 | block, 1-based) points at, with `n`
// bytes there in a block of `type`.
[[nodiscard]] inline std::size_t resolve(View d, const std::vector<Row>& r, std::uint64_t v, std::size_t n,
                                         std::uint32_t type) {
    const std::size_t i = static_cast<std::size_t>(v & 0xfffffu);
    ensure(i >= 1u && i <= r.size() && ((v >> 12u) & 0xffu) == 0u, "a reference outside the blocks");
    const Row& row = r[i - 1u];
    ensure(row.type == type, "a reference to a block of another type");
    const std::size_t o = static_cast<std::size_t>(v >> 20u);
    ensure(o <= row.size && row.size - o >= n, "a reference past its block's end");
    const std::size_t at = off(row.addr) + o;
    need(d, at, n);
    return at;
}

// The NUL-ended string reference `v` points at.
[[nodiscard]] inline std::string string_at(View d, const std::vector<Row>& r, std::uint64_t v) {
    const std::size_t at = resolve(d, r, v, 1u, kStrings);
    const Row& row = r[static_cast<std::size_t>(v & 0xfffffu) - 1u];
    const std::size_t end = off(row.addr) + row.size;
    for (std::size_t i = at; i < end; ++i) {
        if (d[i] == 0u) {
            return std::string(d.begin() + static_cast<std::ptrdiff_t>(at), d.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    fail("a string with no NUL");
}

// File offsets of every row of `type` (whole rows of the schema's size).
[[nodiscard]] inline std::vector<std::size_t> rows_of(View d, const std::vector<Row>& r, const Schemas& s,
                                                      std::uint32_t type) {
    const std::size_t size = s.at(type).size;
    std::vector<std::size_t> out;
    for (const Row& x : r) {
        if (x.type != type) {
            continue;
        }
        ensure(x.size % size == 0u, "a block of part of a row");
        const std::size_t a = off(x.addr);
        need(d, a, x.size);
        for (std::size_t k = 0; k < x.size; k += size) {
            out.push_back(a + k);
        }
    }
    return out;
}

// The value of the entry named `name` of the enum `tag`.
[[nodiscard]] inline std::uint32_t enum_value(View d, std::uint32_t tag, std::string_view name) {
    const std::size_t t = off(u64(d, 0x30u));
    const std::size_t n = u16(d, 0x4au);
    std::optional<std::size_t> row;
    for (std::size_t k = 0; k < n; ++k) {
        if (u32(d, t + 24u * k) == tag) {
            ensure(!row.has_value(), "an enum given twice");
            row = t + 24u * k;
        }
    }
    if (!row) {
        fail("the field's enum is not in the register");
    }
    const std::size_t at = off(u64(d, *row + 8u));
    const std::size_t count = u16(d, *row + 16u);
    const std::uint32_t h = schema_name(name);
    std::vector<std::uint32_t> values;
    for (std::size_t k = 0; k < count; ++k) {
        if (u32(d, at + 16u * k + 8u) == h) {
            values.push_back(u32(d, at + 16u * k));
        }
    }
    if (values.size() != 1u) {
        fail("'" + std::string(name) + "' is not an entry of the field's enum");
    }
    return values.front();
}

// The field `path` names in the schema of `type`: its offset in the row and its schema entry,
// through inline structures. None when `type` has no field of the path's first name.
[[nodiscard]] inline std::optional<std::pair<std::size_t, std::array<std::uint32_t, 4>>>
find_path(const Schemas& s, std::uint32_t type, const std::vector<std::string>& path, const std::string& name) {
    std::size_t base = 0u;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const auto it = s.find(type);
        ensure(it != s.end(), "a structure the register has no schema of");
        const std::uint32_t h = schema_name(path[i]);
        std::vector<const std::array<std::uint32_t, 4>*> hits;
        for (const auto& f : it->second.fields) {
            if (f[0] == h && f[0] != 0x100u) {
                hits.push_back(&f);
            }
        }
        if (hits.empty()) {
            if (i == 0u) {
                return std::nullopt;
            }
            fail("field '" + name + "': no '" + path[i] + "' in its structure");
        }
        ensure(hits.size() == 1u, "a field name given twice in the schema");
        const auto& f = *hits.front();
        base += f[1];
        if (i + 1u == path.size()) {
            return std::pair{base, f};
        }
        if (f[2] != kTypeStruct) {
            fail("field '" + name + "': '" + path[i] + "' is not an inline structure");
        }
        type = f[3];
    }
    return std::nullopt;
}

// Writes the `set` values whose field `type`'s schema has into `row` (the rows of kind `kind`:
// appearance, preset or model); marks them used. A name without a row goes to the appearances
// and the model, one with a row only to that row. A field at one of the `managed` offsets
// (keys and links the clone writes) is refused.
inline void apply_sets(View d, const Schemas& s, std::uint32_t type, std::string_view kind,
                       const std::vector<std::pair<std::string, SetValue>>& set, Bytes& row, std::vector<bool>& used,
                       const std::vector<std::size_t>& managed) {
    for (std::size_t i = 0; i < set.size(); ++i) {
        const std::string& name = set[i].first;
        const SetValue& value = set[i].second;
        const SetName n = split_set_name(name);
        if (n.row.empty() ? kind == "preset" : n.row != kind) {
            continue;
        }
        const auto hit = find_path(s, type, n.path, name);
        if (!hit) {
            continue;
        }
        const std::size_t at = hit->first;
        const auto& f = hit->second;
        if (std::find(managed.begin(), managed.end(), at) != managed.end()) {
            fail("field '" + name + "': the clone sets it itself");
        }
        const auto wrong = [&name]() { fail("field '" + name + "': not a value of its type"); };
        switch (f[2]) {
        case kTypeEnum:
            if (value.type != SetValue::Type::Name) {
                wrong();
            }
            put32(row, at, enum_value(d, f[3], value.name));
            break;
        case kTypeI32:
            if (value.type != SetValue::Type::Number || value.number < std::numeric_limits<std::int32_t>::min() ||
                value.number > std::numeric_limits<std::int32_t>::max()) {
                wrong();
            }
            put32(row, at, static_cast<std::uint32_t>(static_cast<std::int32_t>(value.number)));
            break;
        case kTypeF32: {
            const auto bits = f32_bits(value);
            if (!bits) {
                wrong();
            }
            put32(row, at, *bits);
            break;
        }
        case kTypeColour:
            if (value.type != SetValue::Type::Rgb) {
                wrong();
            }
            need(row, at, 3u);
            std::copy(value.rgb.begin(), value.rgb.end(), row.begin() + static_cast<std::ptrdiff_t>(at));
            break;
        case kTypeHash: {
            if (value.type != SetValue::Type::Name) {
                wrong();
            }
            std::uint32_t key = 0u;
            put32(row, at, parse_hash32(value.name, key) ? key : vc::joaat(value.name));
            break;
        }
        case kTypeHash64: {
            if (value.type != SetValue::Type::Name) {
                wrong();
            }
            std::uint64_t key = 0u;
            put64(row, at, parse_hash64(value.name, key) ? key : name64(value.name));
            break;
        }
        default:
            fail("field '" + name + "': clone sets enums, 32-bit numbers and floats, colours and keys, not this type (0x" +
                 hex32(f[2]) + ")");
        }
        used[i] = true;
    }
}

[[nodiscard]] inline bool has_sheet(const CloneSpec& spec, std::string_view sheet) {
    return std::find(spec.sheets.begin(), spec.sheets.end(), sheet) != spec.sheets.end();
}

// The field of `type` at `offset` is an array of structures of `element`.
[[nodiscard]] inline bool has_struct_array(const Schemas& s, std::uint32_t type, std::size_t offset,
                                           std::uint32_t element) {
    const auto it = s.find(type);
    if (it == s.end()) {
        return false;
    }
    const auto* f = field_at(it->second, offset);
    if (f == nullptr || ((*f)[2] & 0xffffu) != kTypeArray) {
        return false;
    }
    const std::size_t e = (*f)[2] >> 16u;
    return e < it->second.fields.size() && it->second.fields[e][2] == kTypeStruct && it->second.fields[e][3] == element;
}

// `type` has exactly one field at `offset` of the type word `kind` (offset 0 too, unlike field_at).
[[nodiscard]] inline bool has_scalar(const Schemas& s, std::uint32_t type, std::size_t offset, std::uint32_t kind) {
    const auto it = s.find(type);
    if (it == s.end()) {
        return false;
    }
    std::size_t at = 0u;
    std::size_t of_kind = 0u;
    for (const auto& f : it->second.fields) {
        if (f[0] != 0x100u && f[1] == offset) {
            ++at;
            of_kind += f[2] == kind ? 1u : 0u;
        }
    }
    return at == 1u && of_kind == 1u;
}

// The register has the rows and fields an own body copies and rewrites, where it does.
inline void check_body_layout(const Schemas& s) {
    const auto sized = [&s](std::uint32_t type, std::size_t size) {
        const auto it = s.find(type);
        return it != s.end() && it->second.size == size;
    };
    const bool ok = sized(kVisual, kVisualSize) && sized(kPart, kPartSize) && sized(kChoice, kChoiceSize) &&
                    sized(kWeight, kWeightSize) &&
                    has_fields(s, kVisual, {{kKey, kTypeHash}, {kVisualModel, kTypeHash64}}) &&
                    has_fields(s, kPart, {{kKey, kTypeHash}, {kPartSlot, kTypeHash}, {kPartElements, kTypeArray}}) &&
                    has_fields(s, kGroup, {{kGroupParts, kTypeArray}}) &&
                    has_fields(s, kAppearance, {{kAppearanceParts, kTypeArray}}) &&
                    has_struct_array(s, kPreset, kPresetChoices, kChoice) &&
                    has_struct_array(s, kChoice, kChoiceWeights, kWeight) && has_scalar(s, kChoice, 0u, kTypeHash) &&
                    has_scalar(s, kWeight, 0u, kTypeHash) && has_scalar(s, kWeight, 4u, kTypeF32);
    ensure(ok, "the register's body rows are laid out otherwise (another game version?)");
}

// An array field at `at` ({ u32 capacity, u32 count, u64 reference }): where its `count`
// elements of `stride` bytes are, in a block of `type`.
struct ArrayAt {
    std::size_t count = 0u;
    std::size_t at = 0u;
};

[[nodiscard]] inline ArrayAt array_at(View d, const std::vector<Row>& r, std::size_t at, std::size_t stride,
                                      std::uint32_t type) {
    const std::size_t cap = u32(d, at);
    const std::size_t n = u32(d, at + 4u);
    if (n == 0u) {
        return {};
    }
    ensure(n <= cap, "an array holds more than its capacity");
    return ArrayAt{n, resolve(d, r, u64(d, at + 8u), stride * n, type)};
}

// The keys of the key array at `at`.
[[nodiscard]] inline std::vector<std::uint32_t> keys_at(View d, const std::vector<Row>& r, std::size_t at) {
    const ArrayAt a = array_at(d, r, at, 4u, kKeys);
    std::vector<std::uint32_t> out;
    for (std::size_t k = 0; k < a.count; ++k) {
        out.push_back(u32(d, a.at + 4u * k));
    }
    return out;
}

// A visual named in `body`: the 64-bit key of its model, by name or `0x` and 16 hex digits.
[[nodiscard]] inline std::uint64_t visual_model(std::string_view name) {
    std::uint64_t v = 0u;
    return parse_hash64(name, v) ? v : name64(name);
}

// A slot named in `body`: joaat of its name, or `0x` and 8 hex digits.
[[nodiscard]] inline std::uint32_t slot_key(std::string_view name) {
    std::uint32_t v = 0u;
    return parse_hash32(name, v) ? v : vc::joaat(name);
}

// What an own body copies and rewrites, chosen from the donor's rows.
struct BodyPlan {
    std::size_t visual = 0u;  // the donor's body visual row (file offset)
    std::size_t part = 0u;    // the donor's body part row
    std::uint32_t visual_key = 0u;
    std::uint32_t part_key = 0u;
    std::set<std::uint32_t> omit;     // visual keys taken off the body part
    std::set<std::uint32_t> slots;    // cleared slots
    std::set<std::uint32_t> cleared;  // parts taken off the appearance; a choice of only them is nothing
    std::size_t appearance = 0u;      // the one appearance kept
    std::vector<std::size_t> presets; // the presets kept, in the donor's order
    std::set<std::size_t> binding;    // of those, the ones that choose the body part
    std::uint64_t nothing = 0u;       // a stock reference to the weighted part { null, 100 }; 0: none
};

// The own body of `spec` over the donor's `appearances` and `presets` (its family's).
[[nodiscard]] inline BodyPlan plan_body(View d, const std::vector<Row>& r, const Schemas& s, const CloneSpec& spec,
                                        const std::vector<std::size_t>& appearances,
                                        const std::vector<std::size_t>& presets) {
    check_body_layout(s);
    const BodySpec& body = *spec.body;
    const std::uint64_t from_id = name64(spec.from);
    const std::uint64_t as_id = name64(spec.as);
    BodyPlan plan;
    const std::vector<std::size_t> visuals = rows_of(d, r, s, kVisual);
    const auto visuals_of = [&](std::uint64_t model) {
        std::vector<std::size_t> out;
        for (const std::size_t v : visuals) {
            if (u64(d, v + kVisualModel) == model) {
                out.push_back(v);
            }
        }
        return out;
    };
    ensure(visuals_of(as_id).empty(), "the register has a body visual of that name already");
    const std::vector<std::size_t> body_visuals = visuals_of(from_id);
    if (body_visuals.size() != 1u) {
        fail("'" + spec.from + "' has " + std::to_string(body_visuals.size()) + " body visuals (one is needed)");
    }
    plan.visual = body_visuals.front();
    plan.visual_key = u32(d, plan.visual + kKey);
    const std::vector<std::size_t> parts = rows_of(d, r, s, kPart);
    std::map<std::uint32_t, std::vector<std::uint32_t>> elements;  // part key -> its visuals
    std::vector<std::size_t> body_parts;
    for (const std::size_t p : parts) {
        const std::vector<std::uint32_t> e = keys_at(d, r, p + kPartElements);
        if (std::find(e.begin(), e.end(), plan.visual_key) != e.end()) {
            body_parts.push_back(p);
        }
        elements[u32(d, p + kKey)] = e;
    }
    if (body_parts.size() != 1u) {
        fail("the body visual of '" + spec.from + "' is in " + std::to_string(body_parts.size()) +
             " parts (one is needed)");
    }
    plan.part = body_parts.front();
    plan.part_key = u32(d, plan.part + kKey);
    const std::vector<std::uint32_t>& on_body = elements[plan.part_key];
    ensure(std::count(on_body.begin(), on_body.end(), plan.visual_key) == 1, "the body visual is on its part twice");
    for (const std::string& name : body.omit) {
        const std::vector<std::size_t> found = visuals_of(visual_model(name));
        if (found.size() != 1u) {
            fail("body.omit: '" + name + "' is " + std::to_string(found.size()) + " visuals (one is needed)");
        }
        const std::uint32_t k = u32(d, found.front() + kKey);
        if (std::count(on_body.begin(), on_body.end(), k) != 1 || k == plan.visual_key) {
            fail("body.omit: '" + name + "' is not on the body part once");
        }
        plan.omit.insert(k);
    }
    std::set<std::uint32_t> clear_visuals;
    for (const std::string& name : body.clear_visuals) {
        const std::vector<std::size_t> found = visuals_of(visual_model(name));
        if (found.empty()) {
            fail("body.clear_visuals: no visual '" + name + "'");
        }
        for (const std::size_t v : found) {
            clear_visuals.insert(u32(d, v + kKey));
        }
    }
    for (const std::string& name : body.clear_slots) {
        plan.slots.insert(slot_key(name));
    }
    for (const std::size_t p : parts) {
        const std::vector<std::uint32_t>& e = elements[u32(d, p + kKey)];
        const bool only_cleared = !e.empty() && std::all_of(e.begin(), e.end(), [&](std::uint32_t v) {
            return clear_visuals.count(v) != 0u;
        });
        if (only_cleared || plan.slots.count(u32(d, p + kPartSlot)) != 0u) {
            plan.cleared.insert(u32(d, p + kKey));
        }
    }
    ensure(plan.cleared.count(plan.part_key) == 0u, "body: the body part itself is cleared");

    // The presets that choose the body part, and the parents they name (kept as they are).
    const std::uint32_t null = vc::joaat("null");
    std::map<std::uint32_t, std::size_t> by_key;
    for (const std::size_t p : presets) {
        by_key[u32(d, p + kKey)] = p;
        const ArrayAt choices = array_at(d, r, p + kPresetChoices, kChoiceSize, kChoice);
        bool binds = false;
        for (std::size_t j = 0; j < choices.count; ++j) {
            const std::size_t c = choices.at + kChoiceSize * j;
            const ArrayAt weights = array_at(d, r, c + kChoiceWeights, kWeightSize, kWeight);
            for (std::size_t k = 0; k < weights.count; ++k) {
                const std::uint32_t part = u32(d, weights.at + kWeightSize * k);
                binds = binds || part == plan.part_key;
                // What a cleared slot chooses is taken off the appearance too.
                if (plan.slots.count(u32(d, c)) != 0u && part != null) {
                    plan.cleared.insert(part);
                }
            }
        }
        if (binds) {
            plan.binding.insert(p);
        }
    }
    if (plan.binding.empty()) {
        fail("no preset of '" + spec.from + "' chooses its body part");
    }
    ensure(plan.cleared.count(plan.part_key) == 0u, "body: a cleared slot chooses the body part");
    std::set<std::size_t> keep = plan.binding;
    for (std::vector<std::size_t> todo(plan.binding.begin(), plan.binding.end()); !todo.empty();) {
        const std::size_t p = todo.back();
        todo.pop_back();
        const auto it = by_key.find(u32(d, p + kPresetParent));
        if (it != by_key.end() && keep.insert(it->second).second) {
            todo.push_back(it->second);
        }
    }
    for (const std::size_t p : presets) {
        if (keep.count(p) != 0u) {
            plan.presets.push_back(p);
        }
    }

    // The appearance with the body part whose other parts draw the fewest visuals.
    std::optional<std::pair<std::pair<std::size_t, std::size_t>, std::size_t>> best;
    for (const std::size_t a : appearances) {
        const std::vector<std::uint32_t> installed = keys_at(d, r, a + kAppearanceParts);
        if (std::count(installed.begin(), installed.end(), plan.part_key) != 1) {
            continue;
        }
        std::size_t drawn = 0u;
        for (const std::uint32_t k : installed) {
            if (const auto it = elements.find(k); k != plan.part_key && it != elements.end()) {
                drawn += it->second.size();
            }
        }
        const std::pair<std::size_t, std::size_t> score{drawn, installed.size()};
        if (!best || score < best->first) {
            best = std::pair{score, a};
        }
    }
    if (!best) {
        fail("no appearance of '" + spec.from + "' has its body part once");
    }
    plan.appearance = best->second;

    // The weighted part { null, 100 } a cleared choice points at.
    const std::uint32_t full = 0x42c80000u;  // 100.0f
    for (std::size_t i = 0; i < r.size() && plan.nothing == 0u; ++i) {
        if (r[i].type != kWeight) {
            continue;
        }
        const std::size_t a = off(r[i].addr);
        need(d, a, r[i].size);
        for (std::size_t k = 0; k + kWeightSize <= r[i].size; k += kWeightSize) {
            if (u32(d, a + k) == null && u32(d, a + k + 4u) == full) {
                plan.nothing = static_cast<std::uint64_t>(i + 1u) | (static_cast<std::uint64_t>(k) << 20u);
                break;
            }
        }
    }
    return plan;
}

}  // namespace detail

// `spec.from`'s rows of the register `d` (its group, the appearances and presets of the
// group's family, its model, with its name and dependency keys) copied for `spec.as`, as a
// register fragment (S21REG01) that merge() adds. The copies get new keys (joaat of
// `<as>_<donor key>`, then with `_1`, `_2`... when taken in `d` or in `reserved`, which
// gets them), `as`'s name and model key, the vehicle's own sheets and handling id when
// `spec.sheets` names them, and the `set` values. Whatever else the donor's rows point at
// they share with it. `context`, when given, is the register with the packages' own
// fragments added: its names and keys are taken too. Throws MergeError.
[[nodiscard]] inline Bytes clone_fragment(View d, const CloneSpec& spec, std::set<std::uint32_t>& reserved,
                                          View context = {}) {
    using namespace detail;
    const Schemas s = schemas(d);
    check_layout(s);
    const std::vector<Row> r = rows(d);
    const std::uint64_t from_id = name64(spec.from);
    const std::uint64_t as_id = name64(spec.as);
    // Names and keys in `context` (the packages' own vehicles) are taken as well.
    std::set<std::uint32_t> context_keys;
    if (!context.empty()) {
        const Schemas cs = schemas(context);
        check_layout(cs);
        const std::vector<Row> cr = rows(context);
        for (const std::size_t g : rows_of(context, cr, cs, kGroup)) {
            ensure(u64(context, g + kGroupModel) != as_id, "the register has a vehicle of that name already");
            context_keys.insert(u32(context, g + kKey));
        }
        for (const std::size_t a : rows_of(context, cr, cs, kAppearance)) {
            context_keys.insert(u32(context, a + kKey));
            context_keys.insert(u32(context, a + kAppearanceFamily));
        }
        for (const std::size_t p : rows_of(context, cr, cs, kPreset)) {
            context_keys.insert(u32(context, p + kKey));
            context_keys.insert(u32(context, p + kPresetFamily));
        }
        for (const std::size_t m : rows_of(context, cr, cs, kModel)) {
            ensure(ascii_lower(string_at(context, cr, u64(context, m + kModelName))) != ascii_lower(spec.as),
                   "the register has a model of that name already");
        }
    }
    const std::vector<std::size_t> groups = rows_of(d, r, s, kGroup);
    const std::vector<std::size_t> appearances_all = rows_of(d, r, s, kAppearance);
    const std::vector<std::size_t> presets_all = rows_of(d, r, s, kPreset);
    const std::vector<std::size_t> models = rows_of(d, r, s, kModel);

    std::vector<std::size_t> group;
    for (const std::size_t g : groups) {
        ensure(u64(d, g + kGroupModel) != as_id, "the register has a vehicle of that name already");
        if (u64(d, g + kGroupModel) == from_id) {
            group.push_back(g);
        }
    }
    if (group.size() != 1u) {
        fail(group.empty() ? "the register has no vehicle '" + spec.from + "'"
                           : "'" + spec.from + "' has " + std::to_string(group.size()) +
                                 " groups (only a vehicle with one can be cloned)");
    }
    const std::uint32_t family = u32(d, group.front() + kKey);
    std::vector<std::size_t> appearances;
    for (const std::size_t a : appearances_all) {
        if (u32(d, a + kAppearanceFamily) == family) {
            appearances.push_back(a);
        }
    }
    std::vector<std::size_t> presets;
    for (const std::size_t p : presets_all) {
        if (u32(d, p + kPresetFamily) == family) {
            ensure(u64(d, p + kPresetModel) == from_id, "a preset of the donor's family is of another vehicle");
            presets.push_back(p);
        }
    }
    ensure(!appearances.empty() && !presets.empty(), "the donor has no appearances or no presets");
    std::vector<std::size_t> model;
    const std::string from_lower = ascii_lower(spec.from);
    for (const std::size_t m : models) {
        const std::string name = ascii_lower(string_at(d, r, u64(d, m + kModelName)));
        ensure(name != ascii_lower(spec.as), "the register has a model of that name already");
        if (name == from_lower) {
            model.push_back(m);
        }
    }
    if (model.size() != 1u) {
        fail("'" + spec.from + "' has " + std::to_string(model.size()) + " model rows (one is needed)");
    }
    // An own body keeps one appearance and the presets that choose the body part.
    std::optional<BodyPlan> body;
    if (spec.body) {
        body = plan_body(d, r, s, spec, appearances, presets);
        appearances = {body->appearance};
        presets = body->presets;
    }

    // New keys for the family, the appearances and the presets.
    std::set<std::uint32_t> taken = reserved;
    taken.insert(context_keys.begin(), context_keys.end());
    for (const std::size_t g : groups) {
        taken.insert(u32(d, g + kKey));
    }
    for (const std::size_t a : appearances_all) {
        taken.insert(u32(d, a + kKey));
        taken.insert(u32(d, a + kAppearanceFamily));
    }
    for (const std::size_t p : presets_all) {
        taken.insert(u32(d, p + kKey));
        taken.insert(u32(d, p + kPresetFamily));
    }
    if (body) {
        // The keys of every visual and part are taken; a visual drawing `as` refuses the body.
        const auto add_keys = [&taken, as_id](View x, const std::vector<Row>& xr, const Schemas& xs) {
            for (const std::uint32_t type : {kVisual, kPart}) {
                if (xs.contains(type)) {
                    for (const std::size_t row : rows_of(x, xr, xs, type)) {
                        taken.insert(u32(x, row + kKey));
                        ensure(type != kVisual || u64(x, row + kVisualModel) != as_id,
                               "the register has a body visual of that name already");
                    }
                }
            }
        };
        add_keys(d, r, s);
        if (!context.empty()) {
            add_keys(context, rows(context), schemas(context));
        }
    }
    std::vector<std::uint32_t> donor_keys{family};
    for (const std::size_t a : appearances) {
        donor_keys.push_back(u32(d, a + kKey));
    }
    for (const std::size_t p : presets) {
        donor_keys.push_back(u32(d, p + kKey));
    }
    if (body) {
        donor_keys.push_back(body->visual_key);
        donor_keys.push_back(body->part_key);
    }
    std::map<std::uint32_t, std::uint32_t> ids;
    std::set<std::uint32_t> fresh;
    for (const std::uint32_t k : donor_keys) {
        ensure(ids.find(k) == ids.end(), "the donor has one key on two rows");
        std::optional<std::uint32_t> got;
        for (std::size_t n = 0; n < kKeyTries && !got; ++n) {
            const std::string stem = spec.as + "_" + hex64(k).substr(8u) + (n == 0u ? "" : "_" + std::to_string(n));
            const std::uint32_t v = vc::joaat(stem);
            if (v != 0u && taken.count(v) == 0u) {
                got = v;
            }
        }
        if (!got) {
            fail("no free key for the donor's key 0x" + hex32(k));
        }
        taken.insert(*got);
        fresh.insert(*got);
        ids[k] = *got;
    }
    const auto key = [&ids](std::uint32_t k) { return ids.at(k); };

    const bool own_handling = has_sheet(spec, "handlinginfo");
    const std::uint32_t handling_from = vc::joaat(spec.from);
    const std::uint32_t handling_as = vc::joaat(spec.as);
    const auto handling = [&](Bytes& row, std::size_t at, const char* what) {
        if (!own_handling) {
            return;
        }
        if (u32(row, at) != handling_from) {
            fail(std::string("the donor's ") + what + " has another handling id than '" + spec.from + "'");
        }
        put32(row, at, handling_as);
    };
    std::vector<bool> used(spec.set.size(), false);

    // An own body's blocks (0-based; references name them 1-based): 6 its visual, 7 its part,
    // 8 the key arrays it writes, 9 preset choices, 10 weighted parts.
    constexpr std::uint32_t kBodyVisualBlock = 6u;
    constexpr std::uint32_t kBodyPartBlock = 7u;
    constexpr std::uint32_t kBodyKeysBlock = 8u;
    constexpr std::uint32_t kBodyChoicesBlock = 9u;
    constexpr std::uint32_t kBodyWeightsBlock = 10u;
    Bytes body_keys;
    Bytes body_choices;
    Bytes body_weights;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> body_fixups;
    const auto ref_to = [](std::uint32_t block, std::size_t at) {
        return static_cast<std::uint64_t>(block + 1u) | (static_cast<std::uint64_t>(at) << 20u);
    };
    // `keys` as the array at `field` of `row`, which is at `at` in `block`.
    const auto put_keys = [&](Bytes& row, std::size_t field, const std::vector<std::uint32_t>& keys,
                              std::uint32_t block, std::size_t at) {
        const auto n = static_cast<std::uint32_t>(keys.size());
        put32(row, field, n);
        put32(row, field + 4u, n);
        if (keys.empty()) {
            put64(row, field + 8u, 0u);
            return;
        }
        put64(row, field + 8u, ref_to(kBodyKeysBlock, body_keys.size()));
        body_fixups.emplace_back(block, static_cast<std::uint32_t>(at + field + 8u));
        for (const std::uint32_t k : keys) {
            push32(body_keys, k);
        }
    };
    const auto swapped = [](std::vector<std::uint32_t> keys, std::uint32_t from, std::uint32_t to) {
        std::replace(keys.begin(), keys.end(), from, to);
        return keys;
    };

    Bytes appearance_block;
    for (const std::size_t a : appearances) {
        Bytes row = slice(d, a, 144u);
        put32(row, kKey, key(u32(row, kKey)));
        put32(row, kAppearanceFamily, key(family));
        handling(row, kAppearanceHandling, "appearance");
        std::vector<std::size_t> managed{kKey, kAppearanceFamily};
        if (own_handling) {
            managed.push_back(kAppearanceHandling);
        }
        if (body) {
            managed.push_back(kAppearanceParts);
        }
        apply_sets(d, s, kAppearance, "appearance", spec.set, row, used, managed);
        if (body) {
            std::vector<std::uint32_t> installed;
            for (const std::uint32_t k : keys_at(d, r, a + kAppearanceParts)) {
                if (body->cleared.count(k) == 0u) {
                    installed.push_back(k == body->part_key ? key(k) : k);
                }
            }
            put_keys(row, kAppearanceParts, installed, 0u, appearance_block.size());
        }
        append(appearance_block, row);
    }
    Bytes preset_block;
    for (const std::size_t p : presets) {
        Bytes row = slice(d, p, 240u);
        put32(row, kKey, key(u32(row, kKey)));
        put32(row, kPresetFamily, key(family));
        put64(row, kPresetModel, as_id);
        if (const auto parent = ids.find(u32(row, kPresetParent)); parent != ids.end()) {
            put32(row, kPresetParent, parent->second);
        }
        handling(row, kPresetHandling, "preset");
        std::vector<std::size_t> managed{kKey, kPresetFamily, kPresetModel, kPresetParent};
        if (own_handling) {
            managed.push_back(kPresetHandling);
        }
        if (body) {
            managed.push_back(kPresetChoices);
        }
        apply_sets(d, s, kPreset, "preset", spec.set, row, used, managed);
        const ArrayAt choices =
            body ? array_at(d, r, p + kPresetChoices, kChoiceSize, kChoice) : ArrayAt{};
        if (choices.count != 0u) {
            // Every kept preset: the body part's choices name the copy; a cleared slot, or a
            // choice of only cleared parts, chooses nothing. A preset none of whose choices
            // changes keeps its own.
            bool changed = false;
            Bytes picks = slice(d, choices.at, kChoiceSize * choices.count);
            const std::size_t picks_at = body_choices.size();
            const std::uint32_t null = vc::joaat("null");
            for (std::size_t j = 0; j < choices.count; ++j) {
                const std::size_t c = kChoiceSize * j;
                const ArrayAt weights = array_at(d, r, choices.at + c + kChoiceWeights, kWeightSize, kWeight);
                if (weights.count == 0u) {
                    continue;
                }
                Bytes w = slice(d, weights.at, kWeightSize * weights.count);
                bool drawn = false;
                bool all_cleared = true;
                bool has_body = false;
                for (std::size_t k = 0; k < weights.count; ++k) {
                    const std::uint32_t part = u32(w, kWeightSize * k);
                    if (part != null) {
                        drawn = true;
                        all_cleared = all_cleared && body->cleared.count(part) != 0u;
                    }
                    if (part == body->part_key) {
                        has_body = true;
                        put32(w, kWeightSize * k, key(part));
                    }
                }
                if (body->slots.count(u32(picks, c)) != 0u || (drawn && all_cleared)) {
                    ensure(body->nothing != 0u, "the register has no weighted part {null, 100} to clear a choice with");
                    put32(picks, c + kChoiceWeights, 1u);
                    put32(picks, c + kChoiceWeights + 4u, 1u);
                    put64(picks, c + kChoiceWeights + 8u, body->nothing);
                    changed = true;
                } else if (has_body) {
                    const auto n = static_cast<std::uint32_t>(weights.count);
                    put32(picks, c + kChoiceWeights, n);
                    put32(picks, c + kChoiceWeights + 4u, n);
                    put64(picks, c + kChoiceWeights + 8u, ref_to(kBodyWeightsBlock, body_weights.size()));
                    body_fixups.emplace_back(kBodyChoicesBlock,
                                             static_cast<std::uint32_t>(picks_at + c + kChoiceWeights + 8u));
                    append(body_weights, w);
                    changed = true;
                }
            }
            if (!changed) {
                append(preset_block, row);
                continue;
            }
            append(body_choices, picks);
            const auto n = static_cast<std::uint32_t>(choices.count);
            put32(row, kPresetChoices, n);
            put32(row, kPresetChoices + 4u, n);
            put64(row, kPresetChoices + 8u, ref_to(kBodyChoicesBlock, picks_at));
            body_fixups.emplace_back(1u, static_cast<std::uint32_t>(preset_block.size() + kPresetChoices + 8u));
        }
        append(preset_block, row);
    }
    Bytes group_block = slice(d, group.front(), 208u);
    put32(group_block, kKey, key(family));
    put64(group_block, kGroupModel, as_id);
    Bytes visual_row;
    Bytes part_row;
    if (body) {
        const std::vector<std::uint32_t> parts = keys_at(d, r, group.front() + kGroupParts);
        ensure(std::count(parts.begin(), parts.end(), body->part_key) == 1,
               "the body part is not in the donor's group once");
        put_keys(group_block, kGroupParts, swapped(parts, body->part_key, key(body->part_key)), 2u, 0u);
        visual_row = slice(d, body->visual, kVisualSize);
        put32(visual_row, kKey, key(body->visual_key));
        put64(visual_row, kVisualModel, as_id);
        part_row = slice(d, body->part, kPartSize);
        put32(part_row, kKey, key(body->part_key));
        std::vector<std::uint32_t> on_body;
        for (const std::uint32_t k : keys_at(d, r, body->part + kPartElements)) {
            if (body->omit.count(k) == 0u) {
                on_body.push_back(k == body->visual_key ? key(k) : k);
            }
        }
        put_keys(part_row, kPartElements, on_body, kBodyPartBlock, 0u);
    }

    // The model's dependency keys are one run in a keys block; the copy keeps its layout.
    Bytes model_row = slice(d, model.front(), 1152u);
    struct Arr {
        std::size_t field;
        std::size_t at;
        std::size_t block;
    };
    std::vector<Arr> arrays;
    for (const std::size_t f : kDependencies) {
        const std::size_t cap = u32(model_row, f);
        const std::size_t n = u32(model_row, f + 4u);
        const std::uint64_t v = u64(model_row, f + 8u);
        if (cap == 0u && n == 0u && v == 0u) {
            continue;
        }
        ensure(n <= cap, "a dependency array holds more than its capacity");
        arrays.push_back(Arr{f, resolve(d, r, v, 4u * cap, kKeys), static_cast<std::size_t>(v & 0xfffffu)});
    }
    ensure(!arrays.empty(), "the donor's model has no dependency keys");
    std::size_t lo = std::numeric_limits<std::size_t>::max();
    std::size_t hi = 0u;
    std::size_t words = 0u;
    for (const Arr& a : arrays) {
        const std::size_t cap = u32(model_row, a.field);
        ensure(a.block == arrays.front().block, "the donor's dependency keys are in two blocks");
        lo = std::min(lo, a.at);
        hi = std::max(hi, a.at + 4u * cap);
        words += cap;
    }
    ensure(hi - lo == 4u * words, "the donor's dependency keys are not one run");
    Bytes keys = slice(d, lo, hi - lo);
    for (const std::string& sheet : spec.sheets) {
        const std::uint32_t old_key = vc::joaat(spec.from + "/" + sheet);
        std::vector<std::size_t> at;
        for (std::size_t i = 0; i + 4u <= keys.size(); i += 4u) {
            if (u32(keys, i) == old_key) {
                at.push_back(i);
            }
        }
        if (at.size() != 1u) {
            fail("the donor's model names its " + sheet + (at.empty() ? " nowhere" : " more than once"));
        }
        put32(keys, at.front(), vc::joaat(spec.as + "_" + sheet));
    }
    handling(model_row, kModelHandling, "model");
    std::vector<std::size_t> model_managed{kModelName};
    if (own_handling) {
        model_managed.push_back(kModelHandling);
    }
    apply_sets(d, s, kModel, "model", spec.set, model_row, used, model_managed);
    for (std::size_t i = 0; i < used.size(); ++i) {
        if (!used[i]) {
            const std::string row = split_set_name(spec.set[i].first).row;
            fail("set: no field '" + spec.set[i].first + "' in the " +
                 (row.empty() ? std::string("model or appearance") : row) + " rows");
        }
    }
    Bytes name(spec.as.begin(), spec.as.end());
    name.push_back(0u);

    // Blocks: 0 appearances, 1 presets, 2 group, 3 model, 4 its name, 5 its keys.
    // References in a fragment name its blocks 1-based; merge() moves them.
    put64(model_row, kModelName, 5u);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> fixups{{3u, static_cast<std::uint32_t>(kModelName)}};
    for (const Arr& a : arrays) {
        put64(model_row, a.field + 8u, 6u | (static_cast<std::uint64_t>(a.at - lo) << 20u));
        fixups.emplace_back(3u, static_cast<std::uint32_t>(a.field + 8u));
    }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> records;
    for (std::size_t i = 0; i < appearances.size(); ++i) {
        records.emplace_back(0u, static_cast<std::uint32_t>(144u * i));
    }
    for (std::size_t i = 0; i < presets.size(); ++i) {
        records.emplace_back(1u, static_cast<std::uint32_t>(240u * i));
    }
    records.emplace_back(2u, 0u);
    records.emplace_back(3u, 0u);
    std::vector<std::pair<std::uint32_t, const Bytes*>> blocks{{kAppearance, &appearance_block},
                                                               {kPreset, &preset_block},
                                                               {kGroup, &group_block},
                                                               {kModel, &model_row},
                                                               {kStrings, &name},
                                                               {kKeys, &keys}};
    if (body) {
        blocks.insert(blocks.end(), {{kVisual, &visual_row},
                                     {kPart, &part_row},
                                     {kKeys, &body_keys},
                                     {kChoice, &body_choices},
                                     {kWeight, &body_weights}});
        records.emplace_back(kBodyVisualBlock, 0u);
        records.emplace_back(kBodyPartBlock, 0u);
        fixups.insert(fixups.end(), body_fixups.begin(), body_fixups.end());
    }
    Bytes f(8u, 0u);
    std::memcpy(f.data(), "S21REG01", 8u);
    push32(f, static_cast<std::uint32_t>(blocks.size()));
    push32(f, static_cast<std::uint32_t>(records.size()));
    push32(f, static_cast<std::uint32_t>(fixups.size()));
    push32(f, 0u);
    for (const auto& [type, data] : blocks) {
        push32(f, type);
        push32(f, static_cast<std::uint32_t>(data->size()));
        append(f, *data);
        // fragment() pads each block's data to 16 from its own start.
        f.resize(f.size() + (16u - data->size() % 16u) % 16u, 0u);
    }
    for (const auto& [block, at] : records) {
        push32(f, block);
        push32(f, at);
    }
    for (const auto& [block, at] : fixups) {
        push32(f, block);
        push32(f, at);
    }
    reserved.insert(fresh.begin(), fresh.end());
    return f;
}

// The walk list's entry of `from` (16 bytes, its 64-bit name key first) under `as`'s key.
[[nodiscard]] inline Bytes walk_clone(View d, std::string_view from, std::string_view as) {
    using namespace detail;
    const std::vector<Row> b = rows(d);
    ensure(b.size() == 2u && b[0].type == 0x100u && b[1].type == 0x2bf76252u, "not the walk list");
    const std::size_t at = off(b[0].addr);
    const std::uint64_t from_id = name64(from);
    const std::uint64_t as_id = name64(as);
    std::optional<Bytes> found;
    for (std::size_t k = 0; k + 16u <= b[0].size; k += 16u) {
        const std::uint64_t n = u64(d, at + k);
        ensure(n != as_id, "the walk list has an entry of that name already");
        if (n == from_id && !found) {
            found = slice(d, at + k, 16u);
        }
    }
    if (!found) {
        fail("the walk list has no entry '" + std::string(from) + "'");
    }
    put64(*found, 0u, as_id);
    return *found;
}

}  // namespace reg

// ---- rows cloned from a stock handling item ----------------------------------------------
//
// Written for vise-vfs. The handling list is a PSIN file (vc::parse): blocks of one structure
// each (the head names each block's structure), references `block + 1 | offset << 20`, and
// the structures' layout in the LSCH chunk after the blocks. Its root holds a list of
// references to the handling items. An item has its name (joaat), its parent's name and a
// list of references to its records, one per record type, each holding what differs from its
// parent's. A clone copies the donor's item and its records under a new name, so the new
// vehicle's handling id (`clone register` with `sheets: [handlinginfo]`) has a row.

namespace handling {

// Member names of the root's list and of an item, checked against the LSCH before use.
inline constexpr std::uint32_t kList = 0xd7d2768du;     // root: the items (0x52, references)
inline constexpr std::uint32_t kName = 0x93db5464u;     // item: its name (0x4a)
inline constexpr std::uint32_t kParent = 0x49a01a86u;   // item: its parent's name (0x4a)
inline constexpr std::uint32_t kRecords = 0x41c8dec7u;  // item: its records (0x5c, references)
inline constexpr std::size_t kMaxParents = 32u;

struct Member {
    std::uint32_t name = 0u;
    std::uint32_t offset = 0u;
    std::uint8_t type = 0u;
    std::uint32_t extra = 0u;  // an inline structure's or an enum's name
};

struct Struct {
    std::uint32_t size = 0u;
    std::vector<Member> members;
};

// The structures (LSCH) and enums (LENM) of a PSIN file.
struct Layout {
    std::map<std::uint32_t, Struct> structs;
    std::map<std::uint32_t, std::vector<std::pair<std::int64_t, std::uint32_t>>> enums;  // value, name
};

namespace detail {

using namespace table_merge::detail;

inline constexpr std::uint8_t kTypeI32 = 0x14u;
inline constexpr std::uint8_t kTypeF32 = 0x21u;
inline constexpr std::uint8_t kTypeHash = 0x4au;
inline constexpr std::uint8_t kTypeStruct = 0x05u;
inline constexpr std::uint8_t kTypePointers = 0x52u;  // { u64 reference, u16 count, u16 capacity }
inline constexpr std::uint8_t kTypeArray = 0x5cu;     // { u32 count, u32 capacity, u64 reference }
inline constexpr std::uint8_t kTypeEnum = 0x62u;
// Member names below this are the schema's own entries (an array's element), not fields.
inline constexpr std::uint32_t kMarkerLimit = 0x1000u;

struct Chunk {
    std::size_t at = 0u;  // its payload, in `rest`
    std::size_t size = 0u;
};

// The chunks after the blocks: a tag, a big-endian length with its 8-byte head.
[[nodiscard]] inline std::map<std::string, Chunk> chunks(View rest) {
    std::map<std::string, Chunk> out;
    std::size_t at = 0u;
    while (at + 8u <= rest.size()) {
        const std::string tag(rest.begin() + static_cast<std::ptrdiff_t>(at),
                              rest.begin() + static_cast<std::ptrdiff_t>(at + 4u));
        const std::size_t n = be32(rest, at + 4u);
        ensure(n >= 8u && n <= rest.size() - at, "a PSIN chunk of a bad length");
        ensure(out.emplace(tag, Chunk{at + 8u, n - 8u}).second, "duplicate PSIN chunk");
        at += n;
    }
    return out;
}

[[nodiscard]] inline std::uint32_t block_type(const vc::Psin& p, std::size_t block) {
    return u32(p.head, 8u + 16u * block);
}

struct Where {
    std::size_t block = 0u;  // 0-based
    std::size_t offset = 0u;
};

// Where reference `v` points, with `n` bytes there.
[[nodiscard]] inline Where deref(const vc::Psin& p, std::uint64_t v, std::size_t n) {
    const std::size_t b = static_cast<std::size_t>(v & 0xfffffu);
    ensure(b >= 1u && b <= p.blocks.size(), "a reference outside the blocks");
    const std::size_t o = static_cast<std::size_t>(v >> 20u);
    ensure(o <= p.blocks[b - 1u].size() && p.blocks[b - 1u].size() - o >= n, "a reference past its block's end");
    return Where{b - 1u, o};
}

[[nodiscard]] inline std::uint64_t reference(std::size_t block, std::size_t offset) {
    ensure(block < (1ull << 20u) - 1u && offset < (1ull << 44u), "handling reference overflow");
    return (static_cast<std::uint64_t>(block) + 1u) | (static_cast<std::uint64_t>(offset) << 20u);
}

// The member of `s` named `name` (not an element entry), when there is exactly one.
[[nodiscard]] inline const Member* member(const Struct& s, std::uint32_t name) {
    const Member* hit = nullptr;
    for (const Member& m : s.members) {
        if (m.name == name && m.name >= kMarkerLimit) {
            if (hit != nullptr) {
                return nullptr;
            }
            hit = &m;
        }
    }
    return hit;
}

// Pads block `b` to a multiple of `align` and appends `bytes`; returns where they start.
inline std::size_t put_at_end(vc::Psin& p, std::size_t b, View bytes, std::size_t align) {
    Bytes& z = p.blocks[b];
    z.resize(round_up(z.size(), align), 0u);
    const std::size_t at = z.size();
    append(z, bytes);
    return at;
}

}  // namespace detail

// The structures and enums of the PSIN file `p`. Throws MergeError.
[[nodiscard]] inline Layout layout(const vc::Psin& p) {
    using namespace detail;
    const auto c = chunks(p.rest);
    const auto lsch = c.find("LSCH");
    const auto lenm = c.find("LENM");
    const auto lrsc = c.find("LRSC");
    ensure(lsch != c.end() && lenm != c.end() && lrsc != c.end(), "no LSCH, LENM or LRSC chunk");
    View rest = p.rest;
    ensure(lrsc->second.size >= 0x3cu, "LRSC chunk cut short");
    const std::size_t n_structs = u16(rest, lrsc->second.at + 0x38u);
    const std::size_t n_enums = u16(rest, lrsc->second.at + 0x3au);
    Layout out;
    const std::size_t s0 = lsch->second.at;
    const std::size_t s_end = s0 + lsch->second.size;
    ensure(n_structs * 0x20u <= lsch->second.size, "LSCH chunk cut short");
    std::size_t m = s0 + n_structs * 0x20u;
    for (std::size_t i = 0; i < n_structs; ++i) {
        const std::size_t at = s0 + 0x20u * i;
        Struct st;
        st.size = u32(rest, at + 0x18u);
        const std::size_t count = u16(rest, at + 0x1eu);
        ensure(count * 16u <= s_end - m, "LSCH members cut short");
        for (std::size_t k = 0; k < count; ++k, m += 16u) {
            st.members.push_back(Member{u32(rest, m), u32(rest, m + 4u), rest[m + 8u], u32(rest, m + 12u)});
        }
        out.structs[u32(rest, at)] = std::move(st);
    }
    const std::size_t e0 = lenm->second.at;
    const std::size_t e_end = e0 + lenm->second.size;
    ensure(n_enums * 0x18u <= lenm->second.size, "LENM chunk cut short");
    std::size_t v = e0 + n_enums * 0x18u;
    for (std::size_t i = 0; i < n_enums; ++i) {
        const std::size_t at = e0 + 0x18u * i;
        const std::size_t count = u16(rest, at + 0x10u);
        ensure(count * 16u <= e_end - v, "LENM values cut short");
        auto& values = out.enums[u32(rest, at)];
        for (std::size_t k = 0; k < count; ++k, v += 16u) {
            values.emplace_back(static_cast<std::int64_t>(u64(rest, v)), u32(rest, v + 8u));
        }
    }
    return out;
}

// Copies the item named `spec.from` of the handling list `p` (with the layout `l`) under the
// name `spec.as`, with its records, into `p`, and sets `spec.set` on the copied records. A
// `set` name is `<record type>/<path>` or `<path>`: the field of the donor's records, else of
// the nearest parent's that has it (that record is then copied for the clone too). Whatever
// the copied records point at stays shared with the donor. Throws MergeError and leaves `p`
// unspecified on error: apply it to a copy.
inline void clone(vc::Psin& p, const Layout& l, const CloneSpec& spec) {
    using namespace detail;
    // The root and item layouts this is written for.
    const Member* list = nullptr;
    std::uint32_t root_type = 0u;
    std::uint32_t item_type = 0u;
    const Struct* item = nullptr;
    const auto has = [](const Member* m, std::uint8_t type) { return m != nullptr && m->type == type; };
    for (const auto& [type, st] : l.structs) {
        if (const Member* m = member(st, kList); has(m, kTypePointers)) {
            ensure(list == nullptr, "two structures hold the handling items");
            list = m;
            root_type = type;
        }
        if (has(member(st, kName), kTypeHash) && has(member(st, kParent), kTypeHash) &&
            has(member(st, kRecords), kTypeArray)) {
            ensure(item == nullptr, "two structures are handling items");
            item = &st;
            item_type = type;
        }
    }
    ensure(list != nullptr && item != nullptr, "the handling list is laid out otherwise (another game version?)");
    const std::size_t name_at = member(*item, kName)->offset;
    const std::size_t parent_at = member(*item, kParent)->offset;
    const std::size_t records_at = member(*item, kRecords)->offset;
    ensure(name_at + 4u <= item->size && parent_at + 4u <= item->size && records_at + 16u <= item->size,
           "the handling list is laid out otherwise (another game version?)");
    std::optional<std::size_t> root;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        if (block_type(p, b) == root_type) {
            ensure(!root.has_value(), "two roots of the handling list");
            root = b;
        }
    }
    ensure(root.has_value() && list->offset + 12u <= p.blocks[*root].size(), "no root of the handling list");
    const std::size_t lo = list->offset;

    // The items, by name.
    const Bytes& rb = p.blocks[*root];
    const std::size_t count = u16(rb, lo + 8u);
    const Where refs = deref(p, u64(rb, lo), 8u * count);
    std::map<std::uint32_t, std::vector<Where>> items;
    for (std::size_t i = 0; i < count; ++i) {
        const Where w = deref(p, u64(p.blocks[refs.block], refs.offset + 8u * i), item->size);
        ensure(block_type(p, w.block) == item_type, "a handling item in a block of another structure");
        items[u32(p.blocks[w.block], w.offset + name_at)].push_back(w);
    }
    const std::uint32_t from_id = vc::joaat(spec.from);
    const std::uint32_t as_id = vc::joaat(spec.as);
    if (items.find(as_id) != items.end()) {
        fail("the handling list has a row named '" + spec.as + "' already");
    }
    const auto one = [&items](std::uint32_t id, const std::string& what) -> const Where& {
        const auto it = items.find(id);
        if (it == items.end() || it->second.size() != 1u) {
            fail(it == items.end() ? "the handling list has no row " + what : "the handling list has two rows " + what);
        }
        return it->second.front();
    };
    const Where donor = one(from_id, "'" + spec.from + "'");

    struct Record {
        std::uint32_t type;
        std::size_t block;
        std::size_t offset;  // where the original is
        Bytes bytes;
    };
    // The records of the item at `w`.
    const auto records_of = [&](const Where& w) {
        const Bytes& z = p.blocks[w.block];
        const std::size_t n = u32(z, w.offset + records_at);
        std::vector<Record> out;
        if (n == 0u) {
            return out;
        }
        const Where r = deref(p, u64(z, w.offset + records_at + 8u), 8u * n);
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint64_t v = u64(p.blocks[r.block], r.offset + 8u * i);
            const std::size_t b = static_cast<std::size_t>(v & 0xfffffu);
            ensure(b >= 1u && b <= p.blocks.size(), "a reference outside the blocks");
            const std::uint32_t type = block_type(p, b - 1u);
            const auto st = l.structs.find(type);
            ensure(st != l.structs.end(), "a handling record of a structure the file does not describe");
            const Where at = deref(p, v, st->second.size);
            out.push_back(Record{type, at.block, at.offset, slice(p.blocks[at.block], at.offset, st->second.size)});
        }
        return out;
    };
    // The donor's records and its parents' (nearest first), as they are in the file: each
    // `set` is looked up there, so what an earlier `set` copied does not change where a later
    // one goes.
    std::vector<std::vector<Record>> levels{records_of(donor)};
    if (!spec.set.empty()) {
        std::set<std::uint32_t> seen{from_id};
        std::uint32_t parent = u32(p.blocks[donor.block], donor.offset + parent_at);
        for (std::size_t depth = 0; depth < kMaxParents; ++depth) {
            if (seen.count(parent) != 0u || items.find(parent) == items.end()) {
                break;
            }
            seen.insert(parent);
            const Where w = one(parent, "0x" + hex32(parent));
            levels.push_back(records_of(w));
            parent = u32(p.blocks[w.block], w.offset + parent_at);
        }
    }
    // The clone's records: copies of the donor's, then of the parents' records a `set` needs.
    std::vector<Record> records = levels.front();

    for (const auto& [name, value] : spec.set) {
        const SetName n = split_set_name(name);
        const std::uint32_t want_type = n.row.empty() ? 0u : schema_name(n.row);
        const auto fits = [&](const Record& r) {
            if (!n.row.empty()) {
                return r.type == want_type;
            }
            return member(l.structs.at(r.type), schema_name(n.path.front())) != nullptr;
        };
        const Record* source = nullptr;
        for (const std::vector<Record>& level : levels) {
            for (const Record& r : level) {
                if (fits(r)) {
                    if (source != nullptr) {
                        fail("field '" + name + "': in more than one record type; name it as <record type>/" + name);
                    }
                    source = &r;
                }
            }
            if (source != nullptr) {
                break;
            }
        }
        if (source == nullptr) {
            fail("set: no field '" + name + "' in the handling records of '" + spec.from + "' or its parents");
        }
        const auto copy = std::find_if(records.begin(), records.end(), [source](const Record& r) {
            return r.block == source->block && r.offset == source->offset;
        });
        const std::size_t target = static_cast<std::size_t>(copy - records.begin());
        if (copy == records.end()) {
            records.push_back(*source);
        }
        // The field, through inline structures.
        Record& r = records[target];
        const Struct* st = &l.structs.at(r.type);
        std::size_t at = 0u;
        const Member* f = nullptr;
        for (std::size_t i = 0; i < n.path.size(); ++i) {
            f = member(*st, schema_name(n.path[i]));
            if (f == nullptr) {
                fail("field '" + name + "': no '" + n.path[i] + "' in its structure");
            }
            at += f->offset;
            if (i + 1u < n.path.size()) {
                if (f->type != kTypeStruct) {
                    fail("field '" + name + "': '" + n.path[i] + "' is not an inline structure");
                }
                const auto inner = l.structs.find(f->extra);
                ensure(inner != l.structs.end(), "an inline structure the file does not describe");
                st = &inner->second;
            }
        }
        need(r.bytes, at, 4u);
        const auto wrong = [&name]() { fail("field '" + name + "': not a value of its type"); };
        switch (f->type) {
        case kTypeF32: {
            const auto bits = f32_bits(value);
            if (!bits) {
                wrong();
            }
            put32(r.bytes, at, *bits);
            break;
        }
        case kTypeI32:
            if (value.type != SetValue::Type::Number || value.number < std::numeric_limits<std::int32_t>::min() ||
                value.number > std::numeric_limits<std::int32_t>::max()) {
                wrong();
            }
            put32(r.bytes, at, static_cast<std::uint32_t>(static_cast<std::int32_t>(value.number)));
            break;
        case kTypeHash: {
            if (value.type != SetValue::Type::Name) {
                wrong();
            }
            std::uint32_t key = 0u;
            put32(r.bytes, at, parse_hash32(value.name, key) ? key : vc::joaat(value.name));
            break;
        }
        case kTypeEnum: {
            if (value.type != SetValue::Type::Name) {
                wrong();
            }
            const auto e = l.enums.find(f->extra);
            ensure(e != l.enums.end(), "the field's enum is not in the file");
            const std::uint32_t h = schema_name(value.name);
            std::vector<std::int64_t> hits;
            for (const auto& [v, entry] : e->second) {
                if (entry == h) {
                    hits.push_back(v);
                }
            }
            if (hits.size() != 1u) {
                fail("'" + value.name + "' is not an entry of the field's enum");
            }
            ensure(hits.front() >= std::numeric_limits<std::int32_t>::min() &&
                       hits.front() <= std::numeric_limits<std::int32_t>::max(),
                   "handling enum outside int32 range");
            put32(r.bytes, at, static_cast<std::uint32_t>(static_cast<std::int32_t>(hits.front())));
            break;
        }
        default:
            fail("field '" + name + "': clone sets 32-bit floats, whole numbers, keys and enum entries, not this type (0x" +
                 hex32(f->type) + ")");
        }
    }

    // The copies go at their blocks' ends: the records, their list, the item, then the
    // root's list of items (moved to its block's end when it is not there).
    const Bytes donor_item = slice(p.blocks[donor.block], donor.offset, item->size);
    Bytes new_item = donor_item;
    put32(new_item, name_at, as_id);
    if (!records.empty()) {
        Bytes refs_out;
        for (const Record& r : records) {
            const std::size_t align = r.bytes.size() % 16u == 0u ? 16u : 8u;
            const std::size_t at = put_at_end(p, r.block, r.bytes, align);
            push64(refs_out, reference(r.block, at));
        }
        std::size_t list_block = refs.block;
        if (u32(donor_item, records_at) != 0u) {
            list_block = deref(p, u64(donor_item, records_at + 8u), 8u).block;
        }
        const std::size_t at = put_at_end(p, list_block, refs_out, 16u);
        put32(new_item, records_at, static_cast<std::uint32_t>(records.size()));
        put32(new_item, records_at + 4u, static_cast<std::uint32_t>(records.size()));
        put64(new_item, records_at + 8u, reference(list_block, at));
    }
    const std::size_t item_at = put_at_end(p, donor.block, new_item, item->size % 16u == 0u ? 16u : 8u);
    ensure(count < 0xffffu, "the handling list is full");
    Bytes one_ref;
    push64(one_ref, reference(donor.block, item_at));
    Bytes& list_blk = p.blocks[refs.block];
    std::size_t list_at = refs.offset;
    if (list_at + 8u * count != list_blk.size()) {
        const Bytes old = slice(list_blk, refs.offset, 8u * count);
        list_at = put_at_end(p, refs.block, old, 16u);
    }
    append(p.blocks[refs.block], one_ref);
    Bytes& r0 = p.blocks[*root];
    put64(r0, lo, reference(refs.block, list_at));
    put16(r0, lo + 8u, static_cast<std::uint16_t>(count + 1u));
    put16(r0, lo + 10u, static_cast<std::uint16_t>(count + 1u));
}

}  // namespace handling

// ---- the tables vise-vfs serves --------------------------------------------------------------

enum class Kind : std::uint8_t { Register, Vehicles, Models, Walk, Tints, Rig, Rims, Handling };

// The stock entries the builder merges into (main.rs MERGED, CONTENT and SHARED): where
// they live, their entry number, and whether the archive keeps them as a resource.
struct TableInfo {
    Kind kind;
    std::string_view name;      // the manifest's name for it
    std::string_view archive;   // title archive (for the docs and the log)
    std::uint64_t nested;       // nested archive inside it, 0 for none
    std::uint64_t entry;        // entry number
    bool typed;                 // the builder's type 11 (a .zmt streaming entry)
    bool resource;              // RSC8 resource (the builder gives it a virtual size)
    // How the title finds the entry, so how the merged one is served. Empty: by its
    // number (`0x<entry>.zmt` in the stream root). A plain name (`<name>.zmt`): a
    // streaming entry registered under its name when its archive mounts; the number
    // reaches no slot of these .zmt entries, so it is served under the name (the entry
    // is mm3 of the name). A path with a mount (`platform/data/<name>.zmt`): a file the
    // title opens by path, served through Layer 1 (the entry is mm3 of the path in the
    // archive, without the extension).
    std::string_view served;
};

inline constexpr std::array<TableInfo, 8> kTables{{
    {Kind::Register, "register", "packs.rpf", 0x323df7ea46ec4c21ull, 0x6c515f365f7bdf08ull, true, true,
     "lights_and_vehicleinfo.zmt"},
    {Kind::Vehicles, "vehicles", "packs.rpf", 0x323df7ea46ec4c21ull, 0xfbdbcf412c1e487full, true, false,
     "vehiclecontent.zmt"},
    {Kind::Models, "models", "levels.rpf", 0x3a60648d1eaddf1eull, 0x92769c3150ab96c9ull, true, false,
     "vehicles_cars_compact.zmt"},
    {Kind::Walk, "walk", "navmeshes.rpf", 0xf657f29853e656afull, 0x9cb6b7b081fcd2d2ull, true, true, ""},
    {Kind::Tints, "tints", "common.rpf", 0u, 0x247939e0c7e03c72ull, false, false, ""},
    {Kind::Rig, "rig", "anim.rpf", 0u, 0x27b40c11f3f04259ull, true, false, ""},
    {Kind::Rims, "rims", "levels.rpf", 0xa82304007614c489ull, 0xa95e3468b8ac9fcaull, true, false, ""},
    {Kind::Handling, "handling", "data.rpf", 0u, 0xffa84d3f6db63be3ull, true, false,
     "platform/data/vehiclehandling.zmt"},
}};

[[nodiscard]] inline const TableInfo* find_table(std::string_view name) noexcept {
    for (const TableInfo& t : kTables) {
        if (t.name == name) {
            return &t;
        }
    }
    return nullptr;
}

[[nodiscard]] inline const TableInfo* find_table(Kind kind) noexcept {
    for (const TableInfo& t : kTables) {
        if (t.kind == kind) {
            return &t;
        }
    }
    return nullptr;
}

[[nodiscard]] inline const TableInfo* find_table_entry(std::uint64_t entry) noexcept {
    for (const TableInfo& t : kTables) {
        if (t.entry == entry) {
            return &t;
        }
    }
    return nullptr;
}

// The loose form of an entry: an RSC8 resource (16-byte header, then the system page;
// no graphics pages) or plain bytes. Diffs and merges work on `body`.
struct LooseEntry {
    bool resource = false;
    std::array<std::uint8_t, 16> header{};
    Bytes body;
};

[[nodiscard]] inline LooseEntry split_loose(View file) {
    using namespace detail;
    LooseEntry e;
    if (file.size() >= 16u && std::memcmp(file.data(), "RSC8", 4u) == 0) {
        const std::uint32_t sys = u32(file, 8u);
        const std::uint32_t gfx = u32(file, 12u);
        const std::size_t sys_size = sys & 0x7FFFFFF0u;
        ensure((gfx & 0xFFFFFFF0u) == 0u, "an RSC8 resource with graphics pages");
        ensure(file.size() >= 16u + sys_size, "RSC8 resource cut short");
        e.resource = true;
        std::copy(file.begin(), file.begin() + 16, e.header.begin());
        e.body = slice(file, 16u, sys_size);
    } else {
        e.body.assign(file.begin(), file.end());
    }
    return e;
}

// `body` in the form of `like`: under its RSC8 header with the system page size updated.
[[nodiscard]] inline Bytes join_loose(const LooseEntry& like, View body) {
    using namespace detail;
    if (!like.resource) {
        return Bytes(body.begin(), body.end());
    }
    ensure(body.size() % 16u == 0u && body.size() <= 0x7FFFFFF0u, "an RSC8 system page of a bad size");
    Bytes out(like.header.begin(), like.header.end());
    const std::uint32_t sys = u32(out, 8u);
    put32(out, 8u, (sys & ~0x7FFFFFF0u) | static_cast<std::uint32_t>(body.size()));
    append(out, body);
    return out;
}

// ---- manifest --------------------------------------------------------------------------------

inline constexpr char kSchemaId[] = "vise.table_merge.v1";
inline constexpr char kManifestName[] = "tables.json";
inline constexpr std::size_t kMaxManifestBytes = 1u << 20;
inline constexpr std::size_t kMaxItems = 256u;
inline constexpr std::uint64_t kMaxFileBytes = 64ull << 20;
using package_paths::kMaxPathBytes;
using package_paths::normalize_relative;
inline constexpr std::size_t kMaxMessages = 64u;

struct PartDecl {
    Kind kind = Kind::Models;
    std::string data;
    std::size_t index = 0u;
};

struct DiffDecl {
    std::uint64_t entry = 0u;
    std::string ext = "zmt";
    std::string file;          // the title archive holding the entry; empty for a table
    std::uint64_t nested = 0u;  // nested archive inside `file`, 0 for none
    std::string data;
    std::size_t index = 0u;
};

// The archives of the game folder whose untyped entries `replace` takes: vise-vfs rebuilds
// them (allow_unsigned_archives), common.rpf with the tints.
inline constexpr std::array<std::string_view, 2> kReplaceArchives{"common.rpf", "audio.rpf"};

// `name` as one of kReplaceArchives (compared without case), or empty.
[[nodiscard]] inline std::string_view replace_archive(std::string_view name) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    for (const std::string_view a : kReplaceArchives) {
        if (std::equal(name.begin(), name.end(), a.begin(), a.end(),
                       [&lower](char x, char y) { return lower(x) == y; })) {
            return a;
        }
    }
    return {};
}

// An untyped entry of common.rpf or audio.rpf replaced whole, served only in that archive
// rebuilt (allow_unsigned_archives), as the tints are.
struct ReplaceDecl {
    std::uint64_t entry = 0u;
    std::string file;  // one of kReplaceArchives
    std::string data;
    std::size_t index = 0u;
};

// A clone: `spec.as` gets a copy of `spec.from`'s rows of the register or the walk list.
struct CloneDecl {
    Kind kind = Kind::Register;
    CloneSpec spec;
    std::size_t index = 0u;
};

struct Manifest {
    std::vector<std::string> vehicles;
    std::string reg;  // "register": a S21REG01 fragment; empty when absent
    std::vector<PartDecl> parts;
    std::vector<DiffDecl> diffs;
    std::vector<CloneDecl> clones;
    std::vector<ReplaceDecl> replaces;
};

struct ParseResult {
    bool ok = false;
    std::string error;
    Manifest manifest;
};

// A vehicle name the content list can hold inline: 1 to 15 printable ASCII characters.
[[nodiscard]] inline bool valid_vehicle_name(std::string_view s) noexcept {
    if (s.empty() || s.size() > 15u) {
        return false;
    }
    return std::all_of(s.begin(), s.end(), [](char c) { return c > 0x20 && c < 0x7F; });
}

// A model name a clone takes or gives: 1 to 15 lowercase letters, digits or `_`, so the
// content list can hold it too.
[[nodiscard]] inline bool valid_model_name(std::string_view s) noexcept {
    return !s.empty() && s.size() <= 15u && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

// `0x` and 16 hex digits (either case), nonzero.
[[nodiscard]] inline bool parse_entry_number(std::string_view s, std::uint64_t& out) noexcept {
    out = 0u;
    if (s.size() != 18u || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) {
        return false;
    }
    for (const char c : s.substr(2u)) {
        std::uint64_t digit = 0u;
        if (c >= '0' && c <= '9') {
            digit = static_cast<std::uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<std::uint64_t>(c - 'a') + 10u;
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<std::uint64_t>(c - 'A') + 10u;
        } else {
            return false;
        }
        out = (out << 4u) | digit;
    }
    return out != 0u;
}

// A streaming file extension: 1 to 8 lowercase letters or digits.
[[nodiscard]] inline bool valid_ext(std::string_view s) noexcept {
    return !s.empty() && s.size() <= 8u &&
           std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); });
}

namespace detail {

using JsonValue = xml_patch::detail::JsonValue;

[[nodiscard]] inline bool only_keys(const JsonValue& object, std::initializer_list<std::string_view> allowed,
                                    std::string& bad) {
    for (const auto& field : object.object) {
        if (std::find(allowed.begin(), allowed.end(), std::string_view(field.first)) == allowed.end()) {
            bad = field.first;
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool ends_with_rpf(std::string_view s) noexcept {
    if (s.size() < 5u) {
        return false;
    }
    const std::string_view tail = s.substr(s.size() - 4u);
    return tail[0] == '.' && (tail[1] | 0x20) == 'r' && (tail[2] | 0x20) == 'p' && (tail[3] | 0x20) == 'f';
}

[[nodiscard]] inline const JsonValue* field(const JsonValue& object, std::string_view key) {
    return xml_patch::detail::object_field(object, key);
}

}  // namespace detail

[[nodiscard]] inline ParseResult parse_manifest(std::string_view text) {
    using detail::JsonValue;
    ParseResult result;
    const auto fail = [&result](std::string message) {
        result.ok = false;
        result.error = std::move(message);
        result.manifest = Manifest{};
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
    if (!detail::only_keys(root,
                           {"schema", "description", "vehicles", "register", "parts", "diffs", "clone", "replace"},
                           bad)) {
        return fail("unknown key '" + bad + "'");
    }
    const JsonValue* schema = detail::field(root, "schema");
    if (schema == nullptr || schema->type != JsonValue::Type::String || schema->text != kSchemaId) {
        return fail(std::string("schema must be \"") + kSchemaId + "\"");
    }
    if (const JsonValue* d = detail::field(root, "description"); d != nullptr && d->type != JsonValue::Type::String) {
        return fail("description: must be a string");
    }
    Manifest& m = result.manifest;
    std::string error;
    if (const JsonValue* v = detail::field(root, "vehicles"); v != nullptr) {
        if (v->type != JsonValue::Type::Array || v->array.size() > kMaxItems) {
            return fail("vehicles: must be an array of at most 256 names");
        }
        for (std::size_t i = 0; i < v->array.size(); ++i) {
            const JsonValue& n = v->array[i];
            if (n.type != JsonValue::Type::String || !valid_vehicle_name(n.text)) {
                return fail("vehicles[" + std::to_string(i) + "]: 1 to 15 printable ASCII characters, no space");
            }
            if (std::find(m.vehicles.begin(), m.vehicles.end(), n.text) == m.vehicles.end()) {
                m.vehicles.push_back(n.text);
            }
        }
    }
    if (const JsonValue* r = detail::field(root, "register"); r != nullptr) {
        if (r->type != JsonValue::Type::String || !normalize_relative(r->text, m.reg, error)) {
            return fail("register: " + (r->type != JsonValue::Type::String ? std::string("must be a string") : error));
        }
    }
    if (const JsonValue* parts = detail::field(root, "parts"); parts != nullptr) {
        if (parts->type != JsonValue::Type::Array || parts->array.size() > kMaxItems) {
            return fail("parts: must be an array of at most 256 items");
        }
        for (std::size_t i = 0; i < parts->array.size(); ++i) {
            const JsonValue& item = parts->array[i];
            const std::string where = "parts[" + std::to_string(i) + "]: ";
            if (item.type != JsonValue::Type::Object) {
                return fail(where + "must be an object");
            }
            if (!detail::only_keys(item, {"table", "data", "note"}, bad)) {
                return fail(where + "unknown key '" + bad + "'");
            }
            PartDecl decl;
            decl.index = i;
            const JsonValue* table = detail::field(item, "table");
            const TableInfo* info =
                table != nullptr && table->type == JsonValue::Type::String ? find_table(table->text) : nullptr;
            if (info == nullptr || info->kind == Kind::Register || info->kind == Kind::Vehicles) {
                return fail(where + "table: one of models, walk, tints, rig, rims, handling");
            }
            decl.kind = info->kind;
            const JsonValue* data = detail::field(item, "data");
            if (data == nullptr || data->type != JsonValue::Type::String ||
                !normalize_relative(data->text, decl.data, error)) {
                return fail(where + "data: " + (data == nullptr || data->type != JsonValue::Type::String
                                                    ? std::string("must be a string")
                                                    : error));
            }
            if (const JsonValue* note = detail::field(item, "note");
                note != nullptr && note->type != JsonValue::Type::String) {
                return fail(where + "note: must be a string");
            }
            m.parts.push_back(std::move(decl));
        }
    }
    if (const JsonValue* diffs = detail::field(root, "diffs"); diffs != nullptr) {
        if (diffs->type != JsonValue::Type::Array || diffs->array.size() > kMaxItems) {
            return fail("diffs: must be an array of at most 256 items");
        }
        for (std::size_t i = 0; i < diffs->array.size(); ++i) {
            const JsonValue& item = diffs->array[i];
            const std::string where = "diffs[" + std::to_string(i) + "]: ";
            if (item.type != JsonValue::Type::Object) {
                return fail(where + "must be an object");
            }
            if (!detail::only_keys(item, {"entry", "ext", "file", "archive", "data", "note"}, bad)) {
                return fail(where + "unknown key '" + bad + "'");
            }
            DiffDecl decl;
            decl.index = i;
            const JsonValue* entry = detail::field(item, "entry");
            if (entry == nullptr || entry->type != JsonValue::Type::String) {
                return fail(where + "entry: must be \"0x\" and 16 hex digits, or a table name");
            }
            const TableInfo* table = find_table(entry->text);
            if (table != nullptr) {
                decl.entry = table->entry;
            } else if (!parse_entry_number(entry->text, decl.entry)) {
                return fail(where + "entry: must be \"0x\" and 16 hex digits, or a table name");
            } else {
                table = find_table_entry(decl.entry);
            }
            const JsonValue* file = detail::field(item, "file");
            const JsonValue* archive = detail::field(item, "archive");
            if (table != nullptr && (file != nullptr || archive != nullptr)) {
                return fail(where + "file, archive: not given for a table (its archive is known)");
            }
            if (table == nullptr) {
                if (file == nullptr || file->type != JsonValue::Type::String ||
                    !normalize_relative(file->text, decl.file, error)) {
                    return fail(where + "file: the title archive holding the entry, e.g. \"data.rpf\"" +
                                (file != nullptr && file->type == JsonValue::Type::String ? " (" + error + ")"
                                                                                          : std::string()));
                }
                if (!detail::ends_with_rpf(decl.file)) {
                    return fail(where + "file: must name an .rpf archive");
                }
                if (archive != nullptr && (archive->type != JsonValue::Type::String ||
                                           !parse_entry_number(archive->text, decl.nested) || decl.nested == 0u)) {
                    return fail(where + "archive: must be \"0x\" and 16 hex digits (the nested archive's key)");
                }
            }
            if (const JsonValue* ext = detail::field(item, "ext"); ext != nullptr) {
                if (ext->type != JsonValue::Type::String || !valid_ext(ext->text)) {
                    return fail(where + "ext: 1 to 8 lowercase letters or digits");
                }
                decl.ext = ext->text;
            }
            const JsonValue* data = detail::field(item, "data");
            if (data == nullptr || data->type != JsonValue::Type::String ||
                !normalize_relative(data->text, decl.data, error)) {
                return fail(where + "data: " + (data == nullptr || data->type != JsonValue::Type::String
                                                    ? std::string("must be a string")
                                                    : error));
            }
            if (const JsonValue* note = detail::field(item, "note");
                note != nullptr && note->type != JsonValue::Type::String) {
                return fail(where + "note: must be a string");
            }
            m.diffs.push_back(std::move(decl));
        }
    }
    if (const JsonValue* clones = detail::field(root, "clone"); clones != nullptr) {
        if (clones->type != JsonValue::Type::Array || clones->array.size() > kMaxItems) {
            return fail("clone: must be an array of at most 256 items");
        }
        for (std::size_t i = 0; i < clones->array.size(); ++i) {
            const JsonValue& item = clones->array[i];
            const std::string where = "clone[" + std::to_string(i) + "]: ";
            if (item.type != JsonValue::Type::Object) {
                return fail(where + "must be an object");
            }
            if (!detail::only_keys(item, {"table", "from", "as", "set", "sheets", "body", "note"}, bad)) {
                return fail(where + "unknown key '" + bad + "'");
            }
            CloneDecl decl;
            decl.index = i;
            const JsonValue* table = detail::field(item, "table");
            const TableInfo* info =
                table != nullptr && table->type == JsonValue::Type::String ? find_table(table->text) : nullptr;
            if (info == nullptr ||
                (info->kind != Kind::Register && info->kind != Kind::Walk && info->kind != Kind::Handling)) {
                return fail(where + "table: register, walk or handling");
            }
            decl.kind = info->kind;
            for (const auto& [key, out] : {std::pair<const char*, std::string*>{"from", &decl.spec.from},
                                           std::pair<const char*, std::string*>{"as", &decl.spec.as}}) {
                const JsonValue* v = detail::field(item, key);
                if (v == nullptr || v->type != JsonValue::Type::String || !valid_model_name(v->text)) {
                    return fail(where + key + ": a model name, 1 to 15 lowercase letters, digits or _");
                }
                *out = v->text;
            }
            if (decl.spec.from == decl.spec.as) {
                return fail(where + "as: another name than from");
            }
            const bool twice = std::any_of(m.clones.begin(), m.clones.end(), [&decl](const CloneDecl& c) {
                return c.kind == decl.kind && c.spec.as == decl.spec.as;
            });
            if (twice) {
                return fail(where + "as: '" + decl.spec.as + "' is cloned into this table already");
            }
            const JsonValue* set = detail::field(item, "set");
            const JsonValue* sheets = detail::field(item, "sheets");
            if (decl.kind == Kind::Walk && set != nullptr) {
                return fail(where + "set: only for the register and the handling list");
            }
            if (decl.kind != Kind::Register && sheets != nullptr) {
                return fail(where + "sheets: only for the register");
            }
            if (const JsonValue* body = detail::field(item, "body"); body != nullptr) {
                if (decl.kind != Kind::Register) {
                    return fail(where + "body: only for the register");
                }
                if (body->type != JsonValue::Type::Object ||
                    !detail::only_keys(*body, {"omit", "clear_slots", "clear_visuals"}, bad)) {
                    return fail(where + "body: an object of omit, clear_slots and clear_visuals");
                }
                BodySpec b;
                for (const auto& [key, out] :
                     {std::pair<const char*, std::vector<std::string>*>{"omit", &b.omit},
                      std::pair<const char*, std::vector<std::string>*>{"clear_slots", &b.clear_slots},
                      std::pair<const char*, std::vector<std::string>*>{"clear_visuals", &b.clear_visuals}}) {
                    const JsonValue* list = detail::field(*body, key);
                    if (list == nullptr) {
                        continue;
                    }
                    const bool slots = std::string_view(key) == "clear_slots";
                    const std::string what = where + "body." + key + ": an array of at most 64 " +
                                             (slots ? "slot names or 0x and 8 hex digits"
                                                    : "model names or 0x and 16 hex digits") +
                                             ", each once";
                    if (list->type != JsonValue::Type::Array || list->array.size() > 64u) {
                        return fail(what);
                    }
                    for (const JsonValue& v : list->array) {
                        if (v.type != JsonValue::Type::String || !detail::valid_body_name(v.text, slots) ||
                            std::find(out->begin(), out->end(), v.text) != out->end()) {
                            return fail(what);
                        }
                        out->push_back(v.text);
                    }
                }
                decl.spec.body = std::move(b);
            }
            if (set != nullptr) {
                if (set->type != JsonValue::Type::Object || set->object.size() > 64u) {
                    return fail(where + "set: an object of at most 64 fields");
                }
                for (const auto& kv : set->object) {
                    const std::string& name = kv.first;
                    const JsonValue& value = kv.second;
                    const std::string at = where + "set." + name + ": ";
                    if (name.empty() || name.size() > 255u) {
                        return fail(where + "set: a field name of 1 to 255 bytes");
                    }
                    const bool well_formed = decl.kind == Kind::Register
                                                 ? detail::valid_set_name(name, {"appearance", "preset", "model"})
                                                 : detail::valid_set_name(name, {});
                    if (!well_formed) {
                        return fail(at + (decl.kind == Kind::Register
                                              ? "a field name or path (a.b), after appearance/, preset/ or model/"
                                              : "a field name or path (a.b), after <record type>/"));
                    }
                    const bool again = std::any_of(decl.spec.set.begin(), decl.spec.set.end(),
                                                   [&name](const auto& x) { return x.first == name; });
                    if (again) {
                        return fail(at + "given twice");
                    }
                    SetValue v;
                    if (value.type == JsonValue::Type::String && !value.text.empty() && value.text.size() <= 255u) {
                        v.type = SetValue::Type::Name;
                        v.name = value.text;
                    } else if (value.type == JsonValue::Type::Number && value.number_is_int) {
                        v.type = SetValue::Type::Number;
                        v.number = value.int_value;
                    } else if (value.type == JsonValue::Type::Number && std::isfinite(value.number)) {
                        v.type = SetValue::Type::Real;
                        v.real = value.number;
                    } else if (value.type == JsonValue::Type::Array && value.array.size() == 3u &&
                               std::all_of(value.array.begin(), value.array.end(), [](const JsonValue& c) {
                                   return c.type == JsonValue::Type::Number && c.number_is_int && c.int_value >= 0 &&
                                          c.int_value <= 255;
                               })) {
                        v.type = SetValue::Type::Rgb;
                        for (std::size_t c = 0; c < 3u; ++c) {
                            v.rgb[c] = static_cast<std::uint8_t>(value.array[c].int_value);
                        }
                    } else {
                        return fail(at + "a name (1 to 255 bytes), a number or [red, green, blue]");
                    }
                    decl.spec.set.emplace_back(name, std::move(v));
                }
            }
            if (sheets != nullptr) {
                if (sheets->type != JsonValue::Type::Array) {
                    return fail(where + "sheets: an array of vehicleinfostr, hullinfo, handlinginfo");
                }
                for (const JsonValue& sheet : sheets->array) {
                    const bool known = sheet.type == JsonValue::Type::String &&
                                       std::find(kCloneSheets.begin(), kCloneSheets.end(),
                                                 std::string_view(sheet.text)) != kCloneSheets.end();
                    if (!known || std::find(decl.spec.sheets.begin(), decl.spec.sheets.end(), sheet.text) !=
                                      decl.spec.sheets.end()) {
                        return fail(where + "sheets: an array of vehicleinfostr, hullinfo, handlinginfo, each once");
                    }
                    decl.spec.sheets.push_back(sheet.text);
                }
            }
            if (const JsonValue* note = detail::field(item, "note");
                note != nullptr && note->type != JsonValue::Type::String) {
                return fail(where + "note: must be a string");
            }
            m.clones.push_back(std::move(decl));
        }
    }
    if (const JsonValue* replaces = detail::field(root, "replace"); replaces != nullptr) {
        if (replaces->type != JsonValue::Type::Array || replaces->array.size() > kMaxItems) {
            return fail("replace: must be an array of at most 256 items");
        }
        for (std::size_t i = 0; i < replaces->array.size(); ++i) {
            const JsonValue& item = replaces->array[i];
            const std::string where = "replace[" + std::to_string(i) + "]: ";
            if (item.type != JsonValue::Type::Object) {
                return fail(where + "must be an object");
            }
            if (!detail::only_keys(item, {"entry", "file", "data", "note"}, bad)) {
                return fail(where + "unknown key '" + bad + "'");
            }
            ReplaceDecl decl;
            decl.index = i;
            const JsonValue* entry = detail::field(item, "entry");
            if (entry == nullptr || entry->type != JsonValue::Type::String ||
                !parse_entry_number(entry->text, decl.entry)) {
                return fail(where + "entry: must be \"0x\" and 16 hex digits");
            }
            const JsonValue* file = detail::field(item, "file");
            std::string file_name;
            if (file == nullptr || file->type != JsonValue::Type::String ||
                !normalize_relative(file->text, file_name, error) || replace_archive(file_name).empty()) {
                return fail(where + "file: must be \"common.rpf\" or \"audio.rpf\"");
            }
            decl.file = std::string(replace_archive(file_name));
            const TableInfo& tints = *find_table(Kind::Tints);
            if (decl.file == tints.archive && decl.entry == tints.entry) {
                return fail(where + "entry: the tints list takes tints parts and diffs");
            }
            const auto same = [&decl](const ReplaceDecl& r) { return r.entry == decl.entry && r.file == decl.file; };
            if (std::any_of(m.replaces.begin(), m.replaces.end(), same)) {
                return fail(where + "entry: replaced twice");
            }
            const JsonValue* data = detail::field(item, "data");
            if (data == nullptr || data->type != JsonValue::Type::String ||
                !normalize_relative(data->text, decl.data, error)) {
                return fail(where + "data: " + (data == nullptr || data->type != JsonValue::Type::String
                                                    ? std::string("must be a string")
                                                    : error));
            }
            if (const JsonValue* note = detail::field(item, "note");
                note != nullptr && note->type != JsonValue::Type::String) {
                return fail(where + "note: must be a string");
            }
            m.replaces.push_back(std::move(decl));
        }
    }
    if (m.vehicles.empty() && m.reg.empty() && m.parts.empty() && m.diffs.empty() && m.clones.empty() &&
        m.replaces.empty()) {
        return fail("nothing to merge: give vehicles, register, parts, diffs, clone or replace");
    }
    result.ok = true;
    return result;
}

// ---- loader ----------------------------------------------------------------------------------

// `tables/` of one active package, in package order `(load_order, id)`.
struct PackageTables {
    std::string id;
    std::filesystem::path dir;
};

// Where a stock entry lies in the title.
struct StockRef {
    std::string file;           // archive in the title's folder, e.g. "packs.rpf"
    std::uint64_t nested = 0u;  // nested archive inside it, 0 for none
    std::uint64_t entry = 0u;

    [[nodiscard]] bool operator==(const StockRef&) const = default;
    [[nodiscard]] std::string describe() const;
};

// Reads a stock entry in its loose form (an RSC8 resource under its header, else its
// bytes) and the extension of its type (empty when it has none). Returns false with
// `why` set when it cannot.
using StockReader = std::function<bool(const StockRef& ref, Bytes& loose, std::string& ext, std::string& why)>;

// A StockReader over the title's archives.
[[nodiscard]] inline StockReader title_reader(rpf9::Title& title, std::size_t limit) {
    return [&title, limit](const StockRef& ref, Bytes& loose, std::string& ext, std::string& why) {
        try {
            loose = title.read(ref.file, ref.nested, ref.entry, limit, ext);
            return true;
        } catch (const std::exception& ex) {
            why = ex.what();
            return false;
        }
    };
}

// One merged entry, to be served in place of the stock one.
struct BuiltEntry {
    std::uint64_t entry = 0u;
    std::string ext;
    Bytes bytes;
    std::string served;  // the table's TableInfo::served, or a stock entry's new name; empty: by its number
    std::string like;      // a stock entry model's `<file>.like` sidecar text (its donor); empty: none
    std::string textures;  // a stock entry model's `<file>.textures` sidecar text (extra keys); empty: none

    // Where it goes, relative to its cache folder (`/` separated).
    [[nodiscard]] std::string file_name() const {
        return served.empty() ? "0x" + detail::hex64(entry) + "." + ext : served;
    }

    // Served through Layer 1 (a path with a mount), not as a stream file.
    [[nodiscard]] bool by_path() const { return served.find('/') != std::string::npos; }
};

// The tints list with the packages' items, for the rebuilt common.rpf.
struct TintsBuild {
    Bytes bytes;
    std::string packages;  // "aaa, bbb"
};

// An untyped entry of common.rpf or audio.rpf a package replaces whole (`replace`), for
// that archive rebuilt.
struct ReplacedEntry {
    std::uint64_t entry = 0u;
    std::string file;  // one of kReplaceArchives
    Bytes bytes;
    std::string package;
    std::string label;  // "<id> replace[0] audio.rpf/0x... (<data>)"
};

struct LoadReport {
    std::size_t manifests = 0u;
    std::size_t bad_manifests = 0u;
    std::size_t applied = 0u;  // diffs, fragments, parts and vehicle names merged
    std::size_t skipped = 0u;
    std::size_t entries = 0u;  // merged entries served
    std::vector<std::string> messages;  // one per skip
    std::vector<std::string> built;     // one per merged entry
    std::size_t dropped_messages = 0u;
    std::optional<TintsBuild> tints;    // only when load() is asked to build it
    std::vector<ReplacedEntry> replaced;  // likewise: the entries `replace` gives, checked

    void note(std::string message) {
        if (messages.size() < kMaxMessages) {
            messages.push_back(std::move(message));
        } else {
            ++dropped_messages;
        }
    }
};

namespace detail {

// A regular file, not a symbolic link, no larger than `limit`, read whole.
using package_paths::path_utf8;
using package_paths::utf8_path;

[[nodiscard]] inline bool read_plain(const std::filesystem::path& p, std::uint64_t limit, Bytes& out,
                                     std::string& why) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    if (ec || !std::filesystem::exists(st)) {
        why = "missing";
        return false;
    }
    if (std::filesystem::is_symlink(st) || vise::mod_package::is_link_or_reparse_point(p) ||
        !std::filesystem::is_regular_file(st)) {
        why = "not a plain file";
        return false;
    }
    const auto size = std::filesystem::file_size(p, ec);
    if (ec) {
        why = "unreadable";
        return false;
    }
    if (size == 0u || size > limit) {
        why = "empty or larger than " + std::to_string(limit >> 20u) + " MiB";
        return false;
    }
    std::ifstream in(p, std::ios::binary);
    out.assign(static_cast<std::size_t>(size), 0u);
    if (!in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size))) {
        why = "unreadable";
        return false;
    }
    return true;
}

// A data file inside `dir`, with no link or reparse point on the way down and still
// inside `dir` once resolved.
[[nodiscard]] inline bool read_contained(const std::filesystem::path& dir, std::string_view rel, Bytes& out,
                                         std::string& why) {
    const std::filesystem::path path = dir / utf8_path(rel);
    if (!package_paths::contained_data_file(dir, rel, path)) {
        why = "missing, reached through a link or outside " + path_utf8(dir.filename()) + "/";
        return false;
    }
    return read_plain(path, kMaxFileBytes, out, why);
}

struct Contribution {
    std::string label;  // "<id> diffs[2] (sheet.s21diff)"
    std::string package;
    Bytes bytes;
    StockRef ref;     // a diff's stock entry
    std::string ext;  // a diff's extension, as its manifest gives it
    std::optional<CloneSpec> clone;  // a clone: its rows are built from the stock entry
};

struct Target {
    std::string ext;
    StockRef ref;
    bool located = false;
    std::vector<Contribution> diffs;
    std::vector<Contribution> fragments;   // register
    std::vector<Contribution> parts;       // models, walk, tints, rig, rims, handling
    std::vector<std::pair<std::string, std::string>> vehicles;  // name, package
};

[[nodiscard]] inline std::string join_packages(const std::vector<std::string>& ids) {
    std::vector<std::string> seen;
    std::string out;
    for (const std::string& id : ids) {
        if (std::find(seen.begin(), seen.end(), id) != seen.end()) {
            continue;
        }
        seen.push_back(id);
        if (!out.empty()) {
            out += ", ";
        }
        out += id;
    }
    return out;
}

}  // namespace detail

inline std::string StockRef::describe() const {
    return nested != 0u ? file + "/0x" + detail::hex64(nested) : file;
}

// Whether `a` and `b` name one stock entry. The title's folder is case-insensitive on
// Windows, so `X.rpf` and `x.rpf` are one archive there.
[[nodiscard]] inline bool same_stock(const StockRef& a, const StockRef& b) noexcept {
#ifdef _WIN32
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return a.nested == b.nested && a.entry == b.entry &&
           std::equal(a.file.begin(), a.file.end(), b.file.begin(), b.file.end(),
                      [&lower](char x, char y) { return lower(x) == lower(y); });
#else
    return a == b;
#endif
}

// Reads `tables/tables.json` of every package in `packages` (package order, lowest first)
// and merges their contributions into copies of the stock entries `stock` reads from the
// title. Never writes.
//
// Per entry: the stock entry, then every diff in package order (each checked against the
// stock entry's size and FNV-1a; a later diff wins where two change the same bytes), then
// the builder's merge for that table (register fragments, vehicle names, list parts).
// A manifest that does not parse is skipped whole; a contribution that cannot be read or
// does not fit its stock entry is skipped alone, with one message. An entry with nothing
// left to change is not served.
// With `build_tints`, the tints list (an untyped entry of common.rpf that no stream root
// can serve) is built too and given in `report.tints`, not in the result, and the untyped
// entries of common.rpf and audio.rpf the packages `replace` are checked and given in
// `report.replaced` (the earlier package's of an entry two give); without it they are skipped.
[[nodiscard]] inline std::vector<BuiltEntry> load(const std::vector<PackageTables>& packages,
                                                  const StockReader& stock_reader, LoadReport& report,
                                                  bool build_tints = false) {
    using namespace detail;
    std::map<std::uint64_t, Target> targets;
    std::vector<ReplacedEntry> replacing;
    const auto target_for = [&targets](const TableInfo& t) -> Target& {
        Target& x = targets[t.entry];
        x.ext = "zmt";
        x.ref = StockRef{std::string(t.archive), t.nested, t.entry};
        x.located = true;
        return x;
    };
    for (const PackageTables& pkg : packages) {
        const std::filesystem::path manifest = pkg.dir / kManifestName;
        Bytes raw;
        std::string why;
        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::symlink_status(manifest, ec))) {
            continue;
        }
        ++report.manifests;
        if (!read_plain(manifest, kMaxManifestBytes, raw, why)) {
            ++report.bad_manifests;
            report.note(pkg.id + ": tables/tables.json is " + why + "; skipped");
            continue;
        }
        const ParseResult parsed = parse_manifest(std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()));
        if (!parsed.ok) {
            ++report.bad_manifests;
            report.note(pkg.id + ": tables/tables.json: " + parsed.error);
            continue;
        }
        const Manifest& m = parsed.manifest;
        const auto read_item = [&](const std::string& where, const std::string& rel, Bytes& out) {
            std::string w;
            if (!read_contained(pkg.dir, rel, out, w)) {
                ++report.skipped;
                report.note(where + ": data file " + rel + " is " + w + "; skipped");
                return false;
            }
            return true;
        };
        for (const std::string& name : m.vehicles) {
            target_for(*find_table(Kind::Vehicles)).vehicles.emplace_back(name, pkg.id);
        }
        if (!m.reg.empty()) {
            Bytes b;
            const std::string where = pkg.id + " register";
            if (read_item(where, m.reg, b)) {
                target_for(*find_table(Kind::Register))
                    .fragments.push_back(Contribution{where + " (" + m.reg + ")", pkg.id, std::move(b), {}, {}, {}});
            }
        }
        for (const PartDecl& part : m.parts) {
            Bytes b;
            const TableInfo& info = *find_table(part.kind);
            const std::string where = pkg.id + " parts[" + std::to_string(part.index) + "] " + std::string(info.name);
            if (!read_item(where, part.data, b)) {
                continue;
            }
            Target& t = target_for(info);
            // The same part from two packages (shared rims) goes in once.
            const bool seen = std::any_of(t.parts.begin(), t.parts.end(),
                                          [&b](const Contribution& c) { return !c.clone && c.bytes == b; });
            if (!seen) {
                t.parts.push_back(Contribution{where + " (" + part.data + ")", pkg.id, std::move(b), {}, {}, {}});
            }
        }
        for (const DiffDecl& diff : m.diffs) {
            Bytes b;
            const std::string where = pkg.id + " diffs[" + std::to_string(diff.index) + "] 0x" + hex64(diff.entry);
            if (!read_item(where, diff.data, b)) {
                continue;
            }
            const TableInfo* info = find_table_entry(diff.entry);
            if (info != nullptr && diff.ext != "zmt") {
                ++report.skipped;
                report.note(where + ": the " + std::string(info->name) + " table is a .zmt entry; skipped");
                continue;
            }
            // An entry that is not a table takes its extension from its stock entry, once read.
            Target& t = info != nullptr ? target_for(*info) : targets[diff.entry];
            t.diffs.push_back(Contribution{where + " (" + diff.data + ")", pkg.id, std::move(b),
                                           StockRef{diff.file, diff.nested, diff.entry}, diff.ext, {}});
        }
        // Clones go with the register's fragments and the walk and handling lists' parts, in
        // package order.
        for (const CloneDecl& clone : m.clones) {
            const TableInfo& info = *find_table(clone.kind);
            const std::string where = pkg.id + " clone[" + std::to_string(clone.index) + "] " + std::string(info.name) +
                                      " " + clone.spec.from + " as " + clone.spec.as;
            Target& t = target_for(info);
            Contribution c{where, pkg.id, {}, {}, {}, clone.spec};
            if (clone.kind == Kind::Register) {
                t.fragments.push_back(std::move(c));
            } else {
                t.parts.push_back(std::move(c));
            }
        }
        // An entry two packages replace stays the earlier package's.
        for (const ReplaceDecl& r : m.replaces) {
            const std::string where =
                pkg.id + " replace[" + std::to_string(r.index) + "] " + r.file + "/0x" + hex64(r.entry);
            const auto same = [&r](const ReplacedEntry& x) { return x.entry == r.entry && x.file == r.file; };
            if (const auto it = std::find_if(replacing.begin(), replacing.end(), same); it != replacing.end()) {
                ++report.skipped;
                report.note(where + ": replaced by " + it->package + " already; skipped");
                continue;
            }
            Bytes b;
            if (read_item(where, r.data, b)) {
                replacing.push_back(
                    ReplacedEntry{r.entry, r.file, std::move(b), pkg.id, where + " (" + r.data + ")"});
            }
        }
    }

    std::vector<BuiltEntry> built;
    for (auto& [entry, t] : targets) {
        const TableInfo* info = find_table_entry(entry);
        // Until its stock entry reads, an entry that is not a table has no extension.
        const auto label_of = [&entry, info](const std::string& ext) {
            const std::string name = "0x" + hex64(entry) + (ext.empty() ? std::string() : "." + ext);
            return info != nullptr ? std::string(info->name) + " " + name : name;
        };
        std::string label = label_of(t.ext);
        const auto skip_all = [&](const std::string& why) {
            const std::size_t contributions =
                t.diffs.size() + t.fragments.size() + t.parts.size() + t.vehicles.size();
            report.skipped += contributions;
            report.note(label + ": " + why + "; " + std::to_string(contributions) + " contribution(s) skipped");
        };
        if (info != nullptr && info->kind == Kind::Tints) {
            // An entry of common.rpf with no type: no entry number reaches it through
            // Layer 2, and serving it means rebuilding common.rpf (see the README).
            label = label_of("");
            if (!build_tints) {
                skip_all("the tints list is an untyped entry of common.rpf, not a streaming entry; vise-vfs serves it "
                         "only in a rebuilt common.rpf (allow_unsigned_archives)");
                continue;
            }
            Bytes own;
            std::string why;
            std::string own_ext;
            if (!stock_reader || !stock_reader(t.ref, own, own_ext, why)) {
                skip_all("cannot read the stock entry from " + t.ref.describe() + " (" +
                         (why.empty() ? std::string("no title archives") : why) + ")");
                continue;
            }
            if (!own_ext.empty()) {
                skip_all("the stock entry in " + t.ref.describe() + " is a ." + own_ext +
                         " entry, not the untyped tints list");
                continue;
            }
            Bytes cur = own;
            std::vector<std::string> from;
            std::size_t used = 0u;
            for (const Contribution& d : t.diffs) {
                try {
                    diff_check(d.bytes, own);
                    diff_overlay(d.bytes, cur);
                    from.push_back(d.package);
                    ++used;
                } catch (const std::exception& ex) {
                    ++report.skipped;
                    report.note(d.label + ": " + ex.what() + "; skipped");
                }
            }
            std::vector<Bytes> items;
            std::vector<std::string> item_from;
            for (const Contribution& part : t.parts) {
                try {
                    // A part is one or more items: <Item>...</Item>.
                    constexpr std::string_view kHead = "<data>";
                    Bytes probe(kHead.begin(), kHead.end());
                    probe.insert(probe.end(), part.bytes.begin(), part.bytes.end());
                    const std::size_t end = vc::last_item_end(probe);
                    for (std::size_t i = end; i < probe.size(); ++i) {
                        detail::ensure(probe[i] == ' ' || probe[i] == '\t' || probe[i] == '\r' || probe[i] == '\n',
                                       "not a list of <Item> elements");
                    }
                    items.push_back(part.bytes);
                    item_from.push_back(part.package);
                } catch (const std::exception& ex) {
                    ++report.skipped;
                    report.note(part.label + ": " + ex.what() + "; skipped");
                }
            }
            if (!items.empty()) {
                try {
                    const std::size_t before = cur.size();
                    // The stock list without its indentation, so the items fit in its size.
                    cur = vc::tints_table(cur, items);
                    report.built.push_back(label + ": " + std::to_string(items.size()) + " part(s), " +
                                           std::to_string(before) + " -> " + std::to_string(cur.size()) + " bytes");
                    from.insert(from.end(), item_from.begin(), item_from.end());
                    used += items.size();
                } catch (const std::exception& ex) {
                    report.skipped += items.size();
                    report.note(label + ": merging " + std::to_string(items.size()) + " part(s) failed (" +
                                ex.what() + "); skipped");
                }
            }
            report.applied += used;
            if (used > 0u && cur != own) {
                report.tints = TintsBuild{std::move(cur), join_packages(from)};
            }
            continue;
        }
        Bytes file;
        std::string why;
        std::string stock_ext;
        if (!t.located) {
            // The first place whose stock entry reads is the entry's, so a wrong place
            // given first does not hide a right one given later.
            std::vector<std::pair<StockRef, std::string>> unread;
            for (const Contribution& d : t.diffs) {
                const auto tried = [&d](const auto& u) { return same_stock(u.first, d.ref); };
                if (std::any_of(unread.begin(), unread.end(), tried)) {
                    continue;
                }
                std::string w;
                if (stock_reader && stock_reader(d.ref, file, stock_ext, w)) {
                    t.ref = d.ref;
                    t.located = true;
                    break;
                }
                unread.emplace_back(d.ref, w.empty() ? std::string("no title archives") : w);
            }
            if (!t.located) {
                skip_all("cannot read the stock entry from " + unread.front().first.describe() + " (" +
                         unread.front().second + ")");
                continue;
            }
            t.ext = stock_ext;
            label = label_of(t.ext);
            std::vector<Contribution> here;
            for (Contribution& d : t.diffs) {
                if (same_stock(d.ref, t.ref) && d.ext == t.ext) {
                    here.push_back(std::move(d));
                    continue;
                }
                ++report.skipped;
                if (same_stock(d.ref, t.ref)) {
                    report.note(d.label + ": the stock entry in " + t.ref.describe() + " is " +
                                (t.ext.empty() ? std::string("of a type with no extension") : "a ." + t.ext) +
                                " entry, not ." + d.ext + "; skipped");
                    continue;
                }
                const auto u = std::find_if(unread.begin(), unread.end(),
                                            [&d](const auto& x) { return same_stock(x.first, d.ref); });
                report.note(d.label + ": " +
                            (u != unread.end()
                                 ? "cannot read the stock entry from " + d.ref.describe() + " (" + u->second + ")"
                                 : "in " + d.ref.describe() + ", not " + t.ref.describe() + " as given before") +
                            "; skipped");
            }
            t.diffs = std::move(here);
            if (t.diffs.empty()) {
                continue;  // each diff has its note
            }
        } else if (!stock_reader || !stock_reader(t.ref, file, stock_ext, why)) {
            skip_all("cannot read the stock entry from " + t.ref.describe() + " (" +
                     (why.empty() ? std::string("no title archives") : why) + ")");
            continue;
        }
        if (stock_ext != t.ext) {
            skip_all("the stock entry in " + t.ref.describe() + " is " +
                     (stock_ext.empty() ? std::string("of a type with no extension") : "a ." + stock_ext) +
                     " entry, not ." + t.ext);
            continue;
        }
        LooseEntry loose;
        try {
            loose = split_loose(file);
        } catch (const std::exception& ex) {
            skip_all(std::string("stock entry: ") + ex.what());
            continue;
        }
        if (info != nullptr && info->resource != loose.resource) {
            skip_all(info->resource ? "stock entry is not an RSC8 resource" : "stock entry is an RSC8 resource");
            continue;
        }
        const Bytes stock = loose.body;
        Bytes cur = stock;
        std::vector<std::string> from;
        std::size_t used = 0u;
        for (const Contribution& d : t.diffs) {
            try {
                diff_check(d.bytes, stock);
                diff_overlay(d.bytes, cur);
                from.push_back(d.package);
                ++used;
            } catch (const std::exception& ex) {
                ++report.skipped;
                report.note(d.label + ": " + ex.what() + "; skipped");
            }
        }
        if (info != nullptr && info->kind == Kind::Register && !t.fragments.empty()) {
            // The packages' own fragments are checked first; the clones are then checked
            // against the register with them added (`context`), so a clone never takes a
            // name or key one of them adds. The order of the merge stays the packages'.
            std::vector<std::optional<Bytes>> checked(t.fragments.size());
            std::vector<Bytes> own;
            for (std::size_t i = 0; i < t.fragments.size(); ++i) {
                const Contribution& f = t.fragments[i];
                if (f.clone) {
                    continue;
                }
                try {
                    reg::check_fragment(cur, f.bytes);
                    checked[i] = f.bytes;
                    own.push_back(f.bytes);
                } catch (const std::exception& ex) {
                    ++report.skipped;
                    report.note(f.label + ": " + ex.what() + "; skipped");
                }
            }
            Bytes context;
            const bool any_clone = std::any_of(t.fragments.begin(), t.fragments.end(),
                                               [](const Contribution& f) { return f.clone.has_value(); });
            if (any_clone && !own.empty()) {
                try {
                    context = reg::merge(cur, own);
                } catch (const std::exception&) {
                    context.clear();  // the merge below reports it
                }
            }
            // Keys and names the clones gave, so two clones never share one.
            std::set<std::uint32_t> clone_keys;
            std::map<std::string, std::string> clone_names;
            for (std::size_t i = 0; i < t.fragments.size(); ++i) {
                const Contribution& f = t.fragments[i];
                if (!f.clone) {
                    continue;
                }
                try {
                    if (const auto it = clone_names.find(f.clone->as); it != clone_names.end()) {
                        detail::fail("'" + f.clone->as + "' is cloned by " + it->second + " already");
                    }
                    std::set<std::uint32_t> keys = clone_keys;
                    Bytes bytes = reg::clone_fragment(cur, *f.clone, keys, context);
                    reg::check_fragment(cur, bytes);
                    clone_keys = std::move(keys);
                    clone_names.emplace(f.clone->as, f.package);
                    checked[i] = std::move(bytes);
                } catch (const std::exception& ex) {
                    ++report.skipped;
                    report.note(f.label + ": " + ex.what() + "; skipped");
                }
            }
            std::vector<Bytes> frags;
            std::vector<std::string> ids;
            for (std::size_t i = 0; i < t.fragments.size(); ++i) {
                if (checked[i]) {
                    frags.push_back(std::move(*checked[i]));
                    ids.push_back(t.fragments[i].package);
                }
            }
            if (!frags.empty()) {
                try {
                    const std::size_t before = reg::count(cur);
                    Bytes merged = reg::merge(cur, frags);
                    report.built.push_back(label + ": " + std::to_string(before) + " records -> " +
                                           std::to_string(reg::count(merged)));
                    cur = std::move(merged);
                    from.insert(from.end(), ids.begin(), ids.end());
                    used += frags.size();
                } catch (const std::exception& ex) {
                    report.skipped += frags.size();
                    report.note(label + ": merging " + std::to_string(frags.size()) + " fragment(s) failed (" +
                                ex.what() + "); skipped");
                }
            }
        }
        if (info != nullptr && info->kind == Kind::Vehicles && !t.vehicles.empty()) {
            std::vector<std::string> wanted;
            std::vector<std::string> ids;
            for (const auto& [n, id] : t.vehicles) {
                if (std::find(wanted.begin(), wanted.end(), n) == wanted.end()) {
                    wanted.push_back(n);
                    ids.push_back(id);
                }
            }
            try {
                const std::size_t before = vc::names(cur).size();
                Bytes merged = vc::content_merge(cur, wanted);
                const std::vector<std::string> listed = vc::names(merged);
                for (const std::string& n : wanted) {
                    detail::ensure(std::find(listed.begin(), listed.end(), n) != listed.end(),
                                   "the content list does not name every vehicle");
                }
                report.built.push_back(label + ": " + std::to_string(before) + " vehicles -> " +
                                       std::to_string(listed.size()));
                cur = std::move(merged);
                from.insert(from.end(), ids.begin(), ids.end());
                used += t.vehicles.size();
            } catch (const std::exception& ex) {
                report.skipped += t.vehicles.size();
                report.note(label + ": adding " + std::to_string(wanted.size()) + " vehicle name(s) failed (" +
                            ex.what() + "); skipped");
            }
        }
        if (info != nullptr && !t.parts.empty()) {
            const Bytes before_parts = cur;
            const std::size_t from_before = from.size();
            std::size_t ok = 0u;
            std::size_t noted = 0u;
            try {
                if (info->kind == Kind::Models || info->kind == Kind::Rims || info->kind == Kind::Handling) {
                    vc::Psin p = vc::parse(cur);
                    std::optional<handling::Layout> layout;  // read at the first clone
                    for (const Contribution& part : t.parts) {
                        vc::Psin next = p;
                        try {
                            if (part.clone) {
                                if (!layout) {
                                    layout = handling::layout(p);
                                }
                                handling::clone(next, *layout, *part.clone);
                            } else {
                                vc::psin_fragment(next, part.bytes);
                                layout.reset();
                            }
                            p = std::move(next);
                            from.push_back(part.package);
                            ++ok;
                        } catch (const std::exception& ex) {
                            ++report.skipped;
                            ++noted;
                            report.note(part.label + ": " + ex.what() + "; skipped");
                        }
                    }
                    if (ok > 0u) {
                        cur = vc::build(p);
                    }
                } else if (info->kind == Kind::Walk) {
                    std::vector<Bytes> entries;
                    std::map<std::string, std::string> clone_names;
                    for (const Contribution& part : t.parts) {
                        if (part.clone) {
                            try {
                                if (const auto it = clone_names.find(part.clone->as); it != clone_names.end()) {
                                    detail::fail("'" + part.clone->as + "' is cloned by " + it->second + " already");
                                }
                                Bytes e = reg::walk_clone(cur, part.clone->from, part.clone->as);
                                // A package's own walk entry of that name keeps it.
                                for (const Contribution& other : t.parts) {
                                    if (!other.clone && other.bytes.size() == 16u &&
                                        std::memcmp(other.bytes.data(), e.data(), 8u) == 0) {
                                        detail::fail("'" + part.clone->as + "' is in " + other.package +
                                                     "'s walk entries already");
                                    }
                                }
                                entries.push_back(std::move(e));
                                clone_names.emplace(part.clone->as, part.package);
                                from.push_back(part.package);
                                ++ok;
                            } catch (const std::exception& ex) {
                                ++report.skipped;
                                ++noted;
                                report.note(part.label + ": " + ex.what() + "; skipped");
                            }
                            continue;
                        }
                        if (part.bytes.size() != 16u) {
                            ++report.skipped;
                            ++noted;
                            report.note(part.label + ": a walk entry is 16 bytes; skipped");
                            continue;
                        }
                        entries.push_back(part.bytes);
                        from.push_back(part.package);
                        ++ok;
                    }
                    if (ok > 0u) {
                        cur = reg::walk_merge(cur, entries);
                    }
                } else if (info->kind == Kind::Rig) {
                    std::vector<Bytes> parts;
                    for (const Contribution& part : t.parts) {
                        parts.push_back(part.bytes);
                        from.push_back(part.package);
                        ++ok;
                    }
                    cur = vc::rig_merge(cur, parts);
                }
                if (ok > 0u) {
                    report.built.push_back(label + ": " + std::to_string(ok) + " part(s), " +
                                           std::to_string(before_parts.size()) + " -> " + std::to_string(cur.size()) +
                                           " bytes");
                    used += ok;
                }
            } catch (const std::exception& ex) {
                // The parts are dropped; what came before them (diffs) stays.
                report.skipped += t.parts.size() - noted;
                report.note(label + ": merging " + std::to_string(t.parts.size() - noted) + " part(s) failed (" +
                            ex.what() + "); skipped");
                cur = before_parts;
                from.resize(from_before);
            }
        }
        report.applied += used;
        if (used == 0u || cur == stock) {
            continue;
        }
        try {
            BuiltEntry b;
            b.entry = entry;
            b.ext = t.ext;
            b.bytes = join_loose(loose, cur);
            if (info != nullptr) {
                b.served = std::string(info->served);
            }
            report.built.push_back(label + ": served from " + join_packages(from) + " (" +
                                   std::to_string(b.bytes.size()) + " bytes)");
            built.push_back(std::move(b));
        } catch (const std::exception& ex) {
            report.skipped += used;
            report.applied -= used;
            report.note(label + ": " + ex.what() + "; skipped");
        }
    }
    // Untyped entries of common.rpf and audio.rpf replaced whole: like the tints, only in that
    // archive rebuilt.
    for (ReplacedEntry& r : replacing) {
        const auto skip = [&report, &r](const std::string& why) {
            ++report.skipped;
            report.note(r.label + ": " + why + "; skipped");
        };
        if (!build_tints) {
            skip("an untyped entry of " + r.file + ", not a streaming entry; vise-vfs replaces it only in a rebuilt " +
                 r.file + " (allow_unsigned_archives)");
            continue;
        }
        Bytes own;
        std::string why;
        std::string own_ext;
        if (!stock_reader || !stock_reader(StockRef{r.file, 0u, r.entry}, own, own_ext, why)) {
            skip("cannot read the stock entry from " + r.file + " (" +
                 (why.empty() ? std::string("no title archives") : why) + ")");
            continue;
        }
        if (!own_ext.empty()) {
            skip("the stock entry is a ." + own_ext + " entry, which stream/ replaces by its number");
            continue;
        }
        ++report.applied;
        report.built.push_back(r.label + ": " + std::to_string(own.size()) + " -> " + std::to_string(r.bytes.size()) +
                               " bytes, in the rebuilt " + r.file);
        report.replaced.push_back(std::move(r));
    }
    report.entries = built.size();
    return built;
}

// The first folder from `root` down to `dir` (both included) that is a link or a reparse
// point, or nothing when none is. A `dir` that is not `root` or below it counts as linked.
[[nodiscard]] inline std::optional<std::filesystem::path> linked_folder(const std::filesystem::path& root,
                                                                        const std::filesystem::path& dir) {
    if (vise::mod_package::is_link_or_reparse_point(root)) {
        return root;
    }
    const std::filesystem::path rel = dir.lexically_relative(root);
    if (rel.empty() || *rel.begin() == "..") {
        return dir;
    }
    std::filesystem::path p = root;
    for (const std::filesystem::path& part : rel) {
        if (part == ".") {
            continue;
        }
        p /= part;
        if (vise::mod_package::is_link_or_reparse_point(p)) {
            return p;
        }
    }
    return std::nullopt;
}

namespace detail {

// Writes `bytes` to `final_path` (`name` in `out_dir`) through a sibling `.tmp`, then a
// rename; a file that already holds them is left alone.
[[nodiscard]] inline bool write_atomic(const std::filesystem::path& out_dir, const std::filesystem::path& final_path,
                                     const std::string& name, const Bytes& bytes, std::string& error) {
    Bytes existing;
    std::string why;
    if (read_plain(final_path, kMaxFileBytes, existing, why) && existing == bytes) {
        return true;
    }
    const std::filesystem::path tmp = out_dir / utf8_path(name + ".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.close();  // what is still buffered fails here, not unseen in the destructor
        if (!out) {
            std::error_code rm;
            std::filesystem::remove(tmp, rm);
            error = "cannot write " + path_utf8(tmp);
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, final_path, ec);
    if (ec) {
        std::error_code rm;
        std::filesystem::remove(final_path, rm);
        ec.clear();
        std::filesystem::rename(tmp, final_path, ec);
        if (ec) {
            std::filesystem::remove(tmp, rm);
            error = "cannot write " + path_utf8(final_path);
            return false;
        }
    }
    return true;
}

}  // namespace detail

// Writes `built` to `out_dir` under their file_name() (through a sibling `.tmp`, then a
// rename), with a `<file_name()>.like` sidecar next to each entry that has `like`, and
// removes every other `0x<16 hex>.<ext>` file there and every table's served name or path
// not written, so a Rescan that serves less leaves nothing stale. With
// `own_folder` (the stock entries' folder, whose files are all built here), every other file
// directly in `out_dir` is removed too: entries served by a name. With `root` (the cache
// folder `out_dir` is in, such as mods/.vise_cache), every folder from it down to `out_dir`
// must not be a link either. Returns false with `error` set when the folder is unusable, a
// stale file stays (the whole folder is served) or an entry is not written in full.
[[nodiscard]] inline bool publish(const std::filesystem::path& out_dir, const std::vector<BuiltEntry>& built,
                                  std::string& error, bool own_folder = false,
                                  const std::filesystem::path& root = {}) {
    using namespace detail;
    std::error_code ec;
    if (vise::mod_package::is_link_or_reparse_point(out_dir) ||
        vise::mod_package::is_link_or_reparse_point(out_dir.parent_path())) {
        error = "the output folder is a link";
        return false;
    }
    if (!root.empty()) {
        if (const auto link = linked_folder(root, out_dir)) {
            error = path_utf8(*link) + " is a link";
            return false;
        }
    }
    std::set<std::string> keep;
    for (const BuiltEntry& b : built) {
        keep.insert(b.file_name());
        if (!b.like.empty()) {
            keep.insert(b.file_name() + ".like");
        }
        if (!b.textures.empty()) {
            keep.insert(b.file_name() + ".textures");
        }
    }
    // A folder between `out_dir` and `file` that is a link: nothing is written or removed
    // through it.
    const auto linked_parent = [&out_dir](const std::filesystem::path& file) -> std::optional<std::filesystem::path> {
        for (std::filesystem::path p = file.parent_path(); p != out_dir && !p.empty() && p != p.parent_path();
             p = p.parent_path()) {
            if (vise::mod_package::is_link_or_reparse_point(p)) {
                return p;
            }
        }
        return std::nullopt;
    };
    if (std::filesystem::is_directory(out_dir, ec)) {
        std::filesystem::directory_iterator items(out_dir, ec);
        if (ec) {
            error = "cannot list " + path_utf8(out_dir);
            return false;
        }
        for (const auto& item : items) {
            const std::string leaf = path_utf8(item.path().filename());
            const auto dot = leaf.find('.');
            std::uint64_t n = 0u;
            const bool ours = (dot != std::string::npos && parse_entry_number(leaf.substr(0u, dot), n)) ||
                              (own_folder && !item.is_directory(ec) && !item.is_symlink(ec));
            if (ours && keep.count(leaf) == 0u) {
                std::error_code rm;
                std::filesystem::remove(item.path(), rm);
                if (rm) {
                    error = "cannot remove the stale " + path_utf8(item.path());
                    return false;
                }
            }
        }
        // The tables served under a name or a path.
        for (const TableInfo& t : kTables) {
            const std::string name(t.served);
            if (name.empty() || keep.count(name) != 0u) {
                continue;
            }
            const std::filesystem::path stale = out_dir / utf8_path(name);
            if (const auto link = linked_parent(stale)) {
                error = path_utf8(*link) + " is a link";
                return false;
            }
            std::error_code rm;
            if (std::filesystem::is_regular_file(std::filesystem::symlink_status(stale, rm))) {
                std::filesystem::remove(stale, rm);
                if (rm) {
                    error = "cannot remove the stale " + path_utf8(stale);
                    return false;
                }
            }
        }
    }
    if (built.empty()) {
        return true;
    }
    ec.clear();
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        error = "cannot create " + path_utf8(out_dir);
        return false;
    }
    for (const BuiltEntry& b : built) {
        const std::filesystem::path final_path = out_dir / utf8_path(b.file_name());
        if (final_path.parent_path() != out_dir) {
            if (const auto link = linked_parent(final_path)) {
                error = path_utf8(*link) + " is a link";
                return false;
            }
            std::filesystem::create_directories(final_path.parent_path(), ec);
            if (ec) {
                error = "cannot create " + path_utf8(final_path.parent_path());
                return false;
            }
        }
        if (!write_atomic(out_dir, final_path, b.file_name(), b.bytes, error)) {
            return false;
        }
        if (!b.like.empty()) {
            const std::string sidecar = b.file_name() + ".like";
            const Bytes text(b.like.begin(), b.like.end());
            if (!write_atomic(out_dir, out_dir / utf8_path(sidecar), sidecar, text, error)) {
                return false;
            }
        }
        if (!b.textures.empty()) {
            const std::string sidecar = b.file_name() + ".textures";
            const Bytes text(b.textures.begin(), b.textures.end());
            if (!write_atomic(out_dir, out_dir / utf8_path(sidecar), sidecar, text, error)) {
                return false;
            }
        }
    }
    return true;
}

// One summary line, as `vise.log` shows it.
[[nodiscard]] inline std::string format_summary(const LoadReport& report, std::string_view label) {
    std::string line = "[vise-vfs] table merge (" + std::string(label) + "): " + std::to_string(report.entries) +
                       " entr" + (report.entries == 1u ? "y" : "ies") + " merged, " + std::to_string(report.applied) +
                       " contribution(s) applied, " + std::to_string(report.skipped) + " skipped, from " +
                       std::to_string(report.manifests) + " manifest(s)";
    if (report.bad_manifests > 0u) {
        line += ", " + std::to_string(report.bad_manifests) + " manifest(s) rejected";
    }
    return line;
}

}  // namespace vise_vfs::table_merge
