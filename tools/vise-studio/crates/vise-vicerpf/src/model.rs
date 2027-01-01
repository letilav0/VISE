//! Models: drawables (`.zdr`), drawable dictionaries (`.zdd`) and fragments (`.zft`) to glTF binary
//! (`.glb`), with their diffuse textures from the package's texture stores (`data/ttdb/**/*.ttpf`),
//! where a texture the stores lack under its own hash is looked up through the duplicates tables.
//!
//! What is read (docs/FORMAT.md, "Models", has the layouts):
//! - drawables: pointer to the shader group at +0x10, the high-detail model list at +0x50; found by
//!   that shape, so dictionaries and fragments (whose drawables sit inside other structures) need no
//!   parsing of their own. A drawable without shaders (a fragment's child) uses the first one's.
//! - models: geometries (+0x08, count +0x36) and their shader indices (+0x20, u16 each).
//! - geometries: a vertex buffer (+0x08: data +0x18, declaration +0x40: 52 stream offsets, sizes and
//!   formats) and meshlets (+0x40: buffer with a header, 16-byte meshlets, 32-bit triangles of three
//!   7-bit local indices, and u16 vertex references).
//! - positions: 64 bits a vertex (fields of 24, 24 and 16 bits, offset and scale in the stream
//!   header, axis order by header +0x6C) or three floats; UV sets 0 to 7 (streams 28 to 35):
//!   16-bit integers, 8192 a texture, or two floats.
//! - normals (stream 4): in 32 bits, an octahedral map of two 10-bit fields (bit 31 set) or of two
//!   8-bit fields (bit 31 clear; the bits above the fields are not decoded), or three 10-bit
//!   fields, or three floats.
//! - skeletons: the pointer at +0x18 of a drawable: 0x50-byte bones (+0x28, count +0x6C) with a name,
//!   a parent and a local translation, rotation and scale, and inverse bind matrices (+0x30).
//! - skins: bone numbers (streams 20 and 21) and weights (streams 16 and 17), up to eight a vertex.
//!   A ped's parts name their bones by hash (a list at +0x28 of the model); its skeleton is in
//!   another entry, so those bones come out without a place unless `join` gives them that
//!   skeleton's.
//!
//! A `.zvert` is a dictionary of vertex buffers alone (other vertices for a model's triangles); its
//! positions go to glTF as points.
//!
//! shortcut: no tangents, colours or lower LODs.

use anyhow::{bail, ensure, Context, Result};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::path::{Path, PathBuf};

/// joaat("DiffuseTex"): the shader parameter of the base colour map.
const DIFFUSE: u32 = 0xC8E8_C282;
/// joaat("Lyr0DiffuseTex"): primary layer diffuse map on RAGE9 2-layer vehicle shaders.
const LYR0_DIFFUSE: u32 = 0x3463_94EA;
/// joaat("Lyr1DiffuseTex"): secondary layer diffuse map on RAGE9 2-layer vehicle shaders.
const LYR1_DIFFUSE: u32 = 0x7D4F_12E2;
/// joaat("BumpTex"): the normal map's.
const BUMP: u32 = 0x1E77_BF4C;
/// joaat("Lyr0NormalTex") / joaat("Lyr1NormalTex"): layered normal maps on RAGE9 vehicle shaders.
const LYR0_NORMAL: u32 = 0x84C6_9350;
const LYR1_NORMAL: u32 = 0x58B6_E707;
/// The texture hash a shader names for "no texture" (docs/FORMAT.md, "Models").
pub const NO_TEXTURE: u64 = 0x5D7A_3A87_CC19_967D;
/// Built-in solid-white basecoat placeholder used on unpainted 2-layer vehicle paint bodies.
pub const WHITE_BASE_TEXTURE: u64 = 0x7916_10A0_6308_95EB;

#[derive(Clone)]
pub struct Geometry {
    pub positions: Vec<[f32; 3]>,
    pub uvs: Option<Vec<[f32; 2]>>,
    /// The UV sets after the first, streams 29 to 35, one pair a vertex; `None` where a geometry
    /// skips a set, so that a set keeps its number.
    pub more_uvs: Vec<Option<Vec<[f32; 2]>>>,
    /// Unit vectors in the model's own space, one a vertex; empty when the geometry has none.
    pub normals: Vec<[f32; 3]>,
    pub indices: Vec<u32>,
    pub shader: usize,
    /// Per vertex, up to eight bones (indices into the drawable's `bones`) and their weights, of
    /// 255, as the entry has them. Both are empty when the geometry follows no bone.
    pub joints: Vec<[u16; 8]>,
    pub weights: Vec<[u8; 8]>,
}

pub struct Bone {
    /// The name the entry gives; empty for a bone a model names by hash alone.
    pub name: String,
    /// joaat of the name.
    pub hash: u32,
    pub parent: Option<usize>,
    /// Relative to the parent, in the game's axes; the rotation is a quaternion (x, y, z, w).
    pub translation: [f32; 3],
    pub rotation: [f32; 4],
    pub scale: [f32; 3],
    /// Model space to the bone's space, the 16 floats of the entry: the translation is 12 to 14.
    pub inverse_bind: [f32; 16],
}

pub struct Drawable {
    pub geometries: Vec<Geometry>,
    /// Per shader, its diffuse texture's hash (the texture stores' key).
    pub diffuse: Vec<Option<u64>>,
    /// Per shader, its normal map's hash (BumpTex), when it names one; empty when none was read.
    pub bump: Vec<Option<u64>>,
    /// The skeleton's bones, parents first, then the bones a model names that the skeleton lacks.
    /// Empty with geometries that follow bones: those of the drawable before it (see `join`).
    pub bones: Vec<Bone>,
    /// What its nodes are called in the glTF; empty for the file's name and the drawable's number.
    pub name: String,
}

pub(crate) struct R<'a> {
    pub(crate) d: &'a [u8],
    pub(crate) virt: usize,
}

impl R<'_> {
    pub(crate) fn u16(&self, o: usize) -> Result<u16> {
        Ok(u16::from_le_bytes(self.d.get(o..o + 2).context("model: read past the end")?.try_into()?))
    }
    pub(crate) fn u32(&self, o: usize) -> Result<u32> {
        Ok(u32::from_le_bytes(self.d.get(o..o + 4).context("model: read past the end")?.try_into()?))
    }
    pub(crate) fn u64(&self, o: usize) -> Result<u64> {
        Ok(u64::from_le_bytes(self.d.get(o..o + 8).context("model: read past the end")?.try_into()?))
    }
    pub(crate) fn f32(&self, o: usize) -> Result<f32> {
        Ok(f32::from_bits(self.u32(o)?))
    }
    /// The virtual-block offset a pointer at `o` points to.
    pub(crate) fn v(&self, o: usize) -> Option<usize> {
        let p = self.u64(o).ok()?;
        (0x5000_0000..0x5000_0000 + self.virt as u64).contains(&p).then(|| (p - 0x5000_0000) as usize)
    }
    /// The entry offset of the physical-block pointer at `o`.
    pub(crate) fn p(&self, o: usize) -> Option<usize> {
        let p = self.u64(o).ok()?;
        (0x6000_0000..0x6000_0000 + (self.d.len() - self.virt) as u64).contains(&p).then(|| self.virt + (p - 0x6000_0000) as usize)
    }
    fn geometry_like(&self, g: usize) -> bool {
        (|| Some(self.p(self.v(g + 8)? + 0x18)? > 0 && self.v(self.v(g + 8)? + 0x40).is_some() && self.p(self.v(self.v(g + 0x40)?)? + 0x18).is_some()))().unwrap_or(false)
    }
    /// The models of the model list at `l`, when it is one.
    pub(crate) fn models(&self, l: usize) -> Option<Vec<usize>> {
        let (a, n) = (self.v(l)?, self.u16(l + 8).ok()? as usize);
        if n == 0 || n > 64 {
            return None;
        }
        let ms: Option<Vec<usize>> = (0..n).map(|i| self.v(a + 8 * i)).collect();
        let ms = ms?;
        for &m in &ms {
            let (ga, gn) = (self.v(m + 8)?, self.u16(m + 0x36).ok()? as usize);
            if gn == 0 || gn > 1024 || !(0..gn).all(|i| self.v(ga + 8 * i).is_some_and(|g| self.geometry_like(g))) {
                return None;
            }
        }
        Some(ms)
    }
}

/// Virtual-block offsets of every drawable in `r` alongside its LOD 0 (highest-detail)
/// model list.
///
/// A drawable header spans at least `0x70` bytes (`+0x10` shader group, `+0x18` skeleton,
/// `+0x50..+0x68` four LOD model-list slots). Without skipping `[o .. o + 0x70)` and
/// recording the lower-LOD list pointers (`+0x58`, `+0x60`, `+0x68`), scanning every 16
/// bytes can re-match at `o + 0x10` when `o + 0x20` is zero and misread LOD 2 (`o + 0x60`)
/// as a second drawable's LOD 0.
fn drawable_candidates(r: &R) -> Result<Vec<(usize, Vec<usize>)>> {
    let mut out = Vec::new();
    let mut skip_until = 0usize;
    let mut lower_lods = std::collections::HashSet::new();
    for o in (0..r.virt.saturating_sub(0x60)).step_by(16) {
        if o < skip_until {
            continue;
        }
        let Some(lod0_ptr) = r.v(o + 0x50) else { continue };
        if lower_lods.contains(&lod0_ptr) {
            continue;
        }
        let Some(models) = r.models(lod0_ptr) else { continue };
        if r.v(o + 0x10).is_none() && r.u64(o + 0x10)? != 0 {
            continue;
        }
        for slot in [0x58usize, 0x60, 0x68] {
            if let Some(p) = r.v(o + slot) {
                if p != lod0_ptr {
                    lower_lods.insert(p);
                }
            }
        }
        skip_until = o + 0x70;
        out.push((o, models));
    }
    Ok(out)
}

/// Every drawable of a decoded `.zdr`, `.zdd` or `.zft` entry whose virtual block is `virt` bytes.
pub fn drawables(d: &[u8], virt: usize) -> Result<Vec<Drawable>> {
    ensure!(virt <= d.len(), "virtual block past the end");
    let r = R { d, virt };
    let mut out = Vec::new();
    let mut first_shaders: Option<(Vec<Option<u64>>, Vec<Option<u64>>)> = None;
    for (o, models) in drawable_candidates(&r)? {
        let sg = r.u64(o + 0x10)?;
        let (diffuse, bump) = match r.v(o + 0x10) {
            Some(sg) => (
                shaders_any(&r, sg, &[DIFFUSE, LYR0_DIFFUSE, LYR1_DIFFUSE])?,
                shaders_any(&r, sg, &[BUMP, LYR0_NORMAL, LYR1_NORMAL])?
                    .into_iter()
                    .map(|h| h.filter(|&h| h != NO_TEXTURE && h != WHITE_BASE_TEXTURE))
                    .collect(),
            ),
            None if sg == 0 => first_shaders.clone().unwrap_or_default(),
            None => continue,
        };
        first_shaders.get_or_insert_with(|| (diffuse.clone(), bump.clone()));
        let mut bones = match r.v(o + 0x18) {
            Some(s) => skeleton(&r, s).unwrap_or_else(|e| {
                eprintln!("skeleton at 0x{s:x}: {e:#}");
                Vec::new()
            }),
            None => Vec::new(),
        };
        let mut geometries = Vec::new();
        for m in models {
            let (ga, gn) = (r.v(m + 8).unwrap(), r.u16(m + 0x36)? as usize);
            let map = r.v(m + 0x20);
            for i in 0..gn {
                let shader = match map {
                    Some(s) => r.u16(s + 2 * i)? as usize,
                    None => 0,
                };
                let g = r.v(ga + 8 * i).unwrap();
                let mut geo = geometry(&r, g, shader).with_context(|| format!("geometry at 0x{g:x}"))?;
                if let Err(e) = bind(&r, m, &mut bones, &mut geo) {
                    eprintln!("geometry at 0x{g:x}: {e:#}");
                    (geo.joints, geo.weights) = (Vec::new(), Vec::new());
                }
                geometries.push(geo);
            }
        }
        if bones.is_empty() {
            // numbers without a weight leave no bone: nothing to follow (and `glb` would take the
            // geometry for a joined part)
            geometries.iter_mut().for_each(|g| (g.joints, g.weights) = (Vec::new(), Vec::new()));
        }
        out.push(Drawable { geometries, diffuse, bump, bones, name: String::new() });
    }
    Ok(out)
}

/// Where the drawables `drawables` returns lie, in its order: each one's virtual-block offset and the
/// offsets (model, geometry) of its geometries (the models' in order, a model's geometries in order).
pub(crate) fn locate(d: &[u8], virt: usize) -> Result<Vec<(usize, Vec<(usize, usize)>)>> {
    ensure!(virt <= d.len(), "virtual block past the end");
    let r = R { d, virt };
    let mut out = Vec::new();
    for (o, models) in drawable_candidates(&r)? {
        let mut geos = Vec::new();
        for m in models {
            let ga = r.v(m + 8).context("model without geometries")?;
            for i in 0..r.u16(m + 0x36)? as usize {
                geos.push((m, r.v(ga + 8 * i).context("geometry pointer")?));
            }
        }
        out.push((o, geos));
    }
    Ok(out)
}

/// The vertices and meshlets of a decoded model, of every level of detail, or the vertices of a vertex buffer
/// dictionary when `buffers`: each one's kind, place in `d` and length. The game maps each as one piece, so none may
/// lie across two memory blocks.
#[allow(dead_code)] // Kept for upstream conversion helpers.
pub(crate) fn data_parts(d: &[u8], virt: usize, buffers: bool) -> Result<Vec<(&'static str, usize, usize)>> {
    ensure!(virt <= d.len(), "virtual block past the end");
    let r = R { d, virt };
    let vertices = |vb: usize| -> Result<_> {
        let at = r.p(vb + 0x18).context("vertex data not in the physical block")?;
        Ok(("vertices", at, r.u32(vb + 8)? as usize * (r.u16(vb + 0xC)? & 0xFFF) as usize))
    };
    let (mut out, mut seen) = (Vec::new(), std::collections::HashSet::new());
    if buffers {
        let a = r.v(0x10).context("not a vertex buffer dictionary")?;
        for i in 0..r.u16(0x18)? as usize {
            out.push(vertices(r.v(a + 8 * i).context("vertex buffer pointer")?)?);
        }
    }
    for (o, _) in if buffers { Vec::new() } else { locate(d, virt)? } {
        // the levels of detail, nearest first: a list of models each, which two levels may share
        let mut models = Vec::new();
        for l in [0x50, 0x58, 0x60, 0x68] {
            // the game leaves 0, or a value that is no address, where a drawable has no such level
            if (0x5000_0000..0x6000_0000).contains(&r.u64(o + l)?) {
                models.extend(r.v(o + l).and_then(|l| r.models(l)).with_context(|| format!("the model list at 0x{:x} is not one", o + l))?);
            }
        }
        for m in models {
            let ga = r.v(m + 8).context("model without geometries")?;
            for i in 0..r.u16(m + 0x36)? as usize {
                let g = r.v(ga + 8 * i).context("geometry pointer")?;
                if !seen.insert(g) {
                    continue;
                }
                out.extend(r.v(g + 8).and_then(|vb| vertices(vb).ok()));
                let ml = r.v(g + 0x40).and_then(|l| r.v(l));
                if let Some((ml, at)) = ml.and_then(|ml| Some((ml, r.p(ml + 0x18)?))) {
                    out.push(("meshlets", at, r.u32(ml + 8)? as usize * (r.u16(ml + 0xC)? & 0xFFF) as usize));
                }
            }
        }
    }
    for (what, at, len) in &out {
        ensure!(at.checked_add(*len).is_some_and(|end| end <= d.len()), "its {what} (0x{len:x} bytes at 0x{at:x}) run past the end of the file");
    }
    Ok(out)
}

/// The name of the material `glb` gives the geometry `gi` of the drawable `di` of `d`: the shader's place, and
/// the geometry's number when an earlier geometry of the drawable uses the same shader (a material of
/// its own each, so that Blender does not merge their meshes).
pub(crate) fn material_name(d: &Drawable, di: usize, gi: usize) -> Option<String> {
    let g = &d.geometries[gi];
    (g.shader < d.diffuse.len()).then(|| match d.geometries[..gi].iter().any(|e| e.shader == g.shader && !e.positions.is_empty()) {
        false => format!("drawable{di}_shader{}", g.shader),
        true => format!("drawable{di}_shader{}_{gi}", g.shader),
    })
}

/// The bones of the skeleton at `s`: 0x50 bytes each at +0x28, their count at +0x6C, and at +0x30 a
/// 4x4 inverse bind matrix for each.
pub(crate) fn skeleton(r: &R, s: usize) -> Result<Vec<Bone>> {
    let (bones, inverse) = (r.v(s + 0x28).context("no bones")?, r.v(s + 0x30).context("no inverse bind matrices")?);
    let floats = |o: usize, n: usize| (0..n).map(|k| r.f32(o + 4 * k)).collect::<Result<Vec<f32>>>();
    let mut out = Vec::new();
    for i in 0..r.u16(s + 0x6C)? as usize {
        let b = bones + 0x50 * i;
        let parent = r.u16(b + 0x46)? as i16;
        ensure!((parent as i32) < i as i32, "bone {i}: its parent {parent} does not come before it");
        let name = match r.v(b + 0x30) {
            Some(n) => String::from_utf8_lossy(r.d[n..r.virt].split(|&c| c == 0).next().unwrap_or_default()).into_owned(),
            None => String::new(),
        };
        out.push(Bone {
            name,
            hash: r.u32(b + 0x1C)?,
            parent: usize::try_from(parent).ok(),
            translation: floats(b + 0x10, 3)?.try_into().unwrap(),
            rotation: floats(b, 4)?.try_into().unwrap(),
            scale: floats(b + 0x20, 3)?.try_into().unwrap(),
            inverse_bind: floats(inverse + 0x40 * i, 16)?.try_into().unwrap(),
        });
    }
    Ok(out)
}

/// Turns the bone numbers of a geometry of the model at `m` into indices of `bones`. They are the
/// skeleton's own, except in a model that names its bones by hash: +0x28 then points to a sorted
/// list of name hashes (their count at +0x14) and a number is a place in that list. Such a list is
/// there when +0x31 has bit 2 and neither bit 4 nor 5 (0x05 and 0x0D: the parts of peds); with bit
/// 4 the pointer leads to something else, and with bit 5 alone it is null. A hash the skeleton
/// lacks (a ped's skeleton is in another entry) becomes a bone without a place.
fn bind(r: &R, m: usize, bones: &mut Vec<Bone>, g: &mut Geometry) -> Result<()> {
    let list = match r.d.get(m + 0x31) {
        Some(f) if f & 0x34 == 4 => r.v(m + 0x28),
        _ => None,
    };
    if list.is_none() && bones.is_empty() {
        // no skeleton to count in: a drawable without one, or a lower level of detail that the
        // search took for a drawable (its skeleton is not at +0x18)
        (g.joints, g.weights) = (Vec::new(), Vec::new());
        return Ok(());
    }
    let mut places = vec![None; if list.is_some() { r.u16(m + 0x14)? as usize } else { 0 }];
    for (joints, weights) in g.joints.iter_mut().zip(&g.weights) {
        for (j, _) in joints.iter_mut().zip(weights).filter(|(_, w)| **w != 0) {
            let Some(list) = list else {
                ensure!((*j as usize) < bones.len(), "bone {j} of {}", bones.len());
                continue;
            };
            let place = places.get_mut(*j as usize).with_context(|| format!("bone {j} past the model's list"))?;
            if place.is_none() {
                let hash = r.u32(list + 4 * *j as usize)?;
                *place = Some(bones.iter().position(|b| b.hash == hash).unwrap_or_else(|| {
                    let unit = [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0];
                    bones.push(Bone { name: String::new(), hash, parent: None, translation: [0.0; 3], rotation: [0.0, 0.0, 0.0, 1.0], scale: [1.0; 3], inverse_bind: unit });
                    bones.len() - 1
                }));
            }
            *j = u16::try_from(place.unwrap()).context("more than 65,536 bones")?;
        }
    }
    Ok(())
}

/// The stand-in the ped archives hold for a hair they do not draw as a model: a cube of 24 vertices and
/// 12 triangles, half a metre wide on the origin (every coordinate is 0.25 either way, within 1e-6).
/// 7 of the 553 models of metapeds_hair.rpf are one; its 531 one-triangle stand-ins are 1.5 cm across
/// and stay in. None of the 2,439 models of four other ped archives is a cube.
pub fn is_stand_in_box(d: &Drawable) -> bool {
    let (v, i) = d.geometries.iter().fold((0, 0), |(v, i), g| (v + g.positions.len(), i + g.indices.len()));
    v == 24 && i == 36 && d.geometries.iter().flat_map(|g| &g.positions).all(|p| p.iter().all(|c| (c.abs() - 0.25).abs() < 1e-6))
}

/// Per drawable of a decoded entry, in the order of `drawables`, the name hashes of its shaders (the
/// u32 a shader starts with): what tells a glass shader from a paint shader. A drawable without a
/// shader group has the first one's, as its materials do.
pub fn shader_names(d: &[u8], virt: usize) -> Result<Vec<Vec<u32>>> {
    ensure!(virt <= d.len(), "virtual block past the end");
    let r = R { d, virt };
    let mut out: Vec<Vec<u32>> = Vec::new();
    for (o, _) in drawable_candidates(&r)? {
        let names = match r.v(o + 0x10) {
            Some(sg) => match r.v(sg + 0x10) {
                Some(a) => (0..r.u16(sg + 0x18)? as usize).map(|i| r.v(a + 8 * i).and_then(|s| r.u32(s).ok()).unwrap_or(0)).collect(),
                None => Vec::new(),
            },
            None if r.u64(o + 0x10)? == 0 => out.first().cloned().unwrap_or_default(),
            None => continue,
        };
        out.push(names);
    }
    Ok(out)
}

/// Per shader of the shader group at `sg`, resolves the first real texture hash matching any
/// parameter in `params` (e.g. DiffuseTex -> Lyr0DiffuseTex -> Lyr1DiffuseTex on RAGE9 2-layer
/// vehicle shaders), preferring actual textures over `NO_TEXTURE` and `WHITE_BASE_TEXTURE`.
fn shaders_any(r: &R, sg: usize, params_priority: &[u32]) -> Result<Vec<Option<u64>>> {
    let (Some(a), n) = (r.v(sg + 0x10), r.u16(sg + 0x18)? as usize) else { return Ok(Vec::new()) };
    let mut out = Vec::with_capacity(n);
    for i in 0..n {
        let found = (|| -> Option<u64> {
            let s = r.v(a + 8 * i)?;
            let (texs, params) = (r.v(s + 0x10), r.v(s + 0x20)?);
            let count = *r.d.get(params + 1)? as usize;
            let mut fallback: Option<u64> = None;
            for &param in params_priority {
                let hit = (0..count).find_map(|k| {
                    let e = params + 8 + 8 * k;
                    (r.u32(e).ok()? == param).then_some(())?;
                    let t = texs.and_then(|texs| r.v(texs + 8 * (r.u32(e + 4).ok()? as usize / 4)));
                    Some(t.and_then(|t| r.u64(r.v(t + 0x30)? + 8).ok()).unwrap_or(NO_TEXTURE))
                });
                if let Some(h) = hit {
                    if h != NO_TEXTURE && h != WHITE_BASE_TEXTURE {
                        return Some(h);
                    }
                    fallback.get_or_insert(h);
                }
            }
            fallback
        })();
        out.push(found);
    }
    Ok(out)
}

/// Every texture the shaders of the shader group at `sg` name, as (the parameter's name hash, the
/// texture's hash), "no texture" left out: the first entries of a shader's parameter table (its byte +1
/// counts them) are its textures, each with its place among the shader's texture pointers.
fn shader_maps(r: &R, sg: usize) -> Vec<(u32, u64)> {
    let (Some(a), Ok(n)) = (r.v(sg + 0x10), r.u16(sg + 0x18)) else { return Vec::new() };
    let mut out = Vec::new();
    for i in 0..n as usize {
        let Some(s) = r.v(a + 8 * i) else { continue };
        let (Some(texs), Some(params)) = (r.v(s + 0x10), r.v(s + 0x20)) else { continue };
        for k in 0..r.d.get(params + 1).copied().unwrap_or(0) as usize {
            let e = params + 8 + 8 * k;
            let tex = (|| r.u64(r.v(r.v(texs + 8 * (r.u32(e + 4).ok()? as usize / 4))? + 0x30)? + 8).ok())();
            if let (Ok(p), Some(t)) = (r.u32(e), tex.filter(|&t| t != NO_TEXTURE)) {
                out.push((p, t));
            }
        }
    }
    out
}

/// The shader parameter whose texture is the model's own, in no store: 18,581 of the 18,775 textures under it that a
/// sampled seventh of the package's models name are not in the model's texture list (measured 2026-12-21).
const OWN_TEXTURE: u32 = 0x2C8D_7182;

/// The textures an archive lists for a model entry (`COL_TEXTURES`; the game makes them ready for its far levels, and
/// draws a model without the list with no textures from about 10 m): every one its shaders name but `OWN_TEXTURE`'s.
pub fn listed_textures(d: &[u8], virt: usize) -> Result<Vec<u64>> {
    Ok(maps(d, virt)?.into_iter().filter(|m| m.1.iter().any(|&p| p != OWN_TEXTURE)).map(|m| m.0).collect())
}

/// The textures the shaders of a `.zdr`, `.zdd` or `.zft` entry (virtual block `virt` bytes) name, every map
/// (DiffuseTex, BumpTex, SpecularTex, the rest of a shader's texture entries), each texture once in the order
/// met with the parameters that name it. The geometry is not read.
pub fn maps(d: &[u8], virt: usize) -> Result<Vec<(u64, Vec<u32>)>> {
    ensure!(virt <= d.len(), "virtual block past the end");
    let r = R { d, virt };
    let mut out: Vec<(u64, Vec<u32>)> = Vec::new();
    for (o, _) in drawable_candidates(&r)? {
        let Some(sg) = r.v(o + 0x10) else { continue };
        for (p, t) in shader_maps(&r, sg) {
            match out.iter_mut().find(|m| m.0 == t) {
                Some(m) if !m.1.contains(&p) => m.1.push(p),
                Some(_) => {}
                None => out.push((t, vec![p])),
            }
        }
    }
    Ok(out)
}

pub(crate) fn geometry(r: &R, g: usize, shader: usize) -> Result<Geometry> {
    let vb = r.v(g + 8).context("no vertex buffer")?;
    let vd = r.p(vb + 0x18).context("vertex data not in the physical block")?;
    let decl = r.v(vb + 0x40).context("no vertex declaration")?;
    let ml = r.v(r.v(g + 0x40).context("no meshlets")?).context("no meshlet buffer")?;
    let md = r.p(ml + 0x18).context("meshlets not in the physical block")?;
    let md_len = r.u32(ml + 8)? as usize * (r.u16(ml + 0xC)? & 0xFFF) as usize;

    // meshlets: { u16 count, u16, u32 triangles, u32 references }, 16 bytes each, triangles, references
    let (cnt, ntri, nref) = (r.u16(md)? as usize, r.u32(md + 4)? as usize, r.u32(md + 8)? as usize);
    let tris = md + 12 + 16 * cnt;
    let refs = tris + 4 * ntri;
    ensure!(refs + 2 * nref <= r.d.len(), "its {ntri} triangles and {nref} references run past the end of the file");
    let wide = 12 + 16 * cnt + 4 * ntri + 2 * nref > md_len.max(1) && md_len > 0;
    let rf = |i: usize| -> Result<u32> { if wide { r.u32(refs + 4 * i) } else { Ok(r.u16(refs + 2 * i)? as u32) } };
    // a meshlet's first reference and triangle, as u16s that wrap
    let (mut starts, mut last) = (Vec::with_capacity(cnt), (0usize, 0usize));
    for k in 0..cnt {
        let (mut v, mut t) = (r.u16(md + 12 + 16 * k + 4)? as usize, r.u16(md + 12 + 16 * k + 6)? as usize);
        while v < last.0 { v += 1 << 16 }
        while t < last.1 { t += 1 << 16 }
        starts.push((v, t));
        last = (v, t);
    }
    let mut indices = Vec::with_capacity(3 * ntri);
    for k in 0..cnt {
        let (vb0, t0) = starts[k];
        let (vb1, t1) = if k + 1 < cnt { starts[k + 1] } else { (nref, ntri) };
        ensure!(t0 <= t1 && t1 <= ntri && vb0 <= vb1 && vb1 <= nref, "meshlet {k} out of range");
        for t in t0..t1 {
            let w = r.u32(tris + 4 * t)?;
            for l in [w & 127, (w >> 7) & 127, (w >> 14) & 127] {
                ensure!((l as usize) < vb1 - vb0, "meshlet {k}: index {l} past its {} vertices", vb1 - vb0);
                indices.push(rf(vb0 + l as usize)?);
            }
        }
    }
    let n = indices.iter().max().map_or(0, |&m| m as usize + 1);
    let positions = positions(r, vd, decl, n)?;
    let uvs = uv_set(r, vd, decl, n, 0)?;
    // a set that can't be read is no reason to lose the model
    let mut more_uvs: Vec<_> = (1..UV_SETS)
        .map(|set| {
            uv_set(r, vd, decl, n, set).unwrap_or_else(|e| {
                eprintln!("geometry at 0x{g:x}: UV set {set}: {e:#}");
                None
            })
        })
        .collect();
    while more_uvs.last().is_some_and(Option::is_none) {
        more_uvs.pop();
    }
    let normals = normals(r, vd, decl, n).unwrap_or_else(|e| {
        eprintln!("geometry at 0x{g:x}: {e:#}");
        Default::default()
    });
    let (joints, weights) = skin(r, vd, decl, n).unwrap_or_else(|e| {
        eprintln!("geometry at 0x{g:x}: {e:#}");
        Default::default()
    });
    Ok(Geometry { positions, uvs, more_uvs, normals, indices, shader, joints, weights })
}

/// How many UV sets a vertex declaration has room for: streams 28 to 35.
pub const UV_SETS: usize = 8;

/// The first `n` pairs of UV set `set` of the vertex data at `vd`, `None` when the declaration at
/// `decl` has no such stream or has it in a format that isn't known.
fn uv_set(r: &R, vd: usize, decl: usize, n: usize, set: usize) -> Result<Option<Vec<[f32; 2]>>> {
    let s = 28 + set;
    let at = vd + r.u32(decl + 4 * s)? as usize;
    Ok(match (r.d[decl + 0xD0 + s], r.d[decl + 0x104 + s]) {
        (4, 0x26) => Some((0..n).map(|i| Ok([r.u16(at + 4 * i)? as i16 as f32 / 8192.0, r.u16(at + 4 * i + 2)? as i16 as f32 / 8192.0])).collect::<Result<_>>()?),
        (8, 0x10) => Some((0..n).map(|i| Ok([r.f32(at + 8 * i)?, r.f32(at + 8 * i + 4)?])).collect::<Result<_>>()?),
        _ => None,
    })
}

/// The first `n` normals of the vertex data at `vd` (stream 4 of the declaration at `decl`), as unit
/// vectors; none when the declaration has no such stream. The 32-bit form (format 0x29) is an
/// octahedral map: two fields, each `v / max * 2 - 1`, are x and y; z is `1 - |x| - |y|`, and where
/// that is negative x and y are folded over the diagonals. The fields are 10 bits wide, at bits 0
/// and 10, when bit 31 is set, and 8 bits wide, at bits 0 and 8, when it is clear; the bits above are
/// not read (`modeledit::encode_tangent` writes them). With format 0x18 the three 10-bit fields are x, y and z.
fn normals(r: &R, vd: usize, decl: usize, n: usize) -> Result<Vec<[f32; 3]>> {
    let (size, ty) = (r.d[decl + 0xD0 + 4], r.d[decl + 0x104 + 4]);
    let at = vd + r.u32(decl + 4 * 4)? as usize;
    let unit = |v: [f32; 3]| {
        let l = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt();
        if l > 0.0 { [v[0] / l, v[1] / l, v[2] / l] } else { [0.0, 0.0, 1.0] }
    };
    let field = |w: u32, k: u32, bits: u32| (w >> (bits * k) & ((1 << bits) - 1)) as f32 / ((1 << bits) - 1) as f32 * 2.0 - 1.0;
    (0..n * (size != 0) as usize)
        .map(|i| {
            let v = match (size, ty) {
                (4, 0x29) => {
                    let w = r.u32(at + 4 * i)?;
                    let bits = if w >> 31 == 1 { 10 } else { 8 };
                    let (x, y) = (field(w, 0, bits), field(w, 1, bits));
                    let z = 1.0 - x.abs() - y.abs();
                    let fold = (-z).max(0.0);
                    [x - fold.copysign(x), y - fold.copysign(y), z]
                }
                (4, 0x18) => {
                    let w = r.u32(at + 4 * i)?;
                    [field(w, 0, 10), field(w, 1, 10), field(w, 2, 10)]
                }
                (12, 6) => [r.f32(at + 12 * i)?, r.f32(at + 12 * i + 4)?, r.f32(at + 12 * i + 8)?],
                (s, t) => bail!("normals of {s} bytes, format 0x{t:x}, are not known"),
            };
            Ok(unit(v))
        })
        .collect()
}

/// The first `n` vertices' bone numbers and weights, as the entry has them. Slots 20 and 21 hold up
/// to four numbers each and slots 16 and 17 their weights (four bytes); a vertex with numbers and
/// no weights follows its first bone alone. A number is a byte, a u16, or the low 12 bits of a u32
/// (what the 20 bits above are is not known). A bone without weight gets the number 0.
fn skin(r: &R, vd: usize, decl: usize, n: usize) -> Result<(Vec<[u16; 8]>, Vec<[u8; 8]>)> {
    let slot = |s: usize| Ok::<_, anyhow::Error>((vd + r.u32(decl + 4 * s)? as usize, r.d[decl + 0xD0 + s], r.d[decl + 0x104 + s]));
    if slot(20)?.1 == 0 {
        return Ok(Default::default());
    }
    let (mut joints, mut weights) = (vec![[0u16; 8]; n], vec![[0u8; 8]; n]);
    for (set, (js, ws)) in [(20, 16), (21, 17)].into_iter().enumerate() {
        let ((jo, jsize, jty), (wo, wsize, wty)) = (slot(js)?, slot(ws)?);
        if jsize == 0 {
            continue;
        }
        let (width, count) = match (jsize, jty) {
            (1, 0x3E) => (1, 1),
            (2, 0x39) => (2, 1),
            (4, 0x1E) => (1, 4),
            (8, 0x0C) => (2, 4),
            (16, 0x03) => (4, 4),
            (s, t) => bail!("bone numbers of {s} bytes, format 0x{t:x}, are not known"),
        };
        ensure!(matches!((wsize, wty), (0, _) | (4, 0x1C)), "weights of {wsize} bytes, format 0x{wty:x}, are not known");
        for i in 0..n {
            for k in 0..count {
                let w = if wsize == 0 { [255, 0, 0, 0][k] } else { *r.d.get(wo + 4 * i + k).context("model: read past the end")? };
                let at = jo + jsize as usize * i + width * k;
                let j = match width {
                    1 => *r.d.get(at).context("model: read past the end")? as u16,
                    2 => r.u16(at)?,
                    _ => r.u32(at)? as u16 & 0xFFF,
                };
                (joints[i][4 * set + k], weights[i][4 * set + k]) = (if w == 0 { 0 } else { j }, w);
            }
        }
    }
    Ok((joints, weights))
}

/// The first `n` positions of the vertex data at `vd`, laid out by the declaration at `decl`.
pub(crate) fn positions(r: &R, vd: usize, decl: usize, n: usize) -> Result<Vec<[f32; 3]>> {
    ensure!(decl + 0x138 <= r.virt, "vertex declaration past the virtual block");
    let (psize, pty) = (r.d[decl + 0xD0], r.d[decl + 0x104]);
    let pos = vd + r.u32(decl)? as usize;
    ensure!(n <= r.d.len().saturating_sub(pos) / (psize as usize).max(1), "its {n} vertices run past the end of the file");
    let mut positions = Vec::with_capacity(n);
    match (psize, pty) {
        (8, 0x10) => {
            // fields: bits 8-31, bits 32-47 above bits 0-7, bits 48-63; header +0x60 offsets, +0x70 scales
            let o = [r.f32(vd + 0x60)?, r.f32(vd + 0x64)?, r.f32(vd + 0x68)?];
            let s = [r.f32(vd + 0x70)?, r.f32(vd + 0x74)?, r.f32(vd + 0x78)?];
            let order: [usize; 3] = match r.u32(vd + 0x6C)? {
                0 => [2, 1, 0], // fields are z, y, x: the 16-bit one is x
                1 => [1, 2, 0], // z, x, y
                2 => [0, 1, 2], // x, y, z
                m => bail!("position axis order {m} is not known"),
            };
            for i in 0..n {
                let q = r.u64(pos + 8 * i)?;
                let f = [((q >> 8) & 0xFF_FFFF) as f32, (((q >> 32) & 0xFFFF) << 8 | (q & 0xFF)) as f32, (q >> 48) as f32];
                let v: Vec<f32> = (0..3).map(|k| f[k] * s[k] + o[k]).collect();
                positions.push([v[order[0]], v[order[1]], v[order[2]]]);
            }
        }
        (12, 6) => {
            for i in 0..n {
                positions.push([r.f32(pos + 12 * i)?, r.f32(pos + 12 * i + 4)?, r.f32(pos + 12 * i + 8)?]);
            }
        }
        (s, t) => bail!("positions of {s} bytes, format 0x{t:x}, are not known"),
    }
    Ok(positions)
}

/// The vertex buffers of a decoded `.zvert` entry (a dictionary of them: pointers at +0x10, count
/// at +0x18), each as a drawable of points: a `.zvert` has no triangles of its own.
pub fn vertex_sets(d: &[u8], virt: usize) -> Result<Vec<Drawable>> {
    ensure!(virt <= d.len(), "virtual block past the end");
    let r = R { d, virt };
    let (Some(a), n) = (r.v(0x10), r.u16(0x18)? as usize) else { bail!("not a vertex buffer dictionary") };
    let mut out = Vec::with_capacity(n);
    for i in 0..n {
        let vb = r.v(a + 8 * i).context("vertex buffer pointer")?;
        let (vd, decl) = (r.p(vb + 0x18).context("vertex data not in the physical block")?, r.v(vb + 0x40).context("no vertex declaration")?);
        ensure!(decl + 0x138 <= r.virt, "vertex declaration past the virtual block");
        // the positions run to the next stream, or to the end of the buffer
        let start = r.u32(decl)? as usize;
        let bytes = r.u32(vb + 8)? as usize * (r.u16(vb + 0xC)? & 0xFFF) as usize;
        let end = (1..52).filter(|&s| r.d[decl + 0xD0 + s] != 0).filter_map(|s| r.u32(decl + 4 * s).ok()).map(|o| o as usize).filter(|&o| o > start).min().unwrap_or(bytes);
        let size = r.d[decl + 0xD0].max(1) as usize;
        let positions = positions(&r, vd, decl, end.saturating_sub(start) / size).with_context(|| format!("vertex buffer {i}"))?;
        out.push(Drawable { geometries: vec![Geometry { positions, uvs: None, more_uvs: Vec::new(), normals: Vec::new(), indices: Vec::new(), shader: usize::MAX, joints: Vec::new(), weights: Vec::new() }], diffuse: Vec::new(), bump: Vec::new(), bones: Vec::new(), name: String::new() });
    }
    Ok(out)
}

/// The drawables of a ped's parts on the ped's skeleton, which is another entry's (a fragment):
/// first a drawable of the bones alone, then the parts, their bone numbers turned into its. A bone
/// of a part is the skeleton's bone of the same name hash; the game's skeletons hold a table from
/// that hash to the bone (+0x20). A bone the skeleton lacks is added after the skeleton's, with
/// the place and the parent the part gives it, or without a place when no part has it in a
/// skeleton of its own. The face rig's top bone, which no part gives a parent, is hung on the head
/// bone (`FACE_ROOT`).
pub fn join(mut bones: Vec<Bone>, mut parts: Vec<Drawable>) -> Result<Vec<Drawable>> {
    let skeleton = bones.len();
    for d in &mut parts {
        let mut place: Vec<usize> = Vec::new();
        for b in std::mem::take(&mut d.bones) {
            // a part's own skeleton has parents first
            let b = Bone { parent: b.parent.and_then(|p| place.get(p).copied()), ..b };
            place.push(match bones.iter().position(|s| s.hash == b.hash) {
                Some(i) => {
                    // the parent must not be under the bone itself, or the bones make a loop
                    if i >= skeleton && bones[i].name.is_empty() && !b.name.is_empty() && !b.parent.is_some_and(|p| under(&bones, p, i)) {
                        bones[i] = b; // a part before this one only named the bone; this one holds it
                    }
                    i
                }
                None => {
                    bones.push(b);
                    bones.len() - 1
                }
            });
        }
        ensure!(bones.len() <= 1 << 16, "more than 65,536 bones");
        for g in &mut d.geometries {
            for (joints, weights) in g.joints.iter_mut().zip(&g.weights) {
                for (j, _) in joints.iter_mut().zip(weights).filter(|(_, w)| **w != 0) {
                    *j = *place.get(*j as usize).with_context(|| format!("bone {j} of {}", place.len()))? as u16;
                }
            }
        }
    }
    let (face, head) = (FACE_ROOT.0, FACE_ROOT.1);
    if let (Some(f), Some(h)) = (bones.iter().position(|b| b.hash == face && b.parent.is_none()), bones[..skeleton].iter().position(|b| b.hash == head)) {
        // the rig is given in the head bone's frame: its model space is the head bone's space
        let to_head = bones[h].inverse_bind;
        bones[f].parent = Some(h);
        let rig: Vec<usize> = (0..bones.len()).filter(|&i| under(&bones, i, f)).collect();
        for i in rig {
            bones[i].inverse_bind = affine(&bones[i].inverse_bind, &to_head);
        }
    }
    parts.insert(0, Drawable { geometries: Vec::new(), diffuse: Vec::new(), bump: Vec::new(), bones, name: String::new() });
    Ok(parts)
}

/// joaat of the face rig's top bone and of the head bone, its parent in the 45 fragments that hold
/// it; the eye bones lie 0.001 from their vertices hung there (docs/FORMAT.md, "A ped's skeleton").
const FACE_ROOT: (u32, u32) = (0x5453_2D85, 0x34C5_3E77);

/// Whether bone `i` is `top` or under it.
fn under(bones: &[Bone], mut i: usize, top: usize) -> bool {
    for _ in 0..=bones.len() {
        if i == top {
            return true;
        }
        match bones[i].parent {
            Some(p) => i = p,
            None => return false,
        }
    }
    false
}

/// `a` after `b`, as matrices of 16 floats by columns whose fourth row is taken as 0, 0, 0, 1 (the
/// entries' inverse bind matrices have other values there).
fn affine(a: &[f32; 16], b: &[f32; 16]) -> [f32; 16] {
    let mut c = *a;
    for col in 0..4 {
        for r in 0..3 {
            c[col * 4 + r] = (0..3).map(|k| a[k * 4 + r] * b[col * 4 + k]).sum::<f32>() + if col == 3 { a[12 + r] } else { 0.0 };
        }
    }
    c
}

/// The base colour texture of a ped's part, for the shaders of the part that name none of their own:
/// `<set>_c0_000_ab` (name64), where `<set>` is the part's entry name without `+hi`/`+lo`, its
/// extension and its last word (two when the last is a number: `_cull_00`). The part's own textures
/// are named that way (`_ab` DiffuseTex, `_nm` the normal map, `_muv_id` and `_muv_nm` the material
/// maps of the clothes' shaders, joaat 0xD5ED50F4): in the 980 part entries of four ped archives, of 1,037
/// shader slots for which a texture of that name and kind is in a store, 1,020 hold it. The game
/// builds no such name (it gives a part its base colour at run time, 0x1435B5170), so the albedo is
/// taken only when `data`, the decoded entry, names a texture of the same set (an aligned u64 equal
/// to its name64: a texture's name record is 8-aligned).
pub fn part_albedo(name: &str, data: &[u8]) -> Option<u64> {
    let w: Vec<&str> = part_stem(name).split('_').collect();
    let cut = if w.len() > 2 && w[w.len() - 1].bytes().all(|c| c.is_ascii_digit()) { 2 } else { 1 };
    let set = w[..w.len().checked_sub(cut).filter(|&n| n > 0)?].join("_");
    let named = |kind: &str| names(data, vicerpf_core::hash::name64(&format!("{set}_c0_000_{kind}")));
    ["nm", "muv_id", "muv_nm"].into_iter().any(named).then(|| vicerpf_core::hash::name64(&format!("{set}_c0_000_ab")))
}

/// The base colour a ped kit gives a part. The kits (`character_kits_streamed.zmt`, a PSIN file; `kits`
/// is the file) list each part with its textures in a 56-byte structure (0x147FDAB5; parser record
/// 0x146C565F8): +0x00 the name64 of the part's name (as `part_stem`), +0x08 the base colour, +0x10
/// the normal map, +0x18 the material, +0x20 a map of more. A part has several when it comes in
/// several colours (skin tones, chosen per ped at run time); the one taken is the first whose normal
/// map the part itself names (`data`, its decoded entry), else the first. In 43 parts of four ped
/// archives that are in a kit and whose own shader names a DiffuseTex, 33 name a kit's base colour.
/// The game takes the base colour of a part from its component at run time (0x1435B5170 puts the
/// component's +0x60 texture where 0x140293C10 sets DiffuseTex); that +0x60 is the kit's +0x08 was
/// not traced in the executable.
pub fn kit_albedo(kits: &[u8], name: &str, data: &[u8]) -> Option<u64> {
    let stem = part_stem(name);
    // an entry with no name in the list is shown as its name64
    let part = u64::from_str_radix(stem, 16).ok().filter(|_| stem.len() == 16).unwrap_or_else(|| vicerpf_core::hash::name64(stem)).to_le_bytes();
    let word = |i: usize| kits.get(8 * i..8 * i + 8).map(|b| u64::from_le_bytes(b.try_into().unwrap()));
    let entries: Vec<(u64, u64)> = kits.chunks_exact(8).enumerate().filter(|(_, c)| *c == part).filter_map(|(i, _)| Some((word(i + 1)?, word(i + 2)?))).filter(|&(a, n)| a != 0 && n != 0).collect();
    entries.iter().find(|&&(_, n)| names(data, n)).or(entries.first()).map(|&(a, _)| a)
}

/// A part's entry name without its folder, extension and `+hi`/`+lo`.
fn part_stem(name: &str) -> &str {
    let stem = name.rsplit('/').next().unwrap_or(name);
    let stem = stem.rsplit_once('.').map_or(stem, |(s, _)| s);
    stem.strip_suffix("+hi").or_else(|| stem.strip_suffix("+lo")).unwrap_or(stem)
}

/// Whether `data` holds `hash` as an aligned u64 (a texture's name record is 8-aligned).
fn names(data: &[u8], hash: u64) -> bool {
    data.chunks_exact(8).any(|c| c == hash.to_le_bytes())
}

/// The package's texture stores, by texture hash. Only a store's tables are read (src/ttpf.rs, which
/// `convert` of a store uses too), and then the chunks a wanted texture covers.
pub struct Stores {
    files: Vec<PathBuf>,
    index: HashMap<u64, usize>,
    stores: HashMap<usize, crate::ttpf::Store>,
    png: HashMap<u64, Option<Vec<u8>>>,
    /// Duplicate texture hash -> the hash the stores hold the texture under.
    alias: HashMap<u64, u64>,
}

impl Stores {
    /// The stores under `game`/data/ttdb and `game`/pack/*/data/ttdb.
    pub fn open(game: &Path) -> Stores {
        let mut files = Vec::new();
        let mut dirs = vec![game.join("data").join("ttdb")];
        if let Ok(rd) = std::fs::read_dir(game.join("pack")) {
            dirs.extend(rd.flatten().map(|e| e.path().join("data").join("ttdb")));
        }
        while let Some(d) = dirs.pop() {
            for e in std::fs::read_dir(&d).into_iter().flatten().flatten() {
                let p = e.path();
                if p.is_dir() {
                    dirs.push(p);
                } else if p.extension().is_some_and(|x| x.eq_ignore_ascii_case("ttpf")) {
                    files.push(p);
                }
            }
        }
        files.sort();
        let (mut index, mut stores) = (HashMap::new(), HashMap::new());
        for (i, f) in files.iter().enumerate() {
            match crate::ttpf::Store::open(f) {
                Ok(st) => {
                    for t in &st.textures {
                        index.entry(t.hash).or_insert(i);
                    }
                    stores.insert(i, st);
                }
                Err(err) => eprintln!("{}: {err:#}", f.display()),
            }
        }
        Stores { files, index, stores, png: HashMap::new(), alias: HashMap::new() }
    }

    /// Adds a duplicates table (`ttdb/globalduplicates.ztdup` of an archive; src/tables.rs reads it).
    pub fn duplicates(&mut self, d: &[u8]) -> Result<()> {
        self.alias.extend(crate::tables::duplicates(d)?);
        Ok(())
    }

    /// Every texture hash a store holds.
    pub fn hashes(&self) -> impl Iterator<Item = u64> + '_ {
        self.index.keys().copied()
    }

    /// The store file that holds a texture.
    pub fn file(&self, hash: u64) -> Option<&Path> {
        self.index.get(&hash).map(|&i| self.files[i].as_path())
    }

    /// Every store file that holds a texture, and the texture's entry there. A few are in two or more.
    pub fn all(&self, hash: u64) -> Vec<(&Path, &bcpack::ttpf::Texture)> {
        let entry = |i: usize| self.stores.get(&i)?.textures.iter().find(|t| t.hash == hash);
        self.files.iter().enumerate().filter_map(|(i, f)| Some((f.as_path(), entry(i)?))).collect()
    }

    /// A texture as PNG, when a store has it and it decodes.
    pub fn png(&mut self, hash: u64) -> Option<Vec<u8>> {
        let hash = self.stored(hash); // one image per stored texture, however many names reach it
        if let Some(p) = self.png.get(&hash) {
            return p.clone();
        }
        let got = self.decode(hash).map_err(|e| eprintln!("texture {hash:016x}: {e:#}")).ok().flatten();
        self.png.insert(hash, got.clone());
        got
    }

    /// Whether a store holds the texture `hash`, under its own hash or through a duplicates table.
    pub fn holds(&self, hash: u64) -> bool {
        self.index.contains_key(&self.stored(hash))
    }

    /// The hash the stores hold the texture `hash` under: its own, else the one a duplicates table names.
    pub(crate) fn stored(&self, hash: u64) -> u64 {
        if self.index.contains_key(&hash) { hash } else { self.alias.get(&hash).copied().unwrap_or(hash) }
    }

    fn decode(&self, hash: u64) -> Result<Option<Vec<u8>>> {
        let hash = self.stored(hash);
        let Some(&i) = self.index.get(&hash) else { return Ok(None) };
        let st = &self.stores[&i];
        Ok(Some(st.png(st.textures.iter().find(|t| t.hash == hash).unwrap())?))
    }
}

/// A normal map whose blue is 0 everywhere (BC5: x and y only) with its z made, sqrt(1 - x^2 - y^2), as glTF
/// wants it; None for one that has its z (BC1 and BC7 ones hold it in blue, about 255 on flat parts).
/// shortcut: green is kept as the game stores it; not checked against glTF's +Y (flip it if bumps look inverted)
fn with_z(png: &[u8]) -> Option<Vec<u8>> {
    let img = crate::texture::read_png(png).ok()?;
    if img.kind != crate::texture::Px::Rgba8 || img.px.chunks_exact(4).any(|p| p[2] != 0) {
        return None;
    }
    let mut px = img.px.clone();
    for p in px.chunks_exact_mut(4) {
        let (x, y) = (p[0] as f32 / 127.5 - 1.0, p[1] as f32 / 127.5 - 1.0);
        p[2] = (((1.0 - x * x - y * y).max(0.0).sqrt() + 1.0) * 127.5).round() as u8;
    }
    let mut out = Vec::new();
    let mut enc = png::Encoder::new(&mut out, img.width, img.height);
    enc.set_color(png::ColorType::Rgba);
    enc.set_depth(png::BitDepth::Eight);
    enc.write_header().ok()?.write_image_data(&px).ok()?;
    Some(out)
}

/// glTF binary of the drawables: a node and mesh per drawable, a primitive per geometry, a material
/// per shader with its diffuse texture and its normal map (PNG, from `tex`) when it has them. The game's Z-up axes
/// become glTF's Y-up ones. A drawable with bones also gets a node per bone, under one node of
/// their own, and a skin of them all; its geometries that follow bones are a second mesh on a
/// node with that skin (glTF wants every primitive of a skinned mesh to have joints). A drawable
/// without bones whose geometries follow some takes the skin before it: a ped's part after `join`.
pub fn glb(name: &str, ds: &[Drawable], tex: &mut dyn FnMut(u64) -> Option<Vec<u8>>) -> Result<Vec<u8>> {
    let mut bin: Vec<u8> = Vec::new();
    let (mut skins, mut roots) = (Vec::new(), Vec::new());
    let (mut views, mut accessors, mut meshes, mut nodes) = (Vec::new(), Vec::new(), Vec::new(), Vec::new());
    let (mut materials, mut textures, mut images) = (Vec::new(), Vec::new(), Vec::new());
    // a texture's image, by its hash and whether it is a normal map (whose PNG gets its z made when it lacks one)
    let mut image_of: HashMap<(u64, bool), Option<usize>> = HashMap::new();
    let mut view = |bin: &mut Vec<u8>, bytes: &[u8], target: Option<u32>| -> usize {
        while bin.len() % 4 != 0 {
            bin.push(0);
        }
        let mut v = json!({ "buffer": 0, "byteOffset": bin.len(), "byteLength": bytes.len() });
        if let Some(t) = target {
            v["target"] = t.into();
        }
        bin.extend_from_slice(bytes);
        views.push(v);
        views.len() - 1
    };
    for (di, d) in ds.iter().enumerate() {
        let label = if d.name.is_empty() { format!("{name}_{di}") } else { d.name.clone() };
        // a material for each shader a primitive uses, none for the rest (a drawable that shares its
        // group's shaders with others names them all)
        let mut slot = vec![None; d.diffuse.len()];
        for (si, h) in d.diffuse.iter().enumerate().filter(|(si, _)| d.geometries.iter().any(|g| g.shader == *si && !g.positions.is_empty())) {
            slot[si] = Some(materials.len());
            let mut m = json!({ "name": format!("drawable{di}_shader{si}"), "doubleSided": true,
                "pbrMetallicRoughness": { "metallicFactor": 0.0, "roughnessFactor": 0.8 } });
            let maps = [(*h, false), (d.bump.get(si).copied().flatten(), true)];
            for (h, normal) in maps {
                let Some(h) = h else { continue };
                let img = *image_of.entry((h, normal)).or_insert_with(|| {
                    tex(h).map(|png| if normal { with_z(&png).unwrap_or(png) } else { png }).map(|png| {
                        let v = view(&mut bin, &png, None);
                        images.push(json!({ "name": format!("{h:016x}"), "bufferView": v, "mimeType": "image/png" }));
                        images.len() - 1
                    })
                });
                if let Some(i) = img {
                    textures.push(json!({ "source": i, "sampler": 0 }));
                    if normal {
                        m["normalTexture"] = json!({ "index": textures.len() - 1 });
                    } else {
                        m["pbrMetallicRoughness"]["baseColorTexture"] = json!({ "index": textures.len() - 1 });
                    }
                }
            }
            materials.push(m);
        }
        let (mut prims, mut skinned) = (Vec::new(), Vec::new());
        // the second four bones of a vertex are written when any vertex of the drawable has them
        let sets = if d.geometries.iter().any(|g| g.weights.iter().any(|w| w[4..] != [0; 4])) { 2 } else { 1 };
        for (gi, g) in d.geometries.iter().enumerate() {
            if g.positions.is_empty() {
                continue;
            }
            let pos: Vec<[f32; 3]> = g.positions.iter().map(|p| [p[0], p[2], -p[1]]).collect();
            let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
            for p in &pos {
                for k in 0..3 {
                    lo[k] = lo[k].min(p[k]);
                    hi[k] = hi[k].max(p[k]);
                }
            }
            let pv = view(&mut bin, &pos.iter().flatten().flat_map(|f| f.to_le_bytes()).collect::<Vec<u8>>(), Some(34962));
            accessors.push(json!({ "bufferView": pv, "componentType": 5126, "count": pos.len(), "type": "VEC3", "min": lo, "max": hi }));
            let mut attrs = json!({ "POSITION": accessors.len() - 1 });
            if g.normals.len() == pos.len() {
                let nv = view(&mut bin, &g.normals.iter().flat_map(|n| [n[0], n[2], -n[1]]).flat_map(|f| f.to_le_bytes()).collect::<Vec<u8>>(), Some(34962));
                accessors.push(json!({ "bufferView": nv, "componentType": 5126, "count": pos.len(), "type": "VEC3" }));
                attrs["NORMAL"] = (accessors.len() - 1).into();
            }
            // glTF wants the sets numbered without a gap, so a skipped one goes out as zeros
            let none = vec![[0.0f32; 2]; pos.len()];
            let first = if g.more_uvs.is_empty() { g.uvs.as_ref() } else { Some(g.uvs.as_ref().unwrap_or(&none)) };
            for (set, uv) in first.into_iter().chain(g.more_uvs.iter().map(|s| s.as_ref().unwrap_or(&none))).enumerate() {
                let uvv = view(&mut bin, &uv.iter().flatten().flat_map(|f| f.to_le_bytes()).collect::<Vec<u8>>(), Some(34962));
                accessors.push(json!({ "bufferView": uvv, "componentType": 5126, "count": uv.len(), "type": "VEC2" }));
                attrs[format!("TEXCOORD_{set}")] = (accessors.len() - 1).into();
            }
            let follows = !g.joints.is_empty() && !(d.bones.is_empty() && skins.is_empty());
            for set in 0..if follows { sets } else { 0 } {
                let jv = view(&mut bin, &g.joints.iter().flat_map(|j| &j[4 * set..4 * set + 4]).flat_map(|j| j.to_le_bytes()).collect::<Vec<u8>>(), Some(34962));
                accessors.push(json!({ "bufferView": jv, "componentType": 5123, "count": pos.len(), "type": "VEC4" }));
                attrs[format!("JOINTS_{set}")] = (accessors.len() - 1).into();
                let wv = view(&mut bin, &g.weights.iter().flat_map(|w| &w[4 * set..4 * set + 4]).copied().collect::<Vec<u8>>(), Some(34962));
                accessors.push(json!({ "bufferView": wv, "componentType": 5121, "normalized": true, "count": pos.len(), "type": "VEC4" }));
                attrs[format!("WEIGHTS_{set}")] = (accessors.len() - 1).into();
            }
            let mut p = json!({ "attributes": attrs, "extras": { "vicerpf": { "drawable": di, "geometry": gi } } });
            if g.indices.is_empty() {
                p["mode"] = 0.into(); // points
            } else {
                let iv = view(&mut bin, &g.indices.iter().flat_map(|i| i.to_le_bytes()).collect::<Vec<u8>>(), Some(34963));
                accessors.push(json!({ "bufferView": iv, "componentType": 5125, "count": g.indices.len(), "type": "SCALAR" }));
                p["indices"] = (accessors.len() - 1).into();
            }
            if let Some(&Some(m)) = slot.get(g.shader) {
                // a second geometry on one shader gets a copy of the material, named for it (`material_name`)
                let m = match material_name(d, di, gi) {
                    Some(n) if !n.ends_with(&format!("_shader{}", g.shader)) => {
                        let mut copy = materials[m].clone();
                        copy["name"] = n.into();
                        materials.push(copy);
                        materials.len() - 1
                    }
                    _ => m,
                };
                p["material"] = m.into();
            }
            if follows { skinned.push(p) } else { prims.push(p) }
        }
        if !prims.is_empty() {
            meshes.push(json!({ "name": label, "primitives": prims }));
            nodes.push(json!({ "name": label, "mesh": meshes.len() - 1 }));
            roots.push(nodes.len() - 1);
        }
        if d.bones.is_empty() {
            if !skinned.is_empty() {
                meshes.push(json!({ "name": format!("{label}_skinned"), "primitives": skinned }));
                nodes.push(json!({ "name": format!("{label}_skinned"), "mesh": meshes.len() - 1, "skin": skins.len() - 1 }));
                roots.push(nodes.len() - 1);
            }
            continue;
        }
        let base = nodes.len();
        let mut children = vec![Vec::new(); d.bones.len() + 1];
        for (i, b) in d.bones.iter().enumerate() {
            children[b.parent.unwrap_or(d.bones.len())].push(base + i);
        }
        let mut inverse = Vec::with_capacity(64 * d.bones.len());
        for (b, kids) in d.bones.iter().zip(&children) {
            let (t, q, s, m) = (b.translation, b.rotation, b.scale, &b.inverse_bind);
            let mut n = json!({ "name": if b.name.is_empty() { format!("{:08x}", b.hash) } else { b.name.clone() },
                "translation": [t[0], t[2], -t[1]], "rotation": [q[0], q[2], -q[1], q[3]], "scale": [s[0], s[2], s[1]] });
            if !kids.is_empty() {
                n["children"] = json!(kids);
            }
            nodes.push(n);
            // the axes turn on both sides of the matrix; its fourth row is not the entry's (it has other values there)
            for column in [[m[0], m[2], -m[1], 0.0], [m[8], m[10], -m[9], 0.0], [-m[4], -m[6], m[5], 0.0], [m[12], m[14], -m[13], 1.0]] {
                inverse.extend(column.iter().flat_map(|f| f.to_le_bytes()));
            }
        }
        nodes.push(json!({ "name": format!("{label}_skeleton"), "children": children[d.bones.len()] }));
        roots.push(nodes.len() - 1);
        let iv = view(&mut bin, &inverse, None);
        accessors.push(json!({ "bufferView": iv, "componentType": 5126, "count": d.bones.len(), "type": "MAT4" }));
        skins.push(json!({ "name": label, "joints": (base..base + d.bones.len()).collect::<Vec<_>>(),
            "inverseBindMatrices": accessors.len() - 1, "skeleton": nodes.len() - 1 }));
        if !skinned.is_empty() {
            meshes.push(json!({ "name": format!("{label}_skinned"), "primitives": skinned }));
            nodes.push(json!({ "name": format!("{label}_skinned"), "mesh": meshes.len() - 1, "skin": skins.len() - 1 }));
            roots.push(nodes.len() - 1);
        }
    }
    ensure!(!meshes.is_empty(), "no geometry");
    let mut doc = json!({
        "asset": { "version": "2.0", "generator": concat!("vicerpf ", env!("CARGO_PKG_VERSION")) },
        "scene": 0,
        "scenes": [{ "nodes": roots }],
        "nodes": nodes, "meshes": meshes, "accessors": accessors, "bufferViews": views,
        "buffers": [{ "byteLength": bin.len() }],
    });
    if !skins.is_empty() {
        doc["skins"] = Value::Array(skins);
    }
    if !materials.is_empty() {
        doc["materials"] = Value::Array(materials);
    }
    if !images.is_empty() {
        doc["images"] = Value::Array(images);
        doc["textures"] = Value::Array(textures);
        doc["samplers"] = json!([{ "wrapS": 10497, "wrapT": 10497 }]);
    }
    let mut js = serde_json::to_vec(&doc)?;
    while js.len() % 4 != 0 {
        js.push(b' ');
    }
    while bin.len() % 4 != 0 {
        bin.push(0);
    }
    let total = 12 + 8 + js.len() + 8 + bin.len();
    ensure!(total <= u32::MAX as usize, "the model is over 4 GiB");
    let mut out = Vec::with_capacity(total);
    out.extend_from_slice(b"glTF");
    out.extend_from_slice(&2u32.to_le_bytes());
    out.extend_from_slice(&(total as u32).to_le_bytes());
    out.extend_from_slice(&(js.len() as u32).to_le_bytes());
    out.extend_from_slice(b"JSON");
    out.extend_from_slice(&js);
    out.extend_from_slice(&(bin.len() as u32).to_le_bytes());
    out.extend_from_slice(b"BIN\0");
    out.extend_from_slice(&bin);
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put_u16(buf: &mut [u8], o: usize, v: u16) {
        buf[o..o + 2].copy_from_slice(&v.to_le_bytes());
    }
    fn put_u32(buf: &mut [u8], o: usize, v: u32) {
        buf[o..o + 4].copy_from_slice(&v.to_le_bytes());
    }
    fn put_u64(buf: &mut [u8], o: usize, v: u64) {
        buf[o..o + 8].copy_from_slice(&v.to_le_bytes());
    }
    fn put_f32(buf: &mut [u8], o: usize, v: f32) {
        buf[o..o + 4].copy_from_slice(&v.to_le_bytes());
    }

    #[test]
    fn drawable_scan_keeps_only_lod0_and_never_merges_lod2_shell() {
        let virt = 0x1000usize;
        let phys = 0x1000usize;
        let mut buf = vec![0u8; virt + phys];
        let vptr = |off: usize| 0x5000_0000u64 + off as u64;
        let pptr = |off: usize| 0x6000_0000u64 + off as u64;

        // Shared vertex declaration: stream 0 = 12-byte float3 positions (format 6) at offset 0.
        let decl = 0x200usize;
        buf[decl + 0xD0] = 12;
        buf[decl + 0x104] = 6;

        // Helper to place a minimal 1-model, 1-geometry LOD list with `tris` triangles.
        let build_lod = |buf: &mut [u8],
                         list_off: usize,
                         model_off: usize,
                         geo_off: usize,
                         vb_off: usize,
                         ml_ptr_off: usize,
                         ml_off: usize,
                         vd_phys: usize,
                         md_phys: usize,
                         tris: usize| {
            // Model list: ptr to [model_off] at +0, count=1 at +8.
            let arr_off = list_off + 0x10;
            put_u64(buf, list_off, vptr(arr_off));
            put_u16(buf, list_off + 8, 1);
            put_u64(buf, arr_off, vptr(model_off));

            // Model: ptr to [geo_off] at +8, geom count=1 at +0x36.
            let garr_off = model_off + 0x40;
            put_u64(buf, model_off + 8, vptr(garr_off));
            put_u16(buf, model_off + 0x36, 1);
            put_u64(buf, garr_off, vptr(geo_off));

            // Geometry: vb at +8, meshlet ptr-ptr at +0x40.
            put_u64(buf, geo_off + 8, vptr(vb_off));
            put_u64(buf, geo_off + 0x40, vptr(ml_ptr_off));
            put_u64(buf, ml_ptr_off, vptr(ml_off));

            // Vertex buffer: count at +8, stride=12 at +0xC, phys ptr at +0x18, decl at +0x40.
            let nverts = tris * 3;
            put_u32(buf, vb_off + 8, nverts as u32);
            put_u16(buf, vb_off + 0xC, 12);
            put_u64(buf, vb_off + 0x18, pptr(vd_phys));
            put_u64(buf, vb_off + 0x40, vptr(decl));
            for v in 0..nverts {
                put_f32(buf, virt + vd_phys + v * 12, v as f32);
                put_f32(buf, virt + vd_phys + v * 12 + 4, 1.0);
                put_f32(buf, virt + vd_phys + v * 12 + 8, 2.0);
            }

            // Meshlet buffer: 1 meshlet with `tris` triangles and `nverts` u16 refs.
            let md_len = 12 + 16 + 4 * tris + 2 * nverts;
            put_u32(buf, ml_off + 8, md_len as u32);
            put_u16(buf, ml_off + 0xC, 1);
            put_u64(buf, ml_off + 0x18, pptr(md_phys));
            let md = virt + md_phys;
            put_u16(buf, md, 1); // cnt = 1
            put_u32(buf, md + 4, tris as u32);
            put_u32(buf, md + 8, nverts as u32);
            // meshlet 0 starts at (v=0, t=0) -> already zeroed
            let tris_at = md + 12 + 16;
            for t in 0..tris {
                let a = (t * 3) as u32;
                let b = (t * 3 + 1) as u32;
                let c = (t * 3 + 2) as u32;
                put_u32(buf, tris_at + 4 * t, a | (b << 7) | (c << 14));
            }
            let refs_at = tris_at + 4 * tris;
            for v in 0..nverts {
                put_u16(buf, refs_at + 2 * v, v as u16);
            }
        };

        // Drawable at 0x00: shader group at 0x100, bounds at +0x20 left 0 (triggers the o+0x10 bug!).
        let sg = 0x100usize;
        put_u64(&mut buf, 0x10, vptr(sg));
        // LOD 0 (2 triangles = 6 indices) at +0x50, LOD 2 (1 triangle = 3 indices) at +0x60.
        let lod0_list = 0x400;
        let lod2_list = 0x700;
        put_u64(&mut buf, 0x50, vptr(lod0_list));
        put_u64(&mut buf, 0x60, vptr(lod2_list));

        build_lod(&mut buf, lod0_list, 0x440, 0x4A0, 0x500, 0x560, 0x580, 0x000, 0x200, 2);
        build_lod(&mut buf, lod2_list, 0x740, 0x7A0, 0x800, 0x860, 0x880, 0x400, 0x600, 1);

        let ds = drawables(&buf, virt).unwrap();
        assert_eq!(ds.len(), 1, "LOD 2 at d0+0x60 must not be emitted as a second drawable");
        assert_eq!(ds[0].geometries.len(), 1);
        assert_eq!(ds[0].geometries[0].indices.len(), 6, "only LOD 0 triangles kept");
        assert_eq!(locate(&buf, virt).unwrap().len(), 1);
        assert_eq!(shader_names(&buf, virt).unwrap().len(), 1);
    }
}

