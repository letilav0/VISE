//! Runtime add-on builders and lossless edits to staged stream resources.

use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::Arc;

use image::RgbaImage;
use serde::Deserialize;
use serde_json::{json, Value};
use vicerpf_core::rpf::{Archive, Entry};
use vise_ttpf::{self as ttpf, TtpfTextureEntry, ACTION_ADD, ACTION_REPLACE};
use vise_vicerpf::{psin::Dict, pso, roxmltree, texture};

use crate::state::StudioState;
use crate::v3::{self, RebuildJob, RpfSession, StagedChange, StagedChangeDto};

type Result<T> = std::result::Result<T, String>;

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CustomWeaponRequest {
    id: String,
    name: String,
    template: String,
    damage: f64,
    clip: u32,
    range: f64,
    fire_rate: f64,
    icon_key: Option<String>,
    icon_png: Option<String>,
    #[serde(default)]
    replace_icon: bool,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct TimeCyclePresetRequest {
    name: String,
    minute_of_day: Option<u32>,
    atmosphere: f64,
    sky: f64,
    fog: f64,
    exposure: f64,
    contrast: f64,
    bloom: f64,
    saturation: f64,
    sun_intensity: f64,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ModshopKitRequest {
    vehicle: String,
    name: String,
    parts: Vec<ModshopPart>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct ModshopPart {
    slot: String,
    label: String,
    price: u32,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct BodyPropRequest {
    model: String,
    bone: String,
    offset: [f64; 3],
    rotation: [f64; 3],
    drawable_path: Option<String>,
    archetype_path: Option<String>,
    needs_path: Option<String>,
    #[serde(default)]
    pub like_donor: Option<String>,
}

fn identifier(value: &str, label: &str, max: usize) -> Result<String> {
    let value = value.trim();
    if value.len() > max
        || !value
            .as_bytes()
            .first()
            .is_some_and(u8::is_ascii_alphanumeric)
        || !value
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'_')
    {
        return Err(format!("{label} needs 1–{max} ASCII letters, digits or underscores and must start with a letter or digit."));
    }
    Ok(value.to_ascii_lowercase())
}

fn label(value: &str, description: &str, max: usize) -> Result<String> {
    let value = value.trim();
    if value.is_empty() || value.len() > max || value.chars().any(char::is_control) {
        return Err(format!(
            "{description} must be 1–{max} UTF-8 bytes without control characters."
        ));
    }
    Ok(value.into())
}

fn slug(value: &str, max: usize) -> Result<String> {
    let value = value
        .split(|c: char| !c.is_ascii_alphanumeric())
        .filter(|word| !word.is_empty())
        .collect::<Vec<_>>()
        .join("_")
        .to_ascii_lowercase();
    identifier(&value, "Name used for the file ID", max)
}

fn bounded(field: &str, value: f64, min: f64, max: f64) -> Result<()> {
    if (min..=max).contains(&value) {
        Ok(())
    } else {
        Err(format!("{field} must be between {min} and {max}."))
    }
}

fn luau_string(value: &str) -> String {
    let mut out = String::from("\"");
    for ch in value.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            c if c.is_ascii_control() => out.push_str(&format!("\\{:03}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

fn staged_file(
    path: String,
    kind: &str,
    target: &str,
    source: &str,
    bytes: Vec<u8>,
) -> StagedChange {
    StagedChange {
        id: path.clone(),
        kind: kind.into(),
        title: path.rsplit('/').next().unwrap_or(&path).into(),
        target: target.into(),
        source: source.into(),
        size_bytes: bytes.len() as u64,
        rel_path: path,
        bytes,
        rebuild: None,
    }
}

fn upsert(staged: &mut Vec<StagedChange>, item: StagedChange) -> StagedChangeDto {
    let dto = StagedChangeDto {
        id: item.id.clone(),
        kind: item.kind.clone(),
        title: item.title.clone(),
        target: item.target.clone(),
        source: item.source.clone(),
        size_bytes: item.size_bytes,
    };
    if let Some(old) = staged
        .iter_mut()
        .find(|old| old.rel_path.eq_ignore_ascii_case(&item.rel_path))
    {
        *old = item;
    } else {
        staged.push(item);
    }
    dto
}

fn stage_batch(state: &StudioState, files: Vec<StagedChange>) -> Result<Vec<StagedChangeDto>> {
    let mut staged = state.staged.lock().map_err(|e| e.to_string())?;
    Ok(files
        .into_iter()
        .map(|file| upsert(&mut staged, file))
        .collect())
}

fn weapon_template(value: &str) -> Result<String> {
    let name = identifier(value, "Template", 96)?;
    Ok(match name.as_str() {
        "weapon_pistol" => "weaponspec_pistol_polymer_default",
        "weapon_carbinerifle" => "weaponspec_autorifle_carbine_default",
        "weapon_smg" => "weaponspec_smg_compact_default",
        "weapon_pumpshotgun" => "weaponspec_shotgun_pumpaction_default",
        "weapon_sniperrifle" => "weaponspec_sniper_service_default",
        _ if name.starts_with("weaponspec_") && name.len() > 11 => &name,
        _ => return Err("Choose a stock weaponspec template.".into()),
    }
    .into())
}

fn build_weapon(
    req: &CustomWeaponRequest,
    resolved_icon: Option<&str>,
) -> Result<(String, String)> {
    let id = identifier(&req.id, "Weapon ID", 48)?;
    let id = id.strip_prefix("weapon_").unwrap_or(&id);
    let id = identifier(id, "Weapon ID", 48)?;
    let name = label(&req.name, "Weapon name", 255)?;
    let template = weapon_template(&req.template)?;
    bounded("Damage", req.damage, 0., 100000.)?;
    bounded("Clip", f64::from(req.clip), 1., 10000.)?;
    bounded("Range", req.range, 1., 10000.)?;
    bounded("Fire rate", req.fire_rate, 2., 6000.)?;
    let spec = format!("weaponspec_{id}_default");
    if spec == template {
        return Err("Choose an ID different from the stock template.".into());
    }
    let icon = req
        .icon_key
        .as_deref()
        .filter(|v| !v.trim().is_empty())
        .map(texture_key)
        .transpose()?;
    let icon = resolved_icon.map(str::to_owned).or_else(|| {
        if req.replace_icon && req.icon_png.is_some() {
            Some(template.clone())
        } else if req.icon_png.is_some() || icon.is_some() {
            Some(icon.map_or_else(|| spec.clone(), |key| key.reference()))
        } else {
            None
        }
    });
    let icon_field = icon.map_or_else(String::new, |key| {
        format!("        icon = {},\n", luau_string(&key))
    });
    let name = luau_string(&name);
    let time_between_shots = 60.0 / req.fire_rate;
    let script = format!(
        r#"local done = false
vise.on_tick(function()
    if done or not vise.weapon.can_register() then return end
    done = true
    local ok, info = vise.weapon.register({{
        name = "weapon_{id}",
        spec = "{spec}",
        template = "{template}",
        label = {name},
{icon_field}    }})
    if not ok then
        vise.log("Weapon registration failed: " .. tostring(info))
        return
    end
    if vise.weapon.tuning and vise.weapon.tuning.is_available() then
        local hash = vise.joaat("weapon_{id}")
        vise.weapon.tuning.set_field(hash, 1, {damage}, true)
        vise.weapon.tuning.set_field(hash, 3, {clip}, true)
        vise.weapon.tuning.set_field(hash, 7, {tbs:.6}, true)
        vise.weapon.tuning.set_field(hash, 11, {range}, true)
    end
end)
"#,
        damage = req.damage,
        clip = req.clip,
        tbs = time_between_shots,
        range = req.range,
    );
    Ok((format!("scripts/weapon_{id}.luau"), script))
}

fn build_timecycle(req: &TimeCyclePresetRequest) -> Result<(String, String)> {
    let name = label(&req.name, "Preset name", 128)?;
    let id = format!("studio_{}", slug(&name, 56)?);
    for (field, value, min, max) in [
        ("Atmosphere haze", req.atmosphere, 0., 4.),
        ("Sky intensity", req.sky, 0., 4.),
        ("Fog density", req.fog, 0., 1.),
        ("Exposure tweak", req.exposure, -8., 8.),
        ("Contrast", req.contrast, 0., 2.5),
        ("Bloom", req.bloom, 0., 10.),
        ("Saturation", req.saturation, 0., 1.),
        ("Sun intensity", req.sun_intensity, 0., 10.),
    ] {
        bounded(field, value, min, max)?;
    }
    let clock = if let Some(minute) = req.minute_of_day {
        bounded("Time of day", f64::from(minute), 0., 1439.)?;
        format!(
            "    if ok then\n        local set, why = pcall(vise.native.call, \"CLOCK::SET_CLOCK_TIME\", \"i32,i32,i32,b->\", {}, {}, 0, false)\n        if not set then vise.log(tostring(why)) end\n    end\n",
            minute / 60, minute % 60
        )
    } else {
        String::new()
    };
    let preset = json!({
        "schema": "vise.timecycle.v1",
        "id": id,
        "name": name,
        "vars": {
            "local_atmosphere_haze_intensity": req.atmosphere,
            "local_atmosphere_sky_intensity": req.sky,
            "local_atmosphere_fog_density": req.fog,
            "postfx_exposure_tweak": req.exposure,
            "postfx_contrast_amount": req.contrast,
            "postfx_intensity_bloom": req.bloom,
            "postfx_desaturation": 1. - req.saturation,
            "light_dir_sun_mult": req.sun_intensity,
        }
    });
    let preset = luau_string(&preset.to_string());
    let script = format!(
        r#"local done = false
vise.on_tick(function()
    if done or not vise.timecycle.is_available() then return end
    done = true
    local ok, err = vise.timecycle.apply_preset({preset})
    if not ok then vise.log("Timecycle preset failed: " .. tostring(err)) end
{clock}end)
"#
    );
    Ok((format!("scripts/timecycle_{id}.luau"), script))
}

fn build_modshop(req: &ModshopKitRequest) -> Result<(String, String)> {
    let model = identifier(&req.vehicle, "Vehicle spawn name", 64)?;
    let name = label(&req.name, "Kit name", 64)?;
    let kit = format!("kit_{}", slug(&name, 48)?);
    let model_hash = format!("0x{:016X}", vise_hash::murmur3_x64_128_low64(&model));
    if !(1..=64).contains(&req.parts.len()) {
        return Err("Add 1–64 parts.".into());
    }
    let parts = req
        .parts
        .iter()
        .enumerate()
        .map(|(index, part)| {
            let slot = texture_key(&part.slot)?.hash32()?;
            let label = label(&part.label, "Part label", 255)?;
            bounded("Part price", f64::from(part.price), 0., 100_000_000.)?;
            let id = format!("{kit}_{}", index + 1);
            let list = format!("{kit}_{slot:08x}_list");
            Ok(json!({
                "id": id, "part": format!("{id}_part"), "slot": slot,
                "label": label, "price": part.price, "tab": kit, "list": list,
                "category": format!("{list}_category"), "fits": slot,
                "name": format!("{id}_label"),
                "offer_anchor": "0x017D9A0A", "offer_after": 1,
                "allow_models": [model], "replace": false,
            }))
        })
        .collect::<Result<Vec<_>>>()?;
    let labels: Vec<_> = parts
        .iter()
        .map(|part| {
            json!({
                "id": part["name"],
                "text": part["label"],
            })
        })
        .collect();
    let document = json!({
        "schema": "vise.modshop.v1", "id": kit, "models": [model_hash],
        "tab": { "id": kit, "label": name },
        "tabs": [{ "id": kit, "label": name }],
        "labels": labels,
        "parts": parts,
    });
    Ok((
        format!("modshop/{kit}.modshop.json"),
        serde_json::to_string_pretty(&document).map_err(|e| e.to_string())? + "\n",
    ))
}

const BODY_PROP: &str = include_str!("../assets/body_prop.luau");

fn build_body_prop(req: &BodyPropRequest) -> Result<(String, String)> {
    let model = texture_key(&req.model)?.reference();
    identifier(&req.bone, "Ped bone name", 64)?;
    let bone = luau_string(req.bone.trim());
    for (name, value) in ["Side", "Forward", "Height"].into_iter().zip(req.offset) {
        bounded(name, value, -10., 10.)?;
    }
    for (name, value) in ["Pitch", "Roll", "Yaw"].into_iter().zip(req.rotation) {
        bounded(name, value, -360., 360.)?;
    }
    let id = format!("{model}_{}", req.bone.trim().to_ascii_lowercase());
    let [side, forward, height] = req.offset;
    let [pitch, roll, yaw] = req.rotation;
    let model = luau_string(&model);
    let script = format!(
        r#"local BodyProp = require("@/studio_body_prop")
local wearer, lastPed
vise.on_tick(function(dt)
    local ok, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if not ok or not vise.native.handle_valid(ped) then
        if wearer then wearer:remove("ped unavailable") end
        wearer, lastPed = nil, nil
        return
    end
    if ped ~= lastPed then
        if wearer then wearer:remove("ped changed") end
        wearer, lastPed = nil, nil
        local found, bone = pcall(vise.native.call, "ENTITY::GET_ENTITY_BONE_INDEX_BY_NAME", "h,u32->i32", ped, vise.joaat({bone}))
        if not found or type(bone) ~= "number" or bone < 0 then return end
        wearer = BodyProp.new({{
            models = {{ {model} }}, bone = bone,
            side = {side}, forward = {forward}, height = {height},
            pitch = {pitch}, roll = {roll}, yaw = {yaw},
            place_key = "studio_body_prop:{id}",
        }})
        lastPed = ped
    end
    wearer:update(dt, true, ped)
end)
vise.on_unload(function(reason)
    if wearer then wearer:remove(reason) end
end)
"#
    );
    Ok((format!("scripts/body_prop_{id}.luau"), script))
}

fn body_prop_library() -> String {
    // The upstream module uses names internally. Keep its exact u64 string representation
    // for a literal model hash as well, including when it compares nearby objects.
    let source = BODY_PROP.replace("vise.mm3_64(", "model_key(");
    format!(
        "local function model_key(name: string): string\n    if string.match(name, \"^0x%x+$\") then return name end\n    return vise.mm3_64(name)\nend\n{source}"
    )
}

fn prop_assets(req: &BodyPropRequest) -> Result<Vec<StagedChange>> {
    let like_donor = req
        .like_donor
        .as_deref()
        .map(str::trim)
        .filter(|s| !s.is_empty());
    let (drawable, archetype) = match (&req.drawable_path, &req.archetype_path) {
        (None, None) if req.needs_path.is_none() && like_donor.is_none() => return Ok(Vec::new()),
        (Some(drawable), Some(archetype)) => (drawable, archetype),
        _ => {
            return Err("Select both the add-on drawable (.zdr) and its archetype (.ztyp).".into())
        }
    };
    let model = texture_key(&req.model)?.reference();
    let mut files = Vec::new();
    for (ext, path) in [("zdr", drawable), ("ztyp", archetype)] {
        let path = crate::commands::canonical_path(Path::new(path))?;
        let file = format!("{model}.{ext}");
        if !path
            .file_name()
            .and_then(|name| name.to_str())
            .is_some_and(|name| name.eq_ignore_ascii_case(&file))
        {
            return Err(format!(
                "Select {file} so the stream name matches the prop model."
            ));
        }
        let bytes = fs::read(&path).map_err(|e| e.to_string())?;
        vise_rsc8::unpack_loose(&bytes).map_err(|e| format!("{file}: {e}"))?;
        files.push(staged_file(
            format!("stream/addon/{file}"),
            "prop",
            &model,
            &path.display().to_string(),
            bytes,
        ));
    }
    if let Some(donor_text) = like_donor {
        let normalized = validate_like_donor(donor_text)?;
        files.push(staged_file(
            format!("stream/addon/{model}.zdr.like"),
            "prop",
            &model,
            "Donor texture list (.like)",
            normalized.into_bytes(),
        ));
    }
    if let Some(path) = &req.needs_path {
        let path = crate::commands::canonical_path(Path::new(path))?;
        let bytes = fs::read(&path).map_err(|e| e.to_string())?;
        validate_needs(&bytes)?;
        files.push(staged_file(
            format!("stream/addon/{model}.zdr.needs"),
            "prop",
            &model,
            &path.display().to_string(),
            bytes,
        ));
    }
    Ok(files)
}

/// Validates a `.like` donor sidecar against `plugins/vise-vfs/src/stream_like.hpp`:
/// max 4 KiB, single donor entry (ignoring blank lines and `#` comments), either an
/// asset name of 1..=255 `[a-z0-9_.-]` chars not starting with `0x`, or `0x` + 16
/// nonzero hex digits.
fn validate_like_donor(text: &str) -> Result<String> {
    if text.len() > 4096 {
        return Err("Donor texture list (.like) exceeds 4 KiB.".into());
    }
    let mut found: Option<String> = None;
    for (idx, raw_line) in text.split('\n').enumerate() {
        let mut line = raw_line.split('#').next().unwrap_or("");
        if idx == 0 {
            line = line.strip_prefix('\u{feff}').unwrap_or(line);
        }
        let line = line.trim_matches([' ', '\t', '\r']);
        if line.is_empty() {
            continue;
        }
        if found.is_some() {
            return Err(format!(
                "Line {}: only one donor is allowed in a .like sidecar.",
                idx + 1
            ));
        }
        let lower = line.to_ascii_lowercase();
        let is_hex_key = lower.len() == 18
            && lower.starts_with("0x")
            && lower[2..].bytes().all(|b| b.is_ascii_hexdigit())
            && u64::from_str_radix(&lower[2..], 16).is_ok_and(|n| n != 0);
        if is_hex_key {
            found = Some(lower);
            continue;
        }
        let name_ok = lower.len() <= 255
            && !lower.starts_with("0x")
            && lower
                .bytes()
                .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || matches!(b, b'_' | b'-' | b'.'));
        if !name_ok {
            return Err(format!(
                "Line {} is neither a valid stock asset name nor 0x + 16 nonzero hex digits.",
                idx + 1
            ));
        }
        found = Some(lower);
    }
    let donor = found.ok_or("Enter a stock donor asset name or 0x + 16 hex digits.")?;
    Ok(format!("{donor}\n"))
}

fn validate_needs(bytes: &[u8]) -> Result<()> {
    if bytes.len() > 256 * 1024 {
        return Err("Texture dependency list exceeds 256 KiB.".into());
    }
    let text =
        std::str::from_utf8(bytes).map_err(|_| "Texture dependency list must be UTF-8 text.")?;
    let mut keys = std::collections::HashSet::new();
    for (index, line) in text.trim_start_matches('\u{feff}').lines().enumerate() {
        let line = line
            .split('#')
            .next()
            .unwrap_or("")
            .trim_matches([' ', '\t', '\r']);
        if line.is_empty() {
            continue;
        }
        let hex = line
            .strip_prefix("0x")
            .or_else(|| line.strip_prefix("0X"))
            .unwrap_or(line);
        let key = u64::from_str_radix(hex, 16)
            .ok()
            .filter(|key| {
                *key != 0 && hex.len() <= 16 && hex.bytes().all(|b| b.is_ascii_hexdigit())
            })
            .ok_or_else(|| {
                format!(
                    "Line {} of the texture dependency list needs a nonzero hex key.",
                    index + 1
                )
            })?;
        keys.insert(key);
    }
    if !(1..=4096).contains(&keys.len()) {
        return Err("The texture dependency list needs 1–4096 unique keys.".into());
    }
    Ok(())
}

#[derive(Clone)]
enum TextureKey {
    Name(String),
    Hex(u64),
}

impl TextureKey {
    fn reference(&self) -> String {
        match self {
            Self::Name(name) => name.clone(),
            Self::Hex(key) => format!("0x{key:016X}"),
        }
    }

    fn hash32(&self) -> Result<u32> {
        match self {
            Self::Name(name) => Ok(vise_hash::joaat32(name)),
            Self::Hex(value) => {
                u32::try_from(*value).map_err(|_| "Slot hash must fit in 32 bits.".into())
            }
        }
    }
}

fn texture_key(value: &str) -> Result<TextureKey> {
    let clean = value.trim().to_ascii_lowercase();
    if let Some(hex) = clean.strip_prefix("0x").or_else(|| {
        (clean.len() == 16 && clean.bytes().all(|b| b.is_ascii_hexdigit()))
            .then_some(clean.as_str())
    }) {
        let key = u64::from_str_radix(hex, 16)
            .ok()
            .filter(|key| {
                *key != 0 && hex.len() <= 16 && hex.bytes().all(|b| b.is_ascii_hexdigit())
            })
            .ok_or("Enter a nonzero hex key of up to 16 digits.")?;
        return Ok(TextureKey::Hex(key));
    }
    let name = identifier(&clean, "Asset name", 96)?;
    if matches!(name.as_str(), "con" | "prn" | "aux" | "nul")
        || matches!(
            name.as_bytes(),
            [b'c', b'o', b'm', b'1'..=b'9'] | [b'l', b'p', b't', b'1'..=b'9']
        )
    {
        return Err("Choose a name that is valid for a Windows asset file.".into());
    }
    Ok(TextureKey::Name(name))
}

fn pool_path(state: &StudioState, input: &str) -> Result<(PathBuf, String)> {
    let game = crate::commands::canonical_path(&v3::game_from(state)?)?;
    let normalized = input.trim().replace('/', "\\");
    let path = Path::new(&normalized);
    let path = crate::commands::canonical_path(&game.join(path))?;
    let relative = path
        .strip_prefix(&game)
        .map_err(|_| "Choose a texture pool in the selected game folder.")?;
    let rel =
        ttpf::normalize_pool_rel(&relative.to_string_lossy(), None).map_err(|e| e.to_string())?;
    Ok((path, rel))
}

fn png_path(path: &str) -> Result<PathBuf> {
    let path = crate::commands::canonical_path(Path::new(path))?;
    if !path
        .extension()
        .and_then(|ext| ext.to_str())
        .is_some_and(|ext| ext.eq_ignore_ascii_case("png"))
    {
        return Err("Choose a PNG file.".into());
    }
    Ok(path)
}

fn shard(pool: &str) -> Option<(u64, u64)> {
    let (stem, _) = pool.rsplit_once('.')?;
    let (prefix, mask) = stem.rsplit_once('_')?;
    let (_, index) = prefix.rsplit_once('_')?;
    Some((index.parse().ok()?, mask.parse().ok()?))
}

fn add_key(
    requested: &TextureKey,
    last: u64,
    pool: &str,
    available: impl Fn(&str, u64) -> bool,
) -> Result<(String, u64)> {
    let shard = shard(pool);
    let fits = |key| key > last && shard.is_none_or(|(index, mask)| key & mask == index);
    match requested {
        TextureKey::Hex(key) => {
            let stem = format!("{key:016X}");
            if fits(*key) && available(&stem, *key) {
                Ok((stem, *key))
            } else {
                Err(format!(
                    "Add key must be free, greater than 0x{last:016X}, and match the pool shard."
                ))
            }
        }
        TextureKey::Name(base) => {
            for suffix in 0..1_000_000 {
                let name = if suffix == 0 {
                    base.clone()
                } else {
                    format!("{base}_{suffix}")
                };
                let key = vise_hash::murmur3_x64_128_low64(&name);
                if fits(key) && available(&name, key) {
                    return Ok((name, key));
                }
            }
            Err("Could not allocate a name in this pool shard. Choose another base name or an explicit key.".into())
        }
    }
}

fn dxgi_format(value: &str) -> Result<u32> {
    match value.trim().to_ascii_uppercase().as_str() {
        "BC1" | "BC1_UNORM" => Ok(ttpf::BC1_UNORM),
        "BC1_UNORM_SRGB" => Ok(ttpf::BC1_UNORM_SRGB),
        "BC3" | "BC3_UNORM" => Ok(ttpf::BC3_UNORM),
        "BC3_UNORM_SRGB" => Ok(ttpf::BC3_UNORM_SRGB),
        "BC5" | "BC5_UNORM" => Ok(ttpf::BC5_UNORM),
        "BC5_SNORM" => Ok(ttpf::BC5_SNORM),
        "BC7" | "BC7_UNORM" => Ok(ttpf::BC7_UNORM),
        "BC7_UNORM_SRGB" => Ok(ttpf::BC7_UNORM_SRGB),
        _ => Err("Choose BC1, BC3, BC5 or BC7.".into()),
    }
}

fn donor_record(path: &Path, directory: u64, entry: &TtpfTextureEntry) -> Result<[u8; 16]> {
    let mut file = File::open(path).map_err(|e| e.to_string())?;
    let mut descriptor = [0; 16];
    file.seek(SeekFrom::Start(directory + 16 + entry.index as u64 * 16))
        .and_then(|_| file.read_exact(&mut descriptor))
        .map_err(|e| e.to_string())?;
    Ok(descriptor)
}

fn encode_texture(
    image: &RgbaImage,
    format: u32,
    action: u32,
    key: u64,
    rel: &str,
    mode: u32,
    mips: u32,
) -> Result<Vec<u8>> {
    ttpf::rgba_to_dgtex_with_mips(
        image.as_raw(),
        image.width(),
        image.height(),
        format,
        action,
        key,
        rel,
        mode,
        mips,
    )
    .map_err(|e| e.to_string())
}

fn staged_texture_path(stem: &str) -> String {
    format!("textures/{stem}.dgtex")
}

enum DgtexTarget {
    Add(u32),
    AddIcon(u64),
    Replace,
}

fn make_dgtex(
    state: &StudioState,
    staged: &[StagedChange],
    pool_input: &str,
    requested: &TextureKey,
    png: &str,
    target: DgtexTarget,
) -> Result<(StagedChange, String)> {
    let (path, rel) = pool_path(state, pool_input)?;
    let pool = ttpf::TtpfPool::open(&path).map_err(|e| e.to_string())?;
    let info = pool.info();
    let (_, entries) = pool.list_entries(0, info.texture_count, None, None);
    let last = entries
        .last()
        .ok_or("The stock texture pool is empty.")?
        .key;
    let png = png_path(png)?;
    let image = image::ImageReader::with_format(
        std::io::BufReader::new(File::open(&png).map_err(|e| e.to_string())?),
        image::ImageFormat::Png,
    )
    .decode()
    .map_err(|e| e.to_string())?
    .to_rgba8();
    let action = if matches!(target, DgtexTarget::Replace) {
        ACTION_REPLACE
    } else {
        ACTION_ADD
    };
    let stock = |key| pool.find_by_key(key).and_then(|i| entries.get(i));
    let (stem, key, donor) = if action == ACTION_ADD {
        let (stem, key) = add_key(requested, last, &rel, |stem, key| {
            let path = staged_texture_path(stem);
            staged.iter().all(|item| {
                let same_path = item.rel_path.eq_ignore_ascii_case(&path);
                let same_pool = item.target.eq_ignore_ascii_case(&rel);
                let same_key = item.bytes.get(16..24) == Some(&key.to_le_bytes());
                if same_path {
                    same_pool && same_key
                } else {
                    !same_pool || !same_key
                }
            })
        })?;
        let donor = if let DgtexTarget::Add(format) = target {
            entries.iter().filter(|e| e.dxgi_format == format).min_by_key(|e| {
                e.width.abs_diff(image.width()) + e.height.abs_diff(image.height())
            }).ok_or("This pool has no stock descriptor for that DXGI format. Choose a format present in the pool.")?
        } else if let DgtexTarget::AddIcon(template) = target {
            stock(template).ok_or("The template's icon key is absent from the stock UI pool.")?
        } else {
            unreachable!()
        };
        let pending = staged
            .iter()
            .filter(|item| {
                item.target.eq_ignore_ascii_case(&rel)
                    && item.bytes.get(8..12) == Some(&ACTION_ADD.to_le_bytes())
                    && item.rel_path != staged_texture_path(&stem)
            })
            .count();
        if info.texture_count + pending >= 0x8000 {
            return Err("This pool has reached the runtime's 32,768-texture limit.".into());
        }
        (stem, key, donor)
    } else {
        let key = match requested {
            TextureKey::Name(name) => vise_hash::murmur3_x64_128_low64(name),
            TextureKey::Hex(key) => *key,
        };
        let donor = stock(key).ok_or("The replacement key is absent from the stock pool.")?;
        (format!("{key:016X}"), key, donor)
    };
    let record = donor_record(&path, info.etpf_offset, donor)?;
    let (_, _, _, _, _, _, mode, _) = ttpf::descriptor_fields(&record);
    let use_template_shape = !matches!(target, DgtexTarget::Add(_));
    let (image, mips) = if use_template_shape {
        let image = image::imageops::resize(
            &image,
            donor.width,
            donor.height,
            image::imageops::FilterType::Lanczos3,
        );
        (image, u32::from(donor.mip_count))
    } else {
        let mips = image.width().max(image.height()).ilog2() + 1;
        (image, mips)
    };
    let bytes = encode_texture(&image, donor.dxgi_format, action, key, &rel, mode, mips)?;
    let bytes = if use_template_shape {
        let mut dgtex = ttpf::read_dgtex(&bytes).map_err(|e| e.to_string())?;
        dgtex.record = record;
        let address = u32::from_le_bytes(record[8..12].try_into().unwrap()) & !0x1f_ffff;
        dgtex.record[8..12].copy_from_slice(&address.to_le_bytes());
        ttpf::write_dgtex(&dgtex).map_err(|e| e.to_string())?
    } else {
        bytes
    };
    let mut item = staged_file(
        staged_texture_path(&stem),
        "texture",
        &rel,
        &png.display().to_string(),
        bytes,
    );
    item.title = format!("{stem}.dgtex · 0x{key:016X}");
    if action == ACTION_ADD && matches!(requested, TextureKey::Name(_)) {
        item.title.push_str(&format!(
            " / {}",
            vise_hash::format_hash32(vise_hash::joaat32(&stem))
        ));
    }
    Ok((item, format!("0x{key:016X}")))
}

#[tauri::command]
pub fn studio_preview_addon(kind: String, req: Value) -> Result<String> {
    fn request<T: serde::de::DeserializeOwned>(value: Value) -> Result<T> {
        serde_json::from_value(value).map_err(|e| e.to_string())
    }
    let (_, text) = match kind.as_str() {
        "weapon" => build_weapon(&request(req)?, None)?,
        "props" => build_body_prop(&request(req)?)?,
        "timecycle" => build_timecycle(&request(req)?)?,
        "modshop" => build_modshop(&request(req)?)?,
        _ => return Err("Unknown add-on wizard.".into()),
    };
    Ok(text)
}

#[tauri::command]
pub async fn studio_stage_custom_weapon(
    req: CustomWeaponRequest,
    state: tauri::State<'_, StudioState>,
) -> Result<Vec<StagedChangeDto>> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let (path, script) = build_weapon(&req, None)?;
        let snapshot = state.staged.lock().map_err(|e| e.to_string())?.clone();
        let mut files = Vec::new();
        let script = if let Some(png) = &req.icon_png {
            let template = weapon_template(&req.template)?;
            let requested = if req.replace_icon {
                TextureKey::Name(template.clone())
            } else if let Some(key) = req.icon_key.as_deref().filter(|s| !s.trim().is_empty()) {
                texture_key(key)?
            } else {
                TextureKey::Name(format!(
                    "weaponspec_{}_default",
                    path.trim_start_matches("scripts/weapon_")
                        .trim_end_matches(".luau")
                ))
            };
            let target = if req.replace_icon {
                DgtexTarget::Replace
            } else {
                DgtexTarget::AddIcon(vise_hash::murmur3_x64_128_low64(&template))
            };
            let (mut item, reference) = make_dgtex(
                &state,
                &snapshot,
                r"data\ttdb\ui\ttdb_ui.ttpf",
                &requested,
                png,
                target,
            )?;
            item.id = format!("{path}:{}", item.rel_path);
            files.push(item);
            build_weapon(
                &req,
                Some(if req.replace_icon {
                    &template
                } else {
                    &reference
                }),
            )?
            .1
        } else {
            script
        };
        // Re-staging a weapon also replaces the icon owned by its prior script.
        let old_icon_prefix = format!("{path}:");
        files.push(staged_file(
            path,
            "weapon",
            "Weapon registration",
            "Custom Weapon wizard",
            script.into_bytes(),
        ));
        let mut staged = state.staged.lock().map_err(|e| e.to_string())?;
        staged.retain(|file| !file.id.starts_with(&old_icon_prefix));
        Ok(files
            .into_iter()
            .map(|file| upsert(&mut staged, file))
            .collect())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub fn studio_stage_timecycle_preset(
    req: TimeCyclePresetRequest,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let (path, script) = build_timecycle(&req)?;
    v3::stage_push(
        &state,
        staged_file(
            path,
            "timecycle",
            "TimeCycle",
            "TimeCycle wizard",
            script.into_bytes(),
        ),
    )
}

#[tauri::command]
pub fn studio_stage_modshop_kit(
    req: ModshopKitRequest,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let (path, text) = build_modshop(&req)?;
    v3::stage_push(
        &state,
        staged_file(
            path,
            "modshop",
            &req.vehicle,
            "Modshop wizard",
            text.into_bytes(),
        ),
    )
}

#[tauri::command]
pub async fn studio_stage_body_prop_script(
    req: BodyPropRequest,
    state: tauri::State<'_, StudioState>,
) -> Result<Vec<StagedChangeDto>> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let (path, script) = build_body_prop(&req)?;
        let mut files = prop_assets(&req)?;
        files.push(staged_file(
            "scripts/lib/studio_body_prop.luau".into(),
            "prop",
            "Body Prop library",
            "VISE runtime library",
            body_prop_library().into_bytes(),
        ));
        files.push(staged_file(
            path,
            "prop",
            &req.model,
            "Body Prop wizard",
            script.into_bytes(),
        ));
        stage_batch(&state, files)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_stage_dgtex_add(
    pool_rel: String,
    texture_key: String,
    png_path: String,
    format: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let requested = self::texture_key(&texture_key)?;
        let dxgi = dxgi_format(&format)?;
        let snapshot = state.staged.lock().map_err(|e| e.to_string())?.clone();
        let (item, _) = make_dgtex(
            &state,
            &snapshot,
            &pool_rel,
            &requested,
            &png_path,
            DgtexTarget::Add(dxgi),
        )?;
        let mut staged = state.staged.lock().map_err(|e| e.to_string())?;
        Ok(upsert(&mut staged, item))
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_stage_dgtex_replace(
    pool_rel: String,
    texture_key: String,
    png_path: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let requested = self::texture_key(&texture_key)?;
        let snapshot = state.staged.lock().map_err(|e| e.to_string())?.clone();
        let (item, _) = make_dgtex(
            &state,
            &snapshot,
            &pool_rel,
            &requested,
            &png_path,
            DgtexTarget::Replace,
        )?;
        let mut staged = state.staged.lock().map_err(|e| e.to_string())?;
        Ok(upsert(&mut staged, item))
    })
    .await
    .map_err(|e| e.to_string())?
}

struct StockResource {
    session: Arc<RpfSession>,
    archive: Arc<Archive>,
    entry: Entry,
    file: String,
    path: String,
    bytes: Vec<u8>,
}

impl StockResource {
    fn load(state: &StudioState, chain: &[String], index: usize, extension: &str) -> Result<Self> {
        let session = v3::session(state, &v3::game_from(state)?)?;
        let (archive, entry, bytes, ext, file) = v3::shared_entry(&session, chain, index)?;
        if !ext.eq_ignore_ascii_case(extension) {
            return Err(format!("{file} is not a .{extension} resource."));
        }
        let leaf = file.rsplit(['/', '\\']).next().unwrap_or(&file);
        let leaf = if extension == "ztd" && leaf == format!("{:016x}.ztd", entry.name) {
            format!("0x{leaf}")
        } else {
            leaf.into()
        };
        let path = format!("stream/{leaf}");
        Ok(Self {
            session,
            archive,
            entry,
            file,
            path,
            bytes,
        })
    }

    fn current(&self, staged: &[StagedChange], chain: &[String]) -> Result<(Vec<u8>, u64)> {
        let Some(item) = staged
            .iter()
            .find(|item| item.rel_path.eq_ignore_ascii_case(&self.path))
        else {
            return Ok((self.bytes.clone(), self.entry.virt));
        };
        let job = item
            .rebuild
            .as_ref()
            .filter(|job| {
                job.name == self.entry.name && job.ty == self.entry.ty && job.chain == chain
            })
            .ok_or_else(|| format!("The staged path {} belongs to another resource.", self.path))?;
        if item.bytes.starts_with(b"RSC8") {
            let mut packed = vise_rsc8::unpack_loose(&item.bytes).map_err(|e| e.to_string())?;
            let virt = packed.system_bytes.len() as u64;
            packed.system_bytes.append(&mut packed.graphics_bytes);
            Ok((packed.system_bytes, virt))
        } else {
            Ok((item.bytes.clone(), job.virt))
        }
    }

    fn staged(
        &self,
        chain: &[String],
        index: usize,
        bytes: Vec<u8>,
        virt: u64,
        kind: &str,
        source: &str,
    ) -> Result<StagedChange> {
        let anonymous_map = self.file == format!("{:016x}.zmap", self.entry.name);
        let is_loose_resource = self.entry.virt > 0 && !anonymous_map;
        let bytes = if is_loose_resource {
            let location = self
                .archive
                .resource_location(&self.session.exe, &self.entry)
                .map_err(|e| format!("{e:#}"))?;
            let (system, graphics) = bytes
                .split_at_checked(virt as usize)
                .ok_or("Invalid resource page boundary.")?;
            pack_stream_resource(&location, system, graphics)?
        } else {
            bytes
        };
        let mut item = staged_file(self.path.clone(), kind, &chain.join(" / "), source, bytes);
        // v3 selects loose vs RPF installation by title extension. A plain XML/PSIN
        // donor needs its original archive representation; VFS expects RSC8 for .zmap.
        if !is_loose_resource {
            item.title.push_str(" (archive entry)");
        }
        item.rebuild = Some(RebuildJob {
            chain: chain.to_vec(),
            entry_index: index,
            name: self.entry.name,
            hash32: self.entry.hash32,
            ty: self.entry.ty,
            virt,
        });
        Ok(item)
    }
}

fn pack_stream_resource(location: &[u8], system: &[u8], graphics: &[u8]) -> Result<Vec<u8>> {
    let flags = location.get(..8).ok_or("Missing resource flags.")?;
    let version = ((flags[0] & 15) << 4) | (flags[4] & 15);
    for (section, mask) in [
        (system, vise_rsc8::SYSTEM_SIZE_MASK),
        (graphics, vise_rsc8::GRAPHICS_SIZE_MASK),
    ] {
        let alignment = if section.len() > 65536 { 65536 } else { 16 };
        if section.len().next_multiple_of(alignment) > mask as usize {
            return Err("Resource exceeds the RSC8 page size limit.".into());
        }
    }
    let mut packed = vise_rsc8::pack_uncompressed(version, system, graphics);
    // The high system flag is separate from the page size and the version.
    packed[11] |= flags[3] & 0x80;
    Ok(packed)
}

fn replace_dictionary_texture(
    bytes: &mut [u8],
    virt: u64,
    platform: &'static vicerpf_core::platform::Platform,
    name: &str,
    image: &texture::Image,
) -> Result<()> {
    let textures =
        texture::dictionary(platform, bytes, virt as usize).map_err(|e| format!("{e:#}"))?;
    let mut matches = textures
        .iter()
        .filter(|tex| tex.name.eq_ignore_ascii_case(name));
    let first = matches
        .next()
        .ok_or_else(|| format!("No texture named {name:?} in this dictionary."))?;
    if matches.next().is_some() {
        return Err(format!(
            "More than one dictionary texture is named {name:?}."
        ));
    }
    if first.kind != 1 || first.depth != 1 {
        return Err("Choose a single 2D texture to replace with a PNG.".into());
    }
    texture::replace(bytes, first, image).map_err(|e| format!("{e:#}"))?;
    Ok(())
}

#[tauri::command]
pub async fn studio_stage_ztd_texture_replace(
    archive_chain: Vec<String>,
    entry_index: usize,
    texture_name: String,
    png_path: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let source = self::png_path(&png_path)?;
        let image = texture::read_png(&fs::read(&source).map_err(|e| e.to_string())?)
            .map_err(|e| format!("{e:#}"))?;
        let resource = StockResource::load(&state, &archive_chain, entry_index, "ztd")?;
        let (mut bytes, virt) = {
            let staged = state.staged.lock().map_err(|e| e.to_string())?;
            resource.current(&staged, &archive_chain)?
        };
        replace_dictionary_texture(
            &mut bytes,
            virt,
            resource.session.exe.platform,
            &texture_name,
            &image,
        )?;
        let item = resource.staged(
            &archive_chain,
            entry_index,
            bytes,
            virt,
            "texture",
            &source.display().to_string(),
        )?;
        let mut staged = state.staged.lock().map_err(|e| e.to_string())?;
        Ok(upsert(&mut staged, item))
    })
    .await
    .map_err(|e| e.to_string())?
}

struct PlacementEdit {
    pos: [f64; 3],
    rot: [f64; 4],
    scale: [f64; 2],
    lod: f64,
}

impl PlacementEdit {
    fn validate(&self) -> Result<()> {
        for value in self.pos {
            bounded("Position", value, -(f32::MAX as f64), f32::MAX as f64)?;
        }
        for value in self.rot {
            bounded("Quaternion component", value, -1., 1.)?;
        }
        let length = self.rot.into_iter().map(|v| v * v).sum::<f64>().sqrt();
        if (length - 1.).abs() > 0.01 {
            return Err("Use a unit quaternion for Rotation X/Y/Z/W.".into());
        }
        for value in self.scale {
            bounded("Scale", value, f32::MIN_POSITIVE as f64, f32::MAX as f64)?;
        }
        bounded("LOD distance", self.lod, -1., f32::MAX as f64)
    }
}

fn xml_name_matches(actual: &str, expected: &str) -> bool {
    actual.eq_ignore_ascii_case(expected)
        || actual.eq_ignore_ascii_case(&format!("_0x{:08x}", vise_hash::joaat32(expected)))
        || actual.eq_ignore_ascii_case(&format!(
            "_0x{:08x}",
            vise_hash::joaat32_bytes(expected.as_bytes())
        ))
        || actual.eq_ignore_ascii_case(&format!("_0x{:08x}", vicerpf_core::hash::joaat(expected)))
}

fn placements_xml(name: &str, data: &[u8], virt: u64) -> Result<(String, bool)> {
    if data.starts_with(b"PSIN") || data.get(0x10..0x14) == Some(b"0DRP") {
        let writable_name =
            |hash| crate::v4::xml_name(hash).filter(|text| vicerpf_core::hash::joaat(text) == hash);
        let xml = pso::to_xml(data, virt, &Dict(&writable_name))
            .map_err(|e| format!("{e:#}"))?
            .ok_or("Map has no PSO root.")?;
        Ok((xml, true))
    } else {
        let doc = v3::document_of(name, "zmap", data, virt)?;
        Ok((doc.text, doc.format == "XML (UTF-8)"))
    }
}

fn edit_placement_xml(
    xml: &str,
    index: usize,
    archetype: &str,
    edit: &PlacementEdit,
    binary: bool,
) -> Result<String> {
    edit.validate()?;
    let doc = roxmltree::Document::parse(xml).map_err(|e| e.to_string())?;
    // Match the order used by the placement inspector, including MLO instances.
    let entity = doc
        .descendants()
        .filter(|node| {
            if !node.is_element() {
                return false;
            }
            let tag = node.tag_name().name();
            let ty = node.attribute("type").unwrap_or("");
            xml_name_matches(tag, "CEntityDef")
                || xml_name_matches(tag, "CMloInstanceDef")
                || ty.eq_ignore_ascii_case("CMloInstanceDef")
                || xml_name_matches(ty, "CEntityDef")
        })
        .nth(index)
        .ok_or("Entity index is outside this map.")?;
    let child = |name| {
        entity
            .children()
            .find(|node| node.is_element() && xml_name_matches(node.tag_name().name(), name))
    };
    let actual = child("archetypeName")
        .and_then(|node| node.attribute("value").or_else(|| node.text()))
        .or_else(|| entity.attribute("archetypeName"))
        .unwrap_or("")
        .trim();
    if !actual.eq_ignore_ascii_case(archetype.trim()) {
        return Err(format!(
            "Entity {index} is {actual:?}. Reopen the map before staging this edit."
        ));
    }

    let mut replacements = Vec::new();
    let mut missing = String::new();
    let mut patch = |name, values: &[f64]| -> Result<()> {
        let Some(node) = child(name) else {
            if binary || name == "position" {
                return Err(format!("The donor entity has no {name} field."));
            }
            let text = values
                .iter()
                .map(f64::to_string)
                .collect::<Vec<_>>()
                .join(" ");
            missing.push_str(&format!("<{name}>{text}</{name}>"));
            return Ok(());
        };
        let axes = ["x", "y", "z", "w"];
        let has_axes = node.attribute("x").is_some();
        for (axis, value) in axes.into_iter().zip(values).filter(|_| has_axes) {
            let attr = node
                .attribute_node(axis)
                .ok_or_else(|| format!("{name} has no {axis} component."))?;
            replacements.push((attr.range_value(), value.to_string()));
        }
        if !has_axes {
            let separator = if binary || node.text().is_some_and(|text| text.contains(',')) {
                ", "
            } else {
                " "
            };
            let text = values
                .iter()
                .map(f64::to_string)
                .collect::<Vec<_>>()
                .join(separator);
            if let Some(attr) = node.attribute_node("value") {
                replacements.push((attr.range_value(), text));
            } else if let Some(text_node) = node.children().find(roxmltree::Node::is_text) {
                replacements.push((text_node.range(), text));
            } else {
                return Err(format!("{name} has no editable value."));
            }
        }
        Ok(())
    };

    patch("position", &edit.pos)?;
    patch("rotation", &edit.rot)?;
    if child("scale").is_some() {
        patch("scale", &[edit.scale[0], edit.scale[0], edit.scale[1]])?;
    }
    if child("scale").is_none() || child("scaleXY").is_some() {
        patch("scaleXY", &edit.scale[..1])?;
    }
    if child("scale").is_none() || child("scaleZ").is_some() {
        patch("scaleZ", &edit.scale[1..])?;
    }
    patch("lodDist", &[edit.lod])?;
    if !missing.is_empty() {
        let end = entity.range().end;
        let start = xml[..end].rfind("</").ok_or("Entity has no closing tag.")?;
        replacements.push((start..start, missing));
    }
    replacements.sort_unstable_by_key(|(range, _)| std::cmp::Reverse(range.start));
    let mut output = xml.to_owned();
    for (range, text) in replacements {
        output.replace_range(range, &text);
    }
    Ok(output)
}

fn patch_placement(
    name: &str,
    bytes: &[u8],
    virt: u64,
    index: usize,
    archetype: &str,
    edit: &PlacementEdit,
) -> Result<Vec<u8>> {
    let (xml, editable) = placements_xml(name, bytes, virt)?;
    if !editable {
        return Err("This map has no editable XML or PSO structure.".into());
    }
    let binary = bytes.starts_with(b"PSIN") || bytes.get(0x10..0x14) == Some(b"0DRP");
    let xml = edit_placement_xml(&xml, index, archetype, edit, binary)?;
    if binary {
        let patched =
            pso::apply(bytes, virt, &xml).map_err(|e| format!("PSO placement writeback: {e:#}"))?;
        if patched.len() != bytes.len() {
            return Err("Placement writeback changed the PSO page layout.".into());
        }
        Ok(patched)
    } else {
        crate::v4::parse_placements(name, &xml)?;
        Ok(xml.into_bytes())
    }
}

#[tauri::command]
pub async fn studio_stage_placement_edit(
    archive_chain: Vec<String>,
    entry_index: usize,
    entity_index: usize,
    archetype: String,
    pos: [f64; 3],
    rot: [f64; 4],
    scale: [f64; 2],
    lod_dist: f64,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let resource = StockResource::load(&state, &archive_chain, entry_index, "zmap")?;
        let (bytes, virt) = {
            let staged = state.staged.lock().map_err(|e| e.to_string())?;
            resource.current(&staged, &archive_chain)?
        };
        let edit = PlacementEdit {
            pos,
            rot,
            scale,
            lod: lod_dist,
        };
        let bytes = patch_placement(
            &resource.file,
            &bytes,
            virt,
            entity_index,
            &archetype,
            &edit,
        )?;
        let item = resource.staged(
            &archive_chain,
            entry_index,
            bytes,
            virt,
            "placement",
            "Placement Inspector",
        )?;
        let mut staged = state.staged.lock().map_err(|e| e.to_string())?;
        Ok(upsert(&mut staged, item))
    })
    .await
    .map_err(|e| e.to_string())?
}

// Keep the archive view's existing command and payload, with an edit target
// supplied by the backend so the view never infers an archive from its label.
#[tauri::command(rename = "studio_parse_zmap_entities")]
pub async fn studio_read_editable_placements(
    archive_chain: Vec<String>,
    entry_index: usize,
    state: tauri::State<'_, StudioState>,
) -> Result<Value> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        if let Ok(resource) = StockResource::load(&state, &archive_chain, entry_index, "zmap") {
            let (bytes, virt) = {
                let staged = state.staged.lock().map_err(|e| e.to_string())?;
                resource.current(&staged, &archive_chain)?
            };
            let (xml, editable) = placements_xml(&resource.file, &bytes, virt)?;
            let mut data =
                serde_json::to_value(crate::v4::parse_placements(&resource.file, &xml)?)
                    .map_err(|e| e.to_string())?;
            if editable {
                data["editTarget"] =
                    json!({ "archiveChain": archive_chain, "entryIndex": entry_index });
            }
            Ok(data)
        } else {
            let game = v3::game_from(&state)?;
            let session = v3::session(&state, &game)?;
            serde_json::to_value(crate::v4::placements(&session, &archive_chain, entry_index)?)
                .map_err(|e| e.to_string())
        }
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;

    fn weapon() -> CustomWeaponRequest {
        CustomWeaponRequest {
            id: "neon_pistol".into(),
            name: "Lumière \"Night\" \\ Studio".into(),
            template: "WEAPON_PISTOL".into(),
            damage: 24.5,
            clip: 12,
            range: 60.,
            fire_rate: 450.,
            icon_key: Some("0xFEDCBA9876543210".into()),
            icon_png: None,
            replace_icon: false,
        }
    }

    #[test]
    fn weapon_emits_registration_options_and_uses_the_resolved_icon() {
        let (path, script) = build_weapon(&weapon(), None).unwrap();
        assert_eq!(path, "scripts/weapon_neon_pistol.luau");
        assert!(script.contains("vise.on_tick"));
        assert!(script.contains("vise.weapon.can_register()"));
        assert!(script.contains("vise.weapon.register({"));
        assert!(script.contains(r#"name = "weapon_neon_pistol""#));
        assert!(script.contains(r#"spec = "weaponspec_neon_pistol_default""#));
        assert!(script.contains(r#"template = "weaponspec_pistol_polymer_default""#));
        assert!(script.contains(r#"label = "Lumière \"Night\" \\ Studio""#));
        assert!(script.contains(r#"icon = "0xFEDCBA9876543210""#));
        assert!(script.contains(r#"local hash = vise.joaat("weapon_neon_pistol")"#));
        assert!(script.contains("vise.weapon.tuning.set_field(hash, 1, 24.5, true)"));
        assert!(script.contains("vise.weapon.tuning.set_field(hash, 3, 12, true)"));
        assert!(script.contains("vise.weapon.tuning.set_field(hash, 7, 0.133333, true)"));
        assert!(script.contains("vise.weapon.tuning.set_field(hash, 11, 60, true)"));
        assert!(!script.contains("damage ="));
        let (_, script) = build_weapon(&weapon(), Some("my_icon_17")).unwrap();
        assert!(script.contains(r#"icon = "my_icon_17""#));
        assert!(!script.contains("FEDCBA98"));
        let mut req = weapon();
        req.icon_key = None;
        let (_, script) = build_weapon(&req, None).unwrap();
        assert!(!script.contains("icon ="));
    }

    #[test]
    fn weapon_validation_rejects_invalid_id_stats_template_and_icon() {
        let mut req = weapon();
        req.id = "../stock".into();
        assert!(build_weapon(&req, None).is_err());
        req = weapon();
        req.name = "one\ntwo".into();
        assert!(build_weapon(&req, None).is_err());
        req = weapon();
        req.damage = f64::NAN;
        assert!(build_weapon(&req, None).is_err());
        req = weapon();
        req.clip = 0;
        assert!(build_weapon(&req, None).is_err());
        req = weapon();
        req.range = f64::INFINITY;
        assert!(build_weapon(&req, None).is_err());
        req = weapon();
        req.fire_rate = -1.;
        assert!(build_weapon(&req, None).is_err());
        req = weapon();
        req.template = "weapon_unknown".into();
        assert!(build_weapon(&req, None).is_err());
        req = weapon();
        req.icon_key = Some("0x1234567890ABCDEF0".into());
        assert!(build_weapon(&req, None).is_err());
    }

    #[test]
    fn staged_wizards_use_the_existing_package_dispatcher() {
        let state = StudioState::new();
        let (weapon_path, weapon_script) = build_weapon(&weapon(), None).unwrap();
        let req = BodyPropRequest {
            model: "prop_camera".into(),
            bone: "SKEL_Spine3".into(),
            offset: [0., 0., 0.4],
            rotation: [0.; 3],
            drawable_path: None,
            archetype_path: None,
            needs_path: None,
            like_donor: None,
        };
        let (body_path, body_script) = build_body_prop(&req).unwrap();
        let library = "scripts/lib/studio_body_prop.luau";
        stage_batch(
            &state,
            vec![
                staged_file(
                    weapon_path.clone(),
                    "weapon",
                    "",
                    "",
                    weapon_script.into_bytes(),
                ),
                staged_file(body_path.clone(), "prop", "", "", body_script.into_bytes()),
                staged_file(
                    library.into(),
                    "prop",
                    "",
                    "",
                    body_prop_library().into_bytes(),
                ),
            ],
        )
        .unwrap();
        let out =
            std::env::temp_dir().join(format!("vise-studio-v6-package-{}.zip", std::process::id()));
        let result = v3::export_zip(&state, "studio_addons_test", &out)
            .and_then(|_| fs::read(&out).map_err(|e| e.to_string()));
        let _ = fs::remove_file(out);
        let mut archive = zip::ZipArchive::new(std::io::Cursor::new(result.unwrap())).unwrap();
        let mut read = |path: &str| {
            let mut content = String::new();
            archive
                .by_name(&format!("studio_addons_test/{path}"))
                .unwrap()
                .read_to_string(&mut content)
                .unwrap();
            content
        };
        let manifest: Value = serde_json::from_str(&read("vise.mod.json")).unwrap();
        assert_eq!(manifest["entry"], "scripts/main.luau");
        assert!(read("scripts/main.luau").contains(r#"run(require("@/studio_0"))"#));
        assert!(read("scripts/lib/studio_0.luau").contains(r#"require("@/studio_body_prop")"#));
        assert!(read("scripts/lib/studio_1.luau").contains("vise.weapon.register("));
        assert!(read(library).contains("function Prop:update"));
        assert!(read(&body_path).contains("vise.on_unload("));
        assert!(read(&weapon_path).contains("vise.weapon.can_register()"));
    }

    #[test]
    fn timecycle_applies_runtime_variables_and_optional_clock() {
        let mut req = TimeCyclePresetRequest {
            name: "Haze \"blue\" ]]".into(),
            minute_of_day: Some(390),
            atmosphere: 1.2,
            sky: 0.8,
            fog: 0.3,
            exposure: -1.,
            contrast: 1.2,
            bloom: 0.5,
            saturation: 0.75,
            sun_intensity: 1.1,
        };
        let (path, script) = build_timecycle(&req).unwrap();
        assert_eq!(path, "scripts/timecycle_studio_haze_blue.luau");
        let literal = script
            .lines()
            .find_map(|line| {
                line.trim()
                    .strip_prefix("local ok, err = vise.timecycle.apply_preset(")
            })
            .unwrap()
            .strip_suffix(')')
            .unwrap();
        let json: String = serde_json::from_str(literal).unwrap();
        let preset: Value = serde_json::from_str(&json).unwrap();
        assert_eq!(preset["schema"], "vise.timecycle.v1");
        assert_eq!(preset["name"], req.name);
        assert_eq!(preset["vars"]["postfx_desaturation"], 0.25);
        assert_eq!(preset["vars"]["light_dir_sun_mult"], 1.1);
        assert_eq!(preset["vars"]["local_atmosphere_fog_density"], 0.3);
        assert!(script.contains(r#""i32,i32,i32,b->", 6, 30, 0, false"#));
        req.minute_of_day = None;
        assert!(!build_timecycle(&req).unwrap().1.contains("SET_CLOCK_TIME"));
        req.minute_of_day = Some(1440);
        assert!(build_timecycle(&req).is_err());
        req.minute_of_day = None;
        req.saturation = 1.01;
        assert!(build_timecycle(&req).is_err());
    }

    #[test]
    fn modshop_uses_distinct_part_ids_runtime_lists_and_a_model_hash() {
        let mut req = ModshopKitRequest {
            vehicle: "emerus".into(),
            name: "Road \"Kit\"".into(),
            parts: vec![
                ModshopPart {
                    slot: "rear_slot".into(),
                    label: "Rear \"Lip\"".into(),
                    price: 200,
                },
                ModshopPart {
                    slot: "0x11223344".into(),
                    label: "Front mount".into(),
                    price: 125,
                },
            ],
        };
        let (path, text) = build_modshop(&req).unwrap();
        assert_eq!(path, "modshop/kit_road_kit.modshop.json");
        let doc: Value = serde_json::from_str(&text).unwrap();
        assert_eq!(doc["schema"], "vise.modshop.v1");
        assert_eq!(
            doc["models"][0],
            format!("0x{:016X}", vise_hash::murmur3_x64_128_low64("emerus"))
        );
        assert_eq!(doc["parts"][0]["tab"], doc["tabs"][0]["id"]);
        assert_eq!(doc["parts"][0]["label"], "Rear \"Lip\"");
        assert_eq!(doc["parts"][0]["price"], 200);
        assert_eq!(doc["parts"][0]["replace"], false);
        assert_eq!(doc["parts"][1]["slot"], 0x11223344u32);
        assert_ne!(doc["parts"][0]["list"], doc["parts"][1]["list"]);
        assert_ne!(doc["parts"][0]["id"], doc["parts"][1]["id"]);
        req.parts[1].slot = "0xFFFFFFFFFFFFFFFF".into();
        assert!(build_modshop(&req).is_err());
        req.parts.clear();
        assert!(build_modshop(&req).is_err());
    }

    #[test]
    fn body_prop_uses_a_bone_index_and_keeps_literal_model_hashes() {
        let mut req = BodyPropRequest {
            model: "0xfedcba9876543210".into(),
            bone: "SKEL_R_Hand".into(),
            offset: [0.08, 0.16, 0.4],
            rotation: [-7., 2., 9.],
            drawable_path: None,
            archetype_path: None,
            needs_path: None,
            like_donor: None,
        };
        let (path, script) = build_body_prop(&req).unwrap();
        assert_eq!(
            path,
            "scripts/body_prop_0xFEDCBA9876543210_skel_r_hand.luau"
        );
        assert!(script.contains(r#"require("@/studio_body_prop")"#));
        assert!(script.contains(r#"vise.joaat("SKEL_R_Hand")"#));
        assert!(script.contains(r#"models = { "0xFEDCBA9876543210" }, bone = bone"#));
        assert!(script.contains("side = 0.08, forward = 0.16, height = 0.4"));
        assert!(script.contains("pitch = -7, roll = 2, yaw = 9"));
        assert!(script.contains("wearer:update(dt, true, ped)"));
        assert!(script.contains("vise.on_unload"));
        assert!(body_prop_library().contains("model_key(self.models[self.model_i])"));
        assert!(prop_assets(&req).unwrap().is_empty());
        req.drawable_path = Some("sample.zdr".into());
        assert!(prop_assets(&req).is_err());
        req.rotation[2] = 500.;
        assert!(build_body_prop(&req).is_err());
        assert!(validate_needs(b"0xBEEF # description\nbeef\n0001\n").is_ok());
        assert!(validate_needs(b"# No texture keys").is_err());
        assert!(validate_needs(b"hello").is_err());
        assert_eq!(
            validate_like_donor("  Prop_Candle_01A # donor\n").unwrap(),
            "prop_candle_01a\n"
        );
        assert_eq!(
            validate_like_donor("0xFEDCBA9876543210").unwrap(),
            "0xfedcba9876543210\n"
        );
        assert!(validate_like_donor("# only comment").is_err());
        assert!(validate_like_donor("one\ntwo").is_err());
        assert!(validate_like_donor("0x1234").is_err());
        assert!(validate_like_donor("0x0000000000000000").is_err());
        assert!(validate_like_donor("bad/path").is_err());
        let mut like_only = BodyPropRequest {
            model: "prop_custom_test".into(),
            bone: "SKEL_R_Hand".into(),
            offset: [0.; 3],
            rotation: [0.; 3],
            drawable_path: None,
            archetype_path: None,
            needs_path: None,
            like_donor: Some("prop_candle_01a".into()),
        };
        assert!(prop_assets(&like_only).is_err());
        let tmp = std::env::temp_dir().join(format!("vise-like-test-{}", std::process::id()));
        let _ = fs::create_dir_all(&tmp);
        let zdr = tmp.join("prop_custom_test.zdr");
        let ztyp = tmp.join("prop_custom_test.ztyp");
        let packed = vise_rsc8::pack_uncompressed(0x2F, b"sys", b"gfx");
        fs::write(&zdr, &packed).unwrap();
        fs::write(&ztyp, &packed).unwrap();
        like_only.drawable_path = Some(zdr.display().to_string());
        like_only.archetype_path = Some(ztyp.display().to_string());
        let staged_props = prop_assets(&like_only).unwrap();
        let like_item = staged_props
            .iter()
            .find(|f| f.rel_path == "stream/addon/prop_custom_test.zdr.like")
            .expect("staged .like sidecar");
        assert_eq!(like_item.bytes, b"prop_candle_01a\n");
        let _ = fs::remove_dir_all(&tmp);
    }

    #[test]
    fn add_keys_follow_mm3_sort_order_and_shard_rules() {
        let pool = r"data\ttdb\props\ttdb_props_1_3.ttpf";
        let last = 0xf000_0000_0000_0000;
        let (name, key) =
            add_key(&TextureKey::Name("hello".into()), last, pool, |_, _| true).unwrap();
        assert!(name.starts_with("hello_"));
        assert!(key > last);
        assert_eq!(key & 3, 1);
        assert_eq!(key, vise_hash::murmur3_x64_128_low64(&name));
        let (other, _) = add_key(
            &TextureKey::Name("hello".into()),
            last,
            pool,
            |_, candidate| candidate != key,
        )
        .unwrap();
        assert_ne!(other, name);
        assert!(add_key(&TextureKey::Hex(last), last, pool, |_, _| true).is_err());
        assert!(add_key(&TextureKey::Hex(last + 2), last, pool, |_, _| true).is_err());
        assert_eq!(
            add_key(&TextureKey::Hex(last + 1), last, pool, |_, _| true)
                .unwrap()
                .1,
            last + 1
        );
    }

    #[test]
    fn dgtex_has_runtime_header_action_and_complete_mips() {
        let image = RgbaImage::from_pixel(16, 8, image::Rgba([77, 155, 211, 255]));
        for action in [ACTION_ADD, ACTION_REPLACE] {
            let pool = r"data\ttdb\ui\ttdb_ui.ttpf";
            let bytes = encode_texture(
                &image,
                ttpf::BC7_UNORM,
                action,
                0xFEDCBA9876543210,
                pool,
                0,
                5,
            )
            .unwrap();
            let dgtex = ttpf::read_dgtex(&bytes).unwrap();
            assert_eq!(dgtex.action, action);
            assert_eq!(dgtex.key, 0xFEDCBA9876543210);
            assert_eq!(dgtex.pool_rel, pool);
            let (width, height, mips, format, ..) = ttpf::descriptor_fields(&dgtex.record);
            assert_eq!((width, height, mips, format), (16, 8, 5, ttpf::BC7_UNORM));
            assert_eq!(dgtex.pieces.iter().sum::<u32>() as usize, dgtex.data.len());
            let decoded = ttpf::decode_dgtex_to_rgba(&bytes).unwrap();
            assert_eq!((decoded.width, decoded.height), (16, 8));
        }
    }

    #[test]
    fn ztd_replacement_updates_only_the_named_pixels_and_keeps_the_resource_flags() {
        let mut data = vec![0; 0x200 + 2 * 4096];
        let put16 =
            |data: &mut [u8], at, val: u16| data[at..at + 2].copy_from_slice(&val.to_le_bytes());
        let put32 =
            |data: &mut [u8], at, val: u32| data[at..at + 4].copy_from_slice(&val.to_le_bytes());
        let put64 =
            |data: &mut [u8], at, val: u64| data[at..at + 8].copy_from_slice(&val.to_le_bytes());
        put64(&mut data, 0x20, 0x5000_0040);
        put16(&mut data, 0x28, 2);
        put64(&mut data, 0x30, 0x5000_0050);
        put16(&mut data, 0x38, 2);
        put32(&mut data, 0x40, 1);
        put32(&mut data, 0x44, 2);
        let platform = &vicerpf_core::platform::XBOX_SERIES;
        let code = (0..=u8::MAX)
            .find(|code| (platform.format)(*code).dxgi == ttpf::BC1_UNORM)
            .unwrap();
        for (i, t) in [0x80, 0xd0].into_iter().enumerate() {
            put64(&mut data, 0x50 + 8 * i, 0x5000_0000 + t as u64);
            put32(&mut data, t + 8, 512);
            put16(&mut data, t + 0xC, 8);
            put64(&mut data, t + 0x18, 0x6000_0000 + i as u64 * 4096);
            put16(&mut data, t + 0x38, 4);
            put16(&mut data, t + 0x3A, 4);
            data[t + 0x3E..t + 0x43].copy_from_slice(&[1, code, 5, 0, 1]);
        }
        let original = data.clone();
        let image = texture::Image {
            width: 4,
            height: 4,
            kind: texture::Px::Rgba8,
            px: [255, 128, 0, 255].repeat(16),
        };
        assert!(replace_dictionary_texture(&mut data, 0x200, platform, "missing", &image).is_err());
        replace_dictionary_texture(&mut data, 0x200, platform, "0x00000002", &image).unwrap();
        assert_eq!(data[..0x1200], original[..0x1200]);
        assert_ne!(data[0x1200..], original[0x1200..]);
        replace_dictionary_texture(&mut data, 0x200, platform, "0x00000001", &image).unwrap();
        assert_ne!(data[0x200..0x1200], original[0x200..0x1200]);
        let packed = pack_stream_resource(
            &[2, 0, 0, 0x80, 15, 0, 0, 0],
            &data[..0x200],
            &data[0x200..],
        )
        .unwrap();
        let packed = vise_rsc8::unpack_loose(&packed).unwrap();
        assert_eq!(packed.header.version, 0x1F2F);
        assert_eq!(packed.graphics_bytes, data[0x200..]);
    }

    fn placement_edit() -> PlacementEdit {
        PlacementEdit {
            pos: [11., 22., 33.],
            rot: [0., 0., 1., 0.],
            scale: [2., 3.],
            lod: 150.,
        }
    }

    #[test]
    fn plaintext_placement_edits_are_surgical_and_stack() {
        let xml = r#"<CMapData><entities>
<Item type='CEntityDef'><archetypeName>prop_a</archetypeName><position x='1' y='2' z='3' extra='preserved'/><rotation>0, 0, 0, 1</rotation><scale value='1 1 1'/><lodDist value="60"/><!-- preserved --></Item>
<CMloInstanceDef archetypeName='prop_b'><position>4 5 6</position></CMloInstanceDef>
</entities></CMapData>"#;
        let first = patch_placement(
            "world.zmap",
            xml.as_bytes(),
            0,
            0,
            "prop_a",
            &placement_edit(),
        )
        .unwrap();
        let next =
            patch_placement("world.zmap", &first, 0, 1, "prop_b", &placement_edit()).unwrap();
        let xml = String::from_utf8(next).unwrap();
        assert!(xml.contains("<position x='11' y='22' z='33' extra='preserved'/>"));
        assert!(xml.contains("<rotation>0, 0, 1, 0</rotation><scale value='2 2 3'/>"));
        assert!(xml.contains("<lodDist value=\"150\"/><!-- preserved -->"));
        assert!(xml.contains("<position>11 22 33</position><rotation>0 0 1 0</rotation><scaleXY>2</scaleXY><scaleZ>3</scaleZ><lodDist>150</lodDist>"));
        assert!(patch_placement(
            "world.zmap",
            xml.as_bytes(),
            0,
            0,
            "wrong",
            &placement_edit()
        )
        .is_err());
        let mut edit = placement_edit();
        edit.rot = [0.; 4];
        assert!(patch_placement("world.zmap", xml.as_bytes(), 0, 0, "prop_a", &edit).is_err());
    }

    #[test]
    fn structured_psin_placement_edits_write_only_the_transform() {
        let hash = vicerpf_core::hash::joaat("CEntityDef").to_le_bytes();
        let fields = [
            ("archetypeName", 0u16, 74u8),
            ("position", 4, 50),
            ("rotation", 16, 51),
            ("scaleXY", 32, 33),
            ("scaleZ", 36, 33),
            ("lodDist", 40, 33),
        ];
        let len = 44;
        let mut data = vec![0u8; 32 + len];
        data[..4].copy_from_slice(b"PSIN");
        data[4..8].copy_from_slice(&(76u32).to_be_bytes());
        data[8..12].copy_from_slice(&hash);
        data[12..16].copy_from_slice(&(len as u32).to_le_bytes());
        data[16..24].fill(0xaa);
        data[32..36].copy_from_slice(&12345u32.to_le_bytes());
        for (index, value) in [1., 2., 3., 0., 0., 0., 1., 1., 1., 40.]
            .into_iter()
            .enumerate()
        {
            data[36 + index * 4..40 + index * 4].copy_from_slice(&f32::to_le_bytes(value));
        }
        let mut schema = vec![0u8; 40 + fields.len() * 16];
        schema[..4].copy_from_slice(b"LSCH");
        let size = schema.len() as u32;
        schema[4..8].copy_from_slice(&size.to_be_bytes());
        schema[8..12].copy_from_slice(&hash);
        schema[24..32].fill(0xaa);
        schema[32..36].copy_from_slice(&(len as u32).to_le_bytes());
        schema[38] = fields.len() as u8;
        for (index, (name, offset, ty)) in fields.into_iter().enumerate() {
            let at = 40 + index * 16;
            schema[at..at + 4].copy_from_slice(&vicerpf_core::hash::joaat(name).to_le_bytes());
            schema[at + 4..at + 6].copy_from_slice(&offset.to_le_bytes());
            schema[at + 8] = ty;
        }
        data.extend_from_slice(&schema);
        let mut root = [0u8; 32];
        root[..4].copy_from_slice(b"LRSC");
        root[4..8].copy_from_slice(&32u32.to_be_bytes());
        root[24] = 1;
        data.extend_from_slice(&root);
        let (xml, _) = placements_xml("map.zmap", &data, 0).unwrap();
        let placements =
            serde_json::to_value(crate::v4::parse_placements("map.zmap", &xml).unwrap()).unwrap();
        let archetype = placements["entities"][0]["archetype"].as_str().unwrap();
        let patched =
            patch_placement("map.zmap", &data, 0, 0, archetype, &placement_edit()).unwrap();
        assert_eq!(patched.len(), data.len());
        assert_eq!(patched[..36], data[..36]);
        assert_eq!(patched[76..], data[76..]);
        assert_eq!(f32::from_le_bytes(patched[36..40].try_into().unwrap()), 11.);
        assert_eq!(
            f32::from_le_bytes(patched[72..76].try_into().unwrap()),
            150.
        );
    }

    #[test]
    fn installed_pool_and_map_roundtrip_when_requested() {
        let Some(game) = std::env::var_os("VISE_STUDIO_V6_GAME").map(PathBuf::from) else {
            return;
        };
        let state = StudioState::new();
        v3::set_game_dir(&state, &game).unwrap();
        let session = v3::session(&state, &game).unwrap();
        let path = std::env::temp_dir().join(format!("vise-studio-v6-{}.png", std::process::id()));
        RgbaImage::from_pixel(16, 8, image::Rgba([35, 123, 230, 255]))
            .save(&path)
            .unwrap();
        let template = weapon_template("WEAPON_PISTOL").unwrap();
        let template_hash = vise_hash::murmur3_x64_128_low64(&template);
        let result = make_dgtex(
            &state,
            &[],
            r"data\ttdb\ui\ttdb_ui.ttpf",
            &TextureKey::Name("studio_roundtrip_icon".into()),
            &path.to_string_lossy(),
            DgtexTarget::AddIcon(template_hash),
        );
        fs::remove_file(path).unwrap();
        let (file, reference) = result.expect("write a weapon icon against the installed UI pool");
        let dgtex = ttpf::read_dgtex(&file.bytes).unwrap();
        assert_eq!(reference, format!("0x{:016X}", dgtex.key));
        assert_eq!(dgtex.action, ACTION_ADD);
        eprintln!("Verified installed UI texture pool");

        let mut archives = vec![vec![game.join("levels.rpf").display().to_string()]];
        let mut last = String::new();
        let mut attempted = 0;
        let mut inspected = 0;
        while let Some(chain) = archives.pop() {
            let Ok(tree) = v3::tree(&session, &chain, None, None) else {
                continue;
            };
            if chain.len() < 8 {
                for entry in tree.entries.iter().rev().filter(|entry| entry.is_archive) {
                    let mut child = chain.clone();
                    child.push(format!("#{}", entry.entry_index));
                    archives.push(child);
                }
            }
            for item in tree.entries {
                if item.ext != "zmap" {
                    continue;
                }
                inspected += 1;
                assert!(
                    inspected < 40,
                    "No supported placement after {inspected} maps: {last}"
                );
                let resource = match StockResource::load(&state, &chain, item.entry_index, "zmap") {
                    Ok(resource) => resource,
                    Err(e) => {
                        last = format!("{} load: {e}", item.name);
                        continue;
                    }
                };
                let xml = match placements_xml(&resource.file, &resource.bytes, resource.entry.virt)
                {
                    Ok((xml, true)) => xml,
                    other => {
                        last = format!(
                            "{} unsupported: {:?}",
                            item.name,
                            other.map(|(xml, editable)| (
                                xml.get(..xml.len().min(100)).map(str::to_owned),
                                editable
                            ))
                        );
                        continue;
                    }
                };
                let placements = match crate::v4::parse_placements(&item.name, &xml) {
                    Ok(placements) => placements,
                    Err(e) => {
                        last = format!("{} placement parse: {e}", item.name);
                        continue;
                    }
                };
                let placements = serde_json::to_value(placements).unwrap();
                let Some(entity) = placements["entities"].get(0) else {
                    last = format!("{} contains no entities", item.name);
                    continue;
                };
                attempted += 1;
                let archetype = entity["archetype"].as_str().unwrap();
                let mut edit = placement_edit();
                edit.pos = serde_json::from_value(entity["position"].clone()).unwrap();
                edit.pos[0] += 0.25;
                let bytes = match patch_placement(
                    &resource.file,
                    &resource.bytes,
                    resource.entry.virt,
                    0,
                    archetype,
                    &edit,
                ) {
                    Ok(bytes) => bytes,
                    Err(e) => {
                        last = format!("{}: {e}", item.name);
                        eprintln!("{last}");
                        continue;
                    }
                };
                let patched = resource
                    .staged(
                        &chain,
                        item.entry_index,
                        bytes,
                        resource.entry.virt,
                        "placement",
                        "roundtrip",
                    )
                    .unwrap();
                let (current, virt) = resource.current(&[patched], &chain).unwrap();
                let (xml, _) = placements_xml(&resource.file, &current, virt).unwrap();
                let back =
                    serde_json::to_value(crate::v4::parse_placements(&item.name, &xml).unwrap())
                        .unwrap();
                assert_eq!(back["total"], placements["total"]);
                let actual = back["entities"][0]["position"][0].as_f64().unwrap();
                assert!((actual - edit.pos[0]).abs() <= 0.001);
                assert_eq!(back["entities"][0]["lodDist"], json!(150.0));
                eprintln!("Verified UI texture and {}", item.name);
                return;
            }
        }
        panic!("No editable installed zmap found after {attempted} candidates: {last}");
    }
}
