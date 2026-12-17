"""Makes a prop model for GTA VI 1.0.2.1 from a Wavefront OBJ, for vise-vfs.

    py -I stream_prop.py --obj my_cam.obj --name my_cam --out <runner>/mods/stream \\
        --donor-dr Prop_Am_Camera_Action_01a.#dr --donor-typ am_electronics.#typ \\
        --palette body=4,1 lens=0,3 ...

writes addon/my_cam.zdr (the drawable) and addon/my_cam.ztyp (an archetype
file naming my_cam a model) under --out, so scripts can spawn it by name
(VISE::_CREATE_OBJECT with vise.mm3_64("my_cam")). vise-vfs registers both files
and requests the add-on archetype file on the title thread.

    --stock-typ writes the archetype into a copy of the donor's archetype file
                instead (<file>.ztyp in --out, standing in for the stock file
                when the game loads it). Two mods doing this to the same file
                replace each other.
    --replace   writes <donor model>.zdr only: every object of that stock model
                shows the new mesh instead (no new name, no archetype file).
    --lod-obj   lighter versions of the model for the farther levels of detail,
                nearest first (same axes and materials); without it every level
                draws --obj, which is fine for a small model.

The model is built on a stock prop (the donor) that you extract from your own
game with OpenRAGE; nothing of the game is shipped with this tool. The donor's
shaders and textures stay, and each OBJ material picks its look from them:

    --palette  material=column,row   a flat matte colour: one of the 5 x 5
                                     swatches of the default donor's colour chart
                                     (the textures of its shader 3, which draws
                                     nothing); drawn by the donor's body shader
                                     (shader 0), set to draw with that chart and
                                     its rough finish
    --spot     material=u,v@shader   one spot (0-1 across the picture) of the
                                     textures of that donor shader: its colour,
                                     gloss and metal there, e.g. a patch of
                                     plain plastic or glass
    --textured material@shader       the OBJ's own texture coordinates on that
                                     donor shader (e.g. its lens glass)

Other materials use their own texture coordinates on --shader. Materials on
different shaders become different geometries of the donor, so there can be as
many as the donor has, and each only in a geometry the donor drew with that
shader. With --palette, every material on the body shader needs a swatch (that
shader then draws the chart). See docs/custom-props.md.

OBJ axes: metres, +z up, +y the prop's front, origin where the model stands.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import drawable_write  # noqa: E402
import map_types  # noqa: E402
import rsc8  # noqa: E402
import zdr  # noqa: E402
from mesh import obj_materials, read_obj  # noqa: E402
from rhash import mm3_64  # noqa: E402

# The default donor: a small action camera (6 x 8 x 8 cm) in
# levels.rpf/levels/americas/props/electronics/am_electronics.rpf, with the
# archetype file am_electronics_metadata.rpf/am_electronics.#typ.
DEFAULT_MODEL = 'prop_am_camera_action_01a'
DEFAULT_DR_FLAGS = (0x00005DAB, 0x00011D71)
DEFAULT_TYP_FLAGS = (0x000B0000, 0x00000003)
PALETTE_SHADER = 3  # the shader with the colour chart (no geometry draws with it)
PALETTE_SIDE = 5


def body_shader(donor, sys_flags):
    """The shader that draws palette materials: the first one a geometry of the
    donor's nearest level of detail is drawn with that has the palette shader's
    name (the same shader with other textures)."""
    dr = zdr.Drawable(zdr.Resource(donor, sys_flags & rsc8.SYSTEM_SIZE_MASK))
    names = dr.shader_names
    if len(names) <= PALETTE_SHADER:
        raise SystemExit(f'the donor has no shader {PALETTE_SHADER} with a colour chart')
    for model in dr.lods[0] or []:
        for sh in model.shaders:
            if sh != PALETTE_SHADER and sh < len(names) and names[sh] == names[PALETTE_SHADER]:
                return sh
    raise SystemExit(f'no geometry of the donor is drawn with a shader like its shader {PALETTE_SHADER}')


def flags(text):
    a, b = (int(x, 0) for x in text.split(','))
    return a, b


def typ_stem(path):
    """The stock file's name: am_electronics.#typ -> am_electronics."""
    base = os.path.basename(path)
    for ext in ('.#typ', '.ytyp', '.ztyp'):
        if base.lower().endswith(ext):
            return base[:-len(ext)]
    return os.path.splitext(base)[0]


def write(path, data, what):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)
    print(f'{path}: {what}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--obj', required=True, help='the model (Wavefront OBJ: v, vt, vn, f, usemtl)')
    ap.add_argument('--name', help='the new model name (not with --replace)')
    ap.add_argument('--out', required=True, help='the stream folder: <runner>/mods/stream')
    ap.add_argument('--donor-dr', required=True, help='the donor drawable as `openrage extract` writes it')
    ap.add_argument('--dr-flags', type=flags, default=DEFAULT_DR_FLAGS,
                    help='its resource flags from `openrage info` (system,graphics); default: the default donor\'s')
    ap.add_argument('--donor-typ', help='the archetype file the donor is in, as `openrage extract` writes it')
    ap.add_argument('--typ-flags', type=flags, default=DEFAULT_TYP_FLAGS, help='its resource flags (system,graphics)')
    ap.add_argument('--donor-model', default=DEFAULT_MODEL, help=f'the donor model name (default {DEFAULT_MODEL})')
    ap.add_argument('--palette', nargs='*', default=[], metavar='MATERIAL=COL,ROW',
                    help='colour an OBJ material with a palette swatch (columns and rows 0-4)')
    ap.add_argument('--spot', nargs='*', default=[], metavar='MATERIAL=U,V@SHADER',
                    help='give an OBJ material one spot (0-1 across) of the textures of a donor shader')
    ap.add_argument('--textured', nargs='*', default=[], metavar='MATERIAL@SHADER',
                    help='draw an OBJ material with its own texture coordinates on a donor shader')
    ap.add_argument('--shader', type=int, default=0,
                    help='the donor shader of materials not named (default 0)')
    ap.add_argument('--lod-obj', nargs='*', default=[], metavar='OBJ',
                    help='lighter models for the farther levels of detail, nearest first')
    ap.add_argument('--lod-dist', default='8,16,32,9998', help='level-of-detail distances in metres')
    ap.add_argument('--stock-typ', action='store_true', help='add the archetype to a copy of the donor\'s archetype file')
    ap.add_argument('--replace', action='store_true', help='stand in for the donor model instead of a new name')
    a = ap.parse_args()

    if a.replace == bool(a.name):
        raise SystemExit('give --name for a new model, or --replace to stand in for the donor')
    if a.name and not a.donor_typ:
        raise SystemExit('a new model name needs --donor-typ (the archetype file the donor is in)')
    if a.replace and a.stock_typ:
        raise SystemExit('--stock-typ is for a new model name, not with --replace')
    pal = {}
    for item in a.palette:
        name, cr = item.split('=')
        c, r = (int(x) for x in cr.split(','))
        if not (0 <= c < PALETTE_SIDE and 0 <= r < PALETTE_SIDE):
            raise SystemExit(f'palette swatch {cr} is outside 0-{PALETTE_SIDE - 1}')
        pal[name] = ((c + 0.5) / PALETTE_SIDE, (r + 0.5) / PALETTE_SIDE)
    donor = open(a.donor_dr, 'rb').read()
    body = body_shader(donor, a.dr_flags[0]) if pal else None
    shader = a.shader
    look = {name: (uv, body) for name, uv in pal.items()}  # material: (fixed uv or None, shader)
    for item in a.spot:
        name, rest = item.split('=')
        uv, sh = rest.split('@')
        look[name] = (tuple(float(x) for x in uv.split(',')), int(sh))
    for item in a.textured:
        name, sh = item.split('@')
        look[name] = (None, int(sh))
    dist = [float(x) for x in a.lod_dist.split(',')] if a.lod_dist else None
    if dist is not None and (len(dist) > 4 or any(not d > 0 for d in dist)):
        raise SystemExit('--lod-dist takes up to four distances in metres, each above 0')

    def parts(path):
        """The OBJ's faces by the donor shader that draws them: [(shader, mesh)]."""
        by_shader = {}
        for name in obj_materials(path):
            by_shader.setdefault(look.get(name, (None, shader))[1], set()).add(name)
        if body is not None:
            own = sorted(n for n in by_shader.get(body, ()) if n not in pal)
            if own:
                raise SystemExit(f'{path}: {", ".join(own)} would draw on shader {body}, which draws the colour chart '
                                 'with --palette: give each a swatch, or put it on another shader (--spot, --textured, --shader)')
        fixed = {name: uv for name, (uv, _) in look.items() if uv is not None}
        out = [(sh, read_obj(path, fixed, only=names)) for sh, names in sorted(by_shader.items())]
        out = [(sh, m) for sh, m in out if m.tris]
        if not out:
            raise SystemExit(f'{path} has no faces')
        return out

    meshes = [parts(path) for path in [a.obj] + a.lod_obj]
    out = drawable_write.transplant(donor, a.dr_flags[0], a.dr_flags[1], meshes, shader, dist)
    if body is not None:
        # the body shader draws the colour chart with the chart's own rough finish
        out = drawable_write.share_textures(out, PALETTE_SHADER, body,
                                            [drawable_write.DIFFUSE_TEX, drawable_write.SPECULAR_TEX])
    count = lambda lod: f'{sum(len(m.pos) for _, m in lod)} vertices and {sum(len(m.tris) for _, m in lod)} triangles on {len(lod)} shader(s)'
    shape = f'{len(out)} bytes, ' + ', then '.join(count(lod) for lod in meshes)
    if a.replace:
        write(os.path.join(a.out, a.donor_model + '.zdr'), out, shape)
        return
    # both files made before either is written: a bad archetype file leaves the old pair
    donor_typ = open(a.donor_typ, 'rb').read()
    if a.stock_typ:
        typ = map_types.add(donor_typ, a.donor_model, a.name)
        path = os.path.join(a.out, typ_stem(a.donor_typ) + '.ztyp')
    else:
        typ = map_types.make(donor_typ, a.donor_model, a.name)
        path = os.path.join(a.out, 'addon', a.name + '.ztyp')
    typ_res = map_types.resource(typ, a.typ_flags[0], a.typ_flags[1])
    write(os.path.join(a.out, 'addon', a.name + '.zdr'), out, shape)
    write(path, typ_res, f'model {a.name} (vise.mm3_64 = 0x{mm3_64(a.name):016X}), from {a.donor_model}')


if __name__ == '__main__':
    main()
