//! Additive v4 material, texture and placement IPC.
use crate::{
    commands,
    state::{StudioState, TtpfCache},
    v3::{self, ModelDetailDto, RpfSession},
};
use serde::Serialize;
use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::{Arc, OnceLock};
use vise_vicerpf::ttpf::Store;
use vise_studio_api::Submesh;
use vise_vicerpf::roxmltree;
use vise_vicerpf::{
    model::{self, Drawable},
    psin::Dict,
    pso, texture,
};

#[derive(Default)]
pub struct TextureIndex {
    pub(crate) game: Option<PathBuf>,
    data: Arc<TextureData>,
    reset_pools: bool,
}

#[derive(Default)]
pub(crate) struct TextureData {
    keys: HashMap<u64, (usize, usize)>,
    stores: Vec<Store>,
    summaries: Vec<v3::TtpfPoolDto>,
}

impl TextureData {
    fn scan(game: &Path) -> Self {
        let mut data = Self::default();
        for path in v3::list_ttpf(game) {
            let mut summary = v3::TtpfPoolDto {
                path: path.display().to_string(),
                name: path.file_name().unwrap_or_default().to_string_lossy().into_owned(),
                category: v3::ttpf_category(&path),
                file_size: path.metadata().map(|m| m.len()).unwrap_or(0),
                texture_count: 0,
            };
            // Store reads descriptors and chunk tables only. Keep those same
            // tables for preview and export, without computing tiled mip sizes.
            if let Ok(store) = Store::open(&path) {
                summary.texture_count = store.textures.len();
                let pool = data.stores.len();
                for (i, tex) in store.textures.iter().enumerate() {
                    data.keys.entry(tex.hash).or_insert((pool, i));
                }
                data.stores.push(store);
            }
            data.summaries.push(summary);
        }
        data
    }

    pub(crate) fn png(&self, hash: u64) -> Option<Vec<u8>> {
        let &(pool, i) = self.keys.get(&hash)?;
        let store = self.stores.get(pool)?;
        store.png(store.textures.get(i)?).ok()
    }
}

pub(crate) fn texture_index(state: &StudioState, game: &Path) -> Result<Arc<TextureData>, String> {
    {
        let root = state.game_override.lock().map_err(|e| e.to_string())?;
        if root.as_deref().is_some_and(|path| path != game) {
            return Err("game folder changed".into());
        }
        let index = state.model_textures.lock().map_err(|e| e.to_string())?;
        if index.game.as_deref() == Some(game) {
            return Ok(Arc::clone(&index.data));
        }
    }
    let scanned = Arc::new(TextureData::scan(game));
    let root = state.game_override.lock().map_err(|e| e.to_string())?;
    if root.as_deref().is_some_and(|path| path != game) {
        return Err("game folder changed".into());
    }
    let mut index = state.model_textures.lock().map_err(|e| e.to_string())?;
    drop(root);
    if index.game.as_deref() == Some(game) {
        return Ok(Arc::clone(&index.data));
    }
    *index = TextureIndex {
        game: Some(game.to_owned()),
        data: Arc::clone(&scanned),
        reset_pools: true,
    };
    Ok(scanned)
}

pub(crate) fn pool_summaries(state: &StudioState, game: &Path) -> Vec<v3::TtpfPoolDto> {
    texture_index(state, game).map(|data| data.summaries.clone()).unwrap_or_default()
}

pub fn is_lod_variant(name: &str) -> bool {
    let n = name.to_ascii_lowercase();
    let stem = n.rsplit_once('.').map_or(n.as_str(), |(s, _)| s);
    [
        "_mid",
        "_low",
        "_batchlod",
        "_slod",
        "_lod",
        "+lo",
    ]
    .iter()
    .any(|suffix| {
        stem.rfind(suffix)
            .is_some_and(|i| stem[i + suffix.len()..].chars().all(|c| c.is_ascii_digit()))
    })
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ModelSubmeshDto {
    pub index: usize,
    pub name: String,
    pub shader: String,
    pub material_role: String,
    pub texture_name: Option<String>,
    pub texture_hash: Option<String>,
    pub pool_path: Option<String>,
    pub has_resolved_texture: bool,
    pub vertex_count: usize,
    pub triangle_count: usize,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct BoneDto {
    pub index: usize,
    pub name: String,
    pub parent: i32,
    pub pos: [f32; 3],
}

fn geometry_name(d: &Drawable, di: usize, gi: usize) -> String {
    format!(
        "{}_geometry{gi}",
        if d.name.is_empty() {
            format!("drawable{di}")
        } else {
            d.name.clone()
        }
    )
}
fn diffuse(d: &Drawable, shader: usize) -> Option<u64> {
    d.diffuse
        .get(shader)
        .copied()
        .flatten()
        .filter(|h| *h != model::NO_TEXTURE && *h != model::WHITE_BASE_TEXTURE)
}

fn classify_shader_role(hash: Option<u32>, resolved_name: Option<&str>) -> &'static str {
    if let Some(h) = hash {
        match h {
            0x476a_c73a | 0x4aa3_8282 | 0x412d_a645 => return "paint",
            0xfa9c_c069 => return "glass",
            0x3892_06d1 => return "alpha",
            0xbd71_bdbf => return "wipermask",
            0x03b2_7476 => return "reflector",
            _ => {}
        }
    }
    if let Some(name) = resolved_name {
        let lo = name.to_ascii_lowercase();
        if lo.contains("wipermask") {
            return "wipermask";
        }
        if lo.contains("glass") {
            return "glass";
        }
        if lo.contains("reflector") || lo.contains("light") || lo.contains("emissive") {
            return "reflector";
        }
        if lo.contains("alpha") || lo.contains("decal") || lo.contains("badge") {
            return "alpha";
        }
        if lo.contains("tire") || lo.contains("tyre") || lo.contains("rubber") {
            return "tire";
        }
        if lo.contains("chrome") {
            return "chrome";
        }
        if lo.contains("vehicle") && (lo.contains("paint") || lo.contains("2lyr") || lo == "standard_vehicle") {
            return "paint";
        }
    }
    "standard"
}

fn runtime_shader_names(game: &Path, exe: &vicerpf_core::exe::Exe) -> &'static HashMap<u32, String> {
    use std::sync::OnceLock;
    static CACHE: OnceLock<std::sync::Mutex<Option<(PathBuf, &'static HashMap<u32, String>)>>> = OnceLock::new();
    let lock = CACHE.get_or_init(|| std::sync::Mutex::new(None));
    {
        let guard = lock.lock().unwrap_or_else(|e| e.into_inner());
        if let Some((ref cached_game, map)) = *guard {
            if cached_game == game {
                return map;
            }
        }
    }
    let mut map = HashMap::new();
    let shaders_path = game.join("shaders.rpf");
    if let Ok(arch) = vicerpf_core::rpf::Archive::open(exe, &shaders_path) {
        for e in &arch.entries {
            if let Ok(bytes) = arch.read(exe, e) {
                let mut i = 0usize;
                while i < bytes.len() {
                    if bytes[i].is_ascii_alphabetic() || bytes[i] == b'_' {
                        let start = i;
                        while i < bytes.len() && (bytes[i].is_ascii_alphanumeric() || bytes[i] == b'_') {
                            i += 1;
                        }
                        if (4..=64).contains(&(i - start)) {
                            if let Ok(s) = std::str::from_utf8(&bytes[start..i]) {
                                if s.contains('_') {
                                    let h = vicerpf_core::hash::joaat(s);
                                    map.entry(h).or_insert_with(|| s.to_owned());
                                }
                            }
                        }
                    } else {
                        i += 1;
                    }
                }
            }
        }
    }
    let mut guard = lock.lock().unwrap_or_else(|e| e.into_inner());
    if let Some((ref cached_game, existing)) = *guard {
        if cached_game == game {
            return existing;
        }
    }
    let leaked: &'static HashMap<u32, String> = Box::leak(Box::new(map));
    *guard = Some((game.to_path_buf(), leaked));
    leaked
}
pub fn submesh_ranges(ds: &[Drawable]) -> Vec<Submesh> {
    let mut out = Vec::new();
    let mut start = 0;
    for (di, d) in ds.iter().enumerate() {
        for (gi, g) in d.geometries.iter().enumerate() {
            if g.indices.is_empty() {
                continue;
            }
            out.push(Submesh {
                index_start: start,
                index_count: g.indices.len() as u32,
                name: geometry_name(d, di, gi),
                material: diffuse(d, g.shader)
                    .map_or_else(|| format!("shader_{}", g.shader), |h| format!("0x{h:016x}")),
            });
            start += g.indices.len() as u32;
        }
    }
    out
}
pub fn submesh_details(ds: &[Drawable], bytes: &[u8], virt: u64) -> Vec<ModelSubmeshDto> {
    let names = vise_vicerpf::nameset::bundled();
    let shaders = model::shader_names(bytes, virt as usize).unwrap_or_default();
    let mut out = Vec::new();
    for (di, d) in ds.iter().enumerate() {
        for (gi, g) in d.geometries.iter().enumerate() {
            if g.indices.is_empty() {
                continue;
            }
            let hash = diffuse(d, g.shader);
            let sh_u32 = shaders.get(di).and_then(|s| s.get(g.shader)).copied();
            let mut role = classify_shader_role(sh_u32, None);
            if role == "paint" && hash.is_some() {
                role = "standard";
            }
            out.push(ModelSubmeshDto {
                index: out.len(),
                name: geometry_name(d, di, gi),
                shader: sh_u32.map_or_else(|| format!("shader_{}", g.shader), |h| format!("0x{h:08x}")),
                material_role: role.into(),
                texture_name: hash.and_then(|h| names.get(h).map(str::to_owned)),
                texture_hash: hash.map(|h| format!("0x{h:016x}")),
                pool_path: None,
                has_resolved_texture: false,
                vertex_count: g.positions.len(),
                triangle_count: g.indices.len() / 3,
            });
        }
    }
    out
}
fn quat_rotate(v: [f32; 3], q: [f32; 4]) -> [f32; 3] {
    let norm = q.iter().map(|x| x * x).sum::<f32>();
    if norm < 1e-12 {
        return v;
    }
    let cross = |a: [f32; 3], b: [f32; 3]| {
        [
            a[1] * b[2] - a[2] * b[1],
            a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0],
        ]
    };
    let u = [q[0], q[1], q[2]];
    let uv = cross(u, v);
    let uuv = cross(u, uv);
    std::array::from_fn(|i| v[i] + 2.0 * (q[3] * uv[i] + uuv[i]) / norm)
}

pub fn bone_details(ds: &[Drawable]) -> Vec<BoneDto> {
    let mut out = Vec::new();
    for d in ds {
        let base = out.len();
        for (i, b) in d.bones.iter().enumerate() {
            let mut pos = b.translation;
            let mut parent = b.parent;
            let mut visited = HashSet::from([i]);
            while let Some(j) = parent {
                let Some(ancestor) = d.bones.get(j).filter(|_| visited.insert(j)) else {
                    break;
                };
                let scaled = std::array::from_fn(|k| pos[k] * ancestor.scale[k]);
                let rotated = quat_rotate(scaled, ancestor.rotation);
                pos = std::array::from_fn(|k| rotated[k] + ancestor.translation[k]);
                parent = ancestor.parent;
            }
            out.push(BoneDto {
                index: out.len(),
                name: if b.name.is_empty() {
                    format!("0x{:08x}", b.hash)
                } else {
                    b.name.clone()
                },
                parent: b.parent.filter(|&p| p < d.bones.len() && p != i).map_or(-1, |p| (base + p) as i32),
                pos,
            });
        }
    }
    out
}
fn texture_keys(key: &str) -> Vec<u64> {
    let key = key.trim();
    let mut keys = Vec::new();
    if key.starts_with("0x")
        || key.starts_with("0X")
        || (key.len() == 16 && key.bytes().all(|b| b.is_ascii_hexdigit()))
    {
        if let Ok(h) =
            u64::from_str_radix(key.trim_start_matches("0x").trim_start_matches("0X"), 16)
        {
            keys.push(h);
        }
    }
    keys.extend([
        vicerpf_core::hash::name64(key),
        vise_hash::murmur3_x64_128_low64(key),
        vise_hash::murmur3_x64_128_low64(&key.to_ascii_lowercase()),
        vise_hash::hash64_ascii_lower(key),
    ]);
    keys.sort_unstable();
    keys.dedup();
    keys
}
fn matches_texture(t: &texture::Texture, key: &str, keys: &[u64]) -> bool {
    t.name_hash.is_some_and(|h| keys.contains(&h))
        || t.name.eq_ignore_ascii_case(key)
        || texture_keys(&t.name).iter().any(|h| keys.contains(h))
}
/// Find pgDictionary headers in the virtual block. Pointers retain their resource bases.
fn embedded(
    platform: &'static vicerpf_core::platform::Platform,
    bytes: &[u8],
    virt: u64,
) -> Vec<texture::Texture> {
    let mut out = Vec::new();
    let virt = (virt as usize).min(bytes.len());
    let mut seen = HashSet::new();
    for base in (0..virt.saturating_sub(0x40)).step_by(8) {
        let n = u16::from_le_bytes(bytes[base + 0x38..base + 0x3a].try_into().unwrap());
        if n == 0 || n > 4096 || bytes[base + 0x28..base + 0x2a] != n.to_le_bytes() {
            continue;
        }
        let ptr = u64::from_le_bytes(bytes[base + 0x30..base + 0x38].try_into().unwrap());
        if !(0x5000_0000..0x5000_0000 + virt as u64).contains(&ptr) {
            continue;
        }
        if let Ok(texs) = texture::dictionary_at(platform, bytes, virt, base) {
            out.extend(
                texs.into_iter()
                    .filter(|t| seen.insert((t.at, t.name.clone()))),
            );
        }
    }
    out
}
fn siblings(
    session: &RpfSession,
    archive: &vicerpf_core::rpf::Archive,
    file: &str,
) -> Vec<(usize, String)> {
    let stem = file.rsplit_once('.').map_or(file, |(s, _)| s);
    let stem = stem
        .strip_suffix("+hi")
        .or_else(|| stem.strip_suffix("+lo"))
        .unwrap_or(stem);
    let wanted = [stem.to_string(), format!("{stem}+hi")];
    let names = vise_vicerpf::nameset::bundled();
    let mut out = Vec::new();
    for target in wanted {
        for (i, entry) in archive.entries.iter().enumerate() {
            let (name, ext, file) = v3::entry_names(&session.exe, names, entry);
            if ext == "ztd"
                && (name.eq_ignore_ascii_case(&target)
                    || entry.name == vicerpf_core::hash::name64(&target))
            {
                out.push((i, file));
            }
        }
    }
    out
}
fn ensure_index(
    state: &StudioState,
    cache: &TtpfCache,
    game: &Path,
) -> Result<Arc<TextureData>, String> {
    let data = texture_index(state, game)?;
    // The folder setter receives only StudioState. Flush the separate Tauri
    // pool browser cache on the first model IPC of each new generation.
    let mut index = state.model_textures.lock().map_err(|e| e.to_string())?;
    if !Arc::ptr_eq(&index.data, &data) {
        return Err("game folder changed".into());
    }
    if index.reset_pools {
        cache.0.lock().map_err(|e| e.to_string())?.clear();
        index.reset_pools = false;
    }
    Ok(data)
}
fn dictionary_vimg(t: &texture::Texture) -> Result<Vec<u8>, String> {
    let (img, mip) = texture::preview_pixels(t, 1024).map_err(|e| format!("{e:#}"))?;
    let rgba: Vec<u8> = match img.kind {
        texture::Px::Rgba8 => img.px,
        texture::Px::Grey16 => img
            .px
            .chunks_exact(2)
            .flat_map(|p| [p[1], p[1], p[1], 255])
            .collect(),
        texture::Px::Rgba16 => img
            .px
            .chunks_exact(8)
            .flat_map(|p| [p[1], p[3], p[5], p[7]])
            .collect(),
    };
    let mut image = image::RgbaImage::from_raw(img.width, img.height, rgba)
        .ok_or("invalid decoded texture dimensions")?;
    if image.width().max(image.height()) > 1024 {
        let factor = 1024.0 / image.width().max(image.height()) as f32;
        image = image::imageops::resize(
            &image,
            (image.width() as f32 * factor).max(1.0) as u32,
            (image.height() as f32 * factor).max(1.0) as u32,
            image::imageops::FilterType::Triangle,
        );
    }
    Ok(commands::pack_vimg1(
        image.width(),
        image.height(),
        mip,
        t.levels,
        &format!("dxgi:{}", t.format.dxgi),
        image.as_raw(),
    ))
}
pub fn load_texture(
    state: &StudioState,
    cache: &TtpfCache,
    session: &RpfSession,
    chain: &[String],
    entry_index: usize,
    key: &str,
) -> Result<Vec<u8>, String> {
    let keys = texture_keys(key);
    let (archive, entry, bytes, _, file) = v3::shared_entry(session, chain, entry_index)?;
    let mut errors = Vec::new();
    for t in embedded(session.exe.platform, &bytes, entry.virt)
        .iter()
        .filter(|t| matches_texture(t, key, &keys))
    {
        match dictionary_vimg(t) {
            Ok(v) => return Ok(v),
            Err(e) => errors.push(e),
        }
    }
    for (i, _) in siblings(session, &archive, &file) {
        let e = &archive.entries[i];
        let bytes = archive
            .read(&session.exe, e)
            .map_err(|e| format!("{e:#}"))?;
        if let Ok(texs) = texture::dictionary(session.exe.platform, &bytes, e.virt as usize) {
            for t in texs.iter().filter(|t| matches_texture(t, key, &keys)) {
                match dictionary_vimg(t) {
                    Ok(v) => return Ok(v),
                    Err(e) => errors.push(e),
                }
            }
        }
    }
    let index = ensure_index(state, cache, &session.game)?;
    if let Some(&(pool, i)) = keys.iter().find_map(|key| index.keys.get(key)) {
        let store = &index.stores[pool];
        let (tex, _) = store.texture(&store.textures[i]).map_err(|e| format!("{e:#}"))?;
        return dictionary_vimg(&tex);
    }
    Err(format!(
        "texture {key} unresolved in embedded/sibling dictionaries and TTPF pools: {}",
        errors.join("; ")
    ))
}
pub fn inspect_model(
    state: &StudioState,
    cache: &TtpfCache,
    session: &RpfSession,
    chain: &[String],
    entry_index: usize,
) -> Result<ModelDetailDto, String> {
    let (archive, entry, bytes, ext, file) = v3::shared_entry(session, chain, entry_index)?;
    let ds = v3::decode_drawables(&bytes, entry.virt)?;
    let mut detail = v3::detail_of(
        &file,
        &ext,
        &v3::archive_label(chain),
        entry.size,
        &bytes,
        entry.virt,
        &ds,
    );
    let index = ensure_index(state, cache, &session.game)?;
    let mut local = embedded(session.exe.platform, &bytes, entry.virt);
    let siblings = siblings(session, &archive, &file);
    detail.sibling_ztd = siblings.first().map(|(_, n)| n.clone());
    for (i, _) in siblings {
        let e = &archive.entries[i];
        if let Ok(b) = archive.read(&session.exe, e) {
            if let Ok(ts) = texture::dictionary(session.exe.platform, &b, e.virt as usize) {
                local.extend(ts);
            }
        }
    }
    let shader_dict = runtime_shader_names(&session.game, &session.exe);
    for sub in &mut detail.submeshes {
        if let Some(sh_hex) = sub.shader.strip_prefix("0x") {
            if let Ok(sh_u32) = u32::from_str_radix(sh_hex, 16) {
                if let Some(resolved) = shader_dict.get(&sh_u32) {
                    let mut role = classify_shader_role(Some(sh_u32), Some(resolved));
                    if role == "paint" && sub.texture_hash.is_some() {
                        role = "standard";
                    }
                    sub.material_role = role.into();
                    sub.shader = format!("{resolved} (0x{sh_u32:08x})");
                }
            }
        }
        if let Some(key) = &sub.texture_hash {
            let keys = texture_keys(key);
            let t = local.iter().find(|t| matches_texture(t, key, &keys));
            if let Some(t) = t {
                sub.texture_name = Some(t.name.clone());
            }
            let location = keys.iter().find_map(|k| index.keys.get(k));
            sub.pool_path = location.and_then(|&(pool, _)| {
                let path = index.stores[pool].path.to_string_lossy();
                vise_ttpf::normalize_pool_rel(&path, Some(&session.game)).ok()
            });
            sub.has_resolved_texture = t.is_some() || location.is_some();
        }
    }
    Ok(detail)
}
#[tauri::command]
pub async fn studio_load_model_texture_vimg1(
    archive_chain: Vec<String>,
    entry_index: usize,
    texture_key: String,
    state: tauri::State<'_, StudioState>,
    cache: tauri::State<'_, TtpfCache>,
) -> Result<tauri::ipc::Response, String> {
    let state = state.inner().clone();
    let cache = cache.inner().clone();
    let bytes = tauri::async_runtime::spawn_blocking(move || {
        let game = v3::game_from(&state)?;
        let session = v3::session(&state, &game)?;
        load_texture(
            &state,
            &cache,
            &session,
            &archive_chain,
            entry_index,
            &texture_key,
        )
    })
    .await
    .map_err(|err| err.to_string())??;
    Ok(tauri::ipc::Response::new(bytes))
}

const XML_NAMES: &[&str] = &[
    "CMapData",
    "CEntityDef",
    "entities",
    "archetypeName",
    "position",
    "rotation",
    "scale",
    "scaleXY",
    "scaleZ",
    "lodDist",
    "name",
];

const CONFIG_NAMES: &[&str] = &[
    "Item", "value", "type", "key", "id", "x", "y", "z", "w", "flags", "guid",
    "CBaseArchetypeDef", "CMloArchetypeDef", "CMloInstanceDef",
    "CMapTypes", "archetypes", "extensions", "parent", "parentIndex", "numChildren",
    "childLodDist", "lodLevel", "priorityLevel", "ambientOcclusionMultiplier",
    "artificialAmbientOcclusion", "tintValue", "contentFlags", "streamingExtentsMin",
    "streamingExtentsMax", "entitiesExtentsMin", "entitiesExtentsMax", "physicsDictionaries",
    "timeCycleModifiers", "carGenerators", "instancedData", "boxOccluders", "occludeModels",
    "bbMin", "bbMax", "bsCentre", "bsRadius", "hdTextureDist", "textureDictionary",
    "clipDictionary", "drawableDictionary", "physicsDictionary", "assetType", "assetName",
    "CHandlingDataMgr", "HandlingData", "CHandlingData", "handlingName", "fMass",
    "fInitialDragCoeff", "fPercentSubmerged", "vecCentreOfMassOffset", "vecInertiaMultiplier",
    "fDriveBiasFront", "nInitialDriveGears", "fInitialDriveForce", "fDriveInertia",
    "fInitialDriveMaxFlatVel", "fBrakeForce", "fBrakeBiasFront", "fHandBrakeForce",
    "fSteeringLock", "fTractionCurveMax", "fTractionCurveMin", "fTractionCurveLateral",
    "fSuspensionForce", "fSuspensionRaise", "fCollisionDamageMult", "fEngineDamageMult",
    "strModelFlags", "strHandlingFlags", "SubHandlingData", "CCarHandlingData", "CBikeHandlingData",
    "CVehicleModelInfo__InitDataList", "CVehicleModelInfo__InitData", "InitDatas", "modelName",
    "txdName", "handlingId", "gameName", "vehicleMakeName", "audioNameHash", "layout",
    "vehicleClass", "wheelType", "wheelScale", "wheelScaleRear", "lodDistances",
    "CVehicleModelInfoVarGlobal", "CVehicleModelInfoVariation", "variationData", "colors",
    "indices", "kits", "kitName", "visibleMods", "statMods", "lightSettings", "sirenSettings",
    "CWeaponInfoBlob", "CWeaponInfo", "Infos", "Name", "Model", "Audio", "Slot", "Damage",
    "DamageType", "FireType", "Group", "AmmoInfo", "ClipSize", "TimeBetweenShots", "WeaponRange",
    "WeaponFlags", "RecoilShakeAmplitude", "AccuracySpread", "CPedModelInfo__InitDataList",
    "CPedModelInfo__InitData", "PedType", "Personality", "MovementClipSet", "VoiceGroup",
    "timecycle", "cycle", "region", "weather", "modifier", "strength", "range",
    // Top-frequency verified .zas animscene schema keys
    "Clip", "Duration", "Invert", "Layer", "Mode", "Mood", "Motion", "Optional", "Phase",
    "Properties", "Rate", "Sections", "Stance", "Tag", "Weight", "action", "events",
    "states", "transitions",
];

// Root tags and domain fields from docs/re-deep/common-xml-schemas-1.0.2.1.json.
const SCHEMA_NAMES: &str = "
AIHandPoseRules AISpeedToTest AccuracyModifiers AlwaysUseTransport Ammo AnimRequestConfigMap
AnimRequestDataMap ApplyDecay ArrivalDecision AttachToPed Attributes AuthoredHeaders
AuthoredMeshName BBVarSetOnMotion Bike BodyBlendSettingsMap BodyBlendTemplateId BodyShapePreset
BodyShapePresets BodyShapeVariations BuddyHandPoseRules CAnimSceneAttachSlotSetManager
CAnimalAnimationContexts CAnimalAttackBehaviours CBaitingInfo CBreakableVehicleDoorLockManagerData
CClimbTuneMgr CCombatInfoMgr CContentsOfWeatherXmlFile CConversationDictionary CConversationList
CCoverProcessorTuning CDamageDataManager CDataFileMgr__ContentChangeSetDef
CDataFileMgr__ContentDef CDoorInteractionDataList CDynamicScenarioManager CEnergyConfigInfos
CEntityComponentLodManagerData CFleeDecisionMakerData CFluidVesselManager CGraphicsDefinitionsData
CHazardNodes CHeadbobConditionManager CLadderMetadataManager CLassoDataManager CMissions
CPairedPedDataBlock CPaletteIndexedRecipeTintsArray CParkingSplines CPedAccuracyManager
CPedComponentSetManager CPedFormationInfoManager CPedHeadbobSettingsManager
CPedInventoryLoadOutManager CPedMotivationInfoManager CPedScheduleInfoManager CPedSpeedDataBlock
CPedTimeWarpSettingsManager CPedVariationBodyTypeManager CProceduralInfo
CScatteringTransmittance__FogVolumeListData CScenicViewManager CSearchPointOfInterestRuleSet
CSnowTrackData CStandardPosesManager CTacticalAnalysisDistributionStore CTaskDataInfoManager
CTrainConfigs CTuningFile CTyreDataSet CUpperBodyIdleConditionManager
CUpperBodyIdleSettingsManager CVehicleBaseRatingsAndEstimatesMap CVehicleBoneOffsetsArray
CVehicleComponentSetManager CVehicleDistantLightData CVehiclePerformanceMaps CVehiclePoints
CVehiclePointsMeta Caddy CanSprintInFollowLeaderSeekEntity CancelWaitingForAnimCheck CargoModName
Chance ChangeMax ChangeMin ChassisModName CheckConfrontAllowsReposition ColumnHeaders Combat
Combat__GoalData__Store Condition ConditionalBodyBlendTemplates Conditions
ConsiderPlayingUntilMotionExpires ControlGraphParams CustomClouds Data DecayRate DecreasePerSecond
Default DefaultFearProfileName DefaultHeightMeters DefaultHumanHeightPresets DefaultItemSpeeds
DefaultLoadout DefaultRequestType DefaultSet DefaultSpeed DefaultState DefinitionName
DestinationPropertyTag DiffractionProfiles DistanceMax DistanceMin DoesNotHave
DropCarriablesInHand EScooter Enable EnableTrainDynamicSpeed Enabled EndHeading EndPosition
EndRadius EndTrainStation EntityComponentsInfo EventTypes Expressions ExtraVolumes
ExtremeRainSpeed FallbackSpeed Flags FlattenZ Flee Fog FogVolumeProfileList
FollowLeaderLookaheadTime ForceTwoHanded Gait GenreIntensityMap GlintsProfiles
GlobalNightModifierMax GlobalNightModifierMin GridAtlasInfo GroupWanderSpeed HasAll HasAny
HasDistraction HasFacial HasInventory HasLookAt HasPhone HasRagdollConstraints HasReins
HeavyRainSpeed HeightPresets HeightsInMeters High_Level_Vars HorseDefaultSpeed HurryWanderAway Id
IgnoreBreakout IgnorePending IgnoreXY ImpactParams ImportanceFactors InTransportSettings
IncreasePerSecond Infos InitIncrement IntensitySettingsMap InteriorModName InterpolationType
InterruptCondition IsAlerted IsFullbodySwap IsJogger IsPenVolume IsRidable IsTrue Item ItemSpeeds
Items JogMax JogMin JoggerRestSpeed JoggerRestType LoadOuts LocalNavSpaceParams LocoParams
LowerBound Mag Map Max MaxDecRate MaxDecRateDistance MaxDistance MaxGait MaxImportance MaxIncRate
MaxIncRateDistance MaxLOD MaxLoadedSchedulePacks MaxLoadedSchedules MaxPedImportance
MaxTimeMsFindTaskAgain MaxWaitTimeForWeaponTask Min MinAccuracyModifiers MinDistance MinGait
MinTimeMsFindTaskAgain MobScooter ModDefs ModelName Motivation MotivationImpacts MotivationType
Name NamedLoadoutItems OceanSimPresets OnFootSettings OnlyPendingOrBreakout Options Orientation
Pack PatchConstants PathingStyleData Ped PedDynamicScheduleTuning PedMotivationDefinitions
PedScheduleTuning Player PlayerDecayRate Points PosePrefOverrides Position Priority
PropertySearchRadius PropertyTag Props PropsetExteriorModName QuadBike QueueCondition Radius
RainSpeed Rain_Denisty Rain_Heaviness Rain_chance Relationships__GroupsData
RequestRepositionOneShot RequiredCondition Respawn__MetaData RoofModName Routes RowHeaders RunMax
RunMin SSetupData STPedMotionPredictionSetContainer STPedNavigationPredictiontPresetContainer
STS_Config Scale ScaleProfiles ScaleVariationProfiles ScaleVariations SchedulePacksAssetsPath
Schedules SchedulesAssetsPath Section SelectionWeight SettingsNameToSettingsMap ShopBrowseSpeed
ShopBrowseType ShoreWavePlacementData ShouldWaitForWeaponTask SpawnPositions Speed SpeedCheck
SpeedScoreMax SpeedScoreMin Sprinklers__RootData SprintMax SprintMin StaminaScoreMax
StaminaScoreMin StartHeading StartPosition StartScheduleCondition StartScheduleDistance
StartTrainStation StartingStateValueMax StartingStateValueMin StillLeaderSpacingEpsilon
StopForPassengers StopScheduleCondition StopScheduleDistance StudioConfigurationData Tables TagId
TagsToApply Target TargetMoveParameterName TaskHash TestEntity TimeRefreshScheduleShapes Timeouts
TriggerEvent Type TypesToQuery UpperBound UseCarParks UseLocalPlayerAsFallback UseMainRoads
UseSideRoads UseTargeting UseTrainTrackNodes UtilityModName Value ValueToBeConsideredDrunk
ValueType Values VariantName Variants VehicleDefaultSpeed VehiclePointFiles VehicleSearchRadius
VehicleSetName VehicleStopDistance VisibleFactor VolumeType Volumes WaitForMotionStopToApply
WaitForPlayerToStart WalkAndTalkProfileData WalkMax WalkMin WanderAwayFromVehicle WanderGaitType
WanderInExtremeRain WanderInHeavyRain WanderInRain WanderModifiers WanderSpeed WanderSpeeds
WanderingGaitMax WanderingGaitMin WanderingInWaterGaitMax WanderingInWaterGaitMin
WaypointRecording WeaponAnimations__ConfigData WeaponAnimations__FullbodyControllerData WeaponName
WeaponPreset WeaponRecipe WeaponSpec WeaponToCheck WeaponType Wind_Gust_strength Wind_Strength
Wind_convection Wind_prevailing ZeroRateDistance aFearResponseProfiles aPedFormationInfos
accelZeroSixty accelZeroTwenty aiNavIMapGroupData alpha ambient_bounce_intensity ambient_sh_window
ambient_sky_color_mult_b ambient_sky_color_mult_g ambient_sky_color_mult_r
ambient_sky_distance_mult ambient_sky_intensity artificial_light_power atmospheric_dust
atmospheric_pollution atmospheric_pressure attachBones axis bitsPerIndex blendSpeed blendType
boneOffsets brakingSixtyZero brdf_roughness_bias brdf_roughness_target buoyancyOffsetZ
camera_light_enable chrom_aberration_coeff chrom_aberration_coeff2 climate_humidity
climate_temperature climate_temperature_peak climate_temperature_range cloud_Density cloud_cover
cloud_type color_temperature_target color_temperature_tint content controlValue
coronas_angular_fade_end coronas_intensity_scale coronas_interior_fade coronas_siren_size_scale
coronas_size_scale cycle description dir_shadow_bias_mult dir_shadow_cascade0_scale
dir_shadow_cascade2_scale dir_shadow_num_cascades dir_shadow_quality dir_shadow_softness
dist_light_size_min distantLights drying_factor dust_decrease_speed dust_exterior_amount
dust_increase_speed enable_occlusion enable_shadow_occlusion enable_shadow_reveal estimatesOffroad
estimatesRoad fAccelerationRating fAccelerationTime fAvgLatTraction fBrakesRating fBrakingTime
fCornerSpeed fHandlingRating fNavMaxHeightChange fNavMinZDist fNavOverrideAgentHeight
fNavOverrideAgentRadius fOverallRating fSpeedRating fStandingQuarterSpeed fStandingQuarterTime
fStrengthRating fTopSpeed far_clip far_haze_power far_haze_start flags fog fog_isotropic_phase
fog_shadow_ambient_mult fog_shadow_amount fog_shadow_base_height fog_shadow_falloff fog_start
fog_volume_light_fade fog_volume_light_range fog_volume_light_size force_all_vehicles_wet
galaxy_light_dir_col_b galaxy_light_dir_col_g galaxy_light_dir_col_r galaxy_light_dir_mult
gbuffer_override_metallic gi_bounding_box_center_x gi_bounding_box_center_y
gi_bounding_box_center_z global_emissive_scale global_fog_density global_fog_height
gpu_fx_consistency gpu_fx_density gpu_fx_density_multiplier gpu_fx_hail gpu_fx_heaviness
gpu_fx_min_density gpu_fx_min_heaviness gpu_fx_rain_decal_radius gpu_fx_use_cloud_data gradient
groupApplyTag hair_blur_depth_fade hair_blur_strength hair_quality hh_ly1_maxIntensity
hh_ly1_minIntensity hh_ly2_maxIntensity hh_ly2_minIntensity hh_ly3_maxIntensity
hh_ly3_minIntensity hh_ly4_maxIntensity hh_ly4_minIntensity hh_sun_angle_power_curve
hh_sun_angle_rescale_max hh_sun_angle_rescale_min hh_sun_cone_narrowness hh_sun_direction_bias
hrsSimTuneMgr humidity iNumBoardingPoints idlePitchAngle indirect_light_multiplier
indirect_light_refresh input_max input_min item key keyframe_alpha_value keyframe_t_value
lens_dist_coeff lens_dist_cube_coeff light_ambient_override light_col_mult_b light_col_mult_g
light_col_mult_r light_dir_ao_strength light_dir_col_b light_dir_col_g light_dir_col_r
light_dir_moon_mult light_dir_mult light_dir_sun_mult light_direction_override
light_distance_intensity light_fallof_mult light_int_water_ext_gamma light_int_water_ext_scale
light_int_water_max_ext light_intensity_mult light_interior_tint_b light_interior_tint_g
light_interior_tint_r lightanim_damp lightanim_wind lights localApplyIndex
local_fog_height_falloff local_fog_wind_erosion local_fog_wind_speed lod_mult lod_mult_batch_lod
lod_mult_batch_slod lod_mult_environment_hd lod_mult_environment_lod lod_mult_grass
lod_mult_grass_override lod_mult_hd lod_mult_lod lod_mult_orphanhd lod_mult_override_blend
lod_mult_prop_override lod_mult_slod1 lod_mult_slod2 lod_mult_slod3 lod_mult_slod4
lod_mult_terrain_hd lod_mult_terrain_lod lod_mult_terrain_orphanhd lod_mult_terrain_slod1
lod_mult_terrain_slod2 lod_mult_terrain_slod3 lod_mult_terrain_slod4 lod_mult_vehicle
lod_mult_vehicle_lod lodlight_range_mult lut_tc_strength_mult lux_divisor_scale maxGforceLateral
maxGforceSteering maximum_soak maximum_wetness minimum_soak minimum_wetness mist modifier
moon_direction_override moon_direction_x moon_direction_y moon_direction_z moon_fade_threshold
name no_gpu_fx no_rain no_weather_fx no_wet_peds numAxes numEntries numKeyframes offsets
output_max output_min pColumnAxisType pCondition pRowAxisType packedIndices palette
ped_light0_amb_color_mult ped_light0_col_b ped_light0_col_g ped_light0_col_r ped_light0_dir_x
ped_light0_dir_y ped_light0_dir_z ped_light0_mult ped_light1_amb_color_mult ped_light1_col_b
ped_light1_col_g ped_light1_col_r ped_light1_dir_x ped_light1_dir_y ped_light1_dir_z
ped_light1_mult ped_light2_amb_color_mult ped_light2_col_b ped_light2_col_g ped_light2_col_r
ped_light2_dir_x ped_light2_dir_y ped_light2_dir_z ped_light2_mult ped_light3_amb_color_mult
ped_light3_col_b ped_light3_col_g ped_light3_col_r ped_light3_dir_x ped_light3_dir_y
ped_light3_dir_z ped_light3_mult ped_light_falloff ped_light_falloff_end ped_light_falloff_start
ped_light_fresnel ped_light_min_roughness ped_light_ndotl_bias ped_light_ssao ped_light_wrap_dist
ped_light_wrap_max ped_light_wrap_min peds_max_rain_wetness portal_weight
postfx_aces_gc_limit_cyan postfx_apply_aces_rec709 postfx_contrast_amount postfx_contrast_pivot
postfx_correct_col_b postfx_correct_col_g postfx_correct_col_r postfx_correct_cutoff
postfx_desaturation postfx_dof_fnumber postfx_dof_focal_length postfx_dof_focus_distance
postfx_dof_max_plane_coc postfx_exposure postfx_exposure_key_value postfx_exposure_max
postfx_exposure_min postfx_exposure_tweak postfx_grad_bottom_col_b postfx_grad_bottom_col_g
postfx_grad_bottom_col_r postfx_grad_center_col_b postfx_grad_center_col_g
postfx_grad_center_col_r postfx_grad_centerpoint postfx_grad_color_min postfx_grad_left_col_b
postfx_grad_left_col_fade postfx_grad_left_col_g postfx_grad_left_col_mult postfx_grad_left_col_r
postfx_grad_middle_col_b postfx_grad_middle_col_g postfx_grad_middle_col_r postfx_grad_midpoint
postfx_grad_right_col_b postfx_grad_right_col_g postfx_grad_right_col_r postfx_grad_temporal_rate
postfx_grad_top_col_b postfx_grad_top_col_fade postfx_grad_top_col_g postfx_grad_top_col_mult
postfx_grad_top_col_r postfx_intensity_bloom postfx_motionblurlength postfx_noise
postfx_noise_size postfx_ptfx_dof postfx_scotopic_col_b postfx_scotopic_col_g
postfx_scotopic_col_r postfx_shift_col_b postfx_shift_col_g postfx_shift_col_r postfx_shift_cutoff
postfx_tonemap_filmic_a postfx_tonemap_filmic_b postfx_tonemap_filmic_c postfx_tonemap_filmic_d
postfx_tonemap_filmic_e postfx_tonemap_filmic_f postfx_tonemap_filmic_w postfx_tonemap_lumin_only
postfx_tonemap_use_curve postfx_vibrancy_amount postfx_vignette_intensity postfx_vignette_tint_b
postfx_vignette_tint_g postfx_vignette_tint_r presetLights puddle_detect_disabled
puddle_ripple_sharpness puddle_ripple_size_scale ratingsOffroad ratingsRoad recipeLights ref
reflection_interior_range reflection_lod_range_end reflection_render_hd reflection_slod_range_end
reflection_tweak_emissive region regions render_exterior sPedDamageModifiers
sPedDistractionModifiers screen_space_shadow_bias secondaryRecipes sky_air_glow_base_color_b
sky_air_glow_base_color_g sky_air_glow_base_color_r sky_air_glow_color_b sky_air_glow_color_g
sky_air_glow_color_r sky_air_glow_intensity sky_moon_col_b sky_moon_col_g sky_moon_col_r
sky_moon_disc_size sky_moon_iten sky_new_intensity_aerial sky_new_intensity_sky
sky_new_karman_line sky_new_mie_density_scale sky_new_ozo_0_constant sky_new_ozo_0_linear
sky_new_ozo_0_width sky_new_ozo_1_constant sky_new_ozo_1_linear sky_new_planet_radius
sky_new_ray_density_scale sky_scattering_moon_col_b sky_scattering_moon_col_g
sky_scattering_moon_col_r sky_scattering_sky_col_b sky_scattering_sky_col_g
sky_scattering_sky_col_r sky_scattering_sun_col_b sky_scattering_sun_col_g
sky_scattering_sun_col_r sky_stars_frequency_mult sky_stars_iten sky_sun_disc_size slod_fade_power
slod_fade_range slod_fade_start_distance snowglint_mode soak_decrease_speed soak_increase_speed
spatter_ior_override spatter_uv_offset spatter_uv_scale_override submodifiers
sun_direction_override sun_direction_x sun_direction_y sun_direction_z sun_fade_threshold
sun_moon_crossfade takeOffSpeed temperature_target time_data time_speed_mult
timecycle_keyframe_data timecycle_modifier_data topSpeed tree_imposter_dist_scale turnRadius type
userFlags uv_intensity_blend uv_intensity_scale uv_party_mode value vehicleModelName vehicleName
version vfx_lightning_chance vfx_lightning_forceseed vfx_thunder_chance vfx_volume_hdr_intensity
vfxvolume_density_scalar voltage_fluctuation_range water_clip_bloom_mod water_clip_extinction_b
water_clip_extinction_g water_clip_extinction_r water_clip_fog_brightness water_clip_phase_b
water_clip_phase_g water_clip_phase_r water_clip_scattering_b water_clip_scattering_g
water_clip_scattering_r water_disable_sim water_foam_intensity_mult water_foglight
water_fogstreaming water_fresnel_rescale water_fresnel_rescale_max water_fresnel_rescale_min
water_height water_interior water_ocean_fetch water_ocean_swell water_ocean_tidal_offset
water_override_height water_reflection_far_clip water_rendering_disabled water_ripple_speed_scale
water_wetness_height_max water_wetness_height_min water_wetness_intensity weather_fixed_hipr_noon
weather_niceness wetness_decrease_speed wetness_increase_speed wind wind_gust_channel_scale_b
wind_gust_channel_scale_g wind_gust_channel_scale_r wind_gust_duration_max wind_gust_duration_min
wind_gust_speed_max_kmh wind_gust_speed_min_kmh wind_gust_speed_mult_max wind_gust_speed_mult_min
wind_normal_up_blend_mult wind_speed_mult x y z";

pub fn xml_name(hash: u32) -> Option<String> {
    static NAMES: OnceLock<HashMap<u32, &'static str>> = OnceLock::new();
    let names = NAMES.get_or_init(|| {
        let mut names = HashMap::new();
        let words = XML_NAMES.iter().chain(CONFIG_NAMES).copied().chain(SCHEMA_NAMES.split_ascii_whitespace());
        for word in words.clone() {
            names.entry(vise_hash::joaat32_bytes(word.as_bytes())).or_insert(word);
        }
        for word in words {
            names.entry(vicerpf_core::hash::joaat(word)).or_insert(word);
        }
        names
    });
    names.get(&hash).map(|name| (*name).to_owned())
}
fn named(n: roxmltree::Node, name: &str) -> bool {
    n.tag_name().name().eq_ignore_ascii_case(name)
        || n.tag_name()
            .name()
            .eq_ignore_ascii_case(&format!("_0x{:08x}", vise_hash::joaat32_bytes(name.as_bytes())))
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Placement {
    index: usize,
    archetype: String,
    position: [f32; 3],
    rotation: [f32; 4],
    scale: [f32; 3],
    lod_dist: f32,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ZmapPlacementsDto {
    name: String,
    total: usize,
    bounds_min: [f32; 3],
    bounds_max: [f32; 3],
    entities: Vec<Placement>,
}
fn number(n: roxmltree::Node, default: f32) -> Result<f32, String> {
    let Some(v) = n
        .attribute("value")
        .or_else(|| n.text())
        .map(str::trim)
        .filter(|s| !s.is_empty())
    else {
        return Ok(default);
    };
    v.parse::<f32>()
        .ok()
        .filter(|v| v.is_finite())
        .ok_or_else(|| format!("invalid finite number {v:?}"))
}
fn vector<const N: usize>(n: roxmltree::Node, default: [f32; N]) -> Result<[f32; N], String> {
    let mut out = default;
    let values: Vec<_> = n
        .attribute("value")
        .or_else(|| n.text())
        .unwrap_or("")
        .split(|c: char| c.is_whitespace() || c == ',')
        .filter(|s| !s.is_empty())
        .collect();
    for (i, axis) in ["x", "y", "z", "w"].iter().take(N).enumerate() {
        if let Some(v) = n.attribute(*axis).or_else(|| values.get(i).copied()) {
            out[i] = v
                .parse::<f32>()
                .ok()
                .filter(|v| v.is_finite())
                .ok_or_else(|| format!("invalid vector component {v:?}"))?;
        }
    }
    Ok(out)
}
pub fn parse_placements(name: &str, xml: &str) -> Result<ZmapPlacementsDto, String> {
    let doc = roxmltree::Document::parse(xml).map_err(|e| e.to_string())?;
    let mut entities = Vec::new();
    let mut min = [f32::INFINITY; 3];
    let mut max = [f32::NEG_INFINITY; 3];
    for n in doc.descendants().filter(|n| n.is_element()) {
        let ty = n.attribute("type").unwrap_or("");
        if !named(n, "CEntityDef")
            && !named(n, "CMloInstanceDef")
            && !ty.eq_ignore_ascii_case("CMloInstanceDef")
            && !ty.eq_ignore_ascii_case("CEntityDef")
            && !ty.eq_ignore_ascii_case(&format!("_0x{:08x}", vise_hash::joaat32_bytes(b"CEntityDef")))
        {
            continue;
        }
        let child = |key| n.children().find(|c| c.is_element() && named(*c, key));
        let archetype = child("archetypeName")
            .map(|c| {
                c.attribute("value")
                    .or_else(|| c.text())
                    .unwrap_or("")
                    .trim()
                    .to_string()
            })
            .or_else(|| n.attribute("archetypeName").map(str::to_owned))
            .unwrap_or_default();
        if archetype.is_empty() {
            return Err("CEntityDef missing archetypeName".into());
        }
        let position = child("position")
            .map(|n| vector(n, [0.; 3]))
            .transpose()?
            .ok_or("CEntityDef missing position")?;
        let rotation = child("rotation")
            .map(|n| vector(n, [0., 0., 0., 1.]))
            .transpose()?
            .unwrap_or([0., 0., 0., 1.]);
        let xy = child("scaleXY")
            .map(|n| number(n, 1.))
            .transpose()?
            .unwrap_or(1.);
        let z = child("scaleZ")
            .map(|n| number(n, 1.))
            .transpose()?
            .unwrap_or(1.);
        let scale = child("scale")
            .map(|n| vector(n, [xy, xy, z]))
            .transpose()?
            .unwrap_or([xy, xy, z]);
        let lod_dist = child("lodDist")
            .map(|n| number(n, 0.))
            .transpose()?
            .unwrap_or(0.);
        for k in 0..3 {
            min[k] = min[k].min(position[k]);
            max[k] = max[k].max(position[k]);
        }
        entities.push(Placement {
            index: entities.len(),
            archetype,
            position,
            rotation,
            scale,
            lod_dist,
        });
    }
    if entities.is_empty() {
        min = [0.; 3];
        max = [0.; 3];
    }
    Ok(ZmapPlacementsDto {
        name: name.into(),
        total: entities.len(),
        bounds_min: min,
        bounds_max: max,
        entities,
    })
}
pub fn placements(
    session: &RpfSession,
    chain: &[String],
    index: usize,
) -> Result<ZmapPlacementsDto, String> {
    let (_, entry, bytes, ext, name) = v3::shared_entry(session, chain, index)?;
    if !ext.eq_ignore_ascii_case("zmap") && !ext.eq_ignore_ascii_case("ymap") {
        return Err(format!("{name} is not a zmap"));
    }
    let xml = v3::document_of(&name, &ext, &bytes, entry.virt)?.text;
    if xml.trim().is_empty() {
        return Err(format!("{name} has no readable map data"));
    }
    parse_placements(&name, &xml)
}

pub fn append_real_tests(
    lines: &mut Vec<String>,
    state: &StudioState,
    session: &RpfSession,
) -> Result<(), String> {
    let page = v3::index_models(state, &session.game, Some("all"), None, 0, 500, Some(true))?;
    lines.push(format!(
        "v4 categoryCounts={} hideLodVariants=true",
        serde_json::to_string(&page.category_counts).map_err(|e| e.to_string())?
    ));
    let models = v3::index_models(
        state,
        &session.game,
        Some("vehicles"),
        None,
        0,
        500,
        Some(true),
    )?;
    if models.items.iter().any(|m| is_lod_variant(&m.name)) {
        return Err("LOD variant escaped filtering".into());
    }
    let cache = TtpfCache::new();
    let mut found = false;
    let mut last = String::new();
    let mut items = models.items;
    items.sort_by_key(|m| !m.name.contains("devanity"));
    for m in items.iter().take(80) {
        eprintln!("self-test: inspecting {}", m.name);
        let detail = match inspect_model(state, &cache, session, &m.archive_chain, m.entry_index) {
            Ok(d) => d,
            Err(e) => {
                last = e;
                continue;
            }
        };
        if detail.submeshes.len() <= 1 || detail.bones.is_empty() {
            continue;
        }
        for sub in &detail.submeshes {
            let Some(key) = sub.texture_hash.as_ref() else {
                continue;
            };
            match load_texture(state, &cache, session, &m.archive_chain, m.entry_index, key) {
                Ok(v) => {
                    let read = |o| u32::from_le_bytes(v[o..o + 4].try_into().unwrap());
                    let (w, h, len) = (read(8), read(12), read(24) as usize);
                    let rgba = v.len() - 28 - len;
                    if &v[..4] != b"VIMG"
                        || w == 0
                        || h == 0
                        || w.max(h) > 1024
                        || rgba != w as usize * h as usize * 4
                    {
                        return Err("invalid real model VIMG".into());
                    }
                    let (_, entry, bytes, _, file) =
                        v3::shared_entry(session, &m.archive_chain, m.entry_index)?;
                    let ds = v3::decode_drawables(&bytes, entry.virt)?;
                    let mesh = v3::mesh_from_drawables(&file, &ds)?;
                    let blob = mesh
                        .to_vmesh1_bytes_with_submeshes(&submesh_ranges(&ds))
                        .map_err(|e| e.to_string())?;
                    let (back, ranges) =
                        vise_studio_api::MeshBuffers::from_vmesh1_bytes_with_submeshes(&blob)
                            .map_err(|e| e.to_string())?;
                    if ranges.len() != detail.submeshes.len() || back.uvs.is_empty() {
                        return Err("submesh/UV alignment failed".into());
                    }
                    lines.push(format!("v4 studio_inspect_rpf_model {} submeshes={} bones={} uvVertices={} siblingZtd={:?}", m.name, detail.submeshes.len(), detail.bones.len(), back.uvs.len(), detail.sibling_ztd));
                    lines.push(format!("v4 studio_load_model_texture_vimg1 key={key} name={:?} width={w} height={h} rgba={rgba}", sub.texture_name));
                    let index = texture_index(state, &session.game)?;
                    let key = texture_keys(key).into_iter().find(|k| index.keys.contains_key(k))
                        .or_else(|| index.keys.keys().next().copied()).ok_or("empty texture key index")?;
                    let start = std::time::Instant::now();
                    for _ in 0..100_000 {
                        std::hint::black_box(index.keys.get(&std::hint::black_box(key)));
                    }
                    lines.push(format!(
                        "v4 texture index pools={} keys={} lookupMeanNs={}",
                        index.stores.len(),
                        index.keys.len(),
                        start.elapsed().as_nanos() / 100_000
                    ));
                    found = true;
                    break;
                }
                Err(e) => last = e,
            }
        }
        if found {
            break;
        }
    }
    if !found {
        return Err(format!("no textured vehicle decoded: {last}"));
    }
    eprintln!("self-test: scanning levels.rpf placements");
    let root = session.game.join("levels.rpf");
    if root.is_file() {
        let mut todo = vec![vec![root.display().to_string()]];
        let mut found = false;
        let mut candidates = 0;
        while let Some(chain) = todo.pop() {
            let tree = match v3::tree(session, &chain, None, None) {
                Ok(t) => t,
                Err(_) => continue,
            };
            for e in &tree.entries {
                if e.ext != "zmap" {
                    continue;
                }
                candidates += 1;
                eprintln!("self-test: zmap {}", e.name);
                match placements(session, &chain, e.entry_index) {
                    Ok(p) if p.total > 0 => {
                        lines.push(format!("v4 studio_parse_zmap_entities {} entities={} boundsMin={:?} boundsMax={:?}", p.name, p.total, p.bounds_min, p.bounds_max));
                        // Exercise actual binary compilation and readback using this resource's schema.
                        let (_, ent, bytes, ext, name) =
                            v3::shared_entry(session, &chain, e.entry_index)?;
                        if bytes.get(0x10..0x14) == Some(b"0DRP") {
                            let xml = v3::document_of(&name, &ext, &bytes, ent.virt)?.text;
                            let stage = v3::stage_xml(session, &chain, e.entry_index, &xml)?;
                            let virt = stage.rebuild.as_ref().unwrap().virt;
                            let xml = pso::to_xml(&stage.bytes, virt, &Dict(&xml_name))
                                .map_err(|e| format!("{e:#}"))?
                                .ok_or("staged PSO missing XML")?;
                            let back = parse_placements(&name, &xml)?;
                            if back.total != p.total {
                                return Err("PSO placement writeback mismatch".into());
                            }
                            lines.push(format!(
                                "v4 PSO binary writeback {} bytes={} entities={} OK",
                                name,
                                stage.bytes.len(),
                                back.total
                            ));
                        }
                        found = true;
                        break;
                    }
                    Ok(_) => {}
                    Err(e) => last = e,
                }
            }
            if found {
                break;
            }
            if chain.len() < 8 {
                for e in tree.entries.iter().rev().filter(|e| e.is_archive) {
                    let mut child = chain.clone();
                    child.push(format!("#{}", e.entry_index));
                    todo.push(child);
                }
            }
        }
        if !found && candidates > 0 {
            return Err(format!(
                "{candidates} zmaps found but no placements parsed: {last}"
            ));
        }
        if !found {
            lines.push("v4 studio_parse_zmap_entities skipped (no zmap in levels.rpf)".into());
        }
    } else {
        lines.push("v4 studio_parse_zmap_entities skipped (levels.rpf missing)".into());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn structured_psin_map_uses_the_schema_when_there_is_no_dom() {
        // One CEntityDef block with a hashed archetype and a three-float position.
        let mut bytes = vec![0u8; 48];
        let entity = vise_hash::joaat32("CEntityDef").to_le_bytes();
        bytes[..4].copy_from_slice(b"PSIN");
        bytes[4..8].copy_from_slice(&48u32.to_be_bytes());
        bytes[8..12].copy_from_slice(&entity);
        bytes[12..16].copy_from_slice(&16u32.to_le_bytes());
        bytes[16..24].fill(0xaa);
        bytes[32..36].copy_from_slice(&12345u32.to_le_bytes());
        for (i, component) in [1.5f32, 2.0, -3.0].iter().enumerate() {
            bytes[36 + i * 4..40 + i * 4].copy_from_slice(&component.to_le_bytes());
        }
        let mut schema = [0u8; 72];
        schema[..4].copy_from_slice(b"LSCH");
        schema[4..8].copy_from_slice(&72u32.to_be_bytes());
        schema[8..12].copy_from_slice(&entity);
        schema[24..32].fill(0xaa);
        schema[32..36].copy_from_slice(&16u32.to_le_bytes());
        schema[38] = 2;
        schema[40..44].copy_from_slice(&vise_hash::joaat32("archetypeName").to_le_bytes());
        schema[48] = 74;
        schema[56..60].copy_from_slice(&vise_hash::joaat32("position").to_le_bytes());
        schema[60] = 4;
        schema[64] = 50;
        bytes.extend_from_slice(&schema);
        let mut root = [0u8; 32];
        root[..4].copy_from_slice(b"LRSC");
        root[4..8].copy_from_slice(&32u32.to_be_bytes());
        root[24] = 1;
        bytes.extend_from_slice(&root);
        let doc = v3::document_of("map.zmap", "zmap", &bytes, 0).unwrap();
        assert!(doc.editable);
        let placements = crate::v4::parse_placements("map.zmap", &doc.text).unwrap();
        assert_eq!(placements.total, 1);
        assert_eq!(placements.bounds_min, [1.5, 2., -3.]);
    }

    #[test]
    fn xml_dictionary_resolves_domain_tags_and_attributes() {
        for name in [
            "CHandlingDataMgr", "handlingName", "fMass", "fInitialDriveForce",
            "CVehicleModelInfo__InitDataList", "modelName", "handlingId",
            "CWeaponInfoBlob", "CWeaponInfo", "Damage", "WeaponFlags",
            "CMapData", "CEntityDef", "CBaseArchetypeDef", "archetypeName", "position",
            "CVehiclePerformanceMaps", "CPedComponentSetManager", "timecycle_modifier_data",
            "ambient_sky_intensity", "x", "value",
        ] {
            let hash = vise_hash::joaat32_bytes(name.as_bytes());
            assert_eq!(xml_name(hash).as_deref(), Some(name));
        }
        assert_eq!(xml_name(vicerpf_core::hash::joaat("CMapData")).as_deref(), Some("CMapData"));
    }

    #[test]
    fn bones_include_ancestor_scale_rotation_and_translation() {
        let bone = |parent, translation| model::Bone {
            name: String::new(),
            hash: 0,
            parent,
            translation,
            rotation: [0., 0., 0., 1.],
            scale: [1.; 3],
            inverse_bind: [0.; 16],
        };
        let mut root = bone(None, [10., 3., 1.]);
        root.rotation = [0., 0., 1., 1.];
        root.scale = [2., 3., 1.];
        let drawable = Drawable {
            name: String::new(),
            geometries: vec![],
            diffuse: vec![],
            bump: vec![],
            bones: vec![root, bone(Some(0), [1., 0., 0.]), bone(Some(1), [0., 2., 0.])],
        };
        let bones = bone_details(&[drawable]);
        assert_eq!(bones[1].pos, [10., 5., 1.]);
        assert_eq!(bones[2].pos, [4., 5., 1.]);
    }

    #[test]
    fn placements_accept_attributes_and_pso_text_and_hashes() {
        let xml = r#"<CMapData><entities><Item type="CEntityDef"><archetypeName>prop_palm_01a</archetypeName><position x="12.4" y="-44.2" z="5.1"/><rotation>0 0 0.38 0.92</rotation><scaleXY>2</scaleXY><scaleZ value="3"/><lodDist>150</lodDist></Item></entities></CMapData>"#;
        let p = parse_placements("map.zmap", xml).unwrap();
        assert_eq!(p.total, 1);
        assert_eq!(p.entities[0].scale, [2., 2., 3.]);
        assert_eq!(p.entities[0].rotation, [0., 0., 0.38, 0.92]);
        assert_eq!(p.bounds_min, [12.4, -44.2, 5.1]);
        let hashed = XML_NAMES.iter().fold(xml.to_string(), |s, name| {
            s.replace(name, &format!("_0x{:08X}", vise_hash::joaat32_bytes(name.as_bytes())))
        });
        assert_eq!(parse_placements("map.zmap", &hashed).unwrap().total, 1);
        assert!(parse_placements("bad.zmap", &xml.replace("12.4", "NaN")).is_err());
    }
    #[test]
    fn lod_filter_handles_numbered_suffixes_without_hiding_base_names() {
        for name in [
            "prop_mid.zdr",
            "prop_low.zdr",
            "block_batchlod12.zdd",
            "palm_slod2.zdr",
            "ped+lo.zdd",
        ] {
            assert!(is_lod_variant(name), "{name}");
        }
        for name in ["devanity.zft", "devanity_hi.zft", "ped+hi.zdd", "prop_highway.zdr", "prop_lodestone.zdr"] {
            assert!(!is_lod_variant(name), "{name}");
        }
    }
    #[test]
    fn geometry_ranges_and_details_have_identical_draw_order() {
        let geo = |shader| model::Geometry {
            positions: vec![[0.; 3], [1.; 3], [2.; 3]],
            uvs: Some(vec![[0.; 2], [1.; 2], [0.5; 2]]),
            more_uvs: vec![],
            normals: vec![],
            indices: vec![0, 1, 2],
            shader,
            joints: vec![],
            weights: vec![],
        };
        let ds = vec![Drawable {
            name: "body".into(),
            geometries: vec![geo(0), geo(1)],
            diffuse: vec![Some(0x1234), Some(0x5678)],
            bump: vec![],
            bones: vec![],
        }];
        let mesh = v3::mesh_from_drawables("car", &ds).unwrap();
        let ranges = submesh_ranges(&ds);
        let details = submesh_details(&ds, &[], 0);
        assert_eq!(ranges.len(), 2);
        assert_eq!(ranges[1].index_start, 3);
        assert_eq!(mesh.indices, [0, 1, 2, 3, 4, 5]);
        assert_eq!(mesh.uvs.len(), 6);
        for (i, (range, detail)) in ranges.iter().zip(details).enumerate() {
            assert_eq!(i, detail.index);
            assert_eq!(range.name, detail.name);
            assert_eq!(range.material, detail.texture_hash.unwrap());
        }
    }
}
