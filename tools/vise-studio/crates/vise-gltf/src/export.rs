//! glTF 2.0 binary (`.glb`) writer. One mesh, one primitive, embedded buffer.

use crate::axes::{aabb_of, z_up_to_y_up};
use serde::Serialize;
use vise_studio_api::{MeshBuffers, StudioError, StudioResult};

const FLOAT: u32 = 5126;
const UNSIGNED_SHORT: u32 = 5123;
const UNSIGNED_INT: u32 = 5125;
const ARRAY_BUFFER: u32 = 34962;
const ELEMENT_ARRAY_BUFFER: u32 = 34963;

/// Write `mesh` as a spec-compliant GLB 2.0 blob.
///
/// Positions and normals are stored Y-up. UVs, joints, weights, and indices
/// are copied unchanged. Accessor `min` / `max` describe the stored values.
pub fn export_glb(mesh: &MeshBuffers) -> StudioResult<Vec<u8>> {
    if mesh.positions.is_empty() {
        return Err(StudioError::invalid_argument(
            "glTF export needs at least one position",
        ));
    }
    if mesh.indices.is_empty() {
        return Err(StudioError::invalid_argument(
            "glTF export needs at least one index",
        ));
    }
    let n = mesh.positions.len();
    if mesh.normals.len() != 0 && mesh.normals.len() != n {
        return Err(StudioError::invalid_argument(
            "normals length must be 0 or vertex_count",
        ));
    }
    if mesh.uvs.len() != 0 && mesh.uvs.len() != n {
        return Err(StudioError::invalid_argument(
            "uvs length must be 0 or vertex_count",
        ));
    }
    let skinned = !mesh.joints.is_empty() || !mesh.weights.is_empty();
    if skinned && (mesh.joints.len() != n || mesh.weights.len() != n) {
        return Err(StudioError::invalid_argument(
            "joints and weights must both match vertex_count when skin is present",
        ));
    }
    for (i, index) in mesh.indices.iter().copied().enumerate() {
        if index as usize >= n {
            return Err(StudioError::out_of_bounds(format!(
                "index {index} at slot {i} is outside 0..{n}"
            )));
        }
    }
    require_finite_3("position", &mesh.positions)?;
    require_finite_3("normal", &mesh.normals)?;
    for (i, uv) in mesh.uvs.iter().enumerate() {
        if !uv.iter().all(|c| c.is_finite()) {
            return Err(StudioError::invalid_argument(format!(
                "uv {i} is not finite"
            )));
        }
    }
    for (i, w) in mesh.weights.iter().enumerate() {
        if !w.iter().all(|c| c.is_finite()) {
            return Err(StudioError::invalid_argument(format!(
                "weight {i} is not finite"
            )));
        }
    }

    let positions_y: Vec<[f32; 3]> = mesh.positions.iter().copied().map(z_up_to_y_up).collect();
    let normals_y: Vec<[f32; 3]> = mesh.normals.iter().copied().map(z_up_to_y_up).collect();

    let mut bin: Vec<u8> = Vec::new();
    let mut views: Vec<BufferView> = Vec::new();
    let mut accessors: Vec<Accessor> = Vec::new();
    let mut attributes = Attributes::default();

    attributes.position = u32_len(accessors.len(), "accessor index")?;
    push_vec3(
        &mut bin,
        &mut views,
        &mut accessors,
        &positions_y,
        ARRAY_BUFFER,
        true,
    )?;

    if !normals_y.is_empty() {
        attributes.normal = Some(u32_len(accessors.len(), "accessor index")?);
        push_vec3(
            &mut bin,
            &mut views,
            &mut accessors,
            &normals_y,
            ARRAY_BUFFER,
            true,
        )?;
    }
    if !mesh.uvs.is_empty() {
        attributes.texcoord_0 = Some(u32_len(accessors.len(), "accessor index")?);
        let (min, max) = min_max_2(&mesh.uvs);
        let bytes = flatten_f32x2(&mesh.uvs);
        let view = push_view(&mut bin, &mut views, &bytes, ARRAY_BUFFER)?;
        accessors.push(Accessor {
            buffer_view: view,
            component_type: FLOAT,
            count: u32_len(mesh.uvs.len(), "uv count")?,
            ty: "VEC2".into(),
            min: Some(min),
            max: Some(max),
        });
    }
    if skinned {
        attributes.joints_0 = Some(u32_len(accessors.len(), "accessor index")?);
        let (min, max) = min_max_joints(&mesh.joints);
        let mut bytes = Vec::with_capacity(mesh.joints.len() * 8);
        for j in &mesh.joints {
            for c in j {
                bytes.extend_from_slice(&c.to_le_bytes());
            }
        }
        let view = push_view(&mut bin, &mut views, &bytes, ARRAY_BUFFER)?;
        accessors.push(Accessor {
            buffer_view: view,
            component_type: UNSIGNED_SHORT,
            count: u32_len(mesh.joints.len(), "joint count")?,
            ty: "VEC4".into(),
            min: Some(min),
            max: Some(max),
        });

        attributes.weights_0 = Some(u32_len(accessors.len(), "accessor index")?);
        let (min, max) = min_max_4(&mesh.weights);
        let bytes = flatten_f32x4(&mesh.weights);
        let view = push_view(&mut bin, &mut views, &bytes, ARRAY_BUFFER)?;
        accessors.push(Accessor {
            buffer_view: view,
            component_type: FLOAT,
            count: u32_len(mesh.weights.len(), "weight count")?,
            ty: "VEC4".into(),
            min: Some(min),
            max: Some(max),
        });
    }

    let index_accessor = u32_len(accessors.len(), "accessor index")?;
    let use_u16 = mesh.indices.iter().all(|i| *i <= u16::MAX as u32);
    let index_bytes = if use_u16 {
        let mut bytes = Vec::with_capacity(mesh.indices.len() * 2);
        for i in &mesh.indices {
            bytes.extend_from_slice(&(*i as u16).to_le_bytes());
        }
        bytes
    } else {
        let mut bytes = Vec::with_capacity(mesh.indices.len() * 4);
        for i in &mesh.indices {
            bytes.extend_from_slice(&i.to_le_bytes());
        }
        bytes
    };
    let view = push_view(&mut bin, &mut views, &index_bytes, ELEMENT_ARRAY_BUFFER)?;
    accessors.push(Accessor {
        buffer_view: view,
        component_type: if use_u16 { UNSIGNED_SHORT } else { UNSIGNED_INT },
        count: u32_len(mesh.indices.len(), "index count")?,
        ty: "SCALAR".into(),
        min: None,
        max: None,
    });

    pad4(&mut bin, 0);

    let (materials, material_index) = if mesh.material.is_empty() {
        (Vec::new(), None)
    } else {
        (
            vec![Material {
                name: mesh.material.clone(),
                pbr_metallic_roughness: Pbr {
                    base_color_factor: [1.0, 1.0, 1.0, 1.0],
                    metallic_factor: 0.0,
                    roughness_factor: 1.0,
                },
            }],
            Some(0),
        )
    };

    let root = GltfRoot {
        asset: Asset {
            version: "2.0".into(),
            generator: "vise-gltf".into(),
        },
        scene: 0,
        scenes: vec![Scene { nodes: vec![0] }],
        nodes: vec![Node {
            name: mesh.name.clone(),
            mesh: 0,
        }],
        meshes: vec![GltfMesh {
            name: mesh.name.clone(),
            primitives: vec![Primitive {
                attributes,
                indices: index_accessor,
                material: material_index,
                mode: 4,
                extras: vicerpf_from_material(&mesh.material).map(|vicerpf| Extras { vicerpf }),
            }],
        }],
        materials,
        accessors,
        buffer_views: views,
        buffers: vec![Buffer {
            byte_length: u32_len(bin.len(), "GLB BIN chunk")?,
        }],
    };

    let json = serde_json::to_vec(&root).map_err(|err| {
        StudioError::invalid_format(format!("glTF JSON encode failed: {err}"))
    })?;
    let mut json_chunk = json;
    pad4(&mut json_chunk, b' ');

    let json_len = u32_len(json_chunk.len(), "GLB JSON chunk")?;
    let bin_len = u32_len(bin.len(), "GLB BIN chunk")?;
    let total = 12u32
        .checked_add(8)
        .and_then(|n| n.checked_add(json_len))
        .and_then(|n| n.checked_add(8))
        .and_then(|n| n.checked_add(bin_len))
        .ok_or_else(|| StudioError::invalid_argument("GLB exceeds u32 length"))?;

    let mut out = Vec::with_capacity(total as usize);
    out.extend_from_slice(&0x4654_6C67u32.to_le_bytes());
    out.extend_from_slice(&2u32.to_le_bytes());
    out.extend_from_slice(&total.to_le_bytes());
    out.extend_from_slice(&json_len.to_le_bytes());
    out.extend_from_slice(&0x4E4F_534Au32.to_le_bytes());
    out.extend_from_slice(&json_chunk);
    out.extend_from_slice(&bin_len.to_le_bytes());
    out.extend_from_slice(&0x004E_4942u32.to_le_bytes());
    out.extend_from_slice(&bin);

    Ok(out)
}

fn require_finite_3(label: &str, values: &[[f32; 3]]) -> StudioResult<()> {
    for (i, v) in values.iter().enumerate() {
        if !v.iter().all(|c| c.is_finite()) {
            return Err(StudioError::invalid_argument(format!(
                "{label} {i} is not finite"
            )));
        }
    }
    Ok(())
}

fn u32_len(len: usize, what: &str) -> StudioResult<u32> {
    u32::try_from(len).map_err(|_| {
        StudioError::invalid_argument(format!("{what} exceeds u32::MAX"))
    })
}

fn push_vec3(
    bin: &mut Vec<u8>,
    views: &mut Vec<BufferView>,
    accessors: &mut Vec<Accessor>,
    values: &[[f32; 3]],
    target: u32,
    with_bounds: bool,
) -> StudioResult<()> {
    let (min, max) = min_max_3(values);
    let bytes = flatten_f32x3(values);
    let view = push_view(bin, views, &bytes, target)?;
    accessors.push(Accessor {
        buffer_view: view,
        component_type: FLOAT,
        count: u32_len(values.len(), "accessor count")?,
        ty: "VEC3".into(),
        min: if with_bounds { Some(min) } else { None },
        max: if with_bounds { Some(max) } else { None },
    });
    Ok(())
}

fn push_view(
    bin: &mut Vec<u8>,
    views: &mut Vec<BufferView>,
    data: &[u8],
    target: u32,
) -> StudioResult<u32> {
    pad4(bin, 0);
    let byte_offset = u32_len(bin.len(), "GLB buffer offset")?;
    let byte_length = u32_len(data.len(), "GLB view")?;
    bin.extend_from_slice(data);
    let index = u32_len(views.len(), "bufferView index")?;
    views.push(BufferView {
        buffer: 0,
        byte_offset,
        byte_length,
        target,
    });
    Ok(index)
}

/// `drawable{d}_shader{s}` or `drawable{d}_shader{s}_{geometry}`.
/// Other material names do not invent a vicerpf block.
fn vicerpf_from_material(material: &str) -> Option<VicerpfExtra> {
    let rest = material.strip_prefix("drawable")?;
    let (drawable, after) = rest.split_once("_shader")?;
    if !ascii_u64(drawable) {
        return None;
    }
    let (shader, geometry) = match after.split_once('_') {
        Some((shader, geometry)) => {
            if geometry.contains('_') || !ascii_u64(shader) || !ascii_u64(geometry) {
                return None;
            }
            (shader, Some(geometry))
        }
        None => {
            if !ascii_u64(after) {
                return None;
            }
            (after, None)
        }
    };
    let geometry = match geometry {
        Some(token) => Some(token.parse::<u64>().ok()?),
        None => None,
    };
    Some(VicerpfExtra {
        material: material.to_string(),
        drawable: drawable.parse().ok()?,
        shader: shader.parse().ok()?,
        geometry,
    })
}

fn ascii_u64(token: &str) -> bool {
    !token.is_empty() && token.bytes().all(|b| b.is_ascii_digit())
}

fn pad4(buf: &mut Vec<u8>, byte: u8) {
    while buf.len() % 4 != 0 {
        buf.push(byte);
    }
}

fn flatten_f32x3(values: &[[f32; 3]]) -> Vec<u8> {
    let mut bytes = Vec::with_capacity(values.len() * 12);
    for v in values {
        for c in v {
            bytes.extend_from_slice(&c.to_le_bytes());
        }
    }
    bytes
}

fn flatten_f32x2(values: &[[f32; 2]]) -> Vec<u8> {
    let mut bytes = Vec::with_capacity(values.len() * 8);
    for v in values {
        for c in v {
            bytes.extend_from_slice(&c.to_le_bytes());
        }
    }
    bytes
}

fn flatten_f32x4(values: &[[f32; 4]]) -> Vec<u8> {
    let mut bytes = Vec::with_capacity(values.len() * 16);
    for v in values {
        for c in v {
            bytes.extend_from_slice(&c.to_le_bytes());
        }
    }
    bytes
}

fn min_max_3(values: &[[f32; 3]]) -> (Vec<f64>, Vec<f64>) {
    let (min, max) = aabb_of(values);
    (
        min.into_iter().map(|c| c as f64).collect(),
        max.into_iter().map(|c| c as f64).collect(),
    )
}

fn min_max_2(values: &[[f32; 2]]) -> (Vec<f64>, Vec<f64>) {
    let mut min = values[0];
    let mut max = values[0];
    for v in values.iter().skip(1) {
        for axis in 0..2 {
            min[axis] = min[axis].min(v[axis]);
            max[axis] = max[axis].max(v[axis]);
        }
    }
    (
        min.into_iter().map(|c| c as f64).collect(),
        max.into_iter().map(|c| c as f64).collect(),
    )
}

fn min_max_4(values: &[[f32; 4]]) -> (Vec<f64>, Vec<f64>) {
    let mut min = values[0];
    let mut max = values[0];
    for v in values.iter().skip(1) {
        for axis in 0..4 {
            min[axis] = min[axis].min(v[axis]);
            max[axis] = max[axis].max(v[axis]);
        }
    }
    (
        min.into_iter().map(|c| c as f64).collect(),
        max.into_iter().map(|c| c as f64).collect(),
    )
}

fn min_max_joints(values: &[[u16; 4]]) -> (Vec<f64>, Vec<f64>) {
    let mut min = values[0];
    let mut max = values[0];
    for v in values.iter().skip(1) {
        for axis in 0..4 {
            min[axis] = min[axis].min(v[axis]);
            max[axis] = max[axis].max(v[axis]);
        }
    }
    (
        min.into_iter().map(|c| c as f64).collect(),
        max.into_iter().map(|c| c as f64).collect(),
    )
}

#[derive(Serialize)]
struct GltfRoot {
    asset: Asset,
    scene: u32,
    scenes: Vec<Scene>,
    nodes: Vec<Node>,
    meshes: Vec<GltfMesh>,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    materials: Vec<Material>,
    accessors: Vec<Accessor>,
    #[serde(rename = "bufferViews")]
    buffer_views: Vec<BufferView>,
    buffers: Vec<Buffer>,
}

#[derive(Serialize)]
struct Asset {
    version: String,
    generator: String,
}

#[derive(Serialize)]
struct Scene {
    nodes: Vec<u32>,
}

#[derive(Serialize)]
struct Node {
    name: String,
    mesh: u32,
}

#[derive(Serialize)]
struct GltfMesh {
    name: String,
    primitives: Vec<Primitive>,
}

#[derive(Serialize)]
struct Primitive {
    attributes: Attributes,
    indices: u32,
    #[serde(skip_serializing_if = "Option::is_none")]
    material: Option<u32>,
    mode: u32,
    #[serde(skip_serializing_if = "Option::is_none")]
    extras: Option<Extras>,
}

#[derive(Serialize)]
struct Extras {
    vicerpf: VicerpfExtra,
}

#[derive(Serialize)]
struct VicerpfExtra {
    material: String,
    drawable: u64,
    shader: u64,
    #[serde(skip_serializing_if = "Option::is_none")]
    geometry: Option<u64>,
}

#[derive(Serialize, Default)]
struct Attributes {
    #[serde(rename = "POSITION")]
    position: u32,
    #[serde(rename = "NORMAL", skip_serializing_if = "Option::is_none")]
    normal: Option<u32>,
    #[serde(rename = "TEXCOORD_0", skip_serializing_if = "Option::is_none")]
    texcoord_0: Option<u32>,
    #[serde(rename = "JOINTS_0", skip_serializing_if = "Option::is_none")]
    joints_0: Option<u32>,
    #[serde(rename = "WEIGHTS_0", skip_serializing_if = "Option::is_none")]
    weights_0: Option<u32>,
}

#[derive(Serialize)]
struct Material {
    name: String,
    #[serde(rename = "pbrMetallicRoughness")]
    pbr_metallic_roughness: Pbr,
}

#[derive(Serialize)]
struct Pbr {
    #[serde(rename = "baseColorFactor")]
    base_color_factor: [f32; 4],
    #[serde(rename = "metallicFactor")]
    metallic_factor: f32,
    #[serde(rename = "roughnessFactor")]
    roughness_factor: f32,
}

#[derive(Serialize)]
struct Accessor {
    #[serde(rename = "bufferView")]
    buffer_view: u32,
    #[serde(rename = "componentType")]
    component_type: u32,
    count: u32,
    #[serde(rename = "type")]
    ty: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    min: Option<Vec<f64>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    max: Option<Vec<f64>>,
}

#[derive(Serialize)]
struct BufferView {
    buffer: u32,
    #[serde(rename = "byteOffset")]
    byte_offset: u32,
    #[serde(rename = "byteLength")]
    byte_length: u32,
    target: u32,
}

#[derive(Serialize)]
struct Buffer {
    #[serde(rename = "byteLength")]
    byte_length: u32,
}

#[cfg(test)]
mod tests {
    use super::*;
    use vise_drawable::make_calibration_prop_mesh;
    use vise_studio_api::StudioErrorKind;

    #[test]
    fn rejects_invalid_meshes_without_writing() {
        let mut mesh = make_calibration_prop_mesh("cube");
        mesh.positions.clear();
        mesh.normals.clear();
        mesh.uvs.clear();
        mesh.indices.clear();
        assert_eq!(
            export_glb(&mesh).unwrap_err().kind,
            StudioErrorKind::InvalidArgument
        );

        let mut mesh = make_calibration_prop_mesh("cube");
        mesh.indices = vec![0, 1, 10_000];
        assert_eq!(
            export_glb(&mesh).unwrap_err().kind,
            StudioErrorKind::OutOfBounds
        );

        let mut mesh = make_calibration_prop_mesh("cube");
        mesh.positions[0][0] = f32::NAN;
        assert_eq!(
            export_glb(&mesh).unwrap_err().kind,
            StudioErrorKind::InvalidArgument
        );

        let mut mesh = make_calibration_prop_mesh("cube");
        mesh.joints = vec![[0, 1, 2, 3]; mesh.positions.len().saturating_sub(1)];
        mesh.weights = vec![[1.0, 0.0, 0.0, 0.0]; mesh.positions.len()];
        assert_eq!(
            export_glb(&mesh).unwrap_err().kind,
            StudioErrorKind::InvalidArgument
        );
    }
}
