#!/usr/bin/env python3
"""Unit tests for scripts/stream-prop (pure Python stdlib unittest; no game files)."""

from __future__ import annotations

import math
import pathlib
import struct
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "stream-prop"))

import drawable_write  # noqa: E402
import map_types  # noqa: E402
import rsc8  # noqa: E402
from mesh import Mesh, obj_materials, read_obj  # noqa: E402
from rhash import joaat, mm3_64  # noqa: E402


class HashTests(unittest.TestCase):
    def test_known_prop(self):
        # both read from the game's own archetype file for this prop
        self.assertEqual(joaat("prop_am_camera_action_01a"), 0xFC6736B0)
        self.assertEqual(mm3_64("prop_am_camera_action_01a"), 0x450F449E3D93F610)

    def test_only_ascii_letters_fold(self):
        # the game and VISE lower A-Z only; other UTF-8 bytes stay as they are
        self.assertEqual(mm3_64("\u00c4CAM"), mm3_64("\u00c4cam"))
        self.assertNotEqual(mm3_64("\u00c4cam"), mm3_64("\u00e4cam"))
        self.assertEqual(joaat("\u00c4CAM"), joaat("\u00c4cam"))
        self.assertNotEqual(joaat("\u00c4cam"), joaat("\u00e4cam"))

    def test_case_and_slashes(self):
        self.assertEqual(mm3_64("Prop_AM_Camera_Action_01A"), mm3_64("prop_am_camera_action_01a"))
        self.assertEqual(mm3_64("a\\b"), mm3_64("a/b"))
        self.assertEqual(joaat("ABC"), joaat("abc"))

    def test_every_tail_length(self):
        # the 0..15 byte tails take different paths: all must differ and be 64-bit
        seen = {mm3_64("x" * n) for n in range(1, 40)}
        self.assertEqual(len(seen), 39)
        self.assertTrue(all(0 <= h < 1 << 64 for h in seen))


class ObjTests(unittest.TestCase):
    def _obj(self, text: str) -> pathlib.Path:
        d = pathlib.Path(tempfile.mkdtemp())
        p = d / "m.obj"
        p.write_text(text, encoding="utf-8")
        return p

    def test_quad_fans_and_faces_its_normal(self):
        m = read_obj(self._obj("v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nvn 0 0 1\nf 1//1 2//1 3//1 4//1\n"))
        self.assertEqual(len(m.tris), 2)
        for a, b, c in m.tris:
            u = [m.pos[b][k] - m.pos[a][k] for k in range(3)]
            v = [m.pos[c][k] - m.pos[a][k] for k in range(3)]
            self.assertGreater(u[0] * v[1] - u[1] * v[0], 0)  # cross product along +z

    def test_file_winding_is_kept(self):
        # OBJ faces are front-facing counter-clockwise: written clockwise, they face -z
        m = read_obj(self._obj("v 0 0 0\nv 0 1 0\nv 1 0 0\nf 1 2 3\n"))
        a, b, c = m.tris[0]
        u = [m.pos[b][k] - m.pos[a][k] for k in range(3)]
        v = [m.pos[c][k] - m.pos[a][k] for k in range(3)]
        self.assertLess(u[0] * v[1] - u[1] * v[0], 0)

    def test_flat_normal_without_vn(self):
        m = read_obj(self._obj("v 0 0 0\nv 0 1 0\nv 0 0 1\nf 1 2 3\n"))
        for v in m.tris[0]:
            self.assertAlmostEqual(m.nrm[v][0], 1.0)

    def test_palette_material_and_negative_indices(self):
        m = read_obj(self._obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl red\nf -3 -2 -1\n"), {"red": (0.9, 0.9)})
        self.assertEqual(len(m.tris), 1)
        self.assertTrue(all(uv == (0.9, 0.9) for uv in m.uv))

    def test_negative_uv_and_normal_references(self):
        m = read_obj(self._obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0.25 0.75\nvn 0 0 1\nf 1/-1/-1 2/-1/-1 3/-1/-1\n"))
        self.assertTrue(all(uv == (0.25, 0.25) for uv in m.uv))
        self.assertTrue(all(n == (0.0, 0.0, 1.0) for n in m.nrm))

    def test_the_same_relative_face_twice_is_two_faces(self):
        m = read_obj(self._obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\nf -3//1 -2//1 -1//1\n"
                               "v 5 0 0\nv 6 0 0\nv 5 1 0\nf -3//1 -2//1 -1//1\n"))
        self.assertEqual(len(m.tris), 2)
        self.assertTrue(all(m.pos[v][0] >= 5 for v in m.tris[1]))

    def test_faces_without_normals_keep_only_their_own_vertices(self):
        m = read_obj(self._obj("v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3\nf 1 3 4\n"))
        self.assertEqual(len(m.pos), 6)
        self.assertEqual(sorted(v for t in m.tris for v in t), list(range(6)))

    def test_a_reference_past_the_list_stops(self):
        with self.assertRaises(SystemExit):
            read_obj(self._obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 4\n"))

    TWO = ("v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\nf 1 2 3\nusemtl glass\nf 1 2 4\nf 1 3 4\n"
           "usemtl body\nf 2 3 4\nusemtl glass\nf 4 3 2\n")

    def test_materials_in_order(self):
        # faces before the first usemtl count as material None; each name once
        self.assertEqual(obj_materials(self._obj(self.TWO)), [None, "glass", "body"])

    def test_only_some_materials(self):
        p = self._obj(self.TWO)
        self.assertEqual(len(read_obj(p, only={"glass"}).tris), 3)
        self.assertEqual(len(read_obj(p, only={"body", None}).tris), 2)
        body = read_obj(p, {"body": (0.5, 0.5)}, only={"body"})
        self.assertTrue(all(uv == (0.5, 0.5) for uv in body.uv))


class PlaceTests(unittest.TestCase):
    """Which donor geometry draws each (shader, mesh) part."""
    # the stock action camera: geometries on shaders 0 (body), 1 (lens glass),
    # 2 (printed label, the same vertex parts as the body); shader 3 has the
    # same name as shader 0 but no geometry of its own
    SHADERS = [0, 1, 2]
    NAMES = [0xBCF03FC1, 0xFD9F54F8, 0xE0B4C573, 0xBCF03FC1]

    def test_parts_go_to_their_shaders_geometry(self):
        got = drawable_write.place([(1, "lens"), (0, "body")], self.SHADERS, self.NAMES)
        self.assertEqual(got, {0: (0, "body"), 1: (1, "lens")})

    def test_a_shader_without_geometry_takes_a_free_one_of_its_name(self):
        got = drawable_write.place([(3, "palette"), (1, "lens")], self.SHADERS, self.NAMES)
        self.assertEqual(got, {0: (3, "palette"), 1: (1, "lens")})

    def test_never_a_geometry_of_another_shader(self):
        # the label geometry has the body's vertex parts, but the game does not
        # draw a body there: no room is an error, not the label geometry
        with self.assertRaises(SystemExit):
            drawable_write.place([(0, "body"), (3, "palette")], self.SHADERS, self.NAMES)

    def test_no_such_shader(self):
        with self.assertRaises(SystemExit):
            drawable_write.place([(7, "a")], self.SHADERS, self.NAMES)

    def test_a_bare_mesh_is_one_part(self):
        self.assertEqual(drawable_write.parts_of("m", 3), [(3, "m")])
        self.assertEqual(drawable_write.parts_of([(1, "a")], 3), [(1, "a")])


def synthetic_shaders(keys):
    """A system part with one shader per entry of `keys` ({texture parameter
    name: texture key}) and the list of them at 0: (Resource, list offset)."""
    sys_ = bytearray(0x400 * (len(keys) + 1))
    ptr = lambda at, to: struct.pack_into("<Q", sys_, at, drawable_write.zdr.SYS + to)
    for i, slots in enumerate(keys):
        base = 0x400 * (i + 1)
        shader, info, texlist = base, base + 0x40, base + 0x100
        ptr(i * 8, shader)
        ptr(shader + 16, texlist)
        ptr(shader + 32, info)
        sys_[info + 1] = len(slots)  # textures
        sys_[info + 4] = len(slots) + 1  # parameters: the textures and one number
        for n, (name, key) in enumerate(slots.items()):
            struct.pack_into("<II", sys_, info + 8 + n * 8, name, n << 2)
            texture = base + 0x200 + n * 0x80
            record = texture + 0x50
            ptr(texlist + n * 8, texture)
            ptr(texture + 48, record)
            struct.pack_into("<I", sys_, record - 16, 6)  # the record's kind
            struct.pack_into("<I", sys_, record - 8, key & 0xFFFF)  # its check value
            struct.pack_into("<Q", sys_, record + 8, key)
        struct.pack_into("<II", sys_, info + 8 + len(slots) * 8, 0x12345678, 1)  # a number parameter
    return drawable_write.zdr.Resource(bytes(sys_), len(sys_)), 0


class ShareTexturesTests(unittest.TestCase):
    D, S, T = drawable_write.DIFFUSE_TEX, drawable_write.SPECULAR_TEX, 0x2C8D7182

    def records(self, r, i):
        return drawable_write.texture_records(r, r.sp(i * 8))

    def test_slots_point_at_the_other_shaders_textures(self):
        r, lst = synthetic_shaders([{self.D: 0xA0, self.S: 0xA1, self.T: 0xA2}, {self.D: 0xB0, self.S: 0xB1, self.T: 0xB2}])
        done = drawable_write.copy_texture_keys(r, lst, 2, 1, 0, [self.D, self.S])
        self.assertEqual([(n, o, k) for n, o, k in done], [(self.D, 0xA0, 0xB0), (self.S, 0xA1, 0xB1)])
        body, chart = self.records(r, 0), self.records(r, 1)
        u32, u64 = drawable_write.zdr.u32, drawable_write.zdr.u64
        self.assertEqual(u64(r.sys, body[self.D] + 8), 0xB0)
        self.assertEqual(u32(r.sys, body[self.D] - 8), 0xB0)
        self.assertEqual(u64(r.sys, body[self.T] + 8), 0xA2, "other slots keep their textures")
        self.assertNotEqual(body[self.D], chart[self.D], "each shader keeps its own record")
        self.assertEqual(u64(r.sys, chart[self.D] + 8), 0xB0)

    def test_an_empty_or_missing_slot_stops(self):
        r, lst = synthetic_shaders([{self.D: 0xA0}, {self.D: 0xB0, self.S: 0xB1}])
        with self.assertRaises(SystemExit):
            drawable_write.copy_texture_keys(r, lst, 2, 1, 0, [self.S])
        with self.assertRaises(SystemExit):
            drawable_write.copy_texture_keys(r, lst, 2, 1, 2, [self.D])


def decode_index_buffer(data: bytes):
    """The triangles (global vertex numbers) an index buffer draws, and its clusters."""
    head, tris, refs = struct.unpack_from("<3I", data, 0)
    n = head & 0x7FFFFFFF
    table = [struct.unpack_from("<4I", data, 12 + i * 16) for i in range(n)]
    tri_at = 12 + n * 16
    ref_at = tri_at + tris * 4
    words = struct.unpack_from(f"<{tris}I", data, tri_at)
    ref_list = struct.unpack_from(f"<{refs}H", data, ref_at)
    out, clusters = [], []
    for ci, (counts, starts, _a, _b) in enumerate(table):
        nr, nt = (counts & 0x7F) + 1, ((counts >> 7) & 0x7F) + 1
        fr, ft = starts & 0xFFFF, starts >> 16
        clusters.append((nr, nt))
        for w in words[ft:ft + nt]:
            assert w >> 21 == ci
            out.append(tuple(ref_list[fr + ((w >> s) & 0x7F)] for s in (0, 7, 14)))
    return out, clusters, table


class IndexBufferTests(unittest.TestCase):
    def _grid(self, side: int) -> Mesh:
        m = Mesh()
        for y in range(side + 1):
            for x in range(side + 1):
                m.vert((x * 0.01, y * 0.01, 0.0), (0, 0, 1), (0, 0))
        for y in range(side):
            for x in range(side):
                a = y * (side + 1) + x
                m.tri(a, a + 1, a + side + 2, (0, 0, 1))
                m.tri(a, a + side + 2, a + side + 1, (0, 0, 1))
        return m

    def test_a_part_too_far_out_stops(self):
        m = self._grid(2)
        m.pos = [(x + 130.0, y, z) for x, y, z in m.pos]  # cluster centres are stored within 128 m
        with self.assertRaises(SystemExit):
            drawable_write.index_buffer(m)

    def test_round_trip_and_cluster_limits(self):
        m = self._grid(20)  # 800 triangles, 441 vertices
        data, nc, nt, nr = drawable_write.index_buffer(m)
        self.assertEqual(len(data) % 4, 0)
        got, clusters, _ = decode_index_buffer(data)
        self.assertEqual(got, [tuple(t) for t in m.tris])
        self.assertEqual(nc, len(clusters))
        self.assertGreater(nc, 1)
        for refs, tris in clusters:
            self.assertLessEqual(refs, drawable_write.CLUSTER_VERTS)
            self.assertLessEqual(tris, drawable_write.CLUSTER_TRIS)

    def test_cluster_sphere_holds_its_vertices(self):
        m = self._grid(12)
        data, *_ = drawable_write.index_buffer(m)
        tris, clusters, table = decode_index_buffer(data)
        start = 0
        for (nr, nt), (counts, _s, a, b) in zip(clusters, table):
            radius = struct.unpack("<e", struct.pack("<H", counts >> 16))[0]
            mid = [((a & 0xFFF) - 2048 + 0.5) / 16, (((a >> 12) & 0xFFF) - 2048 + 0.5) / 16, ((b & 0xFFF) - 2048 + 0.5) / 16]
            for t in tris[start:start + nt]:
                for v in t:
                    self.assertLessEqual(math.dist(m.pos[v], mid), radius + 1e-6)
            start += nt


class NormalTests(unittest.TestCase):
    def test_octahedral_round_trip(self):
        for n in [(0, 0, 1), (0, 0, -1), (1, 0, 0), (0, -1, 0), (0.6, 0.0, -0.8), (-0.48, 0.6, 0.64)]:
            w = drawable_write.octahedral(n)
            x, y = (w & 0x3FF) / 1023 * 2 - 1, ((w >> 10) & 0x3FF) / 1023 * 2 - 1
            z = 1 - abs(x) - abs(y)
            if z < 0:
                x, y = (1 - abs(y)) * math.copysign(1, x), (1 - abs(x)) * math.copysign(1, y)
            ln = math.sqrt(x * x + y * y + z * z)
            self.assertGreater((x * n[0] + y * n[1] + z * n[2]) / ln, 0.999)
            self.assertEqual(w >> 20, 0x800)


def meta_names(fields):
    return [(map_types.meta_hash(n), off, kind) for n, off, kind in fields]


def synthetic_map_types(names):
    """A tiny GTA VI meta resource (system part): CMapTypes with an archetype
    pointer list of CBaseArchetypeDef items named `names`."""
    base = map_types.BASE
    arch_fields = meta_names([("name", 120, 74), ("assetName", 136, 74), ("guid", 160, 23), ("id", 168, 8)])
    root_fields = meta_names([("archetypes", 24, 82)])
    out = bytearray(0x60)
    out[0x10:0x18] = map_types.GTA6_TAG

    def put(data: bytes) -> int:
        at = len(out)
        out.extend(data)
        out.extend(bytes(-len(out) % 16))
        return at

    items = bytearray()
    for n in names:
        it = bytearray(184)
        struct.pack_into("<Q", it, 8, mm3_64(n))
        struct.pack_into("<Q", it, 32, mm3_64(n))
        struct.pack_into("<I", it, 120, joaat(n))
        struct.pack_into("<I", it, 136, joaat(n))
        items += it
    items_at = put(bytes(items))
    ptrs = b"".join(struct.pack("<Q", 1 | (i * 184) << 20) for i in range(len(names)))
    ptrs_at = put(ptrs)
    root = bytearray(80)
    struct.pack_into("<QHH", root, 24, 2, len(names), len(names))  # block 2, offset 0
    root_at = put(bytes(root))
    entries = []
    for fields in (arch_fields, root_fields):
        e = b"".join(struct.pack("<IiB3xI", h, off, kind, 0) for h, off, kind in fields)
        entries.append(put(e))
    structs = bytearray()
    for name, size, ep, fields in (("CBaseArchetypeDef", 184, entries[0], arch_fields), ("CMapTypes", 80, entries[1], root_fields)):
        s = bytearray(32)
        struct.pack_into("<I", s, 0, map_types.meta_hash(name))
        struct.pack_into("<Q", s, 0x10, base + ep)
        struct.pack_into("<I", s, 0x18, size)
        struct.pack_into("<H", s, 0x1E, len(fields))
        structs += s
    structs_at = put(bytes(structs))
    blocks = b"".join(struct.pack("<IIQ", map_types.meta_hash(n), ln, base + at) for n, ln, at in (
        ("CBaseArchetypeDef", len(items), items_at), ("ptrs", len(ptrs), ptrs_at), ("CMapTypes", 80, root_at)))
    blocks = bytearray(blocks)
    struct.pack_into("<I", blocks, 16, 7)  # Meta primitive packed-pointer block
    blocks_at = put(blocks)
    struct.pack_into("<I", out, 0x20, 3)
    struct.pack_into("<QQQ", out, 0x28, base + structs_at, base, base + blocks_at)
    struct.pack_into("<HHH", out, 0x48, 2, 0, 3)
    return bytes(out)


class MapTypesTests(unittest.TestCase):
    def test_one_archetype_renamed(self):
        donor = synthetic_map_types(["prop_a", "prop_b", "prop_c"])
        out = map_types.make(donor, "prop_b", "my_prop")
        m = map_types.Meta(out)
        root = m.blocks[m.root_block - 1][2]
        arr = root + 24
        self.assertEqual(m.u16(arr + 8), 1)
        at = m.where(m.u64(m.where(m.u64(arr))))
        self.assertEqual(m.u32(at + 120), joaat("my_prop"))
        self.assertEqual(m.u32(at + 136), joaat("my_prop"))
        self.assertEqual(m.u64(at + 8), mm3_64("my_prop"))
        self.assertEqual(m.u64(at + 32), mm3_64("my_prop"))
        self.assertNotEqual(m.u64(at + 160), 0)
        self.assertEqual(at, m.blocks[0][2] + 184)  # prop_b's own item, now first in the list
        self.assertEqual(len(out), len(donor))

    def test_added_to_the_stock_list(self):
        donor = synthetic_map_types(["prop_a", "prop_b", "prop_c"])
        before = map_types.Meta(donor)
        _arr0, old = map_types._archetypes(before)
        out = map_types.add(donor, "prop_b", "my_prop")
        m = map_types.Meta(out)
        arr, ptrs = map_types._archetypes(m)
        self.assertEqual(len(ptrs), 4)
        self.assertEqual(m.u16(arr + 10), 4)
        self.assertEqual(ptrs[:3], old)
        for p in old:  # the stock archetypes read the same through their pointers
            self.assertEqual(m.s[m.where(p):m.where(p) + 184], before.s[before.where(p):before.where(p) + 184])
        at = m.where(ptrs[3])
        self.assertEqual(m.blocks[0][1], 4 * 184)
        self.assertEqual(at, m.blocks[0][2] + 3 * 184)
        self.assertEqual(m.blocks[0][2] % 16, 0)
        self.assertEqual(m.blocks[1][1], (3 + 4) * 8)
        self.assertEqual(m.where(m.u64(arr)), m.blocks[1][2] + 3 * 8)
        for offset in range(0, m.blocks[1][1], 8):
            packed = m.u64(m.blocks[1][2] + offset)
            self.assertIn(m.where(packed), range(m.blocks[0][2], m.blocks[0][2] + m.blocks[0][1], 184))
        self.assertEqual(m.u32(at + 120), joaat("my_prop"))
        self.assertEqual(m.u64(at + 8), mm3_64("my_prop"))
        self.assertEqual(m.u64(at + 160), mm3_64("vise-addon:my_prop"))
        self.assertEqual(len(m.blocks), len(before.blocks))
        self.assertEqual(len(out) % 16, 0)
        with self.assertRaises(SystemExit):
            map_types.add(out, "prop_b", "my_prop")

    def test_archetype_growth_keeps_typed_fixups_outside_pointer_block(self):
        names = [f"prop_{i}" for i in range(295)]
        donor = map_types.Meta(synthetic_map_types(names))
        # Like the stock donor, the selected archetype has an extension array
        # pointing into the same primitive pointer block as the archetype list.
        _, ptrs = map_types._archetypes(donor)
        struct.pack_into("<QHH", donor.s, donor.where(ptrs[22]) + 144, 2 | (10 * 8) << 20, 2, 2)

        m = map_types.Meta(map_types.add(donor.s, names[22], "my_prop"))
        arr, added = map_types._archetypes(m)
        _, size, start = m.blocks[0]
        _, _, pointers = m.blocks[1]
        for at in range(start, start + size, 184):
            # The engine fixes this field once for every record in the block.
            self.assertLessEqual(at + 144 + 16, pointers)
            extension_list = m.u64(at + 144)
            if extension_list:
                self.assertEqual(m.where(extension_list), pointers + 10 * 8)
        self.assertEqual(added[:295], ptrs)
        self.assertEqual(m.where(added[-1]), start + 295 * 184)
        self.assertEqual(m.where(m.u64(arr)), pointers + 295 * 8)

    def test_packed_pointer_checks_full_block_and_offset_fields(self):
        m = map_types.Meta(synthetic_map_types(["prop_a"]))
        self.assertEqual(m.where((0xAB << 56) | 1), m.blocks[0][2])
        with self.assertRaisesRegex(ValueError, "block 4097"):
            m.where(0x1001)
        with self.assertRaisesRegex(ValueError, "past block 1"):
            m.where(1 | (1 << 40))
        with self.assertRaisesRegex(ValueError, "past block 2"):
            m.where(2, 16)

    def test_unknown_donor_refused(self):
        with self.assertRaises(SystemExit):
            map_types.make(synthetic_map_types(["prop_a"]), "prop_x", "my_prop")

    def test_resource_header(self):
        r = map_types.resource(bytes(32), 0x000B0000, 0x3)
        self.assertEqual(struct.unpack_from("<4I", r), (0x38435352, 0x1F03, 32, 0x3))

    def test_large_stock_resource_uses_padded_system_size(self):
        donor = synthetic_map_types(["prop_a", "prop_b"]).ljust(0xB0000, b"\0")
        system = map_types.add(donor, "prop_a", "my_prop")
        wrapped = map_types.resource(system, 0xB0000, 3)
        self.assertEqual(struct.unpack_from("<4I", wrapped), (rsc8.MAGIC, 0x1F03, 0xC0000, 3))
        self.assertEqual(wrapped[16:16 + len(system)], system)
        self.assertEqual(wrapped[16 + len(system):], bytes(0xC0000 - len(system)))
        m = map_types.Meta(wrapped[16:])
        self.assertEqual(m.u32(m.where(map_types._archetypes(m)[1][-1]) + 120), joaat("my_prop"))


class ResourceTests(unittest.TestCase):
    def test_sections_are_padded_independently_and_metadata_bits_survive(self):
        for size, padded in ((0, 0), (17, 32), (0xFFF0, 0xFFF0), (0x10000, 0x10000),
                             (0x10001, 0x20000), (0x20000, 0x20000), (2231088, 0x230000)):
            for large_system in (False, True):
                with self.subTest(size=size, system=large_system):
                    large, small = b"L" * size, b"S" * 17
                    system, graphics = (large, small) if large_system else (small, large)
                    sys_size, gfx_size = (padded, 32) if large_system else (32, padded)
                    r = rsc8.resource(system, graphics, 0x8000000B, 1)
                    self.assertEqual(struct.unpack_from("<4I", r),
                                     (rsc8.MAGIC, 0x1FB1, 0x8000000B | sys_size, gfx_size | 1))
                    self.assertEqual(r[16:16 + sys_size], system.ljust(sys_size, b"\0"))
                    self.assertEqual(r[16 + sys_size:], graphics.ljust(gfx_size, b"\0"))

    def test_drawable_graphics_relocation_survives_section_padding(self):
        sys_ = bytearray(256)
        graphics = b"A" * 0x10010 + b"B" * 16
        gfx_base = drawable_write.zdr.GFX
        struct.pack_into("<QQ", sys_, 0, gfx_base, gfx_base + 0x10010)
        with patch.object(drawable_write.zdr, "Drawable", return_value=SimpleNamespace(lods=[None] * 4)):
            r = drawable_write.transplant(sys_ + graphics, 0x10B, len(graphics) | 1,
                                          [SimpleNamespace(pos=[(0, 0, 0)])], 0, [])
        self.assertEqual(struct.unpack_from("<4I", r), (rsc8.MAGIC, 0x1FB1, 0x10B, 0x20001))
        self.assertEqual(struct.unpack_from("<QQ", r, 16), (gfx_base, gfx_base + 0x10100))
        self.assertEqual(r[16 + 256:16 + 256 + 0x10010], b"A" * 0x10010)
        self.assertEqual(r[16 + 256 + 0x10100:16 + 256 + 0x10110], b"B" * 16)
        self.assertEqual(r[16 + 256 + 0x10110:], bytes(0x20000 - 0x10110))

    def test_transplant_rebuilds_visibility_boxes_and_expands_bound_for_large_mesh(self):
        """Issue #757: a large replacement mesh transplanted onto a small donor must
        update both the +0xB0 visibility box table and the +0xC8 bound outer box
        without zeroing collision flags."""
        samples_dir = REPO_ROOT / "scripts" / "stream-prop" / "samples"
        sys.path.insert(0, str(samples_dir))
        import make_sample_donor  # noqa: E402

        raw_donor, (sys_flags, gfx_flags) = make_sample_donor.build_sample_donor_dr()
        sys_size = sys_flags & rsc8.SYSTEM_SIZE_MASK
        sys_ = bytearray(raw_donor[:sys_size])
        gfx_ = raw_donor[sys_size:]

        def alloc(size: int) -> int:
            pad = -len(sys_) % 16
            if pad:
                sys_.extend(bytes(pad))
            at = len(sys_)
            sys_.extend(bytes(size))
            return at

        # Populate a tiny donor +0xB0 visibility table (5 atArrays: 4th list = 2 <HH ranges,
        # 5th list = 3 80-byte boxes around the 8 cm donor).
        vis_at = alloc(5 * 16)
        ranges_at = alloc(2 * 4)
        boxes_at = alloc(3 * 80)
        struct.pack_into("<Q", sys_, 0xB0, drawable_write.zdr.SYS + vis_at)
        struct.pack_into("<QHH", sys_, vis_at + 3 * 16, drawable_write.zdr.SYS + ranges_at, 2, 2)
        struct.pack_into("<QHH", sys_, vis_at + 4 * 16, drawable_write.zdr.SYS + boxes_at, 3, 3)
        struct.pack_into("<2H2H", sys_, ranges_at, 0, 1, 2, 2)
        for bi in range(3):
            drawable_write._write_vis_box80(sys_, boxes_at + bi * 80, (-0.04, -0.04, 0.0), (0.04, 0.04, 0.08))

        # Populate a tiny donor +0xC8 composite bound with outer box at +0x20 (max) / +0x30 (min)
        # and non-zero flags that must be preserved.
        bnd_at = alloc(0xB0)
        flags_at = alloc(16)
        struct.pack_into("<Q", sys_, 0xC8, drawable_write.zdr.SYS + bnd_at)
        sys_[bnd_at + 0x10] = 10  # phBoundComposite
        sys_[bnd_at + 0x11] = 0x5A  # non-zero header flags
        struct.pack_into("<f", sys_, bnd_at + 0x14, 0.07)
        struct.pack_into("<4f", sys_, bnd_at + 0x20, 0.04, 0.04, 0.08, 1.0)
        struct.pack_into("<4f", sys_, bnd_at + 0x30, -0.04, -0.04, 0.0, 2.0)
        struct.pack_into("<3f", sys_, bnd_at + 0x40, 0.0, 0.0, 0.04)
        struct.pack_into("<Q", sys_, bnd_at + 0x90, drawable_write.zdr.SYS + flags_at)
        struct.pack_into("<4I", sys_, flags_at, 0x00000001, 0x00000002, 0x00000004, 0x00000008)

        new_sys_size = len(sys_)
        new_sys_flags = new_sys_size | (sys_flags & ~rsc8.SYSTEM_SIZE_MASK)

        # Build a 20 m x 14 m x 10 m replacement mesh (much larger than the 8 cm donor).
        big = Mesh()
        v0 = big.vert((-10.0, -4.0, 0.0), (0.0, 0.0, 1.0), (0.0, 0.0))
        v1 = big.vert((10.0, -4.0, 0.0), (0.0, 0.0, 1.0), (1.0, 0.0))
        v2 = big.vert((10.0, 10.0, 10.0), (0.0, 0.0, 1.0), (1.0, 1.0))
        v3 = big.vert((-10.0, 10.0, 10.0), (0.0, 0.0, 1.0), (0.0, 1.0))
        big.tri(v0, v1, v2, (0.0, 0.0, 1.0))
        big.tri(v0, v2, v3, (0.0, 0.0, 1.0))

        out = drawable_write.transplant(bytes(sys_) + gfx_, new_sys_flags, gfx_flags, [big], 0, [])
        _, _, out_sf, _out_gf = struct.unpack_from("<4I", out, 0)
        out_sys = out[rsc8.HEADER_SIZE:rsc8.HEADER_SIZE + (out_sf & rsc8.SYSTEM_SIZE_MASK)]

        # 1. +0xB0 fourth list updated to 1 box per geometry; fifth list boxes cover the 20 m mesh with identity axes.
        self.assertEqual(struct.unpack_from("<2H2H", out_sys, ranges_at), (0, 0, 1, 1))
        b0 = struct.unpack_from("<20f", out_sys, boxes_at)
        self.assertEqual(b0[0:3], (-10.0, -4.0, 0.0))
        self.assertEqual(b0[4:7], (10.0, 10.0, 10.0))
        self.assertEqual(b0[8:11], (1.0, 0.0, 0.0))
        self.assertEqual(b0[12:15], (0.0, 1.0, 0.0))
        self.assertEqual(b0[16:19], (0.0, 0.0, 1.0))
        # Leftover box 2 also updated to the full mesh bounds (no stale 8 cm box).
        b2 = struct.unpack_from("<20f", out_sys, boxes_at + 2 * 80)
        self.assertEqual(b2[0:3], (-10.0, -4.0, 0.0))
        self.assertEqual(b2[4:7], (10.0, 10.0, 10.0))

        # 2. +0xC8 bound outer box expanded to cover the 20 m mesh while preserving non-zero flags and w components.
        out_hi = struct.unpack_from("<4f", out_sys, bnd_at + 0x20)
        out_lo = struct.unpack_from("<4f", out_sys, bnd_at + 0x30)
        self.assertEqual(out_hi[:3], (10.0, 10.0, 10.0))
        self.assertEqual(out_lo[:3], (-10.0, -4.0, 0.0))
        self.assertEqual(out_hi[3], 1.0)
        self.assertEqual(out_lo[3], 2.0)
        self.assertGreater(drawable_write.zdr.f32(out_sys, bnd_at + 0x14), 10.0)
        self.assertEqual(out_sys[bnd_at + 0x10], 10)
        self.assertEqual(out_sys[bnd_at + 0x11], 0x5A)
        self.assertEqual(struct.unpack_from("<4I", out_sys, flags_at), (1, 2, 4, 8))


if __name__ == "__main__":
    unittest.main()
