"""Puts a new mesh into a GTA VI 1.0.2.1 drawable in place of its own, and
writes a loose .zdr for mods/stream: vise-vfs then streams it instead of the
game's model of that name, so every object of that model shows the new mesh.

The donor keeps its structures, shaders and archetype; only the vertex and
index data, their counts and pointers, the bounds and the level-of-detail
distances change. In each level of detail every part of the mesh goes to a
geometry the donor draws with the part's shader (or a shader of the same
name); the other geometries get one triangle of no size, so they draw nothing.
share_textures() then points a shader's texture slots at another's textures.

Used by stream_prop.py. DONOR is the decoded drawable as `openrage extract`
writes it (system part, then graphics part); its two resource flags are the
numbers `openrage info` prints on its Flags line.
"""
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import zdr  # noqa: E402
import rsc8  # noqa: E402
from mesh import Mesh  # noqa: E402

CLUSTER_VERTS = 128
CLUSTER_TRIS = 128
CELL = 16.0  # cluster centres are stored on a grid of 1/16 m
COLOUR = bytes((0xFF, 0xFF, 0x02, 0xFF))  # the donor's vertex colour
DIFFUSE_TEX = 0xC8E8C282  # texture parameter names (joaat), as OpenRAGE names them
SPECULAR_TEX = 0xC6F46E79


def half_up(x):
    """`x` as a half float, rounded up."""
    h = struct.unpack('<H', struct.pack('<e', min(x, 65000.0)))[0]
    if struct.unpack('<e', struct.pack('<H', h))[0] < x:
        h += 1
    return h


def octahedral(n):
    """A unit normal as the game's 32-bit normal: 10-bit octahedral x and y,
    tangent bits set to the most plain value."""
    x, y, z = n
    s = abs(x) + abs(y) + abs(z) or 1.0
    x, y, z = x / s, y / s, z / s
    if z < 0:
        x, y = (1 - abs(y)) * (1 if x >= 0 else -1), (1 - abs(x)) * (1 if y >= 0 else -1)
    ux = max(0, min(1023, round((x * 0.5 + 0.5) * 1023)))
    uy = max(0, min(1023, round((y * 0.5 + 0.5) * 1023)))
    return ux | uy << 10 | 0x800 << 20


def fnv64(data):
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def vertex_buffer(old_vb, slots, mesh, colours):
    """New vertex data in the donor geometry's format: (bytes, new slot offsets, vertex words)."""
    n = len(mesh.pos)
    order = sorted(slots, key=lambda s: s[1])
    offsets, at = {}, 128
    for s, off, size, enc in order:
        offsets[s] = at
        at += n * size
    out = bytearray(at)
    out[:128] = old_vb[:128]
    # positions: fixed point, the stored parts are z, y, x (24, 24, 16 bits)
    axis_of_part = (2, 1, 0)
    bits = (24, 24, 16)
    lo, scale = [], []
    for k in range(3):
        vals = [p[axis_of_part[k]] for p in mesh.pos]
        mn, mx = min(vals), max(vals)
        lo.append(mn)
        scale.append((mx - mn) / ((1 << bits[k]) - 1) if mx > mn else 1e-9)
    uv_scale = zdr.f32(old_vb, 124) or 4.0
    for s, off, size, enc in order:
        o = offsets[s]
        for i in range(n):
            if s == 0:
                parts = [max(0, min((1 << bits[k]) - 1, round((mesh.pos[i][axis_of_part[k]] - lo[k]) / scale[k]))) for k in range(3)]
                q = (parts[0] & 0xFFFFFF) << 8 | (parts[1] & 0xFF) | ((parts[1] >> 8) & 0xFFFF) << 32 | (parts[2] & 0xFFFF) << 48
                struct.pack_into('<Q', out, o + i * 8, q)
            elif s == 4:
                struct.pack_into('<I', out, o + i * 4, octahedral(mesh.nrm[i]))
            elif s == 29 and s in colours:  # a second set of texture coordinates: the donor's own value
                out[o + i * size:o + (i + 1) * size] = colours[s]
            elif size == 4 and enc == 28:
                out[o + i * 4:o + i * 4 + 4] = colours.get(s, COLOUR)
            elif enc == 16 and size == 8:
                struct.pack_into('<2f', out, o + i * 8, *mesh.uv[i])
            elif enc == 38 and size == 4:
                u, v = mesh.uv[i]
                struct.pack_into('<2h', out, o + i * 4, *(max(-32767, min(32767, round(c / uv_scale * 32767))) for c in (u, v)))
            else:
                raise SystemExit(f'vertex part {s} (size {size}, encoding {enc}) is not one this tool can write')
    # the per-part table at the start: old offset << 7 | kind
    old_offset = {off: s for s, off, size, enc in slots}
    for w_at in range(0, 92, 4):
        w = zdr.u32(old_vb, w_at)
        if w == 0:
            continue
        s = old_offset.get(w >> 7)
        if s is None:
            raise SystemExit(f'vertex header word {w:#x} names no part')
        struct.pack_into('<I', out, w_at, offsets[s] << 7 | (w & 0x7F))
    struct.pack_into('<3f', out, 96, *lo)
    struct.pack_into('<I', out, 108, 0)
    struct.pack_into('<3f', out, 112, *scale)
    vwords = sum(size for s, off, size, enc in slots) // 4
    return bytes(out), offsets, vwords


def index_buffer(mesh):
    """Clusters of at most 128 vertices and 128 triangles: (bytes, clusters, triangles, refs)."""
    clusters = []
    refs, local, tris = [], {}, []
    for t in mesh.tris:
        new = {v for v in t if v not in local}
        if tris and (len(tris) >= CLUSTER_TRIS or len(refs) + len(new) > CLUSTER_VERTS):
            clusters.append((refs, tris))
            refs, local, tris = [], {}, []
        for v in t:
            if v not in local:
                local[v] = len(refs)
                refs.append(v)
        tris.append(tuple(local[v] for v in t))
    if tris:
        clusters.append((refs, tris))
    if len(clusters) >= 2048:
        raise SystemExit('too many clusters for one geometry')
    all_tris = sum(len(c[1]) for c in clusters)
    all_refs = sum(len(c[0]) for c in clusters)
    head = bytearray(struct.pack('<3I', 0x80000000 | len(clusters), all_tris, all_refs))
    table, tri_words, ref_words = bytearray(), bytearray(), bytearray()
    first_ref = first_tri = 0
    for ci, (cr, ct) in enumerate(clusters):
        pts = [mesh.pos[v] for v in cr]
        lo = [min(p[k] for p in pts) for k in range(3)]
        hi = [max(p[k] for p in pts) for k in range(3)]
        cell = [math.floor((lo[k] + hi[k]) / 2 * CELL) for k in range(3)]
        mid = [(c + 0.5) / CELL for c in cell]
        radius = max(math.dist(p, mid) for p in pts) + math.sqrt(3) / 2 / CELL
        if not all(-2048 <= c <= 2047 for c in cell):
            raise SystemExit(f'a part of the model is too far from its origin ({mid[0]:.1f}, {mid[1]:.1f}, {mid[2]:.1f} m): '
                             f'within {2048 / CELL:.0f} m only')
        stored = [(c + 2048) & 0xFFF for c in cell]
        counts = (len(cr) - 1) | (len(ct) - 1) << 7 | half_up(radius) << 16
        if first_ref > 0xFFFF or first_tri > 0xFFFF:
            raise SystemExit('geometry too big for one index buffer')
        table += struct.pack('<4I', counts, first_ref | first_tri << 16, stored[0] | stored[1] << 12, stored[2])
        for a, b, c in ct:
            tri_words += struct.pack('<I', a | b << 7 | c << 14 | ci << 21)
        for v in cr:
            ref_words += struct.pack('<H', v)
        first_ref += len(cr)
        first_tri += len(ct)
    data = head + table + tri_words + ref_words
    data += bytes(-len(data) % 4)
    return bytes(data), len(clusters), all_tris, all_refs


def nothing_at(mesh):
    """One triangle of no size inside `mesh`: a geometry that draws nothing."""
    lo, hi = mesh.bounds()
    c = tuple((lo[k] + hi[k]) / 2 for k in range(3))
    m = Mesh()
    a = m.vert(c, (0, 1, 0), mesh.uv[0])
    b = m.vert(c, (0, 1, 0), mesh.uv[0])
    d = m.vert(c, (0, 1, 0), mesh.uv[0])
    m.tris.append((a, b, d))
    return m


def write_box(sys_, at, lo, hi):
    struct.pack_into('<8f', sys_, at, lo[0], lo[1], lo[2], lo[0], hi[0], hi[1], hi[2], hi[0])


def _write_vis_box80(sys_, at, lo, hi):
    """Writes one 80-byte visibility OBB entry (lo, hi along axes, then identity axes)."""
    struct.pack_into(
        '<4f4f4f4f4f',
        sys_,
        at,
        lo[0], lo[1], lo[2], 0.0,
        hi[0], hi[1], hi[2], 0.0,
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
    )


def _looks_like_vis_box80(sys_, at):
    """True when the 80-byte entry at `at` holds finite lo/hi and 3 near-unit axes."""
    if at < 0 or at + 80 > len(sys_):
        return False
    vals = struct.unpack_from('<20f', sys_, at)
    if not all(math.isfinite(v) for v in vals):
        return False
    lo, hi = vals[0:3], vals[4:7]
    if any(lo[k] > hi[k] + 1e-2 for k in range(3)):
        return False
    for ax_off in (8, 12, 16):
        ax = vals[ax_off:ax_off + 3]
        norm = math.sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2])
        if not (0.5 <= norm <= 1.5):
            return False
    return True


def _detect_range_entry_format(sys_, rng_ptr, rng_count, box_count):
    """Detects whether the +0xB0 fourth list stores <HH (4 B) or <II (8 B) (first, last) pairs,
    and whether the upper index is inclusive or half-open. Returns (fmt, stride, half_open) or None."""
    if rng_ptr is None or rng_count == 0 or box_count == 0:
        return None
    if rng_ptr + rng_count * 4 <= len(sys_):
        pairs16 = [struct.unpack_from('<2H', sys_, rng_ptr + i * 4) for i in range(rng_count)]
        # Distinguish <II from <HH: in <II, small values have 0 in the upper 16 bits,
        # so reading them as <HH yields (f0, 0), (l0, 0) where f0 > 0 violates f <= l.
        looks_u32 = False
        if rng_ptr + rng_count * 8 <= len(sys_):
            pairs32 = [struct.unpack_from('<2I', sys_, rng_ptr + i * 8) for i in range(rng_count)]
            u32_valid = all(0 <= f <= l <= box_count for f, l in pairs32)
            u16_valid = all(0 <= f <= l <= box_count for f, l in pairs16)
            if u32_valid and not u16_valid:
                looks_u32 = True
            elif u32_valid and u16_valid and any(l > 0 for _, l in pairs32):
                # If every odd u16 word is 0 while even u16 words hold the real indices, it is <II.
                raw16 = struct.unpack_from(f'<{rng_count * 4}H', sys_, rng_ptr)
                if all(raw16[k] == 0 for k in range(1, len(raw16), 2)):
                    looks_u32 = True
        if not looks_u32 and all(0 <= f <= l <= box_count for f, l in pairs16):
            half_open = any(l == box_count for _, l in pairs16)
            return '<2H', 4, half_open
    if rng_ptr + rng_count * 8 <= len(sys_):
        pairs32 = [struct.unpack_from('<2I', sys_, rng_ptr + i * 8) for i in range(rng_count)]
        if all(0 <= f <= l <= box_count for f, l in pairs32):
            half_open = any(l == box_count for _, l in pairs32)
            return '<2I', 8, half_open
    return None


def rebuild_visibility_table(r, dr_at, geom_boxes, lo, hi):
    """Rebuilds the drawable +0xB0 visibility box table (fifth list 80-byte OBBs
    and fourth list per-geometry first/last box ranges) to fit the new mesh."""
    sys_ = r.sys
    if dr_at + 0xB8 > len(sys_):
        return False
    vis = r.sp(dr_at + 0xB0)
    if vis is None:
        return False
    # Locate the 5 consecutive 16-byte atArray headers (at +0x00, +0x10, or +0x08).
    found = None
    for base_off in (0x00, 0x10, 0x08):
        list4_at = vis + base_off + 3 * 16
        list5_at = vis + base_off + 4 * 16
        if list5_at + 16 > len(sys_):
            continue
        box_ptr = r.sp(list5_at)
        box_count, box_cap = struct.unpack_from('<2H', sys_, list5_at + 8)
        if box_ptr is None or box_count == 0 or box_count > box_cap:
            continue
        if box_ptr + box_count * 80 > len(sys_):
            continue
        if not _looks_like_vis_box80(sys_, box_ptr):
            continue
        rng_ptr = r.sp(list4_at)
        rng_count, rng_cap = struct.unpack_from('<2H', sys_, list4_at + 8)
        if rng_count > rng_cap:
            continue
        found = (rng_ptr, rng_count, box_ptr, box_count)
        break
    if found is None:
        return False
    rng_ptr, rng_count, box_ptr, box_count = found
    rng_fmt = _detect_range_entry_format(sys_, rng_ptr, rng_count, box_count) if rng_ptr is not None and rng_count > 0 else None

    if rng_fmt is not None and rng_count > 0:
        fmt, stride, half_open = rng_fmt
        if box_count >= rng_count:
            for gi in range(rng_count):
                blo, bhi = geom_boxes[gi] if gi < len(geom_boxes) else (lo, hi)
                _write_vis_box80(sys_, box_ptr + gi * 80, blo, bhi)
                struct.pack_into(fmt, sys_, rng_ptr + gi * stride, gi, gi + (1 if half_open else 0))
            for bi in range(rng_count, box_count):
                _write_vis_box80(sys_, box_ptr + bi * 80, lo, hi)
        else:
            for bi in range(box_count):
                _write_vis_box80(sys_, box_ptr + bi * 80, lo, hi)
            for gi in range(rng_count):
                struct.pack_into(fmt, sys_, rng_ptr + gi * stride, 0, 1 if half_open else 0)
    else:
        for bi in range(box_count):
            blo, bhi = geom_boxes[bi] if bi < len(geom_boxes) else (lo, hi)
            _write_vis_box80(sys_, box_ptr + bi * 80, blo, bhi)
    return True


def update_drawable_bound(r, dr_at, lo, hi, centre, radius):
    """Expands the drawable +0xC8 collision bound's outer group box (+0x20/+0x30)
    to cover the new mesh while preserving the donor's child shapes and flags so
    it never creates a solid blocking body."""
    sys_ = r.sys
    if dr_at + 0xD0 > len(sys_):
        return False
    bnd = r.sp(dr_at + 0xC8)
    if bnd is None or bnd + 0x40 > len(sys_):
        return False
    v20 = zdr.vec3(sys_, bnd + 0x20)
    v30 = zdr.vec3(sys_, bnd + 0x30)
    if not (all(math.isfinite(v) for v in v20) and all(math.isfinite(v) for v in v30)):
        return False

    # Preserve whether the donor stores (max, min) or (min, max) at (+0x20, +0x30).
    is_max_first = (
        all(v20[k] >= v30[k] - 1e-4 for k in range(3))
        and any(v20[k] > v30[k] + 1e-5 for k in range(3))
    )
    is_min_first = (
        all(v20[k] <= v30[k] + 1e-4 for k in range(3))
        and any(v20[k] < v30[k] - 1e-5 for k in range(3))
    )
    if is_max_first:
        old_hi, old_lo = v20, v30
        new_lo = tuple(min(old_lo[k], lo[k]) for k in range(3))
        new_hi = tuple(max(old_hi[k], hi[k]) for k in range(3))
        struct.pack_into('<3f', sys_, bnd + 0x20, *new_hi)
        struct.pack_into('<3f', sys_, bnd + 0x30, *new_lo)
    elif is_min_first:
        old_lo, old_hi = v20, v30
        new_lo = tuple(min(old_lo[k], lo[k]) for k in range(3))
        new_hi = tuple(max(old_hi[k], hi[k]) for k in range(3))
        struct.pack_into('<3f', sys_, bnd + 0x20, *new_lo)
        struct.pack_into('<3f', sys_, bnd + 0x30, *new_hi)
    else:
        old_lo, old_hi = lo, hi
        new_lo, new_hi = lo, hi
        struct.pack_into('<3f', sys_, bnd + 0x20, *new_lo)
        struct.pack_into('<3f', sys_, bnd + 0x30, *new_hi)

    new_centre = tuple((new_lo[k] + new_hi[k]) / 2.0 for k in range(3))
    new_radius = max(radius, math.dist(new_lo, new_hi) * 0.5)
    old_mid = tuple((old_lo[k] + old_hi[k]) / 2.0 for k in range(3))
    old_half = math.dist(old_lo, old_hi) * 0.5

    # Update radius (+0x14) and centroid (+0x40) when they match the donor's outer box.
    if bnd + 0x18 <= len(sys_):
        old_rad = zdr.f32(sys_, bnd + 0x14)
        if math.isfinite(old_rad) and old_rad > 0.0 and old_half > 0.0 and abs(old_rad - old_half) <= max(0.5, old_half * 1.5):
            struct.pack_into('<f', sys_, bnd + 0x14, max(old_rad, new_radius))
    if bnd + 0x4C <= len(sys_):
        old_cen = zdr.vec3(sys_, bnd + 0x40)
        if all(math.isfinite(v) for v in old_cen) and math.dist(old_cen, old_mid) <= max(0.25, old_half + 0.25):
            struct.pack_into('<3f', sys_, bnd + 0x40, *new_centre)
    return True


def parts_of(entry, shader):
    """A level of detail as (shader, mesh) parts: a bare mesh is one part on `shader`."""
    return list(entry) if isinstance(entry, (list, tuple)) else [(shader, entry)]


def place(parts, shaders, names):
    """Which geometry of a donor model draws each part: {geometry: (shader, mesh)}.
    `shaders`: the shader each geometry had, `names`: every shader's name. A
    part goes to the geometry the donor drew with its shader; else to a free
    geometry the donor drew with a shader of the same name (the same shader
    with other textures), so the vertex data suits the shader.

    Never to a geometry of another shader, even one with the same vertex parts:
    the drawable keeps numbers for each geometry of its own (a table at +0xB0
    that this tool does not rewrite), and in the game a whole camera body put
    in the stock camera's printed-label geometry did not show, where in its
    body geometry it did."""
    free = list(range(len(shaders)))
    placed, rest = {}, []
    for shader, mesh in parts:
        gi = next((g for g in free if shaders[g] == shader), None)
        if gi is None:
            rest.append((shader, mesh))
        else:
            free.remove(gi)
            placed[gi] = (shader, mesh)
    for shader, mesh in rest:
        if not 0 <= shader < len(names):
            raise SystemExit(f'the donor has no shader {shader} (it has {len(names)})')
        gi = next((g for g in free if shaders[g] < len(names) and names[shaders[g]] == names[shader]), None)
        if gi is None:
            raise SystemExit(f'the donor has no geometry left that it draws with a shader like {shader} '
                             f'({names[shader]:08X}): put that part on another shader')
        free.remove(gi)
        placed[gi] = (shader, mesh)
    return placed


def transplant(data, sys_flags, gfx_flags, lod_meshes, shader, lod_dist):
    """The donor drawable with new meshes. `lod_meshes`: one entry per level of
    detail, nearest first (the last one serves the rest): a mesh drawn with
    `shader`, or a list of (shader, mesh) parts."""
    sys_size = sys_flags & rsc8.SYSTEM_SIZE_MASK
    r = zdr.Resource(data, sys_size)
    gfx_size = gfx_flags & rsc8.GRAPHICS_SIZE_MASK
    if len(r.gfx) != gfx_size:
        raise SystemExit(f'the donor is {len(r.gfx)} bytes of graphics, its flags say {gfx_size}')
    dr = zdr.Drawable(r)
    sys_ = r.sys
    new_blob = {}  # old graphics offset -> new bytes
    old_len = {}  # old graphics offset -> old length
    formats = {}
    all_geom_boxes = []
    for li, lod in enumerate(dr.lods):
        if not lod:
            continue
        parts = parts_of(lod_meshes[min(li, len(lod_meshes) - 1)], shader)
        for mi, model in enumerate(lod):
            placed = place(parts, model.shaders, dr.shader_names) if mi == 0 else {}
            boxes = []
            for gi, g in enumerate(model.geometries):
                part_shader, m = placed.get(gi, (None, None))
                if m is None:
                    m = nothing_at(parts[0][1])
                old_vb = r.gfx[g.vb.data:g.vb.data + 128]
                colours = {}
                for s, off, size, enc in g.slots:
                    if (enc == 28 and size == 4) or s == 29:
                        colours[s] = bytes(r.gfx[g.vb.data + off:g.vb.data + off + size])
                vb, offsets, vwords = vertex_buffer(old_vb, g.slots, m, colours)
                ib, nc, tris, refs = index_buffer(m)
                # the vertex format: part offsets and the count word
                fmt = g.format
                if fmt in formats and formats[fmt] != (len(m.pos), offsets):
                    raise SystemExit('two geometries share a vertex format but not a vertex count')
                formats[fmt] = (len(m.pos), offsets)
                for s, off in offsets.items():
                    struct.pack_into('<I', sys_, fmt + s * 4, off)
                old_flags = zdr.u32(sys_, fmt + 0x138)
                struct.pack_into('<I', sys_, fmt + 0x138, len(m.pos) << 10 | vwords << 4 | (old_flags & 0xF))
                # buffers: counts in 4-byte words
                struct.pack_into('<I', sys_, g.vb_at + 8, len(vb) // 4)
                struct.pack_into('<I', sys_, g.ib_at + 8, len(ib) // 4)
                struct.pack_into('<II', sys_, g.desc + 8, nc | tris << 16, refs << 8)
                struct.pack_into('<Q', sys_, g.at + 48, fnv64(vb + ib) & ~0xFF)
                old_len[g.vb.data] = g.vb.count * 4
                old_len[g.ib.data] = g.ib.count * 4
                for old, new in ((g.vb.data, vb), (g.ib.data, ib)):
                    if old in new_blob and new_blob[old] != new:
                        raise SystemExit('two geometries share a buffer')
                    new_blob[old] = new
                gb = m.bounds()
                boxes.append(gb)
                all_geom_boxes.append(gb)
                if part_shader is not None:
                    struct.pack_into('<H', sys_, r.sp(model.at + 32) + gi * 2, part_shader)
            # the model's boxes: all of it, then one per geometry
            ball = r.sp(model.at + 24)
            if ball is not None:
                lo = tuple(min(b[0][k] for b in boxes) for k in range(3))
                hi = tuple(max(b[1][k] for b in boxes) for k in range(3))
                write_box(sys_, ball, lo, hi)
                for gi, (blo, bhi) in enumerate(boxes):
                    write_box(sys_, ball + 32 * (gi + 1), blo, bhi)
    # the drawable's sphere and box
    points = [p for _, m in parts_of(lod_meshes[0], shader) for p in m.pos]
    lo = tuple(min(p[k] for p in points) for k in range(3))
    hi = tuple(max(p[k] for p in points) for k in range(3))
    centre = tuple((lo[k] + hi[k]) / 2 for k in range(3))
    radius = max(math.dist(p, centre) for p in points)
    struct.pack_into('<3ff3f', sys_, 32, *centre, radius, *lo)
    struct.pack_into('<3f', sys_, 64, *hi)
    dr_at = getattr(dr, 'at', 0)
    rebuild_visibility_table(r, dr_at, all_geom_boxes, lo, hi)
    update_drawable_bound(r, dr_at, lo, hi, centre, radius)
    if lod_dist:
        if len(lod_dist) > 4:
            raise SystemExit(f'{len(lod_dist)} level-of-detail distances: a drawable has four')
        for k, dist in enumerate(lod_dist):
            if zdr.u32(sys_, 112 + 4 * k) != 0:
                struct.pack_into('<f', sys_, 112 + 4 * k, dist)
    # lay the graphics part out again
    ptrs = [o for o in range(0, len(sys_) - 7, 8) if zdr.GFX <= zdr.u64(sys_, o) < zdr.GFX + len(r.gfx)]
    targets = sorted({zdr.u64(sys_, o) - zdr.GFX for o in ptrs})
    for t in targets:
        for old in new_blob:
            if old < t < old + old_len[old]:
                raise SystemExit(f'a pointer leads into the middle of a buffer at {t:#x}')
    gfx, placed = bytearray(), {}
    for k, t in enumerate(targets):
        gfx += bytes(-len(gfx) % 256)
        placed[t] = len(gfx)
        gfx += new_blob[t] if t in new_blob else r.gfx[t:targets[k + 1] if k + 1 < len(targets) else len(r.gfx)]
    for o in ptrs:
        struct.pack_into('<Q', sys_, o, zdr.GFX + placed[zdr.u64(sys_, o) - zdr.GFX])
    return rsc8.resource(sys_, gfx, sys_flags, gfx_flags)


def texture_records(r, shader_at):
    """{texture parameter name: its texture record (a system offset), or None
    when the slot is empty} for the shader at system offset `shader_at`."""
    S = r.sys
    info, tl = r.sp(shader_at + 32), r.sp(shader_at + 16)
    ntex = S[info + 1]
    out = {}
    for p in range(S[info + 4]):
        name, d = zdr.u32(S, info + 8 + p * 8), zdr.u32(S, info + 8 + p * 8 + 4)
        if d & 3 != 0:
            continue  # a number parameter
        n = d >> 2 & 255
        t = r.sp(tl + n * 8) if tl is not None and n < ntex else None
        out[name] = r.sp(t + 48) if t is not None else None
    return out


def copy_texture_keys(r, shader_list, count, from_shader, to_shader, names):
    """Points the slots `names` of shader `to_shader` at the textures of
    `from_shader`'s, in r.sys. Each shader keeps its own texture records; only
    a record's texture key (8 bytes at +8) and the check value before it (4
    bytes at -8) are copied. Returns [(name, old key, new key)]."""
    for i in (from_shader, to_shader):
        if not 0 <= i < count:
            raise SystemExit(f'the donor has no shader {i} (it has {count})')
    S = r.sys
    every = [texture_records(r, r.sp(shader_list + i * 8)) for i in range(count)]
    have, give = every[from_shader], every[to_shader]
    done = []
    for name in names:
        f, t = have.get(name), give.get(name)
        if f is None or t is None:
            raise SystemExit(f'texture slot {name:08X} is not filled in both shader {from_shader} and shader {to_shader}')
        if zdr.u32(S, f - 16) != zdr.u32(S, t - 16):
            raise SystemExit(f'texture slot {name:08X}: the two records are of different kinds')
        if any(t in recs.values() for i, recs in enumerate(every) if i != to_shader):
            raise SystemExit(f'texture slot {name:08X}: shader {to_shader} shares its record with another shader')
        old = zdr.u64(S, t + 8)
        S[t - 8:t - 4] = S[f - 8:f - 4]
        S[t + 8:t + 16] = S[f + 8:f + 16]
        done.append((name, old, zdr.u64(S, t + 8)))
    return done


def share_textures(data, from_shader, to_shader, names):
    """A written drawable (.zdr bytes, not compressed) whose shader
    `to_shader` draws with `from_shader`'s textures in the slots `names`."""
    magic, _, sys_flags, gfx_flags = struct.unpack_from('<4I', data, 0)
    sys_size = sys_flags & rsc8.SYSTEM_SIZE_MASK
    gfx_size = gfx_flags & rsc8.GRAPHICS_SIZE_MASK
    if magic != rsc8.MAGIC or len(data) != rsc8.HEADER_SIZE + sys_size + gfx_size:
        raise SystemExit('not a drawable as transplant() writes it')
    r = zdr.Resource(data[rsc8.HEADER_SIZE:], sys_size)
    dr = zdr.Drawable(r)
    copy_texture_keys(r, r.sp(dr.group + 16), dr.shader_count, from_shader, to_shader, names)
    return bytes(data[:rsc8.HEADER_SIZE]) + bytes(r.sys) + bytes(r.gfx)
