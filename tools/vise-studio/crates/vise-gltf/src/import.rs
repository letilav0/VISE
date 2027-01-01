//! glTF 2.0 binary (`.glb`) reader. Active scene, embedded BIN only.

use crate::axes::{aabb_of, y_up_to_z_up};
use serde_json::Value;
use vise_studio_api::{MeshBuffers, StudioError, StudioResult};

const BYTE_U: u32 = 5121;
const FLOAT: u32 = 5126;
const UNSIGNED_SHORT: u32 = 5123;
const UNSIGNED_INT: u32 = 5125;
const JSON_CHUNK: u32 = 0x4E4F_534A;
const BIN_CHUNK: u32 = 0x004E_4942;

/// Parse a GLB 2.0 blob into Z-up [`MeshBuffers`].
///
/// `POSITION` is required. `NORMAL`, `TEXCOORD_0`, `JOINTS_0`/`JOINTS_1`
/// (`UNSIGNED_BYTE` or `UNSIGNED_SHORT`), `WEIGHTS_0`/`WEIGHTS_1` (`FLOAT`,
/// normalized `UNSIGNED_BYTE`, or normalized `UNSIGNED_SHORT`), and `indices`
/// (`UNSIGNED_BYTE`, `UNSIGNED_SHORT`, or `UNSIGNED_INT`) are read when present.
/// Every triangle primitive in the scene is kept. Node `matrix` or TRS is
/// applied to positions, and the inverse-transpose of that matrix to normals.
/// A second skin set is packed into four influences and renormalized when a
/// positive weight is dropped. The AABB is recomputed from the converted positions.
pub fn import_glb(bytes: &[u8]) -> StudioResult<MeshBuffers> {
    with_submeshes(bytes).map(|(mesh, _)| mesh)
}

// Re-export companion operations alongside the existing function through lib.rs.
pub mod import_glb {
    pub use super::{aligned_binary, donor_extras, is_donor, with_submeshes};
}

fn parse(bytes: &[u8]) -> StudioResult<(Value, &[u8], usize)> {
    if bytes.len() < 12 {
        return Err(StudioError::invalid_format("GLB header is truncated").with_offset(0));
    }
    let magic = u32::from_le_bytes(bytes[0..4].try_into().unwrap());
    if magic != 0x4654_6C67 {
        return Err(StudioError::invalid_format("GLB magic mismatch").with_offset(0));
    }
    let version = u32::from_le_bytes(bytes[4..8].try_into().unwrap());
    if version != 2 {
        return Err(
            StudioError::invalid_format(format!("unsupported GLB version {version}"))
                .with_offset(4),
        );
    }
    let total = u32::from_le_bytes(bytes[8..12].try_into().unwrap()) as usize;
    if total != bytes.len() {
        return Err(StudioError::invalid_format(format!(
            "GLB length {total} does not match buffer {}",
            bytes.len()
        ))
        .with_offset(8));
    }
    if total < 20 {
        return Err(StudioError::invalid_format("GLB has no JSON chunk").with_offset(12));
    }

    let mut offset = 12usize;
    let mut json: Option<&[u8]> = None;
    let mut origin = 0;
    let mut bin: Option<&[u8]> = None;
    let mut chunk_index = 0u32;
    while offset + 8 <= total {
        let chunk_len = u32::from_le_bytes(bytes[offset..offset + 4].try_into().unwrap()) as usize;
        let chunk_type = u32::from_le_bytes(bytes[offset + 4..offset + 8].try_into().unwrap());
        if chunk_len % 4 != 0 {
            return Err(StudioError::invalid_format(format!(
                "GLB chunk {chunk_index} length {chunk_len} is not a multiple of 4"
            ))
            .with_offset(offset as u64));
        }
        let data_at = offset + 8;
        let data_end = data_at.checked_add(chunk_len).ok_or_else(|| {
            StudioError::out_of_bounds("GLB chunk length overflow").with_offset(offset as u64)
        })?;
        if data_end > total {
            return Err(StudioError::out_of_bounds(format!(
                "GLB chunk {chunk_index} overruns the file"
            ))
            .with_offset(offset as u64));
        }
        let data = &bytes[data_at..data_end];
        if chunk_index == 0 && chunk_type != JSON_CHUNK {
            return Err(StudioError::invalid_format("first GLB chunk must be JSON")
                .with_offset(offset as u64));
        }
        match chunk_type {
            JSON_CHUNK => {
                if json.is_some() {
                    return Err(StudioError::invalid_format("duplicate JSON chunk")
                        .with_offset(offset as u64));
                }
                json = Some(data);
            }
            BIN_CHUNK => {
                if bin.is_some() {
                    return Err(StudioError::invalid_format("duplicate BIN chunk")
                        .with_offset(offset as u64));
                }
                origin = data_at;
                bin = Some(data);
            }
            _ => {}
        }
        offset = data_end;
        chunk_index += 1;
    }
    if offset != total {
        return Err(
            StudioError::invalid_format("truncated GLB chunk header").with_offset(offset as u64)
        );
    }
    let json = json.ok_or_else(|| StudioError::invalid_format("GLB is missing the JSON chunk"))?;
    let mut bin = bin.unwrap_or(&[]);
    let text = std::str::from_utf8(json)
        .map_err(|_| StudioError::invalid_format("GLB JSON chunk is not utf-8"))?;
    let root: Value = serde_json::from_str(text.trim_end())
        .map_err(|err| StudioError::invalid_format(format!("GLB JSON parse failed: {err}")))?;

    let asset_version = root
        .get("asset")
        .and_then(|a| a.get("version"))
        .and_then(|v| v.as_str())
        .unwrap_or("");
    if !asset_version.starts_with("2.") {
        return Err(StudioError::invalid_format(format!(
            "unsupported glTF asset version '{asset_version}'"
        )));
    }

    let buffers = root.get("buffers").and_then(|v| v.as_array());
    if let Some(buffers) = buffers {
        if let Some(buffer) = buffers.first() {
            if buffer.get("uri").is_some() {
                return Err(StudioError::invalid_format(
                    "external glTF buffers are not supported",
                ));
            }
            let len = json_u32(buffer.get("byteLength")).ok_or_else(|| {
                StudioError::invalid_format("buffer is missing byteLength")
            })? as usize;
            if len > bin.len() {
                return Err(StudioError::out_of_bounds(format!(
                    "buffer byteLength {len} exceeds BIN chunk {}",
                    bin.len()
                )));
            }
            // Ignore chunk padding and anything past the declared buffer.
            bin = &bin[..len];
        }
    }

    Ok((root, bin, origin))
}

type Matrix = [f32; 16];
const ID: Matrix = [
    1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.,
];

fn array<const N: usize>(v: &Value, default: [f32; N]) -> StudioResult<[f32; N]> {
    if v.is_null() {
        return Ok(default);
    }
    let mut values = default;
    let src = v
        .as_array()
        .filter(|a| a.len() == N)
        .ok_or_else(|| StudioError::invalid_format("invalid node transform length"))?;
    for (dst, x) in values.iter_mut().zip(src) {
        *dst = x
            .as_f64()
            .ok_or_else(|| StudioError::invalid_format("invalid node transform"))?
            as f32;
    }
    Ok(values)
}

fn local(n: &Value) -> StudioResult<Matrix> {
    if !n["matrix"].is_null() {
        let m = array(&n["matrix"], ID)?;
        if m.iter().any(|c| !c.is_finite()) || m[3] != 0.0 || m[7] != 0.0 || m[11] != 0.0 || m[15] != 1.0
        {
            return Err(StudioError::invalid_format(
                "node matrix must be a finite affine transform",
            ));
        }
        return Ok(m);
    }
    let [x, y, z, w] = array(&n["rotation"], [0., 0., 0., 1.])?;
    let [a, b, c] = array(&n["scale"], [1.; 3])?;
    let [tx, ty, tz] = array(&n["translation"], [0.; 3])?;
    for component in [x, y, z, w, a, b, c, tx, ty, tz] {
        if !component.is_finite() {
            return Err(StudioError::invalid_format(
                "node TRS contains a non-finite component",
            ));
        }
    }
    let len = (x * x + y * y + z * z + w * w).sqrt();
    if !(len.is_finite() && len > 0.0) {
        return Err(StudioError::invalid_format(
            "node rotation quaternion has zero length",
        ));
    }
    let (x, y, z, w) = (x / len, y / len, z / len, w / len);
    Ok([
        (1. - 2. * (y * y + z * z)) * a,
        2. * (x * y + z * w) * a,
        2. * (x * z - y * w) * a,
        0.,
        2. * (x * y - z * w) * b,
        (1. - 2. * (x * x + z * z)) * b,
        2. * (y * z + x * w) * b,
        0.,
        2. * (x * z + y * w) * c,
        2. * (y * z - x * w) * c,
        (1. - 2. * (x * x + y * y)) * c,
        0.,
        tx,
        ty,
        tz,
        1.,
    ])
}
fn multiply(a: Matrix, b: Matrix) -> Matrix {
    std::array::from_fn(|i| (0..4).map(|k| a[4 * k + i % 4] * b[4 * (i / 4) + k]).sum())
}
fn point(m: Matrix, p: [f32; 3]) -> [f32; 3] {
    std::array::from_fn(|i| m[i] * p[0] + m[4 + i] * p[1] + m[8 + i] * p[2] + m[12 + i])
}
fn unit(v: [f32; 3]) -> [f32; 3] {
    let len = v[0].hypot(v[1]).hypot(v[2]);
    if len > 0. {
        v.map(|x| x / len)
    } else {
        v
    }
}
fn inverse(m: Matrix) -> StudioResult<Matrix> {
    let mut inv = ID;
    for i in 0..3 {
        for j in 0..3 {
            let a = (i + 1) % 3 * 4;
            let b = (i + 2) % 3 * 4;
            let c = (j + 1) % 3;
            let d = (j + 2) % 3;
            inv[4 * j + i] = m[a + c] * m[b + d] - m[a + d] * m[b + c];
        }
    }
    let det: f32 = (0..3).map(|k| m[k] * inv[k * 4]).sum();
    if det == 0. || !det.is_finite() {
        return Err(StudioError::invalid_format("singular mesh node transform"));
    }
    for x in &mut inv[..12] {
        *x /= det;
    }
    let t = point(inv, [-m[12], -m[13], -m[14]]);
    inv[12..15].copy_from_slice(&t);
    Ok(inv)
}
fn transpose_normal(m: Matrix, n: [f32; 3]) -> [f32; 3] {
    unit(std::array::from_fn(|i| {
        (0..3).map(|k| m[i * 4 + k] * n[k]).sum()
    }))
}

fn instances(root: &Value) -> StudioResult<Vec<(usize, Matrix)>> {
    let nodes = root["nodes"].as_array().map_or(&[][..], Vec::as_slice);
    if nodes.is_empty() {
        return Ok((0..root["meshes"].as_array().map_or(0, Vec::len))
            .map(|i| (i, ID))
            .collect());
    }
    let index = |v: &Value| {
        json_u32(Some(v))
            .map(|i| i as usize)
            .ok_or_else(|| StudioError::invalid_format("invalid node or mesh index"))
    };
    let mut stack = Vec::new();
    if let Some(scenes) = root["scenes"].as_array() {
        let scene = scenes
            .get(json_u32(root.get("scene")).unwrap_or(0) as usize)
            .ok_or_else(|| StudioError::invalid_format("missing scene"))?;
        for n in scene["nodes"].as_array().into_iter().flatten().rev() {
            stack.push((index(n)?, ID))
        }
    } else {
        let mut children = std::collections::HashSet::new();
        for n in nodes {
            for c in n["children"].as_array().into_iter().flatten() {
                children.insert(index(c)?);
            }
        }
        stack.extend(
            (0..nodes.len())
                .rev()
                .filter(|i| !children.contains(i))
                .map(|i| (i, ID)),
        );
    }
    let mut seen = std::collections::HashSet::new();
    let mut out = Vec::new();
    while let Some((i, parent)) = stack.pop() {
        if !seen.insert(i) {
            return Err(StudioError::invalid_format("cycle or repeated scene node"));
        }
        let node = nodes
            .get(i)
            .ok_or_else(|| StudioError::invalid_format("missing scene node"))?;
        let world = multiply(parent, local(node)?);
        if let Some(m) = node.get("mesh") {
            out.push((index(m)?, world))
        }
        for c in node["children"].as_array().into_iter().flatten().rev() {
            stack.push((index(c)?, world))
        }
    }
    Ok(out)
}

fn append<T: Default + Clone>(dst: &mut Vec<T>, src: Vec<T>, base: usize, count: usize) {
    if !src.is_empty() || !dst.is_empty() {
        dst.resize(base, T::default());
        dst.extend(src);
        dst.resize(base + count, T::default());
    }
}

pub fn with_submeshes(bytes: &[u8]) -> StudioResult<(MeshBuffers, Vec<vise_studio_api::Submesh>)> {
    let (root, bin, _) = parse(bytes)?;
    let mut merged: Option<MeshBuffers> = None;
    let mut groups = Vec::new();
    for (i, world) in instances(&root)? {
        let mesh = root["meshes"]
            .get(i)
            .ok_or_else(|| StudioError::invalid_format("missing mesh"))?;
        for prim in mesh["primitives"].as_array().into_iter().flatten() {
            if prim["mode"].as_u64() == Some(0) {
                continue;
            }
            let mut part = read_part(&root, bin, mesh, prim)?;
            match prim["mode"].as_u64().unwrap_or(4) {
                4 => {}
                mode @ (5 | 6) => {
                    let source = std::mem::take(&mut part.indices);
                    for i in 2..source.len() {
                        let triangle = match mode {
                            6 => [source[0], source[i - 1], source[i]],
                            _ if i % 2 == 1 => [source[i - 1], source[i - 2], source[i]],
                            _ => [source[i - 2], source[i - 1], source[i]],
                        };
                        part.indices.extend(triangle);
                    }
                }
                _ => {
                    return Err(StudioError::invalid_format(
                        "only triangle lists, strips and fans are supported",
                    ))
                }
            }
            if world != ID {
                let inv = inverse(world)?;
                for p in &mut part.positions {
                    *p = y_up_to_z_up(point(world, crate::z_up_to_y_up(*p)));
                    if p.iter().any(|c| !c.is_finite()) {
                        return Err(StudioError::invalid_format(
                            "transformed position is not finite",
                        ));
                    }
                }
                if !part.normals.is_empty() {
                    for n in &mut part.normals {
                        *n = y_up_to_z_up(transpose_normal(inv, crate::z_up_to_y_up(*n)));
                        if n.iter().any(|c| !c.is_finite()) {
                            return Err(StudioError::invalid_format(
                                "transformed normal is not finite",
                            ));
                        }
                    }
                }
            }
            if part.indices.is_empty() || part.indices.len() % 3 != 0 {
                return Err(StudioError::invalid_format(
                    "triangle primitive requires a nonempty multiple of three indices",
                ));
            }
            let start = merged.as_ref().map_or(0, |m| m.indices.len());
            let index_start = u32::try_from(start).map_err(|_| {
                StudioError::invalid_format("merged mesh exceeds u32 limits")
            })?;
            let index_count = u32::try_from(part.indices.len()).map_err(|_| {
                StudioError::invalid_format("merged mesh exceeds u32 limits")
            })?;
            groups.push(vise_studio_api::Submesh {
                index_start,
                index_count,
                name: part.name.clone(),
                material: part.material.clone(),
            });
            if let Some(m) = &mut merged {
                let base = m.positions.len();
                let count = part.positions.len();
                if base.checked_add(count).is_none_or(|n| n > u32::MAX as usize)
                    || start
                        .checked_add(part.indices.len())
                        .is_none_or(|n| n > u32::MAX as usize)
                {
                    return Err(StudioError::invalid_format(
                        "merged mesh exceeds u32 limits",
                    ));
                }
                m.positions.extend(part.positions);
                m.indices
                    .extend(part.indices.into_iter().map(|x| x + base as u32));
                append(&mut m.normals, part.normals, base, count);
                append(&mut m.uvs, part.uvs, base, count);
                append(&mut m.joints, part.joints, base, count);
                append(&mut m.weights, part.weights, base, count);
            } else {
                merged = Some(part)
            }
        }
    }
    let mut mesh =
        merged.ok_or_else(|| StudioError::invalid_format("scene has no mesh primitives"))?;
    (mesh.aabb_min, mesh.aabb_max) = aabb_of(&mesh.positions);
    Ok((mesh, groups))
}

fn read_part(
    root: &Value,
    bin: &[u8],
    mesh: &Value,
    primitive: &Value,
) -> StudioResult<MeshBuffers> {
    let attributes = &primitive["attributes"];
    let accessors = root
        .get("accessors")
        .and_then(|v| v.as_array())
        .ok_or_else(|| StudioError::invalid_format("glTF has no accessors"))?;
    let views = root
        .get("bufferViews")
        .and_then(|v| v.as_array())
        .ok_or_else(|| StudioError::invalid_format("glTF has no bufferViews"))?;
    let position_acc = attr_index(attributes, "POSITION")?;
    let positions_y = read_vec3(bin, views, accessors, position_acc)?;
    if positions_y.is_empty() {
        return Err(StudioError::invalid_format("POSITION accessor is empty"));
    }
    let positions: Vec<[f32; 3]> = positions_y.into_iter().map(y_up_to_z_up).collect();
    let vertex_count = positions.len();

    let normals = if attributes.get("NORMAL").is_some() {
        let acc = attr_index(attributes, "NORMAL")?;
        let raw = read_vec3(bin, views, accessors, acc)?;
        if raw.len() != vertex_count {
            return Err(StudioError::invalid_format(
                "NORMAL count does not match POSITION",
            ));
        }
        raw.into_iter().map(y_up_to_z_up).collect()
    } else {
        Vec::new()
    };

    let uvs = if attributes.get("TEXCOORD_0").is_some() {
        let acc = attr_index(attributes, "TEXCOORD_0")?;
        let raw = read_vec2(bin, views, accessors, acc)?;
        if raw.len() != vertex_count {
            return Err(StudioError::invalid_format(
                "TEXCOORD_0 count does not match POSITION",
            ));
        }
        raw
    } else {
        Vec::new()
    };

    let (joints, weights) = read_skin(bin, views, accessors, attributes, vertex_count)?;

    let indices = if let Some(index_value) = primitive.get("indices") {
        let acc = json_u32(Some(index_value)).ok_or_else(|| {
            StudioError::invalid_format("primitive indices is not an accessor index")
        })?;
        read_indices(bin, views, accessors, acc, vertex_count)?
    } else {
        let count = u32::try_from(vertex_count).map_err(|_| {
            StudioError::invalid_format("POSITION count exceeds u32")
        })?;
        (0..count).collect()
    };

    let name = mesh
        .get("name")
        .and_then(|v| v.as_str())
        .or_else(|| {
            root.get("nodes")
                .and_then(|n| n.as_array())
                .and_then(|n| n.first())
                .and_then(|n| n.get("name"))
                .and_then(|v| v.as_str())
        })
        .unwrap_or("mesh")
        .to_string();

    let named = if let Some(index_value) = primitive.get("material") {
        let index = json_u32(Some(index_value)).ok_or_else(|| {
            StudioError::invalid_format("primitive material is not an index")
        })?;
        let materials = root
            .get("materials")
            .and_then(|m| m.as_array())
            .ok_or_else(|| StudioError::invalid_format("primitive material index has no materials"))?;
        materials
            .get(index as usize)
            .ok_or_else(|| StudioError::out_of_bounds(format!("material {index} is missing")))?
            .get("name")
            .and_then(|n| n.as_str())
            .unwrap_or("")
            .to_string()
    } else {
        String::new()
    };
    let material = if !named.is_empty() {
        named
    } else {
        primitive
            .get("extras")
            .and_then(|e| e.get("vicerpf"))
            .and_then(|v| v.get("material"))
            .and_then(|m| m.as_str())
            .filter(|s| !s.is_empty())
            .unwrap_or("")
            .to_string()
    };

    let (aabb_min, aabb_max) = aabb_of(&positions);
    Ok(MeshBuffers {
        name,
        material,
        lod: 0,
        positions,
        normals,
        uvs,
        indices,
        joints,
        weights,
        aabb_min,
        aabb_max,
    })
}

fn attr_index(attributes: &Value, name: &str) -> StudioResult<u32> {
    json_u32(attributes.get(name))
        .ok_or_else(|| StudioError::invalid_format(format!("missing or invalid {name} accessor")))
}

struct View {
    byte_offset: usize,
    byte_length: usize,
    byte_stride: Option<usize>,
}

fn lookup_view(views: &[Value], index: u32) -> StudioResult<View> {
    let view = views
        .get(index as usize)
        .ok_or_else(|| StudioError::out_of_bounds(format!("bufferView {index} is missing")))?;
    let buffer = json_u32(view.get("buffer")).unwrap_or(0);
    if buffer != 0 {
        return Err(StudioError::invalid_format(
            "only buffer 0 (the GLB BIN chunk) is supported",
        ));
    }
    let byte_offset = json_u32(view.get("byteOffset")).unwrap_or(0) as usize;
    let byte_length = json_u32(view.get("byteLength")).ok_or_else(|| {
        StudioError::invalid_format(format!("bufferView {index} is missing byteLength"))
    })? as usize;
    let byte_stride = json_u32(view.get("byteStride")).map(|v| v as usize);
    Ok(View {
        byte_offset,
        byte_length,
        byte_stride,
    })
}

struct AccMeta {
    view: View,
    byte_offset: usize,
    component_type: u32,
    count: usize,
    ty: String,
    normalized: bool,
}

fn lookup_accessor(views: &[Value], accessors: &[Value], index: u32) -> StudioResult<AccMeta> {
    let acc = accessors
        .get(index as usize)
        .ok_or_else(|| StudioError::out_of_bounds(format!("accessor {index} is missing")))?;
    if acc.get("sparse").is_some_and(|s| !s.is_null()) {
        return Err(StudioError::invalid_format(format!(
            "accessor {index} is sparse, which is not supported"
        )));
    }
    let view_index = json_u32(acc.get("bufferView")).ok_or_else(|| {
        StudioError::invalid_format(format!("accessor {index} has no bufferView"))
    })?;
    let view = lookup_view(views, view_index)?;
    let byte_offset = json_u32(acc.get("byteOffset")).unwrap_or(0) as usize;
    let component_type = json_u32(acc.get("componentType")).ok_or_else(|| {
        StudioError::invalid_format(format!("accessor {index} has no componentType"))
    })?;
    let count = json_u32(acc.get("count"))
        .ok_or_else(|| StudioError::invalid_format(format!("accessor {index} has no count")))?
        as usize;
    let ty = acc
        .get("type")
        .and_then(|v| v.as_str())
        .unwrap_or("")
        .to_string();
    let normalized = acc
        .get("normalized")
        .and_then(|v| v.as_bool())
        .unwrap_or(false);
    Ok(AccMeta {
        view,
        byte_offset,
        component_type,
        count,
        ty,
        normalized,
    })
}

fn component_size(component_type: u32) -> StudioResult<usize> {
    match component_type {
        5120 | 5121 => Ok(1),
        5122 | 5123 => Ok(2),
        5125 | 5126 => Ok(4),
        other => Err(StudioError::invalid_format(format!(
            "unsupported componentType {other}"
        ))),
    }
}

fn type_width(ty: &str) -> StudioResult<usize> {
    match ty {
        "SCALAR" => Ok(1),
        "VEC2" => Ok(2),
        "VEC3" => Ok(3),
        "VEC4" => Ok(4),
        other => Err(StudioError::invalid_format(format!(
            "unsupported accessor type {other}"
        ))),
    }
}

fn element_at<'a>(bin: &'a [u8], meta: &AccMeta) -> StudioResult<(usize, usize, usize)> {
    let comp = component_size(meta.component_type)?;
    let width = type_width(&meta.ty)?;
    let tightly = comp * width;
    let stride = meta.view.byte_stride.unwrap_or(tightly);
    if meta.view.byte_stride.is_some() && stride % 4 != 0 {
        return Err(StudioError::invalid_format(
            "bufferView byteStride must be a multiple of 4",
        ));
    }
    if stride < tightly {
        return Err(StudioError::invalid_format(
            "bufferView byteStride is smaller than the accessor element",
        ));
    }
    let start = meta
        .view
        .byte_offset
        .checked_add(meta.byte_offset)
        .ok_or_else(|| StudioError::out_of_bounds("accessor offset overflow"))?;
    if start % comp != 0 {
        return Err(StudioError::invalid_format(
            "accessor byte offset is not aligned to its component size",
        ));
    }
    let view_end = meta
        .view
        .byte_offset
        .checked_add(meta.view.byte_length)
        .ok_or_else(|| StudioError::out_of_bounds("bufferView range overflow"))?;
    if meta.count > 0 {
        let last = start
            .checked_add(
                (meta.count - 1)
                    .checked_mul(stride)
                    .ok_or_else(|| StudioError::out_of_bounds("accessor span overflow"))?,
            )
            .and_then(|v| v.checked_add(tightly))
            .ok_or_else(|| StudioError::out_of_bounds("accessor span overflow"))?;
        if last > view_end || view_end > bin.len() || start > bin.len() {
            return Err(StudioError::out_of_bounds(format!(
                "accessor spans past the buffer (need {last}, view ends {view_end}, bin {})",
                bin.len()
            )));
        }
    }
    Ok((start, stride, tightly))
}

fn slot_at(start: usize, index: usize, stride: usize) -> StudioResult<usize> {
    index
        .checked_mul(stride)
        .and_then(|offset| start.checked_add(offset))
        .ok_or_else(|| StudioError::out_of_bounds("accessor span overflow"))
}

fn read_vec3(
    bin: &[u8],
    views: &[Value],
    accessors: &[Value],
    index: u32,
) -> StudioResult<Vec<[f32; 3]>> {
    let meta = lookup_accessor(views, accessors, index)?;
    if meta.ty != "VEC3" || meta.component_type != FLOAT {
        return Err(StudioError::invalid_format("expected VEC3 FLOAT accessor"));
    }
    let (start, stride, _) = element_at(bin, &meta)?;
    let mut out = Vec::with_capacity(meta.count);
    for i in 0..meta.count {
        let at = slot_at(start, i, stride)?;
        let value = [f32_at(bin, at)?, f32_at(bin, at + 4)?, f32_at(bin, at + 8)?];
        if value.iter().any(|c| !c.is_finite()) {
            return Err(StudioError::invalid_format(format!(
                "accessor {index} contains a non-finite float"
            )));
        }
        out.push(value);
    }
    Ok(out)
}

fn read_vec2(
    bin: &[u8],
    views: &[Value],
    accessors: &[Value],
    index: u32,
) -> StudioResult<Vec<[f32; 2]>> {
    let meta = lookup_accessor(views, accessors, index)?;
    if meta.ty != "VEC2" || meta.component_type != FLOAT {
        return Err(StudioError::invalid_format("expected VEC2 FLOAT accessor"));
    }
    let (start, stride, _) = element_at(bin, &meta)?;
    let mut out = Vec::with_capacity(meta.count);
    for i in 0..meta.count {
        let at = slot_at(start, i, stride)?;
        let value = [f32_at(bin, at)?, f32_at(bin, at + 4)?];
        if value.iter().any(|c| !c.is_finite()) {
            return Err(StudioError::invalid_format(format!(
                "accessor {index} contains a non-finite float"
            )));
        }
        out.push(value);
    }
    Ok(out)
}

fn read_vec4(
    bin: &[u8],
    views: &[Value],
    accessors: &[Value],
    index: u32,
) -> StudioResult<Vec<[f32; 4]>> {
    let meta = lookup_accessor(views, accessors, index)?;
    if meta.ty != "VEC4" || !matches!(meta.component_type, FLOAT | BYTE_U | UNSIGNED_SHORT) {
        return Err(StudioError::invalid_format(
            "WEIGHTS accessor must be FLOAT, normalized UNSIGNED_BYTE, or normalized UNSIGNED_SHORT",
        ));
    }
    if meta.component_type != FLOAT && !meta.normalized {
        return Err(StudioError::invalid_format(
            "integer WEIGHTS accessors must be normalized",
        ));
    }
    let (start, stride, _) = element_at(bin, &meta)?;
    let mut out = Vec::with_capacity(meta.count);
    for i in 0..meta.count {
        let at = slot_at(start, i, stride)?;
        let mut weights = [0.; 4];
        for (k, w) in weights.iter_mut().enumerate() {
            *w = match meta.component_type {
                BYTE_U => bin[at + k] as f32 / 255.,
                UNSIGNED_SHORT => u16_at(bin, at + 2 * k)? as f32 / 65535.,
                _ => f32_at(bin, at + 4 * k)?,
            };
            if !w.is_finite() || *w < 0.0 {
                return Err(StudioError::invalid_format(format!(
                    "accessor {index} weight is negative or not finite"
                )));
            }
        }
        out.push(weights);
    }
    Ok(out)
}

fn read_joints(
    bin: &[u8],
    views: &[Value],
    accessors: &[Value],
    index: u32,
) -> StudioResult<Vec<[u16; 4]>> {
    let meta = lookup_accessor(views, accessors, index)?;
    if meta.ty != "VEC4" || !matches!(meta.component_type, BYTE_U | UNSIGNED_SHORT) {
        return Err(StudioError::invalid_format(
            "JOINTS accessor must be UNSIGNED_BYTE or UNSIGNED_SHORT",
        ));
    }
    if meta.normalized {
        return Err(StudioError::invalid_format(
            "JOINTS accessors must not be normalized",
        ));
    }
    let (start, stride, _) = element_at(bin, &meta)?;
    let mut out = Vec::with_capacity(meta.count);
    for i in 0..meta.count {
        let at = slot_at(start, i, stride)?;
        if meta.component_type == BYTE_U {
            out.push(std::array::from_fn(|k| bin[at + k] as u16));
            continue;
        }
        out.push([
            u16_at(bin, at)?,
            u16_at(bin, at + 2)?,
            u16_at(bin, at + 4)?,
            u16_at(bin, at + 6)?,
        ]);
    }
    Ok(out)
}

fn read_skin(
    bin: &[u8],
    views: &[Value],
    accessors: &[Value],
    attributes: &Value,
    vertex_count: usize,
) -> StudioResult<(Vec<[u16; 4]>, Vec<[f32; 4]>)> {
    let has = |name: &str| attributes.get(name).is_some();
    let set0 = has("JOINTS_0") || has("WEIGHTS_0");
    let set1 = has("JOINTS_1") || has("WEIGHTS_1");
    if !set0 && !set1 {
        return Ok((Vec::new(), Vec::new()));
    }
    if !set0 || has("JOINTS_0") != has("WEIGHTS_0") {
        return Err(StudioError::invalid_format(
            "JOINTS_0 and WEIGHTS_0 must be provided together",
        ));
    }
    if has("JOINTS_1") != has("WEIGHTS_1") {
        return Err(StudioError::invalid_format(
            "JOINTS_1 and WEIGHTS_1 must be provided together",
        ));
    }
    let joints0 = read_joints(bin, views, accessors, attr_index(attributes, "JOINTS_0")?)?;
    let weights0 = read_vec4(bin, views, accessors, attr_index(attributes, "WEIGHTS_0")?)?;
    if joints0.len() != vertex_count || weights0.len() != vertex_count {
        return Err(StudioError::invalid_format(
            "JOINTS_0 / WEIGHTS_0 count does not match POSITION",
        ));
    }
    let extra = if set1 {
        let joints1 = read_joints(bin, views, accessors, attr_index(attributes, "JOINTS_1")?)?;
        let weights1 = read_vec4(bin, views, accessors, attr_index(attributes, "WEIGHTS_1")?)?;
        if joints1.len() != vertex_count || weights1.len() != vertex_count {
            return Err(StudioError::invalid_format(
                "JOINTS_1 / WEIGHTS_1 count does not match POSITION",
            ));
        }
        Some((joints1, weights1))
    } else {
        None
    };
    let mut joints = Vec::with_capacity(vertex_count);
    let mut weights = Vec::with_capacity(vertex_count);
    for i in 0..vertex_count {
        let second = extra.as_ref().map(|(j, w)| (j[i], w[i]));
        let (j, w) = pack_influences(joints0[i], weights0[i], second)?;
        joints.push(j);
        weights.push(w);
    }
    Ok((joints, weights))
}

/// Keep a 4-influence set intact when the second set carries no weight.
/// When it does, keep the four heaviest positive influences (earlier slots win
/// ties) and renormalize them to sum to 1.
fn pack_influences(
    joints0: [u16; 4],
    weights0: [f32; 4],
    extra: Option<([u16; 4], [f32; 4])>,
) -> StudioResult<([u16; 4], [f32; 4])> {
    check_weights(&weights0)?;
    let Some((joints1, weights1)) = extra else {
        return Ok((joints0, weights0));
    };
    check_weights(&weights1)?;
    if weights1.iter().all(|w| *w == 0.0) {
        return Ok((joints0, weights0));
    }
    let slots = [
        (joints0[0], weights0[0], 0u8),
        (joints0[1], weights0[1], 1),
        (joints0[2], weights0[2], 2),
        (joints0[3], weights0[3], 3),
        (joints1[0], weights1[0], 4),
        (joints1[1], weights1[1], 5),
        (joints1[2], weights1[2], 6),
        (joints1[3], weights1[3], 7),
    ];
    let mut positive: Vec<(u16, f32, u8)> = slots.into_iter().filter(|s| s.1 > 0.0).collect();
    positive.sort_by(|a, b| {
        b.1.partial_cmp(&a.1)
            .unwrap_or(std::cmp::Ordering::Equal)
            .then(a.2.cmp(&b.2))
    });
    positive.truncate(4);
    let sum: f32 = positive.iter().map(|s| s.1).sum();
    if !sum.is_finite() || sum <= 0.0 {
        return Err(StudioError::invalid_format(
            "skin weights cannot be normalized",
        ));
    }
    let mut joints = [0u16; 4];
    let mut weights = [0f32; 4];
    for (i, (joint, weight, _)) in positive.into_iter().enumerate() {
        joints[i] = joint;
        weights[i] = weight / sum;
    }
    Ok((joints, weights))
}

fn check_weights(weights: &[f32; 4]) -> StudioResult<()> {
    if weights.iter().any(|w| !w.is_finite() || *w < 0.0) {
        return Err(StudioError::invalid_format(
            "skin weight is negative or not finite",
        ));
    }
    Ok(())
}

fn read_indices(
    bin: &[u8],
    views: &[Value],
    accessors: &[Value],
    index: u32,
    vertex_count: usize,
) -> StudioResult<Vec<u32>> {
    let meta = lookup_accessor(views, accessors, index)?;
    if meta.ty != "SCALAR" {
        return Err(StudioError::invalid_format("index accessor must be SCALAR"));
    }
    if !matches!(meta.component_type, BYTE_U | UNSIGNED_SHORT | UNSIGNED_INT) {
        return Err(StudioError::invalid_format(
            "index accessor must be UNSIGNED_BYTE, UNSIGNED_SHORT, or UNSIGNED_INT",
        ));
    }
    let (start, stride, _) = element_at(bin, &meta)?;
    let mut out = Vec::with_capacity(meta.count);
    for i in 0..meta.count {
        let at = slot_at(start, i, stride)?;
        let value = if meta.component_type == BYTE_U {
            bin[at] as u32
        } else if meta.component_type == UNSIGNED_SHORT {
            u16_at(bin, at)? as u32
        } else {
            u32_at(bin, at)?
        };
        if vertex_count == 0 || value as usize >= vertex_count {
            return Err(StudioError::out_of_bounds(format!(
                "index {value} at slot {i} is outside 0..{vertex_count}"
            )));
        }
        out.push(value);
    }
    Ok(out)
}

fn f32_at(bin: &[u8], at: usize) -> StudioResult<f32> {
    let b = take4(bin, at)?;
    Ok(f32::from_le_bytes(b))
}

fn u16_at(bin: &[u8], at: usize) -> StudioResult<u16> {
    if at + 2 > bin.len() {
        return Err(StudioError::out_of_bounds("u16 read past BIN").with_offset(at as u64));
    }
    Ok(u16::from_le_bytes([bin[at], bin[at + 1]]))
}

fn u32_at(bin: &[u8], at: usize) -> StudioResult<u32> {
    let b = take4(bin, at)?;
    Ok(u32::from_le_bytes(b))
}

fn take4(bin: &[u8], at: usize) -> StudioResult<[u8; 4]> {
    if at + 4 > bin.len() {
        return Err(StudioError::out_of_bounds("u32 read past BIN").with_offset(at as u64));
    }
    Ok([bin[at], bin[at + 1], bin[at + 2], bin[at + 3]])
}

fn json_u32(value: Option<&Value>) -> Option<u32> {
    let value = value?;
    if let Some(n) = value.as_u64() {
        return u32::try_from(n).ok();
    }
    if let Some(n) = value.as_i64() {
        return u32::try_from(n).ok();
    }
    None
}

/// `extras.vicerpf` on each kept primitive, in the same order as [`with_submeshes`].
/// Missing extras are `None`. Points primitives are skipped.
pub fn donor_extras(bytes: &[u8]) -> StudioResult<Vec<Option<Value>>> {
    let (root, _, _) = parse(bytes)?;
    let mut out = Vec::new();
    for (i, _) in instances(&root)? {
        let mesh = root["meshes"]
            .get(i)
            .ok_or_else(|| StudioError::invalid_format("missing mesh"))?;
        for prim in mesh["primitives"].as_array().into_iter().flatten() {
            match prim["mode"].as_u64().unwrap_or(4) {
                0 => continue,
                4 | 5 | 6 => {}
                _ => {
                    return Err(StudioError::invalid_format(
                        "only triangle lists, strips and fans are supported",
                    ))
                }
            }
            let extra = prim
                .get("extras")
                .and_then(|e| e.get("vicerpf"))
                .filter(|v| !v.is_null())
                .cloned();
            out.push(extra);
        }
    }
    Ok(out)
}

pub fn is_donor(bytes: &[u8]) -> StudioResult<bool> {
    let (root, _, _) = parse(bytes)?;
    let has_metadata = |v: &Value| v["extras"].get("vicerpf").is_some();
    if has_metadata(&root)
        || root["nodes"]
            .as_array()
            .into_iter()
            .flatten()
            .any(has_metadata)
        || root["meshes"].as_array().into_iter().flatten().any(|m| {
            has_metadata(m)
                || m["primitives"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .any(has_metadata)
        })
    {
        return Ok(true);
    }
    Ok(root["materials"]
        .as_array()
        .into_iter()
        .flatten()
        .any(|mat| {
            let Some((drawable, shader)) = mat["name"]
                .as_str()
                .and_then(|s| s.strip_prefix("drawable"))
                .and_then(|s| s.split_once("_shader"))
            else {
                return false;
            };
            drawable.parse::<usize>().is_ok()
                && shader
                    .split('_')
                    .next()
                    .unwrap_or_default()
                    .parse::<usize>()
                    .is_ok()
        }))
}

/// Scatter aligned world-space vertices back into the original strided BIN views.
/// Keep the JSON, skin, morph targets, indices and all other channels byte-identical.
pub fn aligned_binary(bytes: &[u8], mesh: &MeshBuffers) -> StudioResult<Vec<u8>> {
    let (root, bin, origin) = parse(bytes)?;
    let views = root["bufferViews"]
        .as_array()
        .ok_or_else(|| StudioError::invalid_format("no views"))?;
    let accessors = root["accessors"]
        .as_array()
        .ok_or_else(|| StudioError::invalid_format("no accessors"))?;
    let mut out = bytes.to_vec();
    let mut written = std::collections::HashMap::new();
    let mut base = 0;
    for (i, world) in instances(&root)? {
        let inv = inverse(world)?;
        for prim in root["meshes"][i]["primitives"]
            .as_array()
            .into_iter()
            .flatten()
        {
            if prim["mode"].as_u64() == Some(0) {
                continue;
            }
            let attrs = &prim["attributes"];
            let mut count = 0;
            for (semantic, values) in [("POSITION", &mesh.positions), ("NORMAL", &mesh.normals)] {
                if attrs.get(semantic).is_none() {
                    continue;
                }
                let acc = attr_index(attrs, semantic)?;
                let meta = lookup_accessor(views, accessors, acc)?;
                if meta.ty != "VEC3" || meta.component_type != FLOAT {
                    return Err(StudioError::invalid_format(
                        "alignment requires VEC3 FLOAT positions and normals",
                    ));
                }
                let (start, stride, _) = element_at(bin, &meta)?;
                if semantic == "POSITION" {
                    count = meta.count
                }
                let part = values
                    .get(base..base + meta.count)
                    .ok_or_else(|| StudioError::invalid_format("aligned vertex count mismatch"))?;
                if let Some(&(previous, previous_world, previous_kind)) =
                    written.get(&(start, stride, meta.count))
                {
                    if previous_kind != semantic
                        || (previous_world != world
                            && values[previous..previous + meta.count] != *part)
                    {
                        return Err(StudioError::invalid_format("Shared vertices need different transforms. Make each mesh single-user before aligning."));
                    }
                    continue;
                }
                written.insert((start, stride, meta.count), (base, world, semantic));
                for (k, v) in part.iter().enumerate() {
                    let v = crate::z_up_to_y_up(*v);
                    let local = if semantic == "POSITION" {
                        point(inv, v)
                    } else {
                        transpose_normal(world, v)
                    };
                    let at = origin + start + k * stride;
                    for (dst, x) in out[at..at + 12].chunks_exact_mut(4).zip(local) {
                        dst.copy_from_slice(&x.to_le_bytes())
                    }
                }
            }
            base += count;
        }
    }
    if base != mesh.positions.len() {
        return Err(StudioError::invalid_format(
            "aligned mesh does not match GLB",
        ));
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn packed_skin_and_instanced_primitives() {
        let mut bin = Vec::new();
        for p in [[1f32, 0., 0.], [0., 1., 0.], [0., 0., 1.]] {
            bin.extend(p.into_iter().flat_map(f32::to_le_bytes));
            bin.extend([1f32, 1., 0.].into_iter().flat_map(f32::to_le_bytes));
            bin.extend([4, 3, 2, 1, 128, 127, 0, 0]);
            bin.extend(
                [32768u16, 32767, 0, 0]
                    .into_iter()
                    .flat_map(u16::to_le_bytes),
            );
        }
        let mut doc = json!({
            "asset":{"version":"2.0"},"buffers":[{"byteLength":120}],
            "bufferViews":[{"buffer":0,"byteLength":120,"byteStride":40}],
            "accessors":[
                {"bufferView":0,"componentType":5126,"type":"VEC3","count":3},
                {"bufferView":0,"componentType":5126,"type":"VEC3","count":3,"byteOffset":12},
                {"bufferView":0,"componentType":5121,"type":"VEC4","count":3,"byteOffset":24},
                {"bufferView":0,"componentType":5121,"type":"VEC4","normalized":true,"count":3,"byteOffset":28},
                {"bufferView":0,"componentType":5123,"type":"VEC4","normalized":true,"count":3,"byteOffset":32}
            ],
            "materials":[{"name":"red"},{"name":"blue"}],
            "meshes":[{"primitives":[
                {"attributes":{"POSITION":0,"NORMAL":1,"JOINTS_0":2,"WEIGHTS_0":3},"material":0},
                {"attributes":{"POSITION":0,"NORMAL":1,"JOINTS_0":2,"WEIGHTS_0":4},"material":1}
            ]}],
            "nodes":[{"translation":[1,2,3],"children":[1]},
                {"mesh":0,"scale":[2,1,1],"rotation":[0,0,1,0]},
                {"mesh":0,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,4,0,0,1]}],
            "scenes":[{"nodes":[0,2]}],"scene":0
        });
        let encode = |doc: &Value| {
            let mut json = serde_json::to_vec(doc).unwrap();
            json.resize(json.len().next_multiple_of(4), b' ');
            let mut bytes = Vec::new();
            for word in [
                0x46546c67u32,
                2,
                28 + json.len() as u32 + bin.len() as u32,
                json.len() as u32,
                JSON_CHUNK,
            ] {
                bytes.extend(word.to_le_bytes())
            }
            bytes.extend(json);
            bytes.extend((bin.len() as u32).to_le_bytes());
            bytes.extend(BIN_CHUNK.to_le_bytes());
            bytes.extend(&bin);
            bytes
        };
        let bytes = encode(&doc);
        let mesh = import_glb(&bytes).unwrap();
        assert_eq!(mesh.positions[0], [-1., -3., 2.]);
        assert_eq!(mesh.positions[6], [5., 0., 0.]);
        assert!((mesh.normals[0][0] + 1. / 5f32.sqrt()).abs() < 1e-6);
        assert!(mesh.normals[0][1].abs() < 1e-6);
        assert!((mesh.normals[0][2] + 2. / 5f32.sqrt()).abs() < 1e-6);
        assert_eq!(mesh.indices, (0..12).collect::<Vec<_>>());
        assert_eq!(mesh.joints[0], [4, 3, 2, 1]);
        assert_eq!(mesh.weights[0], [128. / 255., 127. / 255., 0., 0.]);
        assert_eq!(mesh.weights[3], [32768. / 65535., 32767. / 65535., 0., 0.]);
        let (_, groups) = with_submeshes(&bytes).unwrap();
        assert_eq!(groups.len(), 4);
        assert_eq!(groups[1].material, "blue");
        assert_eq!(groups[3].index_start, 9);
        mesh.to_vmesh1_bytes_with_submeshes(&groups).unwrap();
        doc["scenes"][0]["nodes"] = json!([0]);
        doc["meshes"][0]["primitives"][0]["extras"] =
            json!({"vicerpf":{"drawable":0,"geometry":0}});
        let original = encode(&doc);
        assert!(is_donor(&original).unwrap());
        let mut edited = import_glb(&original).unwrap();
        for p in &mut edited.positions {
            p[0] += 2.;
        }
        let aligned = aligned_binary(&original, &edited).unwrap();
        let back = import_glb(&aligned).unwrap();
        assert_eq!(back.positions, edited.positions);
        assert_eq!(back.weights, edited.weights);
        assert_eq!(back.joints, edited.joints);
        assert_eq!(parse(&aligned).unwrap().0, doc);
        doc["nodes"][1]["children"] = json!([0]);
        assert!(import_glb(&encode(&doc)).is_err());
    }

    fn pack_glb(doc: &Value, bin: &[u8]) -> Vec<u8> {
        let mut json = serde_json::to_vec(doc).unwrap();
        while json.len() % 4 != 0 {
            json.push(b' ');
        }
        let mut stored = bin.to_vec();
        while stored.len() % 4 != 0 {
            stored.push(0);
        }
        let total = 28 + json.len() + stored.len();
        let mut bytes = Vec::with_capacity(total);
        for word in [
            0x4654_6C67u32,
            2,
            total as u32,
            json.len() as u32,
            JSON_CHUNK,
        ] {
            bytes.extend(word.to_le_bytes());
        }
        bytes.extend(json);
        bytes.extend((stored.len() as u32).to_le_bytes());
        bytes.extend(BIN_CHUNK.to_le_bytes());
        bytes.extend(stored);
        bytes
    }

    fn triangle_doc(bin_len: usize) -> Value {
        json!({
            "asset": {"version": "2.0"},
            "buffers": [{"byteLength": bin_len}],
            "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": bin_len, "target": 34962}],
            "accessors": [{
                "bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"
            }],
            "meshes": [{"name": "tri", "primitives": [{"attributes": {"POSITION": 0}, "mode": 4}]}],
            "nodes": [{"mesh": 0, "name": "tri"}],
            "scenes": [{"nodes": [0]}],
            "scene": 0
        })
    }

    fn triangle_bin() -> Vec<u8> {
        let mut bin = Vec::new();
        for p in [[0f32, 0., 0.], [1., 0., 0.], [0., 1., 0.]] {
            bin.extend(p.into_iter().flat_map(f32::to_le_bytes));
        }
        bin
    }

    #[test]
    fn eight_bone_weights_renormalize_or_stay_intact() {
        let (joints, weights) = pack_influences(
            [4, 3, 2, 1],
            [0.5, 0.25, 0.25, 0.0],
            Some(([9, 9, 9, 9], [0.0, 0.0, 0.0, 0.0])),
        )
        .unwrap();
        assert_eq!(joints, [4, 3, 2, 1]);
        assert_eq!(weights, [0.5, 0.25, 0.25, 0.0]);

        let (joints, weights) = pack_influences(
            [4, 5, 6, 7],
            [0.5; 4],
            Some(([8, 9, 10, 11], [0.5; 4])),
        )
        .unwrap();
        assert_eq!(joints, [4, 5, 6, 7]);
        assert_eq!(weights, [0.25; 4]);

        let err = pack_influences([0, 0, 0, 0], [-1.0, 0.0, 0.0, 0.0], None).unwrap_err();
        assert_eq!(err.kind, vise_studio_api::StudioErrorKind::InvalidFormat);
    }

    #[test]
    fn multi_primitive_skin_nested_transform_and_round_trip() {
        let mut bin = Vec::new();
        let mut push = |bytes: &[u8]| {
            while bin.len() % 4 != 0 {
                bin.push(0);
            }
            let at = bin.len();
            bin.extend_from_slice(bytes);
            (at, bytes.len())
        };
        let pos: Vec<u8> = [[1f32, 0., 0.], [0., 1., 0.], [0., 0., 1.]]
            .into_iter()
            .flatten()
            .flat_map(f32::to_le_bytes)
            .collect();
        let nrm: Vec<u8> = [[1f32, 1., 0.], [1., 1., 0.], [1., 1., 0.]]
            .into_iter()
            .flatten()
            .flat_map(f32::to_le_bytes)
            .collect();
        let (pos_at, pos_len) = push(&pos);
        let (nrm_at, nrm_len) = push(&nrm);
        let (j8_at, j8_len) = push(&[7, 8, 9, 10, 7, 8, 9, 10, 7, 8, 9, 10]);
        let (w8_at, w8_len) = push(&[255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0]);
        let j16: Vec<u8> = [4u16, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7]
            .into_iter()
            .flat_map(u16::to_le_bytes)
            .collect();
        let (j16_at, j16_len) = push(&j16);
        let w32: Vec<u8> = [0.5f32, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5]
            .into_iter()
            .flat_map(f32::to_le_bytes)
            .collect();
        let (w32_at, w32_len) = push(&w32);
        let j1: Vec<u8> = [8u16, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11]
            .into_iter()
            .flat_map(u16::to_le_bytes)
            .collect();
        let (j1_at, j1_len) = push(&j1);
        let (w1_at, w1_len) = push(&w32);
        let (ju8_at, ju8_len) = push(&[1, 2, 3, 4, 1, 2, 3, 4, 1, 2, 3, 4]);
        let (wu8_at, wu8_len) = push(&[255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0]);
        let (j1u8_at, j1u8_len) = push(&[20, 0, 0, 0, 20, 0, 0, 0, 20, 0, 0, 0]);
        let (w1u8_at, w1u8_len) = push(&[255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0]);
        let keep_j: Vec<u8> = [1u16, 2, 3, 4, 1, 2, 3, 4, 1, 2, 3, 4]
            .into_iter()
            .flat_map(u16::to_le_bytes)
            .collect();
        let (kj_at, kj_len) = push(&keep_j);
        let (kw_at, kw_len) = push(&[128, 64, 64, 0, 128, 64, 64, 0, 128, 64, 64, 0]);
        let (zj_at, zj_len) = push(&[9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9]);
        let (zw_at, zw_len) = push(&[0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
        let (i8_at, i8_len) = push(&[0u8, 1, 2]);
        let i16: Vec<u8> = [0u16, 1, 2].into_iter().flat_map(u16::to_le_bytes).collect();
        let (i16_at, i16_len) = push(&i16);
        let i32: Vec<u8> = [0u32, 1, 2].into_iter().flat_map(u32::to_le_bytes).collect();
        let (i32_at, i32_len) = push(&i32);
        drop(push);

        let view = |off: usize, len: usize, target: u32| {
            json!({"buffer": 0, "byteOffset": off, "byteLength": len, "target": target})
        };
        let acc = |view_i: usize, ty: &str, comp: u32, count: usize, norm: bool| {
            json!({
                "bufferView": view_i,
                "componentType": comp,
                "count": count,
                "type": ty,
                "normalized": norm
            })
        };
        let doc = json!({
            "asset": {"version": "2.0"},
            "buffers": [{"byteLength": bin.len()}],
            "bufferViews": [
                view(pos_at, pos_len, 34962),
                view(nrm_at, nrm_len, 34962),
                view(j8_at, j8_len, 34962),
                view(w8_at, w8_len, 34962),
                view(j16_at, j16_len, 34962),
                view(w32_at, w32_len, 34962),
                view(j1_at, j1_len, 34962),
                view(w1_at, w1_len, 34962),
                view(ju8_at, ju8_len, 34962),
                view(wu8_at, wu8_len, 34962),
                view(j1u8_at, j1u8_len, 34962),
                view(w1u8_at, w1u8_len, 34962),
                view(kj_at, kj_len, 34962),
                view(kw_at, kw_len, 34962),
                view(zj_at, zj_len, 34962),
                view(zw_at, zw_len, 34962),
                view(i8_at, i8_len, 34963),
                view(i16_at, i16_len, 34963),
                view(i32_at, i32_len, 34963)
            ],
            "accessors": [
                acc(0, "VEC3", 5126, 3, false),
                acc(1, "VEC3", 5126, 3, false),
                acc(2, "VEC4", 5121, 3, false),
                acc(3, "VEC4", 5121, 3, true),
                acc(4, "VEC4", 5123, 3, false),
                acc(5, "VEC4", 5126, 3, false),
                acc(6, "VEC4", 5123, 3, false),
                acc(7, "VEC4", 5126, 3, false),
                acc(8, "VEC4", 5121, 3, false),
                acc(9, "VEC4", 5121, 3, true),
                acc(10, "VEC4", 5121, 3, false),
                acc(11, "VEC4", 5121, 3, true),
                acc(12, "VEC4", 5123, 3, false),
                acc(13, "VEC4", 5121, 3, true),
                acc(14, "VEC4", 5121, 3, false),
                acc(15, "VEC4", 5121, 3, true),
                acc(16, "SCALAR", 5121, 3, false),
                acc(17, "SCALAR", 5123, 3, false),
                acc(18, "SCALAR", 5125, 3, false)
            ],
            "materials": [
                {"name": "red"},
                {"name": "blue"},
                {"name": "green"},
                {"name": "white"}
            ],
            "meshes": [{
                "name": "skinned",
                "primitives": [
                    {"attributes": {"POSITION": 0, "NORMAL": 1, "JOINTS_0": 2, "WEIGHTS_0": 3}, "indices": 16, "material": 0},
                    {"attributes": {"POSITION": 0, "NORMAL": 1, "JOINTS_0": 4, "WEIGHTS_0": 5, "JOINTS_1": 6, "WEIGHTS_1": 7}, "indices": 17, "material": 1},
                    {"attributes": {"POSITION": 0, "NORMAL": 1, "JOINTS_0": 8, "WEIGHTS_0": 9, "JOINTS_1": 10, "WEIGHTS_1": 11}, "indices": 18, "material": 2},
                    {"attributes": {"POSITION": 0, "NORMAL": 1, "JOINTS_0": 12, "WEIGHTS_0": 13, "JOINTS_1": 14, "WEIGHTS_1": 15}, "indices": 17, "material": 3}
                ]
            }],
            "nodes": [
                {"translation": [10.0, 0.0, 0.0], "scale": [2.0, 1.0, 1.0], "children": [1]},
                {"mesh": 0, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,3,0,1]}
            ],
            "scenes": [{"nodes": [0]}],
            "scene": 0
        });
        let bytes = pack_glb(&doc, &bin);
        let (mesh, groups) = with_submeshes(&bytes).unwrap();
        assert_eq!(mesh.positions.len(), 12);
        assert_eq!(mesh.positions[0], [12.0, 0.0, 3.0]);
        assert_eq!(mesh.positions[1], [10.0, 0.0, 4.0]);
        assert_eq!(mesh.positions[2], [10.0, -1.0, 3.0]);
        assert_eq!(mesh.positions[3], mesh.positions[0]);
        let nx = 1.0 / 5f32.sqrt();
        let nz = 2.0 / 5f32.sqrt();
        for n in &mesh.normals {
            assert!((n[0] - nx).abs() < 1e-5, "{n:?}");
            assert!(n[1].abs() < 1e-5, "{n:?}");
            assert!((n[2] - nz).abs() < 1e-5, "{n:?}");
        }
        assert_eq!(mesh.joints[0], [7, 8, 9, 10]);
        assert_eq!(mesh.weights[0], [1.0, 0.0, 0.0, 0.0]);
        assert_eq!(mesh.joints[3], [4, 5, 6, 7]);
        assert_eq!(mesh.weights[3], [0.25; 4]);
        assert_eq!(mesh.joints[6], [1, 20, 0, 0]);
        assert_eq!(mesh.weights[6], [0.5, 0.5, 0.0, 0.0]);
        assert_eq!(mesh.joints[9], [1, 2, 3, 4]);
        assert_eq!(
            mesh.weights[9],
            [128.0 / 255.0, 64.0 / 255.0, 64.0 / 255.0, 0.0]
        );
        assert_eq!(mesh.indices, (0..12).map(|i| i as u32).collect::<Vec<_>>());
        assert_eq!(groups.len(), 4);
        assert_eq!(groups[0].material, "red");
        assert_eq!(groups[1].material, "blue");
        assert_eq!(groups[2].material, "green");
        assert_eq!(groups[3].material, "white");
        assert_eq!(groups[3].index_start, 9);
        assert_eq!(mesh.name, "skinned");

        let exported = crate::export_glb(&mesh).unwrap();
        let back = import_glb(&exported).unwrap();
        assert_eq!(back.positions, mesh.positions);
        assert_eq!(back.normals, mesh.normals);
        assert_eq!(back.joints, mesh.joints);
        assert_eq!(back.weights, mesh.weights);
        assert_eq!(back.indices, mesh.indices);
        assert_eq!(back.material, "red");
    }

    #[test]
    fn later_primitives_and_meshes_are_kept() {
        let mut bin = Vec::new();
        for p in [[0f32, 0., 0.], [1., 0., 0.], [0., 1., 0.], [2., 0., 0.], [3., 0., 0.], [2., 1., 0.]]
        {
            bin.extend(p.into_iter().flat_map(f32::to_le_bytes));
        }
        let doc = json!({
            "asset": {"version": "2.0"},
            "buffers": [{"byteLength": bin.len()}],
            "bufferViews": [
                {"buffer": 0, "byteOffset": 0, "byteLength": 36, "target": 34962},
                {"buffer": 0, "byteOffset": 36, "byteLength": 36, "target": 34962}
            ],
            "accessors": [
                {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"},
                {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"}
            ],
            "materials": [{"name": "a"}, {"name": "b"}],
            "meshes": [
                {"name": "first", "primitives": [
                    {"attributes": {"POSITION": 0}, "mode": 0},
                    {"attributes": {"POSITION": 0}, "mode": 4, "material": 0}
                ]},
                {"name": "second", "primitives": [
                    {"attributes": {"POSITION": 1}, "mode": 4, "material": 1}
                ]}
            ],
            "nodes": [{"mesh": 0}, {"mesh": 1}],
            "scenes": [{"nodes": [0, 1]}],
            "scene": 0
        });
        let (mesh, groups) = with_submeshes(&pack_glb(&doc, &bin)).unwrap();
        assert_eq!(mesh.positions.len(), 6);
        assert_eq!(mesh.positions[0], [0.0, 0.0, 0.0]);
        assert_eq!(mesh.positions[1], [1.0, 0.0, 0.0]);
        assert_eq!(mesh.positions[2], [0.0, 0.0, 1.0]);
        assert_eq!(mesh.positions[3], [2.0, 0.0, 0.0]);
        assert_eq!(mesh.positions[5], [2.0, 0.0, 1.0]);
        assert_eq!(groups.len(), 2);
        assert_eq!(groups[0].material, "a");
        assert_eq!(groups[1].name, "second");
        assert_eq!(groups[1].material, "b");
        assert_eq!(groups[1].index_start, 3);
    }

    #[test]
    fn strips_fans_and_unsigned_byte_indices() {
        let mut bin = Vec::new();
        for p in [[0f32, 0., 0.], [1., 0., 0.], [1., 1., 0.], [0., 1., 0.]] {
            bin.extend(p.into_iter().flat_map(f32::to_le_bytes));
        }
        let index_at = bin.len();
        bin.extend_from_slice(&[0u8, 1, 2, 3]);
        let doc = |mode: u64| {
            json!({
                "asset": {"version": "2.0"},
                "buffers": [{"byteLength": bin.len()}],
                "bufferViews": [
                    {"buffer": 0, "byteOffset": 0, "byteLength": index_at, "target": 34962},
                    {"buffer": 0, "byteOffset": index_at, "byteLength": 4, "target": 34963}
                ],
                "accessors": [
                    {"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3"},
                    {"bufferView": 1, "componentType": 5121, "count": 4, "type": "SCALAR"}
                ],
                "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "mode": mode}]}],
                "nodes": [{"mesh": 0}],
                "scenes": [{"nodes": [0]}],
                "scene": 0
            })
        };
        let fan = import_glb(&pack_glb(&doc(6), &bin)).unwrap();
        assert_eq!(fan.indices, vec![0, 1, 2, 0, 2, 3]);
        let strip = import_glb(&pack_glb(&doc(5), &bin)).unwrap();
        assert_eq!(strip.indices, vec![0, 1, 2, 2, 1, 3]);
    }

    #[test]
    fn vicerpf_extras_and_material_names_round_trip() {
        let mut mesh = vise_drawable::make_calibration_prop_mesh("cube");
        mesh.name = "body".into();
        mesh.material = "drawable2_shader4_7".into();
        let glb = crate::export_glb(&mesh).unwrap();
        assert!(is_donor(&glb).unwrap());
        let extras = donor_extras(&glb).unwrap();
        assert_eq!(extras.len(), 1);
        let v = extras[0].as_ref().unwrap();
        assert_eq!(v["material"].as_str(), Some("drawable2_shader4_7"));
        assert_eq!(v["drawable"].as_u64(), Some(2));
        assert_eq!(v["shader"].as_u64(), Some(4));
        assert_eq!(v["geometry"].as_u64(), Some(7));
        let back = import_glb(&glb).unwrap();
        assert_eq!(back, mesh);
        let again = crate::export_glb(&back).unwrap();
        assert_eq!(donor_extras(&again).unwrap(), extras);

        mesh.material = "drawable2_shader4".into();
        let glb = crate::export_glb(&mesh).unwrap();
        let v = donor_extras(&glb).unwrap()[0].clone().unwrap();
        assert!(v.get("geometry").is_none());
        assert_eq!(v["shader"].as_u64(), Some(4));
        assert_eq!(import_glb(&glb).unwrap().material, mesh.material);

        mesh.material = "paint \"red\"".into();
        let glb = crate::export_glb(&mesh).unwrap();
        assert!(donor_extras(&glb).unwrap()[0].is_none());
        assert!(!is_donor(&glb).unwrap());
        assert_eq!(import_glb(&glb).unwrap().material, mesh.material);

        mesh.material = "drawable2_shader4_7_1".into();
        let glb = crate::export_glb(&mesh).unwrap();
        assert!(donor_extras(&glb).unwrap()[0].is_none());
        assert_eq!(import_glb(&glb).unwrap().material, mesh.material);

        let bin = triangle_bin();
        let mut fallback = triangle_doc(bin.len());
        fallback["meshes"][0]["primitives"][0]["extras"] =
            json!({"vicerpf": {"material": "from-extras", "drawable": 1, "geometry": 2}});
        let imported = import_glb(&pack_glb(&fallback, &bin)).unwrap();
        assert_eq!(imported.material, "from-extras");

        let mut prefer = triangle_doc(bin.len());
        prefer["materials"] = json!([{"name": "from-material"}]);
        prefer["meshes"][0]["primitives"][0]["material"] = json!(0);
        prefer["meshes"][0]["primitives"][0]["extras"] =
            json!({"vicerpf": {"material": "from-extras", "drawable": 3}});
        let imported = import_glb(&pack_glb(&prefer, &bin)).unwrap();
        assert_eq!(imported.material, "from-material");
        assert_eq!(
            donor_extras(&pack_glb(&prefer, &bin)).unwrap()[0]
                .as_ref()
                .unwrap()["drawable"]
                .as_u64(),
            Some(3)
        );
    }

    #[test]
    fn invalid_glb_inputs_fail_without_corrupting_or_panicking() {
        use vise_studio_api::StudioErrorKind;

        let bin = triangle_bin();
        let mut doc = triangle_doc(bin.len());
        doc["accessors"][0]["count"] = json!(u32::MAX);
        doc["bufferViews"][0]["byteLength"] = json!(4);
        doc["buffers"][0]["byteLength"] = json!(4);
        let err = import_glb(&pack_glb(&doc, &bin[..4])).unwrap_err();
        assert_eq!(err.kind, StudioErrorKind::OutOfBounds);

        let mut doc = triangle_doc(bin.len());
        doc["accessors"].as_array_mut().unwrap().push(json!({
            "bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "sparse": {"count": 1}
        }));
        doc["meshes"][0]["primitives"][0]["attributes"]["POSITION"] = json!(1);
        assert_eq!(
            import_glb(&pack_glb(&doc, &bin)).unwrap_err().kind,
            StudioErrorKind::InvalidFormat
        );

        let mut doc = triangle_doc(bin.len());
        doc["bufferViews"][0]["byteStride"] = json!(6);
        assert_eq!(
            import_glb(&pack_glb(&doc, &bin)).unwrap_err().kind,
            StudioErrorKind::InvalidFormat
        );

        let mut skin = triangle_doc(bin.len());
        skin["bufferViews"].as_array_mut().unwrap().push(json!({
            "buffer": 0, "byteOffset": 0, "byteLength": 12, "target": 34962
        }));
        skin["accessors"].as_array_mut().unwrap().push(json!({
            "bufferView": 1, "componentType": 5121, "count": 3, "type": "VEC4", "normalized": false
        }));
        skin["accessors"].as_array_mut().unwrap().push(json!({
            "bufferView": 1, "componentType": 5121, "count": 3, "type": "VEC4"
        }));
        skin["meshes"][0]["primitives"][0]["attributes"]["JOINTS_0"] = json!(2);
        skin["meshes"][0]["primitives"][0]["attributes"]["WEIGHTS_0"] = json!(1);
        let err = import_glb(&pack_glb(&skin, &bin)).unwrap_err();
        assert_eq!(err.kind, StudioErrorKind::InvalidFormat);
        assert!(err.detail.contains("normalized"), "{}", err.detail);

        skin["accessors"][1]["normalized"] = json!(true);
        skin["accessors"][2]["normalized"] = json!(true);
        let err = import_glb(&pack_glb(&skin, &bin)).unwrap_err();
        assert!(err.detail.contains("must not be normalized"), "{}", err.detail);

        let mut lone = triangle_doc(bin.len());
        lone["meshes"][0]["primitives"][0]["attributes"]["JOINTS_1"] = json!(0);
        lone["meshes"][0]["primitives"][0]["attributes"]["WEIGHTS_1"] = json!(0);
        assert!(import_glb(&pack_glb(&lone, &bin)).is_err());

        let mut half = triangle_doc(bin.len());
        half["meshes"][0]["primitives"][0]["attributes"]["JOINTS_0"] = json!(0);
        assert!(import_glb(&pack_glb(&half, &bin)).is_err());

        let mut bad_index = triangle_doc(bin.len());
        let mut indexed = bin.clone();
        let index_at = indexed.len();
        indexed.extend_from_slice(&[0u8, 1, 5]);
        bad_index["buffers"][0]["byteLength"] = json!(indexed.len());
        bad_index["bufferViews"].as_array_mut().unwrap().push(json!({
            "buffer": 0, "byteOffset": index_at, "byteLength": 3, "target": 34963
        }));
        bad_index["accessors"].as_array_mut().unwrap().push(json!({
            "bufferView": 1, "componentType": 5121, "count": 3, "type": "SCALAR"
        }));
        bad_index["meshes"][0]["primitives"][0]["indices"] = json!(1);
        assert_eq!(
            import_glb(&pack_glb(&bad_index, &indexed)).unwrap_err().kind,
            StudioErrorKind::OutOfBounds
        );

        bad_index["accessors"][1]["componentType"] = json!(5120);
        let err = import_glb(&pack_glb(&bad_index, &indexed)).unwrap_err();
        assert_eq!(err.kind, StudioErrorKind::InvalidFormat);
        assert!(err.detail.contains("UNSIGNED_BYTE"), "{}", err.detail);

        let mut neg = triangle_doc(bin.len());
        let mut neg_bin = Vec::new();
        for w in [-1f32, 0., 0., 0.] {
            neg_bin.extend(w.to_le_bytes());
        }
        let weight_at = bin.len();
        let mut both = bin.clone();
        both.extend_from_slice(&neg_bin);
        neg["buffers"][0]["byteLength"] = json!(both.len());
        neg["bufferViews"].as_array_mut().unwrap().push(json!({
            "buffer": 0, "byteOffset": weight_at, "byteLength": 16, "target": 34962
        }));
        neg["bufferViews"].as_array_mut().unwrap().push(json!({
            "buffer": 0, "byteOffset": 0, "byteLength": 12, "target": 34962
        }));
        neg["accessors"].as_array_mut().unwrap().push(json!({
            "bufferView": 1, "componentType": 5126, "count": 1, "type": "VEC4"
        }));
        neg["accessors"].as_array_mut().unwrap().push(json!({
            "bufferView": 2, "componentType": 5121, "count": 3, "type": "VEC4"
        }));
        neg["meshes"][0]["primitives"][0]["attributes"]["WEIGHTS_0"] = json!(1);
        neg["meshes"][0]["primitives"][0]["attributes"]["JOINTS_0"] = json!(2);
        let err = import_glb(&pack_glb(&neg, &both)).unwrap_err();
        assert_eq!(err.kind, StudioErrorKind::InvalidFormat);

        let mut look = triangle_doc(bin.len());
        look["meshes"][0]["primitives"][0]["attributes"]["JOINTS"] = json!(0);
        look["meshes"][0]["primitives"][0]["attributes"]["WEIGHTS"] = json!(0);
        look["meshes"][0]["primitives"][0]["attributes"]["JOINTS_01"] = json!(0);
        let mesh = import_glb(&pack_glb(&look, &bin)).unwrap();
        assert!(mesh.joints.is_empty());
        assert!(mesh.weights.is_empty());
        assert_eq!(mesh.positions.len(), 3);

        let mut singular = triangle_doc(bin.len());
        singular["nodes"][0]["scale"] = json!([0.0, 1.0, 1.0]);
        assert!(import_glb(&pack_glb(&singular, &bin)).is_err());

        let mut quat = triangle_doc(bin.len());
        quat["nodes"][0]["rotation"] = json!([0.0, 0.0, 0.0, 0.0]);
        assert!(import_glb(&pack_glb(&quat, &bin)).is_err());

        let mut affine = triangle_doc(bin.len());
        affine["nodes"][0]["matrix"] = json!([1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,2]);
        assert!(import_glb(&pack_glb(&affine, &bin)).is_err());

        let mut missing_material = triangle_doc(bin.len());
        missing_material["materials"] = json!([{"name": "only"}]);
        missing_material["meshes"][0]["primitives"][0]["material"] = json!(3);
        assert_eq!(
            import_glb(&pack_glb(&missing_material, &bin))
                .unwrap_err()
                .kind,
            StudioErrorKind::OutOfBounds
        );

        let mut bytes = pack_glb(&triangle_doc(bin.len()), &bin);
        bytes[20] = 0xff;
        let err = import_glb(&bytes).unwrap_err();
        assert_eq!(err.kind, StudioErrorKind::InvalidFormat);
        assert!(err.detail.contains("utf-8"), "{}", err.detail);
    }
}
