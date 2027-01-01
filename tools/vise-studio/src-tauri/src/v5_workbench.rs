//! Stream A: verified entity catalogs, vehicle sockets, aligned meshes and explained configs.
use crate::{
    catalog_data::{CatalogEntry, PEDS, VEHICLES, WEAPONS},
    state::StudioState,
    v3,
};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::{
    atomic::{AtomicU64, Ordering},
    Arc,
};
use vise_studio_api::{MeshBuffers, Submesh};
use vise_vicerpf::modeledit;
use vise_vicerpf::roxmltree::{Document, Node};

#[derive(Default)]
pub struct WorkbenchCache {
    game: Option<PathBuf>,
    index: Option<Arc<WorkbenchIndex>>,
}
#[derive(Default)]
struct WorkbenchIndex {
    models: Vec<ModelRef>,
    by_stem: HashMap<String, usize>,
    by_hash: HashMap<u64, usize>,
    parts: HashMap<String, Vec<usize>>,
    configs: Vec<GameConfigSummaryDto>,
    vehicle_configs: HashMap<String, Vec<VehicleConfigDto>>,
    weapon_models: HashMap<String, String>,
    config_decode_errors: Vec<String>,
}
#[derive(Clone)]
struct ModelRef {
    hit: v3::IndexedModel,
    hash: u64,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct CatalogClassDto {
    id: String,
    label: String,
    count: usize,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct NamedEntityDto {
    model: String,
    display_name: String,
    class_id: String,
    class_label: String,
    found_in_game: bool,
    archive_chain: Vec<String>,
    entry_index: Option<usize>,
    entry_name: Option<String>,
    archive_label: Option<String>,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct VehicleCatalogDto {
    #[serde(flatten)]
    entity: NamedEntityDto,
    hash64: String,
    mod_part_count: usize,
    has_handling: bool,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct VehicleCatalogPage {
    total: usize,
    offset: usize,
    limit: usize,
    classes: Vec<CatalogClassDto>,
    items: Vec<VehicleCatalogDto>,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct NamedEntityPage {
    total: usize,
    offset: usize,
    limit: usize,
    classes: Vec<CatalogClassDto>,
    items: Vec<NamedEntityDto>,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct VehiclePartDto {
    id: String,
    name: String,
    label: String,
    slot: String,
    attach_bone: Option<String>,
    attach_pos: Option<[f32; 3]>,
    archive_chain: Vec<String>,
    entry_index: usize,
    archive_label: String,
    size: u64,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct VehicleWorkbenchDto {
    model: String,
    display_name: String,
    class_id: String,
    class_label: String,
    archive_chain: Vec<String>,
    entry_index: usize,
    entry_name: String,
    archive_label: String,
    parts: Vec<VehiclePartDto>,
    bones: Vec<crate::v4::BoneDto>,
    submeshes: Vec<crate::v4::ModelSubmeshDto>,
    configs: Vec<VehicleConfigDto>,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct VehicleConfigDto {
    id: String,
    title: String,
    file_name: String,
    archive_chain: Vec<String>,
    entry_index: usize,
    summary: String,
    interacts_with: Vec<String>,
    entry_key: String,
    fields: Vec<ConfigFieldDto>,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct GameConfigSummaryDto {
    name: String,
    category: String,
    archive_chain: Vec<String>,
    entry_index: usize,
    archive_label: String,
    size: u64,
    format: String,
    summary: String,
    interacts_with: Vec<String>,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ConfigFieldDto {
    key: String,
    label: String,
    group: String,
    kind: String,
    value: Value,
    min: Option<f64>,
    max: Option<f64>,
    step: Option<f64>,
    description: String,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ConfigItemDto {
    key: String,
    label: String,
    fields: Vec<ConfigFieldDto>,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ExplainedConfigDto {
    name: String,
    title: String,
    category: String,
    summary: String,
    interacts_with: Vec<String>,
    tips: Vec<String>,
    items: Vec<ConfigItemDto>,
    total_items: usize,
    raw_xml: String,
    editable: bool,
}
#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ConfigFieldUpdate {
    key: String,
    value: Value,
}
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ApplyConfigResultDto {
    xml_text: String,
    staged: Option<v3::StagedChangeDto>,
}

fn game(state: &StudioState) -> Result<PathBuf, String> {
    v3::game_from(state)
}
fn stem(name: &str) -> String {
    let tail = name.rsplit(['/', '\\']).next().unwrap_or(name);
    tail.rsplit_once('.')
        .map_or(tail, |(s, _)| s)
        .to_ascii_lowercase()
}
fn classes(entries: &[CatalogEntry]) -> Vec<CatalogClassDto> {
    let mut counts = BTreeMap::<&str, (&str, usize)>::new();
    for c in entries {
        let x = counts.entry(c.class_id).or_insert((c.class_label, 0));
        x.1 += 1;
    }
    let mut out = vec![CatalogClassDto {
        id: "all".into(),
        label: "All".into(),
        count: entries.len(),
    }];
    out.extend(
        counts
            .into_iter()
            .map(|(id, (label, count))| CatalogClassDto {
                id: id.into(),
                label: label.into(),
                count,
            }),
    );
    out
}
fn matches(c: &CatalogEntry, q: &str) -> bool {
    [c.model, c.display_name, c.class_label, c.class_id]
        .iter()
        .any(|s| s.to_ascii_lowercase().contains(q))
        || format!("0x{:016x}", c.hash64).contains(q)
}
fn entity(c: &CatalogEntry, idx: &WorkbenchIndex) -> NamedEntityDto {
    let resolved = idx
        .weapon_models
        .get(c.model)
        .map(String::as_str)
        .unwrap_or(c.model);
    let resolved_hash =
        u64::from_str_radix(resolved.trim_start_matches("0x"), 16).unwrap_or(c.hash64);
    let hit = idx
        .by_stem
        .get(resolved)
        .or_else(|| idx.by_hash.get(&resolved_hash))
        .or_else(|| idx.by_hash.get(&c.hash64))
        .map(|i| &idx.models[*i].hit);
    NamedEntityDto {
        model: if idx.weapon_models.contains_key(c.model) {
            hit.map(|h| stem(&h.name))
                .unwrap_or_else(|| resolved.into())
        } else {
            c.model.into()
        },
        display_name: c.display_name.into(),
        class_id: c.class_id.into(),
        class_label: c.class_label.into(),
        found_in_game: hit.is_some(),
        archive_chain: hit.map(|h| h.archive_chain.clone()).unwrap_or_default(),
        entry_index: hit.map(|h| h.entry_index),
        entry_name: hit.map(|h| h.name.clone()),
        archive_label: hit.map(|h| h.archive_label.clone()),
    }
}
fn cached_index(state: &StudioState) -> Result<Arc<WorkbenchIndex>, String> {
    #[cfg(test)]
    let path_opt = v3::game_dir_of(state);
    #[cfg(not(test))]
    let path_opt = v3::game_from(state).ok();
    let Some(path) = path_opt else {
        return Ok(Arc::new(WorkbenchIndex::default()));
    };
    {
        let cache = state.workbench.lock().map_err(|e| e.to_string())?;
        if cache.game.as_ref() == Some(&path) {
            if let Some(idx) = &cache.index {
                return Ok(Arc::clone(idx));
            }
        }
    }
    let session = v3::session(state, &path)?;
    #[cfg(test)]
    eprintln!("v5_workbench: seeding v3 index");
    v3::index_models(state, &path, None, None, 0, 1, Some(false))?;
    let initial = state
        .model_index
        .lock()
        .map_err(|e| e.to_string())?
        .clone();
    let mut idx = WorkbenchIndex::default();
    let mut seen = HashSet::new();
    for hit in initial.iter().flat_map(|v| v.iter()) {
        seen.insert((hit.archive_chain.clone(), hit.entry_index));
        let hash = u64::from_str_radix(stem(&hit.name).trim_start_matches("0x"), 16).unwrap_or(0);
        idx.models.push(ModelRef {
            hit: hit.clone(),
            hash,
        });
    }
    // Walk whole relevant archives: v3's deliberately bounded index is a useful seed,
    // but cannot be used as an exhaustive catalog or a mod-parts inventory.
    let mut roots = Vec::new();
    collect_roots(&path, &mut roots)?;
    roots.sort();
    roots.dedup();
    for root in roots {
        let n = root
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("")
            .to_ascii_lowercase();
        let config = n == "common.rpf" || n == "data.rpf";
        if !config
            && !["packs.rpf", "levels.rpf"].contains(&n.as_str())
            && !["vehicl", "weapon", "metaped", "_mods"]
                .iter()
                .any(|k| n.contains(k))
        {
            continue;
        }
        #[cfg(test)]
        eprintln!("v5_workbench: scanning {n}");
        let chain = vec![root.display().to_string()];
        let models = ["vehicl", "weapon", "metaped", "_mods"]
            .iter()
            .any(|k| n.contains(k));
        scan_archive(&session, &chain, config, models, 0, &mut idx, &mut seen)?;
        #[cfg(test)]
        eprintln!(
            "v5_workbench: {} models, {} configs",
            idx.models.len(),
            idx.configs.len()
        );
    }
    // v3 seeds use short archive tokens; exhaustive scans use resolved paths.
    // Deduplicate the same physical entry before counting attachment parts.
    idx.models.sort_by(|a, b| {
        a.hit
            .archive_chain
            .first()
            .cmp(&b.hit.archive_chain.first())
            .then_with(|| a.hit.archive_label.cmp(&b.hit.archive_label))
            .then_with(|| a.hit.entry_index.cmp(&b.hit.entry_index))
            .then_with(|| b.hash.cmp(&a.hash))
    });
    idx.models.dedup_by(|a, b| {
        a.hit.archive_chain.first() == b.hit.archive_chain.first()
            && a.hit.archive_label == b.hit.archive_label
            && a.hit.entry_index == b.hit.entry_index
    });
    let is_hi = |name: &str| {
        let s = stem(name);
        s.ends_with("_hi") || s.ends_with("+hi")
    };
    fn hi_base(s: &str) -> Option<&str> {
        s.strip_suffix("_hi").or_else(|| s.strip_suffix("+hi"))
    }
    let model_rank = |m: &ModelRef| -> (u8, u8, u64) {
        let hi_score = if is_hi(&m.hit.name) { 2 } else { 1 };
        let ext_score = match m.hit.ext.as_str() {
            "zft" => 3,
            "zdr" => 2,
            _ => 1,
        };
        (hi_score, ext_score, m.hit.size)
    };
    for (i, m) in idx.models.iter().enumerate() {
        let s = stem(&m.hit.name);
        let rank = model_rank(m);
        // Prefer high-detail (+hi/_hi) hero fragments and larger full meshes over LOD stubs.
        if idx
            .by_stem
            .get(&s)
            .is_none_or(|old| rank > model_rank(&idx.models[*old]))
        {
            idx.by_stem.insert(s.clone(), i);
        }
        if let Some(base) = hi_base(&s) {
            if idx
                .by_stem
                .get(base)
                .is_none_or(|old| rank > model_rank(&idx.models[*old]))
            {
                idx.by_stem.insert(base.to_string(), i);
            }
        }
        if m.hash != 0 {
            if idx
                .by_hash
                .get(&m.hash)
                .is_none_or(|old| rank > model_rank(&idx.models[*old]))
            {
                idx.by_hash.insert(m.hash, i);
            }
        }
    }
    let catalog_models: HashSet<&str> = VEHICLES.iter().map(|c| c.model).collect();
    for (i, m) in idx.models.iter().enumerate() {
        if crate::v4::is_lod_variant(&m.hit.name) {
            continue;
        }
        let name = stem(&m.hit.name);
        let label = m.hit.archive_label.to_ascii_lowercase();
        let mut owners = HashSet::new();
        for archive in label.split(" / ") {
            if let Some(owner) = archive.strip_suffix("_mods.rpf") {
                if let Some(owner) = catalog_models.get(owner) {
                    owners.insert(*owner);
                }
            }
        }
        if m.hit.category == "vehicles" || label.contains("vehicl") {
            for (end, _) in name.match_indices('_') {
                if let Some(owner) = catalog_models.get(&name[..end]) {
                    owners.insert(*owner);
                }
            }
        }
        for owner in owners {
            let c = VEHICLES
                .iter()
                .find(|c| c.model == owner)
                .expect("catalog vehicle");
            let main = idx
                .by_stem
                .get(owner)
                .or_else(|| idx.by_hash.get(&c.hash64))
                .copied();
            if main != Some(i) {
                idx.parts.entry(owner.into()).or_default().push(i);
            }
        }
    }
    #[cfg(test)]
    eprintln!("v5_workbench: linking config entries");
    link_configs(&session, &mut idx)?;
    link_named_weapon_models(&mut idx);
    let idx = Arc::new(idx);
    let mut cache = state.workbench.lock().map_err(|e| e.to_string())?;
    if cache.game.as_ref() == Some(&path) {
        if let Some(existing) = &cache.index {
            return Ok(Arc::clone(existing));
        }
    }
    let active_root = state.game_override.lock().map_err(|e| e.to_string())?;
    if active_root.as_ref().is_some_and(|cur| cur != &path) {
        return Err("game folder changed".into());
    }
    drop(active_root);
    cache.game = Some(path);
    cache.index = Some(Arc::clone(&idx));
    Ok(idx)
}
// Rank only actual indexed weapon resources. Never manufacture archive addresses.
fn weapon_match_rank(key: &str, name: &str) -> Option<u8> {
    let key = key.strip_prefix("weapon_").unwrap_or(key);
    let bare = name.strip_prefix("w_");
    let classless = bare.and_then(|s| s.split_once('_')).map(|(_, rest)| rest);
    let tokens = classless.or(bare).unwrap_or(name);
    if classless == Some(key) {
        Some(0)
    } else if bare == Some(key) {
        Some(1)
    } else if name == key {
        Some(2)
    } else if tokens.strip_prefix(key).is_some_and(|s| s.starts_with('_')) {
        Some(3)
    } else if tokens.strip_suffix(key).is_some_and(|s| s.ends_with('_')) {
        Some(4)
    } else if tokens.split('_').any(|s| s == key) {
        Some(5)
    } else {
        None
    }
}
fn weapon_class_matches(c: &CatalogEntry, name: &str) -> bool {
    let Some(rest) = name.strip_prefix("w_") else {
        return true;
    };
    let prefix = rest.split('_').next().unwrap_or("");
    if ["at", "ammo"].contains(&prefix) {
        return false;
    }
    if ![
        "pi", "rv", "smg", "sb", "ar", "tr", "sg", "sr", "mg", "lr", "me", "ex", "kit", "sports",
    ]
    .contains(&prefix)
    {
        return true;
    }
    let classes: &[&str] = match c.class_id {
        "weap_cat_pistols" => &["pi"],
        "weap_cat_revolvers" => &["rv"],
        "weap_cat_smgs" => &["smg", "sb"],
        "weap_cat_shotguns" => &["sg"],
        "weap_cat_rifles" => &["ar", "tr"],
        "weap_cat_snipers" => &["sr"],
        "weap_cat_heavy" => &["mg", "lr", "pi"],
        "weap_cat_explosives" => &["ex"],
        "weap_cat_melee" => &["me"],
        "weap_cat_tools_sports" => &["kit", "sports", "me"],
        _ => &[
            "pi", "rv", "smg", "sb", "ar", "tr", "sg", "sr", "mg", "lr", "me", "ex",
        ],
    };
    classes.contains(&prefix)
}
const WEAPON_BODY_ROLES: &[&str] = &[
    "frame", "receiver", "body", "ball", "blade", "bottle", "rod",
];
const WEAPON_OPTIONAL_ROLES: &[&str] = &[
    "cheekriser", "follower", "nostock", "railcover", "reflexmount", "scopemount", "suppressor",
    "mag", "magwell", "clip", "ammo", "sight", "optic", "scope", "muzzle", "grip", "fgrip",
    "stock", "barrel", "rail", "light", "laser", "flash", "cover", "plate", "handle",
];

fn weapon_body_role_priority(name: &str) -> Option<usize> {
    let base = name
        .strip_suffix("_hi")
        .or_else(|| name.strip_suffix("+hi"))
        .or_else(|| name.strip_suffix("_mid"))
        .unwrap_or(name);
    let tokens: Vec<&str> = base.split('_').skip(3).collect();
    if tokens.is_empty() {
        return None;
    }
    if tokens.iter().any(|t| matches!(*t, "dmg" | "frag") || (t.starts_with('d') && t.len() == 3 && t[1..].bytes().all(|b| b.is_ascii_digit()))) {
        return None;
    }
    for (idx, role) in WEAPON_BODY_ROLES.iter().enumerate() {
        if tokens.iter().any(|t| t == role) {
            return Some(idx);
        }
    }
    None
}

fn weapon_is_default_variant(name: &str) -> bool {
    let base = name
        .strip_suffix("_hi")
        .or_else(|| name.strip_suffix("+hi"))
        .unwrap_or(name);
    let last = base.rsplit('_').next().unwrap_or("");
    last == "01" || last == "01a" || !last.bytes().all(|b| b.is_ascii_digit())
}

fn upgrade_weapon_proxy_stem(idx: &WorkbenchIndex, stem_name: &str) -> Option<String> {
    let root = stem_name
        .strip_suffix("_hi")
        .or_else(|| stem_name.strip_suffix("+hi"))
        .or_else(|| stem_name.strip_suffix("_mid"))
        .unwrap_or(stem_name);
    let cur_size = idx
        .by_stem
        .get(stem_name)
        .or_else(|| idx.by_stem.get(root))
        .and_then(|&i| idx.models.get(i))
        .map(|m| m.hit.size)
        .unwrap_or(0);
    // Real monolithic high-poly weapons are > 48 KB; modular weapon roots (w_pi_girardi_01,
    // w_sports_football_01_hi, etc.) are tiny 10–35 KB skeleton proxy stubs with sibling parts.
    let prefix = format!("{root}_");
    let mut best: Option<((usize, bool, bool, std::cmp::Reverse<u64>), String)> = None;
    for m in &idx.models {
        if m.hit.category != "weapons" || !matches!(m.hit.ext.as_str(), "zdr" | "zdd" | "zft") {
            continue;
        }
        let s = stem(&m.hit.name);
        if !s.starts_with(&prefix) {
            continue;
        }
        let is_hi = s.ends_with("_hi") || s.ends_with("+hi");
        if !is_hi && crate::v4::is_lod_variant(&m.hit.name) {
            continue;
        }
        if let Some(role_pri) = weapon_body_role_priority(&s) {
            if cur_size < 65_536 || m.hit.size > cur_size.saturating_mul(2) {
                let score = (role_pri, !is_hi, !weapon_is_default_variant(&s), std::cmp::Reverse(m.hit.size));
                if best.as_ref().is_none_or(|(b, _)| score < *b) {
                    best = Some((score, s));
                }
            }
        } else if cur_size < 48_000 && m.hit.size >= 48_000 {
            let role_pri = WEAPON_BODY_ROLES.len() + usize::from(WEAPON_OPTIONAL_ROLES.iter().any(|r| s.contains(r)));
            let score = (role_pri, !is_hi, !weapon_is_default_variant(&s), std::cmp::Reverse(m.hit.size));
            if best.as_ref().is_none_or(|(b, _)| score < *b) {
                best = Some((score, s));
            }
        }
    }
    best.map(|(_, s)| s)
}

fn link_named_weapon_models(idx: &mut WorkbenchIndex) {
    // First upgrade any config-resolved weapon proxy stubs (e.g. 28-64 tri skeleton roots)
    // to their primary high-poly body component (frame/receiver/ball/blade).
    let existing_keys: Vec<(String, String)> = idx
        .weapon_models
        .iter()
        .map(|(k, v)| (k.clone(), v.clone()))
        .collect();
    for (model_key, stem_val) in existing_keys {
        if let Some(upgraded) = upgrade_weapon_proxy_stem(idx, &stem_val) {
            idx.weapon_models.insert(model_key, upgraded);
        }
    }
    for c in WEAPONS {
        let existing = idx.weapon_models.get(c.model);
        if existing.is_some_and(|s| {
            idx.by_stem.contains_key(s)
                || u64::from_str_radix(s.trim_start_matches("0x"), 16)
                    .ok()
                    .is_some_and(|h| idx.by_hash.contains_key(&h))
        }) {
            continue;
        }
        let display = c.display_name.to_ascii_lowercase();
        let tokens = display
            .split(|c: char| !c.is_ascii_alphanumeric())
            .filter(|s| !s.is_empty())
            .collect::<Vec<_>>();
        let mut keys = vec![c.model.to_ascii_lowercase(), tokens.concat()];
        // Common descriptive catalog labels differ from the resource's noun.
        match tokens.concat().as_str() {
            "flashgrenade" => keys.push("flashbang".into()),
            "fraggrenade" => keys.push("grenade".into()),
            "flashlight" => keys.push("torch".into()),
            "brassknuckles" => keys.push("knuckle".into()),
            "coilshocker" => keys.push("shocker".into()),
            "metaldetector" => keys.push("detector".into()),
            "aluminumbat" => keys.push("baseballbat".into()),
            "binocularshightech" => keys.push("binoculars".into()),
            "minifootball" => keys.push("football".into()),
            "miniputter" => keys.push("putter".into()),
            _ => {}
        }
        if let Some(s) = existing {
            keys.push(s.to_ascii_lowercase());
        }
        // Join adjacent display tokens too ("Vom Feuer" -> "vomfeuer").
        // Never let numeric variant labels match magazine/attachment suffixes.
        for start in 0..tokens.len() {
            for end in (start + 1..=tokens.len()).rev() {
                let key = tokens[start..end].concat();
                if key.len() >= 3 && key.bytes().any(|b| b.is_ascii_alphabetic()) {
                    keys.push(key);
                }
            }
        }
        let candidates = idx
            .models
            .iter()
            .filter(|m| {
                m.hit.category == "weapons" && matches!(m.hit.ext.as_str(), "zdr" | "zdd" | "zft")
            })
            .filter_map(|m| {
                let name = stem(&m.hit.name);
                if !weapon_class_matches(c, &name) {
                    return None;
                }
                let rank = keys
                    .iter()
                    .enumerate()
                    .filter_map(|(i, k)| weapon_match_rank(k, &name).map(|r| (r, i)))
                    .min()?;
                let is_hi = name.ends_with("_hi") || name.ends_with("+hi");
                let is_low_lod = !is_hi && crate::v4::is_lod_variant(&m.hit.name);
                let body_pri = weapon_body_role_priority(&name);
                let component = name
                    .split('_')
                    .skip(3)
                    .any(|s| {
                        s != "hi"
                            && s.bytes().any(|b| b.is_ascii_alphabetic())
                            && !s.starts_with("lod")
                    });
                // Tier 0: primary modular body component (frame/receiver/ball/blade) OR substantial monolithic mesh.
                // Tier 1: monolithic root (even if small in unit fixtures without body parts).
                // Tier 2: non-body attachment/slide component.
                let role_tier = if let Some(pri) = body_pri {
                    pri
                } else if !component {
                    WEAPON_BODY_ROLES.len()
                } else {
                    WEAPON_BODY_ROLES.len() + 1
                };
                // Prefer high-detail body parts or monolithic meshes over tiny proxy stubs,
                // while still letting monolithic roots beat non-body attachments when no body part exists.
                let is_tiny_stub = !component && m.hit.size < 48_000;
                let has_body = body_pri.is_some();
                let stub_penalty = is_tiny_stub && !has_body;
                Some((
                    (
                        is_low_lod,
                        !has_body && component,
                        stub_penalty,
                        role_tier,
                        !is_hi,
                        !weapon_is_default_variant(&name),
                        rank,
                        std::cmp::Reverse(m.hit.size),
                    ),
                    name,
                ))
            })
            .collect::<Vec<_>>();
        if let Some((score, name)) = candidates.iter().min_by(|a, b| a.0.cmp(&b.0)) {
            let chosen = if !candidates
                .iter()
                .any(|(other, stem)| other == score && stem != name)
            {
                Some(name.clone())
            } else {
                // On exact tie, pick deterministic lexicographically smallest primary _hi stem.
                candidates
                    .iter()
                    .filter(|(other, _)| other == score)
                    .map(|(_, s)| s.clone())
                    .min()
            };
            if let Some(mut stem_pick) = chosen {
                if let Some(upgraded) = upgrade_weapon_proxy_stem(idx, &stem_pick) {
                    stem_pick = upgraded;
                }
                idx.weapon_models.insert(c.model.into(), stem_pick);
            }
        }
    }
}
fn collect_roots(path: &Path, out: &mut Vec<PathBuf>) -> Result<(), String> {
    for e in fs::read_dir(path).map_err(|e| e.to_string())? {
        let e = e.map_err(|e| e.to_string())?;
        let p = e.path();
        let n = e.file_name().to_string_lossy().to_ascii_lowercase();
        if p.is_file() && n.ends_with(".rpf") && !n.contains("bvh") {
            out.push(p);
        }
    }
    // DLC roots live under pack/<pack name>/*.rpf; do not scan texture stores.
    let pack = path.join("pack");
    if pack.is_dir() {
        for dir in fs::read_dir(pack).map_err(|e| e.to_string())? {
            let dir = dir.map_err(|e| e.to_string())?;
            if dir.path().is_dir() {
                collect_roots(&dir.path(), out)?;
            }
        }
    }
    Ok(())
}
fn scan_archive(
    session: &v3::RpfSession,
    chain: &[String],
    configs: bool,
    models: bool,
    depth: usize,
    idx: &mut WorkbenchIndex,
    seen: &mut HashSet<(Vec<String>, usize)>,
) -> Result<(), String> {
    if depth > 24 {
        return Err(format!("archive nesting exceeds 24: {}", chain.join(" / ")));
    }
    let (archive, labels) = v3::open_chain(session, chain)?;
    scan_open_archive(
        session,
        &archive,
        chain,
        configs,
        models,
        depth,
        &v3::archive_label(&labels),
        idx,
        seen,
    )
}
#[allow(clippy::too_many_arguments)]
fn scan_open_archive(
    session: &v3::RpfSession,
    archive: &vicerpf_core::rpf::Archive,
    chain: &[String],
    configs: bool,
    models: bool,
    depth: usize,
    label: &str,
    idx: &mut WorkbenchIndex,
    seen: &mut HashSet<(Vec<String>, usize)>,
) -> Result<(), String> {
    if depth > 24 {
        return Err(format!("archive nesting exceeds 24: {}", chain.join(" / ")));
    }
    for (i, e) in archive.entries.iter().enumerate() {
        let (_, ext, name) = v3::entry_names(&session.exe, vise_vicerpf::nameset::bundled(), e);
        let lower = name.to_ascii_lowercase();
        if e.ty == Some(0) && archive.is_archive(e) {
            let relevant = models
                || lower.contains("vehicl")
                || lower.contains("_mods")
                || lower.contains("weapon")
                || lower.contains("metaped");
            if configs
                || relevant
                || depth == 0 && (lower.contains("common") || lower.contains("data"))
            {
                let mut child = chain.to_vec();
                child.push(name.clone());
                let nested = archive
                    .nested(&session.exe, e, &name)
                    .map_err(|e| format!("{}: {e:#}", child.join(" / ")))?;
                scan_open_archive(
                    session,
                    &nested,
                    &child,
                    configs
                        || lower == "common.rpf"
                        || lower == "data.rpf"
                        || lower.contains("weapon_metadata")
                        || lower.contains("vehicle_metadata"),
                    relevant,
                    depth + 1,
                    &format!(
                        "{label} / {}",
                        name.rsplit(['/', '\\']).next().unwrap_or(&name)
                    ),
                    idx,
                    seen,
                )?;
            }
        } else if models
            && matches!(ext.as_str(), "zft" | "zdr" | "zdd")
            && seen.insert((chain.to_vec(), i))
        {
            let category = if label.contains("weapon") {
                "weapons"
            } else if label.contains("metaped") {
                "peds"
            } else {
                "vehicles"
            };
            idx.models.push(ModelRef {
                hash: e.name,
                hit: v3::IndexedModel {
                    name,
                    ext,
                    category: category.into(),
                    archive_label: label.to_string(),
                    archive_chain: chain.to_vec(),
                    entry_index: i,
                    size: e.size,
                },
            });
        } else if configs
            && (matches!(
                ext.as_str(),
                "meta" | "xml" | "ymt" | "zmt" | "ztyp" | "zmap"
            ) || [".meta", ".xml", ".ymt", ".zmt", ".ztyp", ".zmap"]
                .iter()
                .any(|x| lower.ends_with(x)))
        {
            let g = guide(&format!("{label}/{name}"));
            idx.configs.push(GameConfigSummaryDto {
                name,
                category: g.category,
                archive_chain: chain.to_vec(),
                entry_index: i,
                archive_label: label.to_string(),
                size: e.size,
                format: "PSO / XML / RBF".into(),
                summary: g.summary,
                interacts_with: g.interacts_with,
            });
        }
    }
    Ok(())
}
// Inventory/component metadata includes thousands of unrelated records. A
// record cannot link a verified entity without containing its key or name.
// Filter those records before allocating their much larger XML representation.
fn mentions_catalog(bytes: &[u8]) -> bool {
    struct Keys {
        words: HashSet<u32>,
        wide: HashSet<u64>,
        word_low: Vec<bool>,
        wide_low: Vec<bool>,
        names: HashSet<&'static str>,
    }
    static KEYS: std::sync::OnceLock<Keys> = std::sync::OnceLock::new();
    let keys = KEYS.get_or_init(|| {
        let mut words = HashSet::new();
        let mut wide = HashSet::new();
        let mut names = HashSet::new();
        for c in VEHICLES {
            words.insert(vise_hash::joaat32(c.model));
            words.insert(vise_hash::joaat32_bytes(
                c.model.to_ascii_uppercase().as_bytes(),
            ));
            wide.insert(c.hash64);
            names.insert(c.model);
        }
        for c in WEAPONS {
            if let Some(h) = c
                .model
                .strip_prefix("weapon_key_")
                .and_then(|s| u32::from_str_radix(s, 16).ok())
            {
                words.insert(h);
            }
        }
        let mut word_low = vec![false; 65536];
        let mut wide_low = vec![false; 65536];
        for h in &words {
            word_low[*h as u16 as usize] = true;
        }
        for h in &wide {
            wide_low[*h as u16 as usize] = true;
        }
        Keys {
            words,
            wide,
            names,
            word_low,
            wide_low,
        }
    });
    std::str::from_utf8(bytes).is_ok_and(|s| s.trim_start().starts_with('<'))
        || bytes.windows(4).any(|b| {
            keys.word_low[u16::from_le_bytes([b[0], b[1]]) as usize]
                && keys
                    .words
                    .contains(&u32::from_le_bytes(b.try_into().expect("four bytes")))
        })
        || bytes.windows(8).any(|b| {
            keys.wide_low[u16::from_le_bytes([b[0], b[1]]) as usize]
                && keys
                    .wide
                    .contains(&u64::from_le_bytes(b.try_into().expect("eight bytes")))
        })
        || bytes
            .split(|b| !b.is_ascii_alphanumeric() && *b != b'_')
            .any(|s| std::str::from_utf8(s).is_ok_and(|s| keys.names.contains(s)))
}

fn link_configs(session: &v3::RpfSession, idx: &mut WorkbenchIndex) -> Result<(), String> {
    let mut vehicle_keys: HashMap<String, String> = VEHICLES
        .iter()
        .map(|c| (c.model.to_string(), c.model.to_string()))
        .collect();
    let base_identities = vehicle_identity_models(&vehicle_keys);
    let mut docs = Vec::new();
    let mut held: Option<(Vec<String>, vicerpf_core::rpf::Archive)> = None;
    for (_number, cfg) in idx.configs.iter().enumerate() {
        #[cfg(test)]
        if _number % 500 == 0 {
            eprintln!(
                "v5_workbench: config links {}/{}",
                _number,
                idx.configs.len()
            );
        }
        let n = format!("{}/{}", cfg.archive_label, cfg.name).to_ascii_lowercase();
        let core_vehicle = [
            "handling",
            "vehicles.meta",
            "carcols",
            "carvariation",
            "vehicle_damage",
            "vehiclepoints",
        ]
        .iter()
        .any(|k| n.contains(k));
        let core_weapon = ["weapons.meta", "weaponcomponents", "weapon_surface"]
            .iter()
            .any(|k| n.contains(k));
        if !core_vehicle && !core_weapon {
            continue;
        }
        if cfg.size > 4 * 1024 * 1024 {
            continue;
        }
        let decoded = (|| {
            if held
                .as_ref()
                .is_none_or(|(chain, _)| chain != &cfg.archive_chain)
            {
                held = Some((
                    cfg.archive_chain.clone(),
                    v3::open_chain(session, &cfg.archive_chain)?.0,
                ));
            }
            let archive = &held.as_ref().ok_or("config archive missing")?.1;
            let entry = archive
                .entries
                .get(cfg.entry_index)
                .ok_or("config entry missing")?;
            let (_, ext, name) =
                v3::entry_names(&session.exe, vise_vicerpf::nameset::bundled(), entry);
            let bytes = archive
                .read(&session.exe, entry)
                .map_err(|e| format!("{e:#}"))?;
            if !n.contains("handling") && !n.contains("vehicles.meta") && !mentions_catalog(&bytes)
            {
                return Ok(None);
            }
            decode_config_document(&name, &ext, &bytes, entry.virt).map(Some)
        })();
        let doc = match decoded {
            Ok(Some(doc)) => doc,
            Ok(None) => continue,
            Err(err) => {
                idx.config_decode_errors
                    .push(format!("{}: {err}", cfg.name));
                continue;
            }
        };
        if !doc.text.trim_start().starts_with('<') {
            continue;
        }
        let parsed = match Document::parse(&doc.text) {
            Ok(doc) => doc,
            Err(err) => {
                idx.config_decode_errors
                    .push(format!("{}: {err}", cfg.name));
                continue;
            }
        };
        if n.contains("vehicle") {
            for item in item_nodes(&parsed) {
                let mut model_val: Option<String> = None;
                let mut handling_val: Option<String> = None;
                for x in item.children().filter(|x| x.is_element()) {
                    let tag = schema_name(x.tag_name().name());
                    if tag.eq_ignore_ascii_case("modelname") {
                        model_val = Some(scalar(x).to_ascii_lowercase());
                    } else if tag.eq_ignore_ascii_case("handlingid") {
                        handling_val = Some(scalar(x).to_ascii_lowercase());
                    }
                }
                if let (Some(model), Some(handling)) = (model_val, handling_val) {
                    if vehicle_keys.contains_key(&model) {
                        vehicle_keys.insert(model, handling);
                    }
                }
            }
        }
        if n.contains("weapon") {
            resolve_weapon_models(&parsed, &mut idx.weapon_models);
        }
        if n.contains("handling") {
            docs.push((cfg, doc.text));
        } else if ["vehicle", "carcols", "carvariation"]
            .iter()
            .any(|k| n.contains(k))
        {
            link_vehicle_document(
                cfg,
                &parsed,
                &doc.text,
                &base_identities,
                &mut idx.vehicle_configs,
            );
        }
    }
    let identity_models = vehicle_identity_models(&vehicle_keys);
    for (cfg, xml) in docs {
        let parsed = Document::parse(&xml).map_err(|e| e.to_string())?;
        link_vehicle_document(
            cfg,
            &parsed,
            &xml,
            &identity_models,
            &mut idx.vehicle_configs,
        );
    }
    for config in &mut idx.configs {
        if idx
            .config_decode_errors
            .iter()
            .any(|e| e.starts_with(&format!("{}:", config.name)))
        {
            config.format = "Decoder unavailable".into();
        }
    }
    Ok(())
}
fn vehicle_identity_models(vehicle_keys: &HashMap<String, String>) -> HashMap<String, Vec<String>> {
    let mut identity_models: HashMap<String, Vec<String>> = HashMap::new();
    for (model, handling) in vehicle_keys {
        let c = VEHICLES
            .iter()
            .find(|c| c.model == model)
            .expect("catalog vehicle");
        for key in [
            model.clone(),
            handling.clone(),
            format!("0x{:08x}", vise_hash::joaat32(model)),
            format!("0x{:08x}", vise_hash::joaat32(handling)),
            format!(
                "0x{:08x}",
                vise_hash::joaat32_bytes(model.to_ascii_uppercase().as_bytes())
            ),
            format!(
                "0x{:08x}",
                vise_hash::joaat32_bytes(handling.to_ascii_uppercase().as_bytes())
            ),
            format!("0x{:016x}", c.hash64),
        ] {
            let list = identity_models.entry(key).or_default();
            if !list.contains(model) {
                list.push(model.clone());
            }
        }
    }
    identity_models
}

fn link_vehicle_document(
    cfg: &GameConfigSummaryDto,
    parsed: &Document<'_>,
    xml: &str,
    identity_models: &HashMap<String, Vec<String>>,
    out: &mut HashMap<String, Vec<VehicleConfigDto>>,
) {
    let g = guide(&format!("{}/{}", cfg.archive_label, cfg.name));
    let keyed = keyed_items(parsed);
    let item_keys: HashMap<_, _> = keyed
        .iter()
        .map(|(n, k)| (n.range().start, k.clone()))
        .collect();
    for (item, key) in keyed {
        let mut identity: HashSet<String> = item
            .descendants()
            .filter(|x| {
                x.is_element() && owned_by(item, *x) && !x.children().any(|c| c.is_element())
            })
            .map(|x| scalar(x).to_ascii_lowercase())
            .collect();
        for n in item
            .descendants()
            .filter(|n| n.is_element() && owned_by(item, *n) && n.has_attribute("hex"))
        {
            if let Some(h) = hex_u64(scalar(n)) {
                identity.insert(format!("0x{h:016x}"));
            }
        }
        if let Some(k) = item.attribute("key") {
            identity.insert(k.to_ascii_lowercase());
        }
        let mut matched = HashSet::new();
        for value in &identity {
            if let Some(models) = identity_models.get(value) {
                matched.extend(models.iter().cloned());
            }
        }
        for model in matched {
            for target in item.descendants().filter(|n| {
                *n == item || n.is_element() && schema_name(n.tag_name().name()) == "Item"
            }) {
                let fields: Vec<_> = field_locations(target, xml)
                    .into_iter()
                    .map(|f| f.dto)
                    .collect();
                if target != item
                    && !fields
                        .iter()
                        .any(|f| field_guide(f.key.rsplit('/').next().unwrap_or(&f.key)).is_some())
                {
                    continue;
                }
                let entry_key = item_keys
                    .get(&target.range().start)
                    .cloned()
                    .unwrap_or_else(|| key.clone());
                let configs = out.entry(model.clone()).or_default();
                if configs.len() >= 8
                    || configs.iter().any(|c| {
                        c.archive_chain == cfg.archive_chain
                            && c.entry_index == cfg.entry_index
                            && c.entry_key == entry_key
                    })
                {
                    continue;
                }
                let fields: Vec<_> = fields.into_iter().take(60).collect();
                configs.push(VehicleConfigDto {
                    id: format!(
                        "{}:{}:{}:{}",
                        cfg.archive_label, cfg.name, cfg.entry_index, entry_key
                    ),
                    title: g.title.clone(),
                    file_name: cfg.name.clone(),
                    archive_chain: cfg.archive_chain.clone(),
                    entry_index: cfg.entry_index,
                    summary: g.summary.clone(),
                    interacts_with: g.interacts_with.clone(),
                    entry_key,
                    fields,
                });
            }
        }
    }
}

fn weapon_key(s: &str) -> Option<String> {
    let hash = if let Some(h) = s.strip_prefix("0x").or_else(|| s.strip_prefix("_0x")) {
        u32::from_str_radix(h, 16).ok()
    } else {
        s.parse::<u32>()
            .ok()
            .or_else(|| Some(vise_hash::joaat32(s)))
    }?;
    let key = format!("weapon_key_{hash:08x}");
    WEAPONS.iter().any(|c| c.model == key).then_some(key)
}
fn hex_u64(s: &str) -> Option<u64> {
    if s.len() != 16 {
        return None;
    }
    let mut b = [0u8; 8];
    for (i, v) in b.iter_mut().enumerate() {
        *v = u8::from_str_radix(&s[i * 2..i * 2 + 2], 16).ok()?;
    }
    Some(u64::from_le_bytes(b))
}
fn owned_by(item: Node<'_, '_>, n: Node<'_, '_>) -> bool {
    n == item
        || !n.ancestors().skip(1).take_while(|a| *a != item).any(|a| {
            a.is_element() && (schema_name(a.tag_name().name()) == "Item" || a.has_attribute("key"))
        }) && schema_name(n.tag_name().name()) != "Item"
}

fn resolve_weapon_models(doc: &Document<'_>, out: &mut HashMap<String, String>) {
    // Only establish links explicitly present in the user's config; display-name
    // similarity is not proof of a weapon-to-drawable mapping.
    for item in item_nodes(doc) {
        let mut key = item.attribute("key").and_then(weapon_key);
        let mut model = None;
        for n in item
            .descendants()
            .filter(|n| n.is_element() && owned_by(item, *n))
        {
            match schema_name(n.tag_name().name())
                .to_ascii_lowercase()
                .as_str()
            {
                "model" | "modelname" | "modelhash" => {
                    let s = scalar(n);
                    if !s.is_empty() {
                        model = Some(if n.has_attribute("hex") {
                            hex_u64(s)
                                .map(|h| format!("0x{h:016x}"))
                                .unwrap_or_else(|| s.into())
                        } else {
                            stem(s)
                        });
                    }
                }
                "name" | "weaponkey" | "weaponhash" | "hash" => {
                    if let Some(k) = weapon_key(scalar(n)) {
                        key = Some(k);
                    }
                }
                _ => {}
            }
        }
        if let (Some(key), Some(model)) = (key, model) {
            if WEAPONS.iter().any(|c| c.model == key) {
                out.insert(key, model);
            }
        }
    }
}

fn list_vehicles(
    state: &StudioState,
    class_id: Option<&str>,
    query: Option<&str>,
    offset: usize,
    limit: usize,
) -> Result<VehicleCatalogPage, String> {
    let idx = cached_index(state)?;
    let q = query.unwrap_or("").trim().to_ascii_lowercase();
    let mut items: Vec<_> = VEHICLES
        .iter()
        .filter(|c| {
            class_id.is_none_or(|id| id.is_empty() || id == "all" || id == c.class_id)
                && matches(c, &q)
        })
        .map(|c| VehicleCatalogDto {
            entity: entity(c, &idx),
            hash64: format!("0x{:016x}", c.hash64),
            mod_part_count: idx.parts.get(c.model).map_or(0, Vec::len),
            has_handling: idx.vehicle_configs.get(c.model).is_some_and(|cs| {
                cs.iter()
                    .any(|c| c.file_name.to_ascii_lowercase().contains("handling"))
            }),
        })
        .collect();
    items.sort_by(|a, b| {
        b.entity
            .found_in_game
            .cmp(&a.entity.found_in_game)
            .then_with(|| {
                a.entity
                    .display_name
                    .to_ascii_lowercase()
                    .cmp(&b.entity.display_name.to_ascii_lowercase())
            })
    });
    let total = items.len();
    let limit = limit.clamp(1, 500);
    Ok(VehicleCatalogPage {
        total,
        offset,
        limit,
        classes: classes(VEHICLES),
        items: items.into_iter().skip(offset).take(limit).collect(),
    })
}
#[tauri::command]
pub async fn studio_list_vehicles(
    class_id: Option<String>,
    query: Option<String>,
    offset: usize,
    limit: usize,
    state: tauri::State<'_, StudioState>,
) -> Result<VehicleCatalogPage, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        list_vehicles(&state, class_id.as_deref(), query.as_deref(), offset, limit)
    })
    .await
    .map_err(|e| e.to_string())?
}
#[tauri::command]
pub async fn studio_list_named_entities(
    category: String,
    query: Option<String>,
    offset: usize,
    limit: usize,
    state: tauri::State<'_, StudioState>,
) -> Result<NamedEntityPage, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        list_named(&state, &category, query.as_deref(), offset, limit)
    })
    .await
    .map_err(|e| e.to_string())?
}
fn list_named(
    state: &StudioState,
    category: &str,
    query: Option<&str>,
    offset: usize,
    limit: usize,
) -> Result<NamedEntityPage, String> {
    let entries = match category {
        "weapons" => WEAPONS,
        "peds" => PEDS,
        _ => return Err("category must be weapons or peds".into()),
    };
    let idx = cached_index(state)?;
    let q = query.unwrap_or("").trim().to_ascii_lowercase();
    let mut items: Vec<_> = entries
        .iter()
        .filter(|c| {
            matches(c, &q)
                || idx
                    .weapon_models
                    .get(c.model)
                    .is_some_and(|m| m.contains(&q))
        })
        .map(|c| entity(c, &idx))
        .collect();
    items.sort_by(|a, b| {
        b.found_in_game.cmp(&a.found_in_game).then_with(|| {
            a.display_name
                .to_ascii_lowercase()
                .cmp(&b.display_name.to_ascii_lowercase())
        })
    });
    let total = items.len();
    let limit = limit.clamp(1, 500);
    Ok(NamedEntityPage {
        total,
        offset,
        limit,
        classes: classes(entries),
        items: items.into_iter().skip(offset).take(limit).collect(),
    })
}
fn socket_candidates(name: &str) -> (&'static str, &'static [&'static str]) {
    let n = name.to_ascii_lowercase();
    if n.contains("bumper_f") {
        ("Front Bumper", &["bumper_f"])
    } else if n.contains("bumper_r") {
        ("Rear Bumper", &["bumper_r"])
    } else if n.contains("bumper") {
        ("Bumper", &["bumper_f", "bumper_r"])
    } else if n.contains("spoiler") || n.contains("wing") {
        ("Spoiler", &["spoiler", "wing", "boot"])
    } else if n.contains("bonnet") || n.contains("hood") {
        ("Bonnet", &["bonnet", "hood"])
    } else if n.contains("boot") {
        ("Boot", &["boot"])
    } else if n.contains("exhaust") {
        ("Exhaust", &["exhaust", "exhaust_2"])
    } else if n.contains("wheel") {
        ("Wheel", &["wheel_lf", "wheel_rf", "wheel_lr", "wheel_rr"])
    } else if n.contains("skirt") {
        ("Skirts", &["skirts", "skirt_l", "skirt_r"])
    } else if n.contains("roof") {
        ("Roof", &["roof"])
    } else {
        ("Body Part", &["chassis_dummy", "chassis"])
    }
}
fn inspect_vehicle(state: &StudioState, model: &str) -> Result<VehicleWorkbenchDto, String> {
    let c = VEHICLES
        .iter()
        .find(|c| c.model.eq_ignore_ascii_case(model))
        .ok_or_else(|| format!("Unknown vehicle {model}"))?;
    let idx = cached_index(state)?;
    let ent = entity(c, &idx);
    let entry_index = ent
        .entry_index
        .ok_or_else(|| format!("{} is not present in this game's model archives", c.model))?;
    let session = v3::session(state, &game(state)?)?;
    let (_, entry, bytes, _, name) = v3::read_entry(&session, &ent.archive_chain, entry_index)?;
    let ds = v3::decode_drawables(&bytes, entry.virt)?;
    let mut bones = crate::v4::bone_details(&ds);
    // v4 reports parent-local translations. Sockets must use model-space bind
    // positions, including every ancestor's rotation and nonuniform scale.
    let mut base = 0;
    for d in &ds {
        for (i, b) in d.bones.iter().enumerate() {
            let mut p = b.translation;
            let mut parent = b.parent;
            let mut visited = HashSet::new();
            visited.insert(i);
            while let Some(j) = parent {
                if !visited.insert(j) {
                    return Err("cycle in vehicle skeleton".into());
                }
                let a = d
                    .bones
                    .get(j)
                    .ok_or("vehicle skeleton parent out of bounds")?;
                for k in 0..3 {
                    p[k] *= a.scale[k];
                }
                p = quat_rotate(p, a.rotation);
                for k in 0..3 {
                    p[k] += a.translation[k];
                }
                parent = a.parent;
            }
            bones[base + i].pos = p;
        }
        base += d.bones.len();
    }
    let mut parts = Vec::new();
    for i in idx.parts.get(c.model).into_iter().flatten() {
        let h = &idx.models[*i].hit;
        let (slot, candidates) = socket_candidates(&h.name);
        let s = stem(&h.name);
        let socket = candidates
            .iter()
            .filter(|key| !key.starts_with("wheel_") || !s.contains("wheel_") || s.contains(**key))
            .find_map(|key| bones.iter().find(|b| b.name.eq_ignore_ascii_case(key)))
            .or_else(|| {
                bones
                    .iter()
                    .find(|b| b.name.eq_ignore_ascii_case("chassis_dummy"))
            })
            .or_else(|| {
                bones
                    .iter()
                    .find(|b| b.name.eq_ignore_ascii_case("chassis"))
            });
        parts.push(VehiclePartDto {
            id: format!("part_{}", parts.len()),
            name: h.name.clone(),
            label: humanize(s.trim_start_matches(&format!("{}_", c.model))),
            slot: slot.into(),
            attach_bone: socket.map(|b| b.name.clone()),
            attach_pos: socket.map(|b| b.pos),
            archive_chain: h.archive_chain.clone(),
            entry_index: h.entry_index,
            archive_label: h.archive_label.clone(),
            size: h.size,
        });
    }
    Ok(VehicleWorkbenchDto {
        model: c.model.into(),
        display_name: c.display_name.into(),
        class_id: c.class_id.into(),
        class_label: c.class_label.into(),
        archive_chain: ent.archive_chain,
        entry_index,
        entry_name: name,
        archive_label: ent.archive_label.unwrap_or_default(),
        parts,
        bones,
        submeshes: crate::v4::submesh_details(&ds, &bytes, entry.virt),
        configs: idx
            .vehicle_configs
            .get(c.model)
            .cloned()
            .unwrap_or_default(),
    })
}
#[tauri::command]
pub async fn studio_inspect_vehicle_workbench(
    model: String,
    state: tauri::State<'_, StudioState>,
) -> Result<VehicleWorkbenchDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || inspect_vehicle(&state, &model))
        .await
        .map_err(|e| e.to_string())?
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

// Preview and staging deliberately share this one transform implementation.
fn load_mesh(path: &Path, bytes: &[u8]) -> Result<(MeshBuffers, Vec<Submesh>), String> {
    if path
        .extension()
        .is_some_and(|x| x.eq_ignore_ascii_case("obj"))
    {
        let text = std::str::from_utf8(bytes).map_err(|e| e.to_string())?;
        vise_drawable::parse_obj_to_mesh::with_submeshes(
            text,
            path.file_stem()
                .and_then(|s| s.to_str())
                .unwrap_or("replacement"),
        )
        .map_err(|e| e.to_string())
    } else if path
        .extension()
        .is_some_and(|x| x.eq_ignore_ascii_case("glb"))
    {
        vise_gltf::import_glb::with_submeshes(bytes).map_err(|e| e.to_string())
    } else {
        Err("Replacement must be a local .glb or .obj file".into())
    }
}
fn rotate(mut p: [f32; 3], rotation: [f32; 3]) -> [f32; 3] {
    for axis in 0..3 {
        let (s, c) = rotation[axis].to_radians().sin_cos();
        let a = (axis + 1) % 3;
        let b = (axis + 2) % 3;
        let x = p[a];
        let y = p[b];
        p[a] = c * x - s * y;
        p[b] = s * x + c * y;
    }
    p
}
fn align_mesh(
    mesh: &mut MeshBuffers,
    donor: Option<([f32; 3], [f32; 3])>,
    auto_fit: bool,
    scale: [f32; 3],
    offset: [f32; 3],
    rotation_deg: [f32; 3],
) -> Result<(), String> {
    if mesh.positions.is_empty() {
        return Err("Replacement mesh has no vertices".into());
    }
    if scale
        .iter()
        .chain(offset.iter())
        .chain(rotation_deg.iter())
        .chain(mesh.positions.iter().flatten())
        .any(|x| !x.is_finite())
        || scale.contains(&0.0)
    {
        return Err("Transform and vertices must be finite, with nonzero scale".into());
    }
    let (min, max) = vise_gltf::aabb_of(&mesh.positions);
    let mut fit = 1.0;
    let mut translation = [0.0; 3];
    if auto_fit {
        let (dmin, dmax) =
            donor.ok_or("Auto-fit requires both donorArchiveChain and donorEntryIndex")?;
        if (0..3).any(|i| !dmin[i].is_finite() || !dmax[i].is_finite() || dmax[i] < dmin[i]) {
            return Err("Invalid donor bounds".into());
        }
        let longest = (0..3).map(|i| max[i] - min[i]).fold(0.0, f32::max);
        let target = (0..3).map(|i| dmax[i] - dmin[i]).fold(0.0, f32::max);
        if longest <= f32::EPSILON || target <= f32::EPSILON {
            return Err("Cannot fit degenerate mesh bounds".into());
        }
        fit = target / longest;
        for i in 0..2 {
            translation[i] = (dmin[i] + dmax[i]) * 0.5 - (min[i] + max[i]) * 0.5 * fit;
        }
        translation[2] = dmin[2] - min[2] * fit;
    }
    for p in &mut mesh.positions {
        for i in 0..3 {
            p[i] = (p[i] * fit + translation[i]) * scale[i];
        }
        *p = rotate(*p, rotation_deg);
        for i in 0..3 {
            p[i] += offset[i];
        }
    }
    for n in &mut mesh.normals {
        for i in 0..3 {
            n[i] /= scale[i];
        }
        *n = rotate(*n, rotation_deg);
        let len = n.iter().map(|x| x * x).sum::<f32>().sqrt();
        if len > 1e-20 {
            for x in n.iter_mut() {
                *x /= len;
            }
        }
    }
    if scale[0] * scale[1] * scale[2] < 0.0 {
        for t in mesh.indices.chunks_exact_mut(3) {
            t.swap(1, 2);
        }
    }
    if mesh
        .positions
        .iter()
        .flatten()
        .chain(mesh.normals.iter().flatten())
        .any(|x| !x.is_finite())
    {
        return Err("Transform overflow".into());
    }
    (mesh.aabb_min, mesh.aabb_max) = vise_gltf::aabb_of(&mesh.positions);
    Ok(())
}
fn donor_bounds(
    state: &StudioState,
    chain: &[String],
    entry_index: usize,
) -> Result<([f32; 3], [f32; 3]), String> {
    let session = v3::session(state, &game(state)?)?;
    let (_, entry, bytes, _, name) = v3::read_entry(&session, chain, entry_index)?;
    let ds = v3::decode_drawables(&bytes, entry.virt)?;
    let m = v3::mesh_from_drawables(&name, &ds)?;
    Ok((m.aabb_min, m.aabb_max))
}
#[tauri::command]
#[allow(clippy::too_many_arguments)]
pub async fn studio_preview_glb_vmesh1(
    glb_path: String,
    donor_archive_chain: Option<Vec<String>>,
    donor_entry_index: Option<usize>,
    auto_fit: bool,
    scale: [f32; 3],
    offset: [f32; 3],
    rotation_deg: [f32; 3],
    state: tauri::State<'_, StudioState>,
) -> Result<tauri::ipc::Response, String> {
    let state = state.inner().clone();
    let vmesh = tauri::async_runtime::spawn_blocking(move || {
        let bytes = fs::read(&glb_path).map_err(|e| e.to_string())?;
        let (mut mesh, groups) = load_mesh(Path::new(&glb_path), &bytes)?;
        let bounds = if auto_fit {
            Some(donor_bounds(
                &state,
                donor_archive_chain
                    .as_deref()
                    .ok_or("Auto-fit requires donorArchiveChain")?,
                donor_entry_index.ok_or("Auto-fit requires donorEntryIndex")?,
            )?)
        } else {
            None
        };
        align_mesh(&mut mesh, bounds, auto_fit, scale, offset, rotation_deg)?;
        mesh.to_vmesh1_bytes_with_submeshes(&groups)
            .map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())??;
    Ok(tauri::ipc::Response::new(vmesh))
}
struct TemporaryGlb(PathBuf);
impl Drop for TemporaryGlb {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}
fn temporary_glb(bytes: &[u8]) -> Result<TemporaryGlb, String> {
    use std::io::Write;
    static SEQ: AtomicU64 = AtomicU64::new(0);
    let path = std::env::temp_dir().join(format!(
        "vise-aligned-{}-{}-{}.glb",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map_err(|e| e.to_string())?
            .as_nanos(),
        SEQ.fetch_add(1, Ordering::Relaxed)
    ));
    let mut f = fs::OpenOptions::new()
        .create_new(true)
        .write(true)
        .open(&path)
        .map_err(|e| e.to_string())?;
    let temp = TemporaryGlb(path);
    let written = f.write_all(bytes);
    drop(f);
    written.map_err(|e| e.to_string())?;
    Ok(temp)
}

#[derive(Clone, Copy)]
struct Alignment {
    bounds: Option<([f32; 3], [f32; 3])>,
    scale: [f32; 3],
    offset: [f32; 3],
    rotation: [f32; 3],
}

fn replacement_glb(
    path: &Path,
    bytes: Vec<u8>,
    alignment: Alignment,
    donor: impl FnOnce() -> Result<Vec<u8>, String>,
) -> Result<Vec<u8>, String> {
    let Alignment {
        bounds,
        scale,
        offset,
        rotation,
    } = alignment;
    let round_trip = path
        .extension()
        .is_some_and(|x| x.eq_ignore_ascii_case("glb"))
        && vise_gltf::import_glb::is_donor(&bytes).map_err(|e| e.to_string())?;
    if round_trip
        && bounds.is_none()
        && scale == [1.; 3]
        && offset == [0.; 3]
        && rotation == [0.; 3]
    {
        return Ok(bytes);
    }
    let (mut mesh, _) = load_mesh(path, &bytes)?;
    align_mesh(&mut mesh, bounds, bounds.is_some(), scale, offset, rotation)?;
    if round_trip {
        return vise_gltf::import_glb::aligned_binary(&bytes, &mesh).map_err(|e| e.to_string());
    }
    // Only external inputs are triangulated for fit. Use the preview's
    // coordinate system and winding, including reflected user scales.
    if path
        .extension()
        .is_some_and(|x| x.eq_ignore_ascii_case("obj"))
    {
        for uv in &mut mesh.uvs {
            uv[1] = 1. - uv[1];
        }
    }
    let external = vise_gltf::export_glb(&mesh).map_err(|e| e.to_string())?;
    let triangles = modeledit::model_triangles(&external)
        .map_err(|e| format!("Cannot read replacement triangles: {e:#}"))?;
    modeledit::fit(&donor()?, &triangles)
        .map(|(glb, _, _)| glb)
        .map_err(|e| {
            format!(
                "Cannot fit external mesh: {e:#}. Choose an unskinned prop with enough independent \
                 triangles in one primitive, or simplify the input. For rigged models edit the \
                 original Studio donor GLB and keep all geometry, materials, bones and triangle counts."
            )
        })
}

#[tauri::command]
#[allow(clippy::too_many_arguments)]
pub async fn studio_stage_model_replace_aligned(
    archive_chain: Vec<String>,
    entry_index: usize,
    glb_path: String,
    auto_fit: bool,
    scale: [f32; 3],
    offset: [f32; 3],
    rotation_deg: [f32; 3],
    state: tauri::State<'_, StudioState>,
) -> Result<v3::StagedChangeDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let session = v3::session(&state, &game(&state)?)?;
        let bounds = if auto_fit {
            Some(donor_bounds(&state, &archive_chain, entry_index)?)
        } else {
            None
        };
        let bytes = fs::read(&glb_path).map_err(|e| e.to_string())?;
        let glb = replacement_glb(
            Path::new(&glb_path),
            bytes,
            Alignment {
                bounds,
                scale,
                offset,
                rotation: rotation_deg,
            },
            || {
                let (_, entry, data, _, name) =
                    v3::read_entry(&session, &archive_chain, entry_index)?;
                v3::glb_bytes(&name, &v3::decode_drawables(&data, entry.virt)?)
            },
        )?;
        let temp = temporary_glb(&glb)?;
        let mut staged = v3::stage_model(
            &session,
            &archive_chain,
            entry_index,
            &temp.0.display().to_string(),
        )?;
        staged.source = glb_path;
        v3::stage_push(&state, staged)
    })
    .await
    .map_err(|e| e.to_string())?
}

struct Guide {
    title: String,
    category: String,
    summary: String,
    interacts_with: Vec<String>,
    tips: Vec<String>,
}
fn guide(name: &str) -> Guide {
    let n = name.to_ascii_lowercase();
    let (title, category, summary, links) = if n.contains("handling") {
        ("Handling Physics","Vehicles & Physics","Defines vehicle weight, drag, steering, drive balance, braking, suspension and damage. In build 1.0.2.1 these properties can live in separate PSIN body, drive, suspension and damage structs.",vec!["vehicles.meta (handlingId link)","Vehicle physics engine","VISE Handling Mods"])
    } else if n.contains("carvariation") {
        ("Vehicle Variations","Vehicles & Appearance","Chooses vehicle paint combinations, liveries, extras and other factory appearance variations.",vec!["vehicles.meta (model identity)","carcols (paint and mod definitions)","Vehicle spawn system"])
    } else if n.contains("carcols") {
        ("Vehicle Colors & Mod Kits","Vehicles & Appearance","Defines paint palettes, lighting and modification kits used by vehicle variations and tuning parts.",vec!["carvariations","Vehicle mod-part drawables","Vehicle customization"])
    } else if n.contains("vehiclepoints") {
        ("Vehicle Navigation & Boarding", "Vehicles & AI", "Defines boarding and navigation points, authored meshes and agent-clearance overrides for this vehicle.", vec!["Vehicle models", "Ped boarding behavior", "Navigation mesh generation"])
    } else if n.contains("vehicle") {
        ("Vehicle Definitions","Vehicles & Physics","Connects vehicle models to handling definitions, layouts, audio and other vehicle metadata.",vec!["Handling definitions (handlingId)","Vehicle fragment models (.zft)","Vehicle audio and seating layouts"])
    } else if n.contains("weapon") {
        ("Weapon Configuration","Weapons & Combat","Controls weapon behavior, damage, recoil, projectile behavior, ammunition or attachment references, depending on the entries in this file.",vec!["Weapon inventory keys","Weapon drawable models and attachments","Projectile and combat systems"])
    } else if n.contains("timecycle") || n.contains("weather") {
        ("Weather & Lighting","World & Rendering","Controls time-of-day or weather-dependent atmosphere, lighting, exposure and color settings.",vec!["Weather controller","Timecycle modifiers","World rendering"])
    } else if n.contains("content") || n.contains("setup") {
        ("Content Registration","Content & Loading","Registers content packages, dependencies and loading instructions used when mounting game data.",vec!["RPF archive mounting","Package setup files","Resource streaming"])
    } else if n.ends_with(".zmap") {
        ("World Placements","World & Streaming","Places world entities with transforms, archetype references and streaming information.",vec!["Archetype definitions (.ztyp)","Drawable assets","World streaming"])
    } else if n.ends_with(".ztyp") {
        ("Archetype Definitions","World & Streaming","Defines reusable world archetypes, resource references and bounds used by placed entities.",vec!["World placements (.zmap)","Drawable dictionaries","World streaming"])
    } else if n.contains("ped") || n.contains("population") {
        ("Ped & Population Configuration","Peds & AI","Defines character or population data consumed by appearance, spawning or AI systems; inspect each entry's references before changing it.",vec!["Ped models and outfits","Population spawning","AI behavior"])
    } else if n.contains("audio") {
        (
            "Audio Configuration",
            "Audio",
            "Defines audio metadata or references used by game sound systems.",
            vec!["Audio banks", "Entity audio profiles", "Game audio engine"],
        )
    } else {
        ("Game Configuration","Game Data","Structured game data consumed by the system referenced by its root and entry names. Named fields are editable where scalar values are available; unresolved hashed fields retain their original identities.",vec!["Referenced game resources","RPF resource loading","Systems identified by this document's entries"])
    };
    Guide{title:title.into(),category:category.into(),summary:summary.into(),interacts_with:links.into_iter().map(str::to_string).collect(),tips:vec!["Change a few values at a time and compare behavior in game.".into(),"Suggested ranges are editor guidance, not verified engine limits.".into(),"Build 1.0.2.1 splits handling into multiple structs; classic GTA V field names are not universally present. Unknown hashes are not assigned speculative meanings.".into(),"Stage compiles through the original resource format before adding a change to your mod.".into()]}
}
fn list_configs(
    state: &StudioState,
    query: Option<&str>,
) -> Result<Vec<GameConfigSummaryDto>, String> {
    let idx = cached_index(state)?;
    let q = query.unwrap_or("").trim().to_ascii_lowercase();
    let mut configs: Vec<_> = idx
        .configs
        .iter()
        .filter(|c| {
            [&c.name, &c.category, &c.summary, &c.archive_label]
                .iter()
                .any(|s| s.to_ascii_lowercase().contains(&q))
        })
        .cloned()
        .collect();
    configs.sort_by(|a, b| {
        a.category
            .cmp(&b.category)
            .then_with(|| a.name.cmp(&b.name))
            .then_with(|| a.archive_chain.cmp(&b.archive_chain))
    });
    Ok(configs)
}
#[tauri::command]
pub async fn studio_list_game_configs(
    query: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<Vec<GameConfigSummaryDto>, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || list_configs(&state, query.as_deref()))
        .await
        .map_err(|e| e.to_string())?
}
fn humanize(name: &str) -> String {
    let name = name.trim_start_matches('@');
    let chars: Vec<char> = name.chars().collect();
    let mut out = String::new();
    for (i, c) in chars.iter().copied().enumerate() {
        if c == '_' || c == '/' {
            if !out.ends_with(' ') {
                out.push(' ');
            }
            continue;
        }
        if i > 0
            && c.is_uppercase()
            && (chars[i - 1].is_lowercase()
                || chars.get(i + 1).is_some_and(|x| x.is_lowercase())
                    && chars[i - 1].is_uppercase())
            && !out.ends_with(' ')
        {
            out.push(' ');
        }
        if out.is_empty() {
            out.extend(c.to_uppercase());
        } else {
            out.push(c);
        }
    }
    out
}
// These explanations describe the identified field's meaning, not a claim that
// every legacy name occurs in every VI schema. Never synthesize absent fields.
fn field_guide(key: &str) -> Option<(&'static str, &'static str, f64, f64, f64, &'static str)> {
    Some(match key {
        "fMass"=>("Vehicle Mass (kg)","Body & Weight",200.,12000.,10.,"Total mass in kilograms. Higher mass resists being pushed and increases collision momentum; acceleration and braking depend on the corresponding drive forces."),
        "fInitialDragCoeff"=>("Aerodynamic Drag","Body & Weight",0.,100.,0.1,"Air resistance coefficient. Increasing drag reduces high-speed acceleration and usually lowers the speed attainable with the same power."),
        "fSteeringLock"=>("Steering Lock","Steering",0.,90.,0.5,"Maximum steering angle. Higher values allow tighter low-speed turns and can make high-speed steering more abrupt; confirm the angular convention in this schema."),
        "fDriveBiasFront"=>("Front Drive Share","Drivetrain",0.,1.,0.01,"Front axle share of drive torque: 0 is rear-wheel drive, 1 is front-wheel drive, and intermediate values distribute power between axles."),
        "fBrakeForce"=>("Brake Force","Brakes",0.,10.,0.01,"Service brake strength. Higher values stop the vehicle more aggressively until tire grip or other braking limits dominate."),
        "fHandBrakeForce"=>("Handbrake Force","Brakes",0.,10.,0.01,"Parking or handbrake strength. Increasing it makes the affected wheels lock or break traction more readily during handbrake maneuvers."),
        "fSuspensionCompDamp"=>("Compression Damping","Suspension",0.,20.,0.05,"Resistance as the suspension compresses over bumps or under load. Too much can make impacts harsh and prevent the wheels following uneven ground."),
        "fSuspensionReboundDamp"=>("Rebound Damping","Suspension",0.,20.,0.05,"Resistance as suspension extends after compression. Increase to calm bouncing; excessive rebound can keep the suspension compressed over repeated bumps."),
        "fSuspensionUpperLimit"=>("Upper Suspension Travel","Suspension",-2.,2.,0.01,"Upper suspension travel limit relative to its reference position. Change with the lower limit and check wheel clearance and ground contact."),
        "fSuspensionLowerLimit"=>("Lower Suspension Travel","Suspension",-2.,2.,0.01,"Lower suspension travel limit. Together with the upper limit this defines available wheel travel; avoid reversing their order."),
        "fSuspensionRaise"=>("Suspension Ride Height","Suspension",-1.,1.,0.01,"Offsets the suspension reference height. Small changes alter ride height and clearance; verify wheel placement and ground contact with the vehicle model."),
        "fAntiRollBarForce"=>("Anti-Roll Strength","Suspension",0.,20.,0.05,"Resistance to unequal suspension travel across an axle. Higher strength reduces body roll but can reduce independent wheel compliance on uneven ground."),
        "fCollisionDamageMult"=>("Collision Damage Multiplier","Damage",0.,10.,0.05,"Scales damage received from impacts. Values above 1 increase damage, values below 1 reduce it; other collision and health rules still apply."),
        "fWeaponDamageMult"=>("Weapon Damage Multiplier","Damage",0.,10.,0.05,"Scales incoming weapon damage to this vehicle. It interacts with projectile damage and vehicle health rather than changing the weapon's own base damage."),
        "fDeformationDamageMult"=>("Deformation Multiplier","Damage",0.,10.,0.05,"Scales visible crash deformation. Higher values increase body distortion; the fragment model's deformation behavior determines the resulting shape."),
        "fEngineDamageMult"=>("Engine Damage Multiplier","Damage",0.,10.,0.05,"Scales engine damage from applicable impacts or attacks. Higher values can disable the powertrain sooner without necessarily increasing visible body deformation."),
        "Damage"=>("Base Damage","Weapon Damage",0.,10000.,1.,"Base weapon damage before hit-location, range, armor and target multipliers. Raising it changes combat balance and may affect both player and AI use."),
        "Force"=>("Impact Force","Weapon Damage",0.,10000.,1.,"Impulse applied by a hit or projectile. Higher force can push targets or props more strongly without directly changing their damage value."),
        "Speed"=>("Projectile Speed","Projectile",0.,10000.,1.,"Speed parameter used by this projectile or weapon definition. Faster projectiles reach a target sooner; trace or hitscan weapons may use different behavior."),
        "ClipSize"=>("Magazine Capacity","Ammunition",0.,1000.,1.,"Number of rounds available before reloading. Check ammunition and magazine attachment definitions for additional limits or overrides."),
        "TimeBetweenShots"=>("Shot Interval (s)","Fire Rate",0.001,10.,0.001,"Delay between shots, in seconds where this field follows the standard weapon convention. Smaller intervals increase the firing rate; animations may impose further timing limits."),
        "RecoilAccuracyMax"=>("Maximum Recoil Inaccuracy","Recoil & Accuracy",0.,100.,0.01,"Upper recoil-related inaccuracy limit during sustained fire. Higher values can allow more aim disturbance; recovery and recoil growth determine how quickly it is reached."),
        "WeaponRange"=>("Weapon Range","Range & Accuracy",0.,10000.,1.,"Distance limit for the weapon's effective trace or projectile behavior. Damage falloff, aiming and AI engagement ranges may be controlled separately."),
        "AccuracySpread"=>("Accuracy Spread","Recoil & Accuracy",0.,100.,0.01,"Baseline shot dispersion around the aim direction. Larger values generally spread shots farther apart; movement and recoil can add further inaccuracy."),
        _=>return None,
    })
}

// Resolve only exact, case-sensitive schema hashes documented for this build.
// Raw XML keeps the original tags so the existing writer sees unchanged shape.
fn schema_name(name: &str) -> &str {
    const NAMES: &[&str] = &[
        "Item",
        "Name",
        "name",
        "Id",
        "id",
        "modelName",
        "handlingName",
        "handlingId",
        "Model",
        "ModelName",
        "ModelHash",
        "Weapon",
        "WeaponKey",
        "WeaponHash",
        "Hash",
        "HandlingName",
        "HandlingId",
        "HandlingData",
        "fMass",
        "fInitialDragCoeff",
        "fSteeringLock",
        "fDriveBiasFront",
        "fBrakeForce",
        "fHandBrakeForce",
        "fSuspensionCompDamp",
        "fSuspensionReboundDamp",
        "fSuspensionUpperLimit",
        "fSuspensionLowerLimit",
        "fSuspensionRaise",
        "fAntiRollBarForce",
        "fCollisionDamageMult",
        "fWeaponDamageMult",
        "fDeformationDamageMult",
        "fEngineDamageMult",
        "Damage",
        "Force",
        "Speed",
        "ClipSize",
        "TimeBetweenShots",
        "RecoilAccuracyMax",
        "WeaponRange",
        "AccuracySpread",
        "CentreOfMassOffset",
        "InertiaMultiplier",
        "DownforceModifier",
    ];
    static DICT: std::sync::OnceLock<HashMap<u32, &'static str>> = std::sync::OnceLock::new();
    let dict = DICT.get_or_init(|| {
        NAMES
            .iter()
            .map(|n| (vise_hash::joaat32_bytes(n.as_bytes()), *n))
            .collect()
    });
    name.strip_prefix("_0x")
        .and_then(|s| u32::from_str_radix(s, 16).ok())
        .and_then(|h| dict.get(&h).copied())
        .unwrap_or(name)
}

fn scalar<'a, 'i>(n: Node<'a, 'i>) -> &'a str {
    n.attribute("value")
        .or_else(|| n.text())
        .unwrap_or("")
        .trim()
}
fn item_nodes<'a, 'i>(doc: &'a Document<'i>) -> Vec<Node<'a, 'i>> {
    let nodes: Vec<_> = doc
        .descendants()
        .filter(|n| {
            n.is_element()
                && (schema_name(n.tag_name().name()).eq_ignore_ascii_case("Item")
                    || n.has_attribute("key") && n.children().any(|c| c.is_element()))
        })
        .collect();
    if nodes.is_empty() {
        vec![doc.root_element()]
    } else {
        nodes
    }
}
fn base_item_key(n: Node<'_, '_>) -> String {
    if let Some(k) = n
        .attribute("key")
        .or_else(|| n.attribute("name"))
        .filter(|s| !s.is_empty())
    {
        return k.into();
    }
    for key in [
        "handlingName",
        "HandlingName",
        "modelName",
        "ModelName",
        "Name",
        "name",
        "Id",
        "id",
        "handlingId",
    ] {
        if let Some(c) = n
            .children()
            .find(|c| c.is_element() && schema_name(c.tag_name().name()) == key)
        {
            if !scalar(c).is_empty() {
                return scalar(c).into();
            }
        }
    }
    format!("item_{}", n.range().start)
}
fn keyed_items<'a, 'i>(doc: &'a Document<'i>) -> Vec<(Node<'a, 'i>, String)> {
    let items: Vec<_> = item_nodes(doc)
        .into_iter()
        .map(|n| (n, base_item_key(n)))
        .collect();
    let mut counts = HashMap::new();
    for (_, key) in &items {
        *counts.entry(key.clone()).or_insert(0usize) += 1;
    }
    items
        .into_iter()
        .map(|(n, key)| {
            let key = if counts[&key] > 1 {
                format!("{key}@{}", n.range().start)
            } else {
                key
            };
            (n, key)
        })
        .collect()
}
struct FieldLocation {
    rbf_prefix: Option<&'static str>,
    dto: ConfigFieldDto,
    range: std::ops::Range<usize>,
}
fn path_segment(n: Node<'_, '_>) -> String {
    let name = schema_name(n.tag_name().name());
    let count = n.parent().map_or(1, |p| {
        p.children()
            .filter(|c| c.is_element() && schema_name(c.tag_name().name()) == name)
            .count()
    });
    if count > 1 {
        format!(
            "{name}[{}]",
            n.prev_siblings()
                .skip(1)
                .filter(|c| c.is_element() && schema_name(c.tag_name().name()) == name)
                .count()
        )
    } else {
        name.into()
    }
}
fn relative_key(item: Node<'_, '_>, node: Node<'_, '_>) -> String {
    let mut parts = Vec::new();
    let mut cursor = Some(node);
    while let Some(n) = cursor {
        if n == item {
            break;
        }
        parts.push(path_segment(n));
        cursor = n.parent();
    }
    parts.reverse();
    parts.join("/")
}
fn infer_field(key: String, name: &str, text: &str, hint: Option<&str>) -> ConfigFieldDto {
    let curated = field_guide(name);
    let lower = name.to_ascii_lowercase();
    let hint = hint.unwrap_or("").to_ascii_lowercase();
    let identifier = lower.contains("name")
        || lower.ends_with("id")
        || lower.contains("hash")
        || lower.contains("flags")
        || hint.contains("string")
        || hint.contains("hash")
        || hint.contains("enum");
    let float = hint.contains("float")
        || hint == "f32"
        || hint == "f64"
        || name.starts_with('f') && name.chars().nth(1).is_some_and(|c| c.is_uppercase())
        || curated.is_some() && name != "ClipSize";
    let (kind, value) = if !identifier
        && (matches!(text, "true" | "false") || hint == "bool" && matches!(text, "0" | "1"))
    {
        ("bool", json!(text == "true" || text == "1"))
    } else if !identifier && !float && text.parse::<i64>().is_ok() {
        ("int", json!(text.parse::<i64>().unwrap()))
    } else if !identifier && !float && text.parse::<u64>().is_ok() {
        ("int", json!(text.parse::<u64>().unwrap()))
    } else if !identifier && text.parse::<f64>().is_ok_and(|v| v.is_finite()) {
        ("float", json!(text.parse::<f64>().unwrap()))
    } else {
        ("string", json!(text))
    };
    let (label, group, min, max, step, description) = if let Some((
        label,
        group,
        min,
        max,
        step,
        description,
    )) = curated
    {
        (
            label.to_string(),
            group.to_string(),
            Some(min),
            Some(max),
            Some(step),
            description.to_string(),
        )
    } else {
        let numeric = kind == "float" || kind == "int";
        let group = if lower.contains("damage") {
            "Damage"
        } else if lower.contains("suspension") {
            "Suspension"
        } else if lower.contains("drive") || lower.contains("gear") {
            "Drivetrain"
        } else if lower.contains("brake") {
            "Brakes"
        } else if lower.contains("traction") {
            "Traction"
        } else if lower.contains("recoil") || lower.contains("accuracy") {
            "Recoil & Accuracy"
        } else if lower.contains("color") || lower.contains("colour") {
            "Appearance"
        } else {
            "General"
        };
        let description = if name.starts_with("_0x") {
            format!("Unresolved schema field {name}. Its engine meaning is unknown; preserve its type and compare against a known entry before changing it.")
        } else if kind == "bool" {
            format!("Enables or disables {} for this entry. Referenced systems may also apply their own conditions.",humanize(name).to_ascii_lowercase())
        } else if kind == "string" {
            format!("Text, identifier or resource reference for {}. Preserve case and verify referenced resources exist; numeric-looking identifiers remain text.",humanize(name).to_ascii_lowercase())
        } else {
            format!("Numeric parameter {} from this file's schema. Units and engine limits are not verified; compare related entries and make small changes.",humanize(name))
        };
        (
            humanize(name),
            group.into(),
            None,
            None,
            if numeric {
                Some(if kind == "int" { 1.0 } else { 0.01 })
            } else {
                None
            },
            description,
        )
    };
    ConfigFieldDto {
        key,
        label,
        group,
        kind: kind.into(),
        value,
        min,
        max,
        step,
        description,
    }
}
fn attribute_location(
    key: String,
    name: &str,
    attr: vise_vicerpf::roxmltree::Attribute<'_, '_>,
    hint: Option<&str>,
    rbf: bool,
) -> FieldLocation {
    let range = attr.range_value();
    let mut rbf_prefix = None;
    let mut dto = infer_field(key, name, attr.value(), hint);
    if rbf {
        // Unmarked RBF attributes (including numeric-looking strings) are text.
        let (prefix, value) = vise_vicerpf::rbf::typed_value(attr.value()).unwrap_or(("", attr.value()));
        rbf_prefix = Some(prefix);
        let (kind, parsed) = match prefix {
            "float:" => ("float", value.parse::<f64>().ok().filter(|v| v.is_finite()).map(|v| json!(v))),
            "int:" => ("int", value.parse::<i64>().ok().map(|v| json!(v))),
            "bool:" => ("bool", value.parse::<bool>().ok().map(|v| json!(v))),
            _ => ("string", None),
        };
        if let Some(value) = parsed {
            dto.kind = kind.into();
            dto.value = value;
        } else {
            dto.kind = "string".into();
            dto.value = json!(value);
        }
    }
    FieldLocation { dto, range, rbf_prefix }
}

fn field_locations(item: Node<'_, '_>, xml: &str) -> Vec<FieldLocation> {
    let rbf = item.document().root_element().has_tag_name("rbf");
    let mut fields = Vec::new();
    for n in item.descendants().filter(|n| n.is_element()) {
        // Nested <Item> nodes own their scalar fields, avoiding ambiguous updates.
        if n != item
            && n.ancestors().skip(1).take_while(|a| *a != item).any(|a| {
                a.is_element()
                    && (schema_name(a.tag_name().name()).eq_ignore_ascii_case("Item")
                        || a.has_attribute("key"))
            })
        {
            continue;
        }
        if n != item
            && (schema_name(n.tag_name().name()).eq_ignore_ascii_case("Item")
                || n.has_attribute("key") && n.children().any(|c| c.is_element()))
        {
            continue;
        }
        let path = relative_key(item, n);
        let name = schema_name(n.tag_name().name());
        let hint = if n.has_attribute("hex") {
            Some("string")
        } else {
            n.attribute("type")
        };
        if let Some(a) = n.attributes().find(|a| a.name() == "value") {
            let key = if path.is_empty() {
                "@value".into()
            } else {
                path.clone()
            };
            fields.push(attribute_location(key, name, a, hint, rbf));
        } else if !n.children().any(|c| c.is_element()) {
            let text_nodes: Vec<_> = n
                .children()
                .filter(|n| n.is_text() && !n.text().unwrap_or("").trim().is_empty())
                .collect();
            if text_nodes.len() == 1 {
                let range = text_nodes[0].range();
                let raw = &xml[range.clone()];
                let trim = raw.trim();
                let start = range.start + raw.len() - raw.trim_start().len();
                let key = if path.is_empty() {
                    "#text".into()
                } else {
                    path.clone()
                };
                fields.push(FieldLocation {
                    rbf_prefix: None,
                    dto: infer_field(key, name, n.text().unwrap_or("").trim(), hint),
                    range: start..start + trim.len(),
                });
            }
        }
        for a in n.attributes().filter(|a| {
            !matches!(
                a.name(),
                "value" | "type" | "n" | "key" | "new" | "delete" | "block" | "hex"
            )
        }) {
            let key = if path.is_empty() {
                format!("@{}", a.name())
            } else {
                format!("{path}/@{}", a.name())
            };
            fields.push(attribute_location(key, a.name(), a, None, rbf));
        }
    }
    fields
}

fn decode_config_document(
    name: &str,
    ext: &str,
    bytes: &[u8],
    virt: u64,
) -> Result<v3::RpfDocumentDto, String> {
    let mut doc = v3::document_of(name, ext, bytes, virt)?;
    // v3's PSIN DOM reader handles XML containers; structured PSIN data has
    // schemas and instance blocks instead. The existing PSO reader handles both.
    if doc.text.trim().is_empty() && bytes.starts_with(b"PSIN") {
        if let Some(xml) =
            vise_vicerpf::pso::to_xml(bytes, virt, &vise_vicerpf::psin::Dict(&crate::v4::xml_name))
                .map_err(|e| format!("{name}: {e:#}"))?
        {
            doc.text = xml;
            doc.format = "XML (PSIN structured data)".into();
            doc.editable = true;
        } else {
            doc.editable = false;
        }
    }
    Ok(doc)
}

fn item_label(key: &str) -> String {
    static LABELS: std::sync::OnceLock<HashMap<String, String>> = std::sync::OnceLock::new();
    let labels = LABELS.get_or_init(|| {
        let mut labels = HashMap::new();
        for c in VEHICLES.iter().chain(PEDS) {
            let label = format!("{} ({})", c.display_name, c.model);
            labels.insert(c.model.into(), label.clone());
            labels.insert(format!("0x{:016x}", c.hash64), label.clone());
            labels.insert(
                format!("0x{:08x}", vise_hash::joaat32(c.model)),
                label.clone(),
            );
            labels.insert(
                format!(
                    "0x{:08x}",
                    vise_hash::joaat32_bytes(c.model.to_ascii_uppercase().as_bytes())
                ),
                label,
            );
        }
        for c in WEAPONS {
            labels.insert(c.model.replace("weapon_key_", "0x"), c.display_name.into());
        }
        labels
    });
    let lookup = key.split('@').next().unwrap_or(key).to_ascii_lowercase();
    labels
        .get(&lookup)
        .map_or_else(|| humanize(key), |label| format!("{label} [{key}]"))
}

fn explain_document(
    doc: v3::RpfDocumentDto,
    item_query: Option<&str>,
) -> Result<ExplainedConfigDto, String> {
    let g = guide(&doc.name);
    let mut items = Vec::new();
    let mut total_items = 0;
    let q = item_query.unwrap_or("").trim().to_ascii_lowercase();
    if !doc.text.trim().is_empty() && doc.text.trim_start().starts_with('<') {
        let xml = Document::parse(&doc.text).map_err(|e| e.to_string())?;
        for (n, key) in keyed_items(&xml) {
            let label = item_label(&key);
            let fields: Vec<_> = field_locations(n, &doc.text)
                .into_iter()
                .map(|f| f.dto)
                .collect();
            if q.is_empty()
                || key.to_ascii_lowercase().contains(&q)
                || label.to_ascii_lowercase().contains(&q)
                || fields.iter().any(|f| {
                    f.key.to_ascii_lowercase().contains(&q)
                        || f.value.to_string().to_ascii_lowercase().contains(&q)
                })
            {
                total_items += 1;
                if items.len() < 200 {
                    items.push(ConfigItemDto { label, key, fields });
                }
            }
        }
    }
    Ok(ExplainedConfigDto {
        name: doc.name,
        title: g.title,
        category: g.category,
        summary: g.summary,
        interacts_with: g.interacts_with,
        tips: g.tips,
        items,
        total_items,
        raw_xml: doc.text,
        editable: doc.editable,
    })
}
fn staged_config(
    state: &StudioState,
    chain: &[String],
    entry_index: usize,
    file: &str,
) -> Result<Option<v3::StagedChange>, String> {
    let rel_path = format!("{}::{file}", chain.join("::"));
    let staged = state.staged.lock().map_err(|e| e.to_string())?;
    Ok(staged.iter().find(|change| {
        !change.bytes.is_empty() && change.rebuild.as_ref().map_or_else(
            || change.rel_path == rel_path,
            |job| job.chain == chain && job.entry_index == entry_index,
        )
    }).cloned())
}

fn config_source(
    state: &StudioState,
    session: &v3::RpfSession,
    chain: &[String],
    entry_index: usize,
) -> Result<(v3::RpfDocumentDto, String, Option<v3::StagedChange>), String> {
    let (archive, _) = v3::open_chain(session, chain)?;
    let entry = archive.entries.get(entry_index).ok_or("entry outside archive")?;
    let (_, ext, name) = v3::entry_names(&session.exe, vise_vicerpf::nameset::bundled(), entry);
    let prior = staged_config(state, chain, entry_index, &name)?;
    let doc = if let Some(change) = &prior {
        let virt = change.rebuild.as_ref().map_or(entry.virt, |job| job.virt);
        decode_config_document(&name, &ext, &change.bytes, virt)?
    } else {
        let bytes = archive.read(&session.exe, entry).map_err(|e| format!("{e:#}"))?;
        decode_config_document(&name, &ext, &bytes, entry.virt)?
    };
    Ok((doc, ext, prior))
}

fn inspect_config(
    state: &StudioState,
    chain: &[String],
    entry_index: usize,
    item_query: Option<&str>,
) -> Result<ExplainedConfigDto, String> {
    let session = v3::session(state, &game(state)?)?;
    let (doc, _, _) = config_source(state, &session, chain, entry_index)?;
    let name = doc.name.clone();
    let mut explained = explain_document(doc, item_query)?;
    let g = guide(&format!("{}/{}", v3::archive_label(chain), name));
    explained.title = g.title;
    explained.category = g.category;
    explained.summary = g.summary;
    explained.interacts_with = g.interacts_with;
    explained.tips = g.tips;
    Ok(explained)
}
#[tauri::command]
pub async fn studio_inspect_config_doc(
    archive_chain: Vec<String>,
    entry_index: usize,
    item_query: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<ExplainedConfigDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        inspect_config(&state, &archive_chain, entry_index, item_query.as_deref())
    })
    .await
    .map_err(|e| e.to_string())?
}
fn escaped(text: &str) -> String {
    text.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
        .replace('\'', "&apos;")
}
fn patch_xml(
    xml: &str,
    item_key_value: &str,
    updates: &[ConfigFieldUpdate],
) -> Result<String, String> {
    let doc = Document::parse(xml).map_err(|e| e.to_string())?;
    let (target, _) = keyed_items(&doc)
        .into_iter()
        .find(|(_, key)| key == item_key_value)
        .ok_or_else(|| format!("No config item {item_key_value}"))?;
    let locations = field_locations(target, xml);
    let mut edits = Vec::new();
    let mut seen = HashSet::new();
    for u in updates {
        if !seen.insert(&u.key) {
            return Err(format!("Duplicate update for {}", u.key));
        }
        let fields: Vec<_> = locations.iter().filter(|f| f.dto.key == u.key).collect();
        if fields.len() != 1 {
            return Err(format!("Field {} is missing or ambiguous", u.key));
        }
        let f = fields[0];
        let text = match f.dto.kind.as_str() {
            "float" if u.value.as_f64().is_some_and(f64::is_finite) => u.value.to_string(),
            "int" if u.value.as_i64().is_some() || u.value.as_u64().is_some() => {
                u.value.to_string()
            }
            "bool" if u.value.is_boolean() => {
                let old = &xml[f.range.clone()];
                if matches!(old, "0" | "1") {
                    if u.value == true {
                        "1".into()
                    } else {
                        "0".into()
                    }
                } else {
                    u.value.to_string()
                }
            }
            "string" if u.value.is_string() => u.value.as_str().unwrap().into(),
            _ => return Err(format!("Field {} requires a {} value", u.key, f.dto.kind)),
        };
        let text = match f.rbf_prefix {
            Some(prefix) => vise_vicerpf::rbf::edited_value(prefix, &text)
                .map_err(|e| format!("{}: {e:#}", u.key))?,
            None => text,
        };
        edits.push((f.range.clone(), escaped(&text)));
    }
    edits.sort_by(|a, b| b.0.start.cmp(&a.0.start));
    for pair in edits.windows(2) {
        if pair[1].0.end > pair[0].0.start {
            return Err("Overlapping field updates".into());
        }
    }
    let mut out = xml.to_string();
    for (range, text) in edits {
        out.replace_range(range, &text);
    }
    Document::parse(&out).map_err(|e| format!("Updated XML is invalid: {e}"))?;
    Ok(out)
}
fn apply_config(
    state: &StudioState,
    chain: &[String],
    entry_index: usize,
    item_key_value: &str,
    updates: &[ConfigFieldUpdate],
    stage: bool,
) -> Result<ApplyConfigResultDto, String> {
    let session = v3::session(state, &game(state)?)?;
    let (doc, ext, prior) = config_source(state, &session, chain, entry_index)?;
    if !doc.editable {
        return Err("This document format cannot be edited".into());
    }
    let original = Document::parse(&doc.text).map_err(|e| e.to_string())?;
    let wanted = keyed_items(&original)
        .iter()
        .position(|(_, key)| key == item_key_value)
        .ok_or("Config item missing")?;
    let xml_text = patch_xml(&doc.text, item_key_value, updates)?;
    // Compile and decode even for a dry run, so a visual edit cannot promise a
    // change that fails the PSO/PSIN/RBF writer on the subsequent stage action.
    let staged_change = match prior {
        Some(mut change) if change.rebuild.is_some() => {
            let job = change.rebuild.as_mut().unwrap();
            change.bytes = if change.bytes.starts_with(vise_vicerpf::rbf::MAGIC) {
                vise_vicerpf::rbf::apply(&xml_text).map_err(|e| format!("{e:#}"))?
            } else if change.bytes.starts_with(b"PSIN") {
                vise_vicerpf::pso::apply(&change.bytes, job.virt, &xml_text)
                    .map_err(|e| format!("{e:#}"))?
            } else if change.bytes.get(0x10..0x14) == Some(b"0DRP") {
                let (bytes, virt) = vise_vicerpf::pso::build::build(&change.bytes, job.virt, &xml_text)
                    .map_err(|e| format!("{e:#}"))?;
                job.virt = virt;
                bytes
            } else if std::str::from_utf8(&change.bytes).is_ok_and(|s| s.trim_start().starts_with('<')) {
                xml_text.as_bytes().to_vec()
            } else {
                return Err("Unsupported staged config format".into());
            };
            change.size_bytes = change.bytes.len() as u64;
            change
        }
        _ => v3::stage_xml(&session, chain, entry_index, &xml_text)?,
    };
    let decoded = decode_config_document(
        &doc.name,
        &ext,
        &staged_change.bytes,
        staged_change
            .rebuild
            .as_ref()
            .map_or(0, |j| j.virt),
    )?;
    let verified =
        Document::parse(&decoded.text).map_err(|e| format!("Compiled config readback: {e}"))?;
    let desired = Document::parse(&xml_text).map_err(|e| e.to_string())?;
    // Readback must retain the same scalar data. Some writers normalize numeric
    // spelling, so compare typed values rather than whitespace or byte offsets.

    let actual_items = item_nodes(&verified);
    let expected_items = item_nodes(&desired);
    let actual = actual_items
        .get(wanted)
        .ok_or("Compiled config lost the edited item")?;
    let actual_fields = field_locations(*actual, &decoded.text);
    let expected_fields = field_locations(expected_items[wanted], &xml_text);
    for u in updates {
        let a = actual_fields
            .iter()
            .find(|f| f.dto.key == u.key)
            .ok_or_else(|| format!("Compiled config lost {}", u.key))?;
        let e = expected_fields
            .iter()
            .find(|f| f.dto.key == u.key)
            .ok_or("Edited field missing")?;
        if a.dto.kind != e.dto.kind && e.rbf_prefix.is_some() {
            return Err(format!("Compiled config changed the RBF type of {}", u.key));
        }
        let equal = match (a.dto.value.as_f64(), e.dto.value.as_f64()) {
            (Some(a), Some(e)) => (a - e).abs() <= 1e-5 * e.abs().max(1.0),
            _ => a.dto.value == e.dto.value,
        };
        if !equal {
            return Err(format!("Compiled readback differs for {}", u.key));
        }
    }
    let staged = if stage {
        Some(v3::stage_push(state, staged_change)?)
    } else {
        None
    };
    Ok(ApplyConfigResultDto { xml_text, staged })
}
#[tauri::command]
pub async fn studio_apply_config_fields(
    archive_chain: Vec<String>,
    entry_index: usize,
    item_key: String,
    updates: Vec<ConfigFieldUpdate>,
    stage: bool,
    state: tauri::State<'_, StudioState>,
) -> Result<ApplyConfigResultDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        apply_config(
            &state,
            &archive_chain,
            entry_index,
            &item_key,
            &updates,
            stage,
        )
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn weapon_matching_uses_boundaries_classes_and_non_lod_resources() {
        assert_eq!(weapon_match_rank("weapon_pistol", "w_pi_pistol"), Some(0));
        assert_eq!(
            weapon_match_rank("carbinerifle", "w_ar_carbinerifle"),
            Some(0)
        );
        assert_eq!(
            weapon_match_rank("pumpshotgun", "w_sg_pumpshotgun"),
            Some(0)
        );
        assert_eq!(weapon_match_rank("combatpistol", "w_combatpistol"), Some(1));
        assert_eq!(weapon_match_rank("pistol", "pistol"), Some(2));
        assert!(weapon_match_rank("pistol", "w_pi_pistol50").is_none());
        let weapon = WEAPONS
            .iter()
            .find(|c| c.display_name == "Duke 1922")
            .unwrap();
        assert!(weapon_class_matches(weapon, "w_pi_duke_01"));
        assert!(!weapon_class_matches(weapon, "w_ar_duke_01"));
        assert!(!weapon_class_matches(weapon, "w_at_pi_mag_01"));
        let mut idx = WorkbenchIndex::default();
        for (i, name) in [
            "w_ar_duke_01.zdr",
            "w_pi_duke_01_lod.zdr",
            "w_pi_duke_01_slide_01.zft",
            "w_pi_duke_01.zdr",
        ]
        .iter()
        .enumerate()
        {
            idx.models.push(ModelRef {
                hash: 0,
                hit: v3::IndexedModel {
                    name: (*name).into(),
                    ext: name.rsplit('.').next().unwrap().into(),
                    category: "weapons".into(),
                    archive_label: "weapons.rpf".into(),
                    archive_chain: vec!["packs.rpf".into(), "weapons.rpf".into()],
                    entry_index: i,
                    size: 1,
                },
            });
        }
        link_named_weapon_models(&mut idx);
        assert_eq!(
            idx.weapon_models.get(weapon.model).map(String::as_str),
            Some("w_pi_duke_01")
        );
        // When a high-poly primary body component (_frame_01_hi) exists beside a tiny proxy stub,
        // modular weapon linking must select the real body mesh over the skeleton proxy.
        idx.models.push(ModelRef {
            hash: 0,
            hit: v3::IndexedModel {
                name: "w_pi_duke_01_frame_01_hi.zft".into(),
                ext: "zft".into(),
                category: "weapons".into(),
                archive_label: "weapons.rpf".into(),
                archive_chain: vec!["packs.rpf".into(), "weapons.rpf".into()],
                entry_index: 99,
                size: 980_000,
            },
        });
        idx.weapon_models.clear();
        link_named_weapon_models(&mut idx);
        assert_eq!(
            idx.weapon_models.get(weapon.model).map(String::as_str),
            Some("w_pi_duke_01_frame_01_hi")
        );
    }
    #[test]
    fn catalog_counts_and_source_identity() {
        assert_eq!(VEHICLES.len(), 329);
        assert_eq!(classes(VEHICLES).len(), 26);
        assert_eq!(WEAPONS.len(), 117);
        assert_eq!(PEDS.len(), 2530);
        assert_eq!(classes(WEAPONS).len(), 11);
        assert_eq!(classes(PEDS).len(), 10);
        assert!(VEHICLES.iter().all(|c| c.hash64 != 0));
        assert!(PEDS.iter().all(|c| c.hash64 != 0));
        assert_eq!(
            VEHICLES
                .iter()
                .map(|c| c.model)
                .collect::<HashSet<_>>()
                .len(),
            329
        );
        assert!(WEAPONS
            .iter()
            .any(|c| c.model == "weapon_key_f591e1d5" && c.display_name == "Coil Shocker"));
    }
    #[test]
    fn offline_paging_filtering_and_camel_case_contract() {
        let state = StudioState::new();
        let page = list_vehicles(&state, None, None, 320, 50).unwrap();
        assert_eq!(page.total, 329);
        assert_eq!(page.items.len(), 9);
        let page = list_vehicles(&state, Some("veh_cat_super"), None, 0, 500).unwrap();
        assert_eq!(page.total, 8);
        let page = list_vehicles(&state, None, Some("comet7"), 0, 500).unwrap();
        assert_eq!(page.total, 1);
        let s = serde_json::to_value(&page).unwrap();
        assert!(s["items"][0].get("displayName").is_some());
        assert!(s["items"][0].get("modPartCount").is_some());
        assert!(s["items"][0].get("entity").is_none());
        assert_eq!(list_named(&state, "peds", None, 0, 1).unwrap().total, 2530);
        assert!(list_named(&state, "unknown", None, 0, 1).is_err());
    }
    fn identity_alignment() -> Alignment {
        Alignment {
            bounds: None,
            scale: [1.; 3],
            offset: [0.; 3],
            rotation: [0.; 3],
        }
    }

    #[test]
    fn donor_binary_preserves_structure() {
        let mut m = cube();
        m.material = "drawable0_shader1".into();
        m.normals[3] = [1., 0., 0.];
        m.joints = vec![[0, 1, 2, 3]; m.positions.len()];
        m.weights = vec![[1., 0., 0., 0.]; m.positions.len()];
        let bytes = vise_gltf::export_glb(&m).unwrap();
        let run = |a| {
            replacement_glb(Path::new("edited.glb"), bytes.clone(), a, || {
                panic!("unexpected fit")
            })
            .unwrap()
        };
        assert_eq!(run(identity_alignment()), bytes);
        let aligned = run(Alignment {
            offset: [3., 4., 5.],
            scale: [2., 1., 1.],
            rotation: [0., 0., 90.],
            ..identity_alignment()
        });
        let at = 28 + u32::from_le_bytes(bytes[12..16].try_into().unwrap()) as usize;
        assert_eq!(&aligned[..at], &bytes[..at]);
        let back = vise_gltf::import_glb(&aligned).unwrap();
        assert_eq!(back.joints, m.joints);
        assert_eq!(back.weights, m.weights);
        close(back.positions[1], [3., 8., 5.]);
        close(back.normals[0], [0., 0., 1.]);
        close(back.normals[3], rotate(m.normals[3], [0., 0., 90.]));
        let fitted = run(Alignment {
            bounds: Some(([-2., -4., 1.], [2., 4., 5.])),
            ..identity_alignment()
        });
        let fitted = vise_gltf::import_glb(&fitted).unwrap();
        close(fitted.aabb_min, [-2., -4., 1.]);
        close(fitted.aabb_max, [2., 4., 5.]);
    }

    #[test]
    fn external_inputs_fit_the_donor() {
        let donor = vise_gltf::export_glb(&cube()).unwrap();
        let obj = b"v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3";
        let external = vise_gltf::export_glb(
            &vise_drawable::parse_obj_to_mesh(std::str::from_utf8(obj).unwrap(), "external")
                .unwrap(),
        )
        .unwrap();
        for (name, input) in [("mesh.obj", obj.to_vec()), ("mesh.glb", external)] {
            let fitted = replacement_glb(
                Path::new(name),
                input,
                Alignment {
                    offset: [1., 2., 3.],
                    ..identity_alignment()
                },
                || Ok(donor.clone()),
            )
            .unwrap();
            let back = vise_gltf::import_glb(&fitted).unwrap();
            assert_eq!(back.indices, cube().indices);
            close(back.positions[0], [1., 2., 3.]);
            close(back.positions[1], [2., 2., 3.]);
        }
        let err = replacement_glb(
            Path::new("large.obj"),
            [obj.as_slice(), b"\nf 1 2 3\nf 1 2 3"].concat(),
            identity_alignment(),
            || Ok(donor),
        )
        .unwrap_err();
        assert!(err.contains("simplify"));
    }

    #[test]
    fn installed_donor_round_trip() {
        let path = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK");
        if !path.is_dir() {
            return;
        }
        let state = StudioState::new();
        v3::set_game_dir(&state, path).unwrap();
        let session = v3::session(&state, &game(&state).unwrap()).unwrap();
        let page = list_vehicles(&state, None, None, 0, 500).unwrap();
        let entity = page
            .items
            .iter()
            .map(|v| &v.entity)
            .find(|e| e.found_in_game)
            .unwrap();
        let (_, entry, data, _, name) =
            v3::read_entry(&session, &entity.archive_chain, entity.entry_index.unwrap()).unwrap();
        let ds = v3::decode_drawables(&data, entry.virt).unwrap();
        let glb = v3::glb_bytes(&name, &ds).unwrap();
        for x in [0., 0.01] {
            let edited = replacement_glb(
                Path::new("vehicle.glb"),
                glb.clone(),
                Alignment {
                    offset: [x, 0., 0.],
                    ..identity_alignment()
                },
                || panic!("unexpected fit"),
            )
            .unwrap();
            let patched = modeledit::apply(&data, entry.virt as usize, &edited).unwrap();
            if x == 0. {
                assert_eq!(patched, data)
            } else {
                assert_ne!(patched, data)
            }
        }
    }

    fn cube() -> MeshBuffers {
        vise_drawable::parse_obj_to_mesh(
            "v 0 0 0\nv 2 0 0\nv 0 4 0\nv 0 0 2\nv 2 4 2\nf 1 2 3\nf 2 4 5\n",
            "box",
        )
        .unwrap()
    }
    fn close(a: [f32; 3], b: [f32; 3]) {
        for i in 0..3 {
            assert!((a[i] - b[i]).abs() < 1e-4, "{a:?} != {b:?}");
        }
    }
    #[test]
    fn ghost_fit_ground_xy_and_longest_dimension() {
        let mut m = cube();
        align_mesh(
            &mut m,
            Some(([-2., -4., 1.], [2., 4., 5.])),
            true,
            [1.; 3],
            [0.; 3],
            [0.; 3],
        )
        .unwrap();
        close(m.aabb_min, [-2., -4., 1.]);
        close(m.aabb_max, [2., 4., 5.]);
    }
    #[test]
    fn ghost_fit_then_user_scale_rotation_offset_and_glb_roundtrip() {
        let mut m = cube();
        align_mesh(
            &mut m,
            Some(([-2., -4., 1.], [2., 4., 5.])),
            true,
            [2., 0.5, 1.],
            [10., 20., 30.],
            [0., 0., 90.],
        )
        .unwrap();
        close(m.aabb_min, [8., 16., 31.]);
        close(m.aabb_max, [12., 24., 35.]);
        let bytes = vise_gltf::export_glb(&m).unwrap();
        let back = vise_gltf::import_glb(&bytes).unwrap();
        close(back.aabb_min, m.aabb_min);
        close(back.aabb_max, m.aabb_max);
        let binary = m.to_vmesh1_bytes().unwrap();
        assert_eq!(&binary[..6], b"VMESH1");
    }
    #[test]
    fn rotation_xyz_normals_and_reflection() {
        close(rotate([0., 1., 0.], [90., 0., 0.]), [0., 0., 1.]);
        close(rotate([1., 0., 0.], [0., 90., 0.]), [0., 0., -1.]);
        let mut m = cube();
        m.normals = vec![[1., 1., 0.]; m.positions.len()];
        let old = m.indices.clone();
        align_mesh(&mut m, None, false, [-2., 1., 1.], [0.; 3], [0., 0., 90.]).unwrap();
        assert_eq!(m.indices[1], old[2]);
        close(m.normals[0], [-0.8944272, -0.4472136, 0.]);
    }
    #[test]
    fn invalid_transforms_are_errors() {
        assert!(align_mesh(&mut cube(), None, true, [1.; 3], [0.; 3], [0.; 3]).is_err());
        assert!(align_mesh(&mut cube(), None, false, [0., 1., 1.], [0.; 3], [0.; 3]).is_err());
        assert!(align_mesh(
            &mut cube(),
            None,
            false,
            [1.; 3],
            [f32::NAN, 0., 0.],
            [0.; 3]
        )
        .is_err());
        let mut m = cube();
        m.positions.clear();
        assert!(align_mesh(&mut m, None, false, [1.; 3], [0.; 3], [0.; 3]).is_err());
    }
    fn explain(xml: &str) -> ExplainedConfigDto {
        explain_document(
            v3::document_of("handling.meta", "meta", xml.as_bytes(), 0).unwrap(),
            None,
        )
        .unwrap()
    }
    #[test]
    fn visual_rbf_edits_keep_binary_types() {
        use vise_vicerpf::rbf;
        let bytes = rbf::apply(r#"<rbf><Root><Item key="car"><fMass value="float:1500.0"/><Count value="int:3"/><Enabled value="bool:true"/><Position x="float:1.0" y="float:2.0" z="float:3.0"/></Item></Root></rbf>"#).unwrap();
        let xml = rbf::to_xml(&bytes).unwrap();
        let doc = explain_document(
            v3::document_of("settings.rbf", "rbf", &bytes, 0).unwrap(),
            None,
        ).unwrap();
        let fields = &doc.items[0].fields;
        for (key, kind) in [("fMass", "float"), ("Count", "int"), ("Enabled", "bool"), ("Position/@x", "float")] {
            assert_eq!(fields.iter().find(|f| f.key == key).unwrap().kind, kind);
        }
        let updates = [("fMass", json!(1600.5)), ("Count", json!(5)), ("Enabled", json!(false)), ("Position/@x", json!(4.5))]
            .map(|(key, value)| ConfigFieldUpdate { key: key.into(), value });
        let edited = patch_xml(&xml, "car", &updates).unwrap();
        let back = rbf::to_xml(&rbf::apply(&edited).unwrap()).unwrap();
        for token in ["float:1600.5", "int:5", "bool:false", "float:4.5"] {
            assert!(back.contains(token), "{back}");
        }
    }

    #[test]
    fn sequential_config_edits_use_the_staged_entry() {
        let state = StudioState::new();
        let chain = vec!["main.rpf".to_string()];
        let stock = "<Root><Item key='car'><Mass value='1'/><Count value='2'/></Item></Root>";
        let first = patch_xml(stock, "car", &[ConfigFieldUpdate { key: "Mass".into(), value: json!(3) }]).unwrap();
        let bytes = first.into_bytes();
        v3::stage_push(&state, v3::StagedChange {
            id: "test".into(), kind: "meta".into(), title: "file.meta".into(),
            target: chain[0].clone(), source: "editor".into(), size_bytes: bytes.len() as u64,
            rel_path: "main.rpf::file.meta".into(), bytes, rebuild: None,
        }).unwrap();
        assert!(staged_config(&state, &chain, 0, "other.meta").unwrap().is_none());
        let prior = staged_config(&state, &chain, 0, "file.meta").unwrap().unwrap();
        let doc = decode_config_document("file.meta", "meta", &prior.bytes, 0).unwrap();
        let second = patch_xml(&doc.text, "car", &[ConfigFieldUpdate { key: "Count".into(), value: json!(4) }]).unwrap();
        assert_eq!(second, stock.replace("'1'", "'3'").replace("'2'", "'4'"));
    }

    #[test]
    fn standard_xml_parse_and_surgical_patch() {
        let xml="<?xml version=\"1.0\"?>\r\n<Handling><!--keep--><Item type='CHandlingData'>\r\n  <handlingName>COMET7</handlingName>\r\n  <fMass value=\"1500\"/> <Enabled value='true'/> <Count value='4'/>\r\n</Item><Item><handlingName>OTHER</handlingName><fMass value=\"900\"/></Item></Handling>";
        let doc = explain(xml);
        assert!(doc.editable);
        assert_eq!(doc.total_items, 2);
        assert_eq!(doc.items[0].key, "COMET7");
        let mass = doc.items[0]
            .fields
            .iter()
            .find(|f| f.key == "fMass")
            .unwrap();
        assert_eq!(mass.kind, "float");
        assert_eq!(mass.value, 1500.);
        assert!(mass.description.contains("kilograms"));
        let patched = patch_xml(
            xml,
            "COMET7",
            &[
                ConfigFieldUpdate {
                    key: "fMass".into(),
                    value: json!(1600.),
                },
                ConfigFieldUpdate {
                    key: "Enabled".into(),
                    value: json!(false),
                },
            ],
        )
        .unwrap();
        assert_eq!(
            patched,
            xml.replace("value=\"1500\"", "value=\"1600.0\"")
                .replace("value='true'", "value='false'")
        );
    }
    #[test]
    fn pso_text_parse_nested_fields_and_patch() {
        let xml="<Root><Item key='COMET7'><Body><fMass> 1500 </fMass><Unknown type='float'>2.5</Unknown></Body><Damage>42</Damage><ClipSize>12</ClipSize><Flag type='bool'>1</Flag></Item></Root>";
        let doc = explain(xml);
        assert_eq!(doc.items[0].key, "COMET7");
        assert_eq!(
            doc.items[0]
                .fields
                .iter()
                .find(|f| f.key == "Body/fMass")
                .unwrap()
                .kind,
            "float"
        );
        let patched = patch_xml(
            xml,
            "COMET7",
            &[
                ConfigFieldUpdate {
                    key: "Body/fMass".into(),
                    value: json!(1700.),
                },
                ConfigFieldUpdate {
                    key: "Flag".into(),
                    value: json!(false),
                },
            ],
        )
        .unwrap();
        assert_eq!(
            patched,
            xml.replace(" 1500 ", " 1700.0 ")
                .replace(">1</Flag>", ">0</Flag>")
        );
        assert_eq!(
            explain(&patched).items[0]
                .fields
                .iter()
                .find(|f| f.key == "ClipSize")
                .unwrap()
                .kind,
            "int"
        );
    }
    #[test]
    fn scalar_attributes_strings_escaping_and_type_validation() {
        let xml="<Root><Item><Name>A</Name><Vector x='1.5' y='2'/><String>A &amp; B</String><Count>4</Count></Item></Root>";
        let p = patch_xml(
            xml,
            "A",
            &[
                ConfigFieldUpdate {
                    key: "Vector/@x".into(),
                    value: json!(3.5),
                },
                ConfigFieldUpdate {
                    key: "String".into(),
                    value: json!("<&\"'"),
                },
            ],
        )
        .unwrap();
        assert!(p.contains("x='3.5'"));
        assert!(p.contains("&lt;&amp;&quot;&apos;"));
        assert!(patch_xml(
            xml,
            "A",
            &[ConfigFieldUpdate {
                key: "Count".into(),
                value: json!(2.5)
            }]
        )
        .is_err());
        assert!(patch_xml(
            xml,
            "A",
            &[ConfigFieldUpdate {
                key: "missing".into(),
                value: json!(0)
            }]
        )
        .is_err());
        assert!(patch_xml(xml, "missing", &[]).is_err());
    }
    #[test]
    fn duplicate_fields_and_nested_items_are_unambiguous() {
        let xml="<R><Item key='A'><v>1</v><v>2</v><Children><Item key='B'><v>3</v></Item></Children></Item><Item key='A'><v>4</v></Item></R>";
        let doc = explain(xml);
        assert_eq!(doc.total_items, 3);
        assert!(doc.items[0].key.starts_with("A@"));
        let p = patch_xml(
            xml,
            &doc.items[0].key,
            &[ConfigFieldUpdate {
                key: "v[1]".into(),
                value: json!(7),
            }],
        )
        .unwrap();
        assert_eq!(p, xml.replace("<v>2</v>", "<v>7</v>"));
        assert_eq!(doc.items[0].fields.len(), 2);
        assert!(patch_xml(xml, "A", &[]).is_err());
    }
    #[test]
    fn generic_root_and_item_cap() {
        let doc=explain("<Settings><Name>Global</Name><Rate>1.25</Rate><Active>false</Active><Mystery>abc</Mystery></Settings>");
        assert_eq!(doc.total_items, 1);
        assert_eq!(doc.items[0].fields.len(), 4);
        let xml = format!(
            "<Root>{}</Root>",
            (0..205)
                .map(|i| format!("<Item key='CAR{i}'><fMass>1500</fMass></Item>"))
                .collect::<String>()
        );
        let doc = explain(&xml);
        assert_eq!(doc.items.len(), 200);
        assert_eq!(doc.total_items, 205);
        let d = v3::document_of("handling.meta", "meta", xml.as_bytes(), 0).unwrap();
        assert_eq!(explain_document(d, Some("CAR204")).unwrap().total_items, 1);
    }
    #[test]
    fn verified_field_guides_cover_requested_names() {
        for name in [
            "fMass",
            "fInitialDragCoeff",
            "fSteeringLock",
            "fDriveBiasFront",
            "fBrakeForce",
            "fHandBrakeForce",
            "fSuspensionCompDamp",
            "fSuspensionReboundDamp",
            "fSuspensionUpperLimit",
            "fSuspensionLowerLimit",
            "fSuspensionRaise",
            "fAntiRollBarForce",
            "fCollisionDamageMult",
            "fWeaponDamageMult",
            "fDeformationDamageMult",
            "fEngineDamageMult",
            "Damage",
            "Force",
            "Speed",
            "ClipSize",
            "TimeBetweenShots",
            "RecoilAccuracyMax",
            "WeaponRange",
            "AccuracySpread",
        ] {
            assert!(field_guide(name).unwrap().5.len() > 70, "{name}");
        }
        let f = infer_field("_0x1234".into(), "_0x1234", "1.5", None);
        assert!(f.description.contains("unknown"));
    }
    #[test]
    fn sockets_use_real_named_bones_and_parent_transforms() {
        assert_eq!(socket_candidates("comet7_bumper_r_1.zdr").1, &["bumper_r"]);
        close(
            quat_rotate(
                [1., 0., 0.],
                [
                    0.,
                    0.,
                    std::f32::consts::FRAC_1_SQRT_2,
                    std::f32::consts::FRAC_1_SQRT_2,
                ],
            ),
            [0., 1., 0.],
        );
    }
    #[test]
    fn real_file_verification() {
        let path = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK");
        if !path.is_dir() {
            eprintln!("v5_workbench real-file verification skipped: game folder absent");
            return;
        }
        let report = verify_real_files(path).expect("real-file verification");
        eprintln!("{report}");
    }
}

/// Read-only verification helper: never stages, installs or changes game files.
#[cfg(test)]
fn verify_real_files(path: &Path) -> Result<String, String> {
    let state = StudioState::new();
    v3::set_game_dir(&state, path)?;
    let page = list_vehicles(&state, None, None, 0, 500)?;
    let found = page.items.iter().filter(|v| v.entity.found_in_game).count();
    if found == 0 {
        return Err("No named vehicles matched the real install".into());
    }
    let configs = list_configs(&state, None)?;
    if configs.is_empty() {
        return Err("No real config files discovered".into());
    }
    let mut inspected = 0;
    let mut bones = 0;
    let mut parts = 0;
    let mut links = 0;
    let mut selected: Vec<_> = page
        .items
        .iter()
        .filter(|v| v.entity.found_in_game)
        .take(8)
        .collect();
    for model in ["comet7", "devanity"] {
        if let Some(v) = page
            .items
            .iter()
            .find(|v| v.entity.model == model && v.entity.found_in_game)
        {
            if !selected.iter().any(|s| s.entity.model == model) {
                selected.push(v);
            }
        }
    }
    for v in selected {
        let d = inspect_vehicle(&state, &v.entity.model)?;
        bones += d.bones.len();
        parts += d.parts.len();
        links += d.configs.len();
        inspected += 1;
    }
    if bones == 0 {
        return Err("Matched real vehicles had no decoded skeleton bones".into());
    }
    let mut editable = 0;
    for c in configs
        .iter()
        .filter(|c| {
            ["handling", "vehicle", "weapon"]
                .iter()
                .any(|k| c.name.contains(k))
        })
        .take(8)
    {
        let d = inspect_config(&state, &c.archive_chain, c.entry_index, None)?;
        editable += usize::from(d.editable);
    }
    let weapon_page = list_named(&state, "weapons", None, 0, 500)?;
    let weapons = weapon_page.items.iter().filter(|i| i.found_in_game).count();
    assert!(weapons > 0, "No real named weapon models matched");
    let session = v3::session(&state, path)?;
    let weapon = weapon_page.items.iter().find(|w| w.found_in_game).unwrap();
    let (_, entry, bytes, _, name) =
        v3::read_entry(&session, &weapon.archive_chain, weapon.entry_index.unwrap())?;
    let drawables = v3::decode_drawables(&bytes, entry.virt)?;
    let mesh = v3::mesh_from_drawables(&name, &drawables)?;
    assert!(!mesh.positions.is_empty());
    eprintln!(
        "named weapon click payload: {} -> {} ({} vertices)",
        weapon.display_name,
        name,
        mesh.positions.len()
    );
    let idx = cached_index(&state)?;
    assert!(Arc::ptr_eq(&idx, &cached_index(&state)?));
    let peds = PEDS
        .iter()
        .filter(|c| entity(c, &idx).found_in_game)
        .count();
    let with_handling = page.items.iter().filter(|v| v.has_handling).count();
    Ok(format!("v5_workbench REAL: vehicles={found}/329; vehiclesWithHandling={with_handling}; inspected={inspected}; bones={bones}; parts={parts}; vehicleConfigLinks={links}; configs={}; inspectedEditableConfigs={editable}; weapons={weapons}/117; peds={peds}/{}; indexedModels={}; configDecodeFailures={}; weaponModelLinks={}",configs.len(),PEDS.len(),idx.models.len(),idx.config_decode_errors.len(),idx.weapon_models.len()))
}

#[cfg(test)]
mod real_config_tests {
    use super::*;
    #[test]
    fn real_xml_and_structured_psin_dry_run_roundtrip() {
        let path = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK");
        if !path.is_dir() {
            return;
        }
        let state = StudioState::new();
        v3::set_game_dir(&state, path).unwrap();
        let session = v3::session(&state, path).unwrap();
        for (root, name) in [
            ("common.rpf", "tyredata.meta"),
            ("data.rpf", "weapon_surface_presets.zmt"),
        ] {
            let chain = vec![path.join(root).display().to_string()];
            let tree = v3::tree(&session, &chain, None, None).unwrap();
            let entry = tree
                .entries
                .iter()
                .find(|e| e.name.ends_with(name))
                .expect("real config entry");
            let doc = inspect_config(&state, &chain, entry.entry_index, None)
                .expect("inspect real config");
            let (item, field) = doc
                .items
                .iter()
                .find_map(|i| i.fields.iter().find(|f| f.kind == "float").map(|f| (i, f)))
                .expect("real numeric config field");
            let value = field.value.as_f64().unwrap() + 0.001;
            let result = apply_config(
                &state,
                &chain,
                entry.entry_index,
                &item.key,
                &[ConfigFieldUpdate {
                    key: field.key.clone(),
                    value: json!(value),
                }],
                false,
            )
            .expect("real config compile/readback");
            assert!(result.staged.is_none());
            assert!(!result.xml_text.is_empty());
            eprintln!("v5_workbench REAL config roundtrip: {root}/{name}, item={}, field={}, staged=false",item.key,field.key);
        }
        assert!(state.staged.lock().unwrap().is_empty());
    }
    #[test]
    fn hash_only_archive_match_preserves_catalog_spawn_name() {
        let c = &VEHICLES[0];
        let hit = v3::IndexedModel {
            name: format!("{:016x}.zft", c.hash64),
            ext: "zft".into(),
            category: "vehicles".into(),
            archive_label: "vehicles.rpf".into(),
            archive_chain: vec!["vehicles.rpf".into()],
            entry_index: 3,
            size: 1,
        };
        let mut idx = WorkbenchIndex::default();
        idx.models.push(ModelRef {
            hit,
            hash: c.hash64,
        });
        idx.by_hash.insert(c.hash64, 0);
        let dto = entity(c, &idx);
        assert!(dto.found_in_game);
        assert_eq!(dto.model, c.model);
        assert_eq!(dto.entry_index, Some(3));
    }
    #[test]
    fn vehicle_handling_links_include_nested_physics_items() {
        let xml="<Root><Item><HandlingName>comet7</HandlingName><Body><Item key='body'><fMass>1500</fMass></Item></Body></Item></Root>";
        let doc = Document::parse(xml).unwrap();
        let g = guide("handling.meta");
        let cfg = GameConfigSummaryDto {
            name: "handling.meta".into(),
            category: g.category,
            archive_chain: vec!["data.rpf".into()],
            entry_index: 1,
            archive_label: "data.rpf".into(),
            size: xml.len() as u64,
            format: "XML".into(),
            summary: g.summary,
            interacts_with: g.interacts_with,
        };
        let ids = vehicle_identity_models(
            &VEHICLES
                .iter()
                .map(|c| (c.model.into(), c.model.into()))
                .collect(),
        );
        let mut linked = HashMap::new();
        link_vehicle_document(&cfg, &doc, xml, &ids, &mut linked);
        let configs = linked.get("comet7").unwrap();
        let body = configs.iter().find(|c| c.entry_key == "body").unwrap();
        assert!(body
            .fields
            .iter()
            .any(|f| f.key == "fMass" && f.value == 1500.0));
        assert!(patch_xml(
            xml,
            &body.entry_key,
            &[ConfigFieldUpdate {
                key: "fMass".into(),
                value: json!(1600.)
            }]
        )
        .unwrap()
        .contains(">1600.0<"));
        assert!(mentions_catalog(&VEHICLES[0].hash64.to_le_bytes()));
        assert!(mentions_catalog(&0x63701876u32.to_le_bytes()));
        assert!(!mentions_catalog(b"unrelated component"));
    }
    #[test]
    fn hashed_schema_names_have_curated_fields_without_rewriting_xml() {
        let xml="<Root><Item key='CAR'><_0x23762435 n='8'>1500</_0x23762435><_0xF1CA7F6C>0.12</_0xF1CA7F6C></Item></Root>";
        let d = explain_document(
            v3::document_of("handling.zmt", "zmt", xml.as_bytes(), 0).unwrap(),
            None,
        )
        .unwrap();
        assert_eq!(d.items[0].fields[0].key, "fMass");
        assert_eq!(d.items[0].fields[0].kind, "float");
        let patched = patch_xml(
            xml,
            "CAR",
            &[ConfigFieldUpdate {
                key: "fMass".into(),
                value: json!(1600.),
            }],
        )
        .unwrap();
        assert_eq!(patched, xml.replace(">1500<", ">1600.0<"));
        assert_eq!(schema_name("_0x93DB5464"), "HandlingName");
    }
}
