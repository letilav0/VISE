//! VISE Studio v3 RPF9 / model / meta / stage commands.
//! Keys come from the user's `game_scarlett_master.exe` at runtime.

use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::collections::VecDeque;

use serde::Serialize;
use vicerpf_core::exe::Exe;
use vicerpf_core::names::Names;
use vicerpf_core::rpf::{Archive, Entry};
use vicerpf_core::write::{self, Change};
use vise_studio_api::MeshBuffers;
use vise_ttpf::{rgba_to_dgtex, ACTION_REPLACE};
use vise_vicerpf::model::{self, Drawable};
use vise_vicerpf::psin::{Dict, PsinContainer};
use vise_vicerpf::{modeledit, pso, rbf, texture};

use crate::commands::{self, ExportResult};
use crate::state::StudioState;

const GAME_HINT: &str = r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK";
const MODEL_EXTS: &[&str] = &["zdr", "zdd", "zft"];

pub struct RpfSession {
    pub exe: Arc<Exe>,
    pub game: PathBuf,
    // The session owns the game root and keys. Dropping it retires every chain.
    archives: Mutex<VecDeque<(Vec<String>, Arc<Archive>)>>,
    ztd_cache: Mutex<VecDeque<((Vec<String>, usize), Arc<(String, Vec<texture::Texture>)>)>>,
}

#[derive(Clone)]
pub struct IndexedModel {
    pub name: String,
    pub ext: String,
    pub category: String,
    pub archive_label: String,
    pub archive_chain: Vec<String>,
    pub entry_index: usize,
    pub size: u64,
}

#[derive(Clone)]
pub struct StagedChange {
    pub id: String,
    pub kind: String,
    pub title: String,
    pub target: String,
    pub source: String,
    pub size_bytes: u64,
    pub rel_path: String,
    pub bytes: Vec<u8>,
    pub rebuild: Option<RebuildJob>,
}

#[derive(Clone)]
pub struct RebuildJob {
    pub chain: Vec<String>,
    #[allow(dead_code)]
    pub entry_index: usize,
    pub name: u64,
    pub hash32: Option<u32>,
    pub ty: Option<u8>,
    pub virt: u64,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct FeaturedModel {
    pub label: String,
    pub archive_chain: Vec<String>,
    pub entry_index: usize,
    pub name: String,
    pub ext: String,
    pub category: String,
    pub size: u64,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TtpfPoolDto {
    pub path: String,
    pub name: String,
    pub category: String,
    pub file_size: u64,
    pub texture_count: usize,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RpfArchiveDto {
    pub path: String,
    pub name: String,
    pub size: u64,
    pub entry_count: u32,
    pub category: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct CrumbDto {
    pub label: String,
    pub archive_chain: Vec<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RpfEntryDto {
    pub entry_index: usize,
    pub name: String,
    pub hash64: String,
    pub ext: String,
    pub kind: String,
    pub size: u64,
    pub is_archive: bool,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RpfTreeResponse {
    pub archive_chain: Vec<String>,
    pub breadcrumbs: Vec<CrumbDto>,
    pub total: usize,
    pub entries: Vec<RpfEntryDto>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ModelHitDto {
    pub name: String,
    pub ext: String,
    pub category: String,
    pub archive_label: String,
    pub archive_chain: Vec<String>,
    pub entry_index: usize,
    pub size: u64,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct CategoryCounts {
    pub all: usize, pub vehicles: usize, pub peds: usize, pub props: usize, pub weapons: usize, pub world: usize,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ModelIndexPage {
    pub total: usize,
    pub offset: usize,
    pub limit: usize,
    pub indexing: bool,
    pub category_counts: CategoryCounts,
    pub items: Vec<ModelHitDto>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ModelDetailDto {
    pub name: String,
    pub ext: String,
    pub archive_label: String,
    pub size: u64,
    pub drawable_count: usize,
    pub vertex_count: usize,
    pub triangle_count: usize,
    pub bone_count: usize,
    pub submeshes: Vec<crate::v4::ModelSubmeshDto>,
    pub bones: Vec<crate::v4::BoneDto>,
    pub sibling_ztd: Option<String>,
    pub shaders: Vec<String>,
    pub texture_names: Vec<String>,
    pub bounds_min: [f32; 3],
    pub bounds_max: [f32; 3],
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ZtdTextureDto {
    pub index: usize,
    pub name: String,
    pub width: u32,
    pub height: u32,
    pub format: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ZtdInfoDto {
    pub name: String,
    pub count: usize,
    pub textures: Vec<ZtdTextureDto>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RpfDocumentDto {
    pub name: String,
    pub ext: String,
    pub format: String,
    pub size: u64,
    pub editable: bool,
    pub text: String,
    pub hex_bytes: Vec<u8>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StagedChangeDto {
    pub id: String,
    pub kind: String,
    pub title: String,
    pub target: String,
    pub source: String,
    pub size_bytes: u64,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct InstallResultDto {
    pub mod_dir: String,
    pub files: usize,
    pub reload: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RunnerModItem {
    pub id: String,
    pub name: String,
    pub version: String,
    pub file_count: usize,
    pub kind: String,
    pub path: String,
    pub has_manifest: bool,
}

#[derive(Clone)]
pub struct BootExtras {
    pub exe_found: bool,
    pub rpf_unlocked: bool,
    pub rpf_status: String,
    pub rpf_count: usize,
    pub ttpf_count: usize,
    pub featured_models: Vec<FeaturedModel>,
    pub ttpf_pools: Vec<TtpfPoolDto>,
    pub rpf_archives: Vec<RpfArchiveDto>,
}

pub fn game_dir_of(state: &StudioState) -> Option<PathBuf> {
    if let Ok(guard) = state.game_override.lock() {
        if let Some(path) = guard.clone() {
            if path.is_dir() {
                return Some(path);
            }
        }
    }
    None
}

pub fn set_game_dir(state: &StudioState, path: &Path) -> Result<(), String> {
    let canon = commands::canonical_path(path)?;
    if !canon.join("game_scarlett_master.exe").is_file() {
        return Err(format!("game_scarlett_master.exe is not in {}", canon.display()));
    }
    // Workbench construction takes the session and model locks in this order.
    let mut workbench = state.workbench.lock().map_err(|e| e.to_string())?;
    let mut root = state.game_override.lock().map_err(|e| e.to_string())?;
    let mut session = state.session.lock().map_err(|e| e.to_string())?;
    let mut models = state.model_index.lock().map_err(|e| e.to_string())?;
    let mut textures = state.model_textures.lock().map_err(|e| e.to_string())?;
    if let Some(old) = session.take() {
        old.archives.lock().map_err(|e| e.to_string())?.clear();
        old.ztd_cache.lock().map_err(|e| e.to_string())?.clear();
    }
    *root = Some(canon);
    *models = None;
    *textures = Default::default();
    *workbench = Default::default();
    Ok(())
}

pub fn session(state: &StudioState, game: &Path) -> Result<Arc<RpfSession>, String> {
    let root = state.game_override.lock().map_err(|e| e.to_string())?;
    if root.as_deref().is_some_and(|path| path != game) {
        return Err("game folder changed".into());
    }
    let mut slot = state.session.lock().map_err(|e| e.to_string())?;
    if let Some(existing) = slot.as_ref() {
        if existing.game == game {
            return Ok(Arc::clone(existing));
        }
    }
    let exe_path = game.join("game_scarlett_master.exe");
    let exe = Exe::load(&exe_path).map_err(|err| format!("loading {}: {err:#}", exe_path.display()))?;
    let built = Arc::new(RpfSession {
        exe: Arc::new(exe),
        game: game.to_path_buf(),
        archives: Mutex::default(),
        ztd_cache: Mutex::default(),
    });
    *slot = Some(Arc::clone(&built));
    Ok(built)
}

fn rpf_entry_count(path: &Path) -> u32 {
    let mut raw = [0; 0x28];
    if File::open(path).and_then(|mut file| file.read_exact(&mut raw)).is_err()
        || (&raw[..4] != b"9FPR" && &raw[..4] != vise_rpf9::MAGIC)
    {
        return 0;
    }
    // The unencrypted column header stores the count at +0x24.
    u32::from_le_bytes(raw[0x24..].try_into().unwrap())
}

pub fn extras(state: &StudioState, game: Option<&Path>) -> BootExtras {
    let Some(game) = game else {
        return BootExtras {
            exe_found: false,
            rpf_unlocked: false,
            rpf_status: "No game folder".into(),
            rpf_count: 0,
            ttpf_count: 0,
            featured_models: Vec::new(),
            ttpf_pools: Vec::new(),
            rpf_archives: Vec::new(),
        };
    };
    let exe_path = game.join("game_scarlett_master.exe");
    let exe_found = exe_path.is_file();
    let opened = if exe_found { session(state, game).ok() } else { None };
    let rpf_unlocked = opened.is_some();
    let archives = list_rpfs(game);
    let mut rpf_archives = Vec::new();
    for path in &archives {
        let size = fs::metadata(path).map(|m| m.len()).unwrap_or(0);
        let name = file_name(path);
        let entry_count = rpf_entry_count(path);
        rpf_archives.push(RpfArchiveDto {
            path: path.display().to_string(),
            name: name.clone(),
            size,
            entry_count,
            category: rpf_category(&name),
        });
    }
    let ttpf_pools = crate::v4::pool_summaries(state, game);
    let featured_models = if opened.is_some() {
        index_models(state, game, Some("all"), None, 0, 1, None)
            .ok()
            .and_then(|_| state.model_index.lock().ok())
            .and_then(|guard| guard.as_ref().map(|all| featured_from(all)))
            .unwrap_or_default()
    } else {
        Vec::new()
    };
    BootExtras {
        exe_found,
        rpf_unlocked,
        rpf_status: if rpf_unlocked {
            "RPF9 Unlocked via game_scarlett_master.exe".into()
        } else if exe_found {
            "game_scarlett_master.exe found, unlock failed".into()
        } else {
            "game_scarlett_master.exe missing".into()
        },
        rpf_count: rpf_archives.len(),
        ttpf_count: ttpf_pools.len(),
        featured_models,
        ttpf_pools,
        rpf_archives,
    }
}

pub fn hint_game() -> Option<PathBuf> {
    let path = PathBuf::from(GAME_HINT);
    path.is_dir().then_some(path)
}

fn featured_from(all: &[IndexedModel]) -> Vec<FeaturedModel> {
    let mut out = Vec::new();
    for cat in ["vehicles", "weapons", "props", "peds"] {
        let mut n = 0;
        for m in all.iter().filter(|m| m.category == cat && !hex_name(&m.name)) {
            out.push(FeaturedModel {
                label: format!("{} / {}", m.archive_label, m.name),
                archive_chain: m.archive_chain.clone(),
                entry_index: m.entry_index,
                name: m.name.clone(),
                ext: m.ext.clone(),
                category: m.category.clone(),
                size: m.size,
            });
            n += 1;
            if n == 2 {
                break;
            }
        }
    }
    out
}

pub fn index_models(state: &StudioState, game: &Path, category: Option<&str>, query: Option<&str>, offset: usize, limit: usize, hide_lod_variants: Option<bool>) -> Result<ModelIndexPage, String> {
    let session = session(state, game)?;
    let all = {
        let current = state.session.lock().map_err(|e| e.to_string())?;
        if !current.as_ref().is_some_and(|active| Arc::ptr_eq(active, &session)) {
            return Err("game folder changed".into());
        }
        let cache = state.model_index.lock().map_err(|e| e.to_string())?;
        cache.as_ref().map(Arc::clone)
    };
    let all = match all {
        Some(cached) => cached,
        None => {
            let built = Arc::new(build_model_index(&session));
            let current = state.session.lock().map_err(|e| e.to_string())?;
            if !current.as_ref().is_some_and(|active| Arc::ptr_eq(active, &session)) {
                return Err("game folder changed".into());
            }
            let mut cache = state.model_index.lock().map_err(|e| e.to_string())?;
            Arc::clone(cache.get_or_insert_with(|| Arc::clone(&built)))
        }
    };
    let cat = category.unwrap_or("all");
    let q = query.unwrap_or("").trim().to_ascii_lowercase();
    let hide_lod = hide_lod_variants.unwrap_or(true);
    let visible: Vec<&IndexedModel> = all
        .iter()
        .filter(|m| !hide_lod || !crate::v4::is_lod_variant(&m.name))
        .collect();
    let count = |cat: &str| visible.iter().filter(|m| m.category == cat).count();
    let category_counts = CategoryCounts {
        all: visible.len(),
        vehicles: count("vehicles"),
        peds: count("peds"),
        props: count("props"),
        weapons: count("weapons"),
        world: count("world"),
    };
    let filtered: Vec<&IndexedModel> = visible
        .into_iter()
        .filter(|m| cat == "all" || cat.is_empty() || m.category == cat)
        .filter(|m| q.is_empty() || m.name.to_ascii_lowercase().contains(&q) || m.archive_label.to_ascii_lowercase().contains(&q))
        .collect();
    let total = filtered.len();
    let limit = limit.clamp(1, 500);
    let items = filtered
        .into_iter()
        .skip(offset)
        .take(limit)
        .cloned()
        .map(hit_dto)
        .collect();
    Ok(ModelIndexPage {
        total,
        offset,
        limit,
        indexing: false,
        category_counts,
        items,
    })
}

const PER_CATEGORY: usize = 2000;
const OPEN_PER_CATEGORY: usize = 12;

fn build_model_index(session: &RpfSession) -> Vec<IndexedModel> {
    let names = vise_vicerpf::nameset::bundled();
    let mut planned: Vec<PlannedArchive> = Vec::new();
    let (primary, extra) = model_roots(&session.game);
    discover_plans(session, names, &primary, &mut planned);
    let covered = ["vehicles", "weapons", "props", "peds", "world"]
        .iter()
        .all(|cat| planned.iter().any(|p| p.category == *cat));
    if !covered {
        discover_plans(session, names, &extra, &mut planned);
    }
    planned.sort_by(|a, b| b.rank.cmp(&a.rank).then_with(|| a.root.cmp(&b.root)).then_with(|| a.child.cmp(&b.child)));
    let mut hits = Vec::new();
    for cat in ["vehicles", "weapons", "props", "peds", "world"] {
        let mine: Vec<&PlannedArchive> = planned.iter().filter(|p| p.category == cat).collect();
        let share = if mine.is_empty() {
            PER_CATEGORY
        } else {
            (PER_CATEGORY / mine.len().min(OPEN_PER_CATEGORY)).clamp(150, PER_CATEGORY)
        };
        let mut got = 0usize;
        let mut opened = 0usize;
        let mut held: Option<(PathBuf, Archive)> = None;
        for plan in mine {
            if got >= PER_CATEGORY || opened >= OPEN_PER_CATEGORY {
                break;
            }
            if held.as_ref().is_none_or(|(path, _)| path != &plan.root) {
                let Ok(archive) = Archive::open(&session.exe, &plan.root) else { continue };
                held = Some((plan.root.clone(), archive));
            }
            let Some((_, archive)) = held.as_ref() else { continue };
            let token = plan.child.clone();
            let Ok(index) = find_entry(&session.exe, names, archive, &token) else { continue };
            let Some(entry) = archive.entries.get(index) else { continue };
            let Ok(child) = archive.nested(&session.exe, entry, &token) else { continue };
            opened += 1;
            let chain = vec![plan.root.display().to_string(), token];
            let label = format!("{} / {}", plan.root_label, plan.child);
            let room = share.min(PER_CATEGORY - got);
            let before = hits.len();
            harvest_models(session, names, &child, &chain, &label, cat, room, &mut hits);
            got += hits.len() - before;
        }
    }
    hits
}

fn discover_plans(session: &RpfSession, names: &Names, roots: &[PathBuf], planned: &mut Vec<PlannedArchive>) {
    for root in roots {
        let Ok(archive) = Archive::open(&session.exe, root) else { continue };
        let root_label = file_name(root);
        for entry in &archive.entries {
            if entry.ty != Some(0) {
                continue;
            }
            let (stem, ext, file) = entry_names(&session.exe, names, entry);
            let tail = stem.rsplit(['\\', '/']).next().unwrap_or(&stem);
            let child = if ext.is_empty() {
                format!("{tail}.rpf")
            } else {
                file.rsplit(['\\', '/']).next().unwrap_or(&file).to_string()
            };
            let Some(category) = bucket_of(&child) else { continue };
            planned.push(PlannedArchive {
                root: root.clone(),
                root_label: root_label.clone(),
                child,
                category,
                rank: archive_rank(category, tail),
            });
        }
    }
}

struct PlannedArchive {
    root: PathBuf,
    root_label: String,
    child: String,
    category: &'static str,
    rank: u8,
}

fn model_roots(game: &Path) -> (Vec<PathBuf>, Vec<PathBuf>) {
    let mut primary = Vec::new();
    for name in ["levels.rpf", "data.rpf", "packs.rpf"] {
        let path = game.join(name);
        if path.is_file() {
            primary.push(path);
        }
    }
    let mut extra = Vec::new();
    let pack = game.join("pack");
    if let Ok(rd) = fs::read_dir(&pack) {
        for entry in rd.flatten() {
            if !entry.path().is_dir() {
                continue;
            }
            let Ok(inner) = fs::read_dir(entry.path()) else { continue };
            for file in inner.flatten() {
                let path = file.path();
                let name = file_name(&path).to_ascii_lowercase();
                if name.ends_with(".rpf") && !name.contains("bvh") {
                    extra.push(path);
                }
            }
        }
    }
    (primary, extra)
}

fn bucket_of(file: &str) -> Option<&'static str> {
    let n = file.rsplit(['\\', '/']).next().unwrap_or(file).to_ascii_lowercase();
    if n.contains("bvh") || n.contains("metadata") || n.contains("bound") || n.contains("occl") || n.contains("motion") {
        return None;
    }
    if n.starts_with("vehicles_") {
        return Some("vehicles");
    }
    if n == "weapons.rpf" || n == "weaponsweeps.rpf" {
        return Some("weapons");
    }
    if n.starts_with("metaped") {
        return Some("peds");
    }
    if n.starts_with("am_") {
        return Some("props");
    }
    if n.starts_with("int_") || n.contains("_merged.rpf") || is_sector_tile(&n) {
        return Some("world");
    }
    None
}

fn is_sector_tile(name: &str) -> bool {
    let stem = name.trim_end_matches(".rpf");
    let mut parts = stem.split('_');
    let a = parts.next().unwrap_or("");
    let b = parts.next().unwrap_or("");
    if parts.next().is_some() || a.len() != 3 || b.len() != 3 {
        return false;
    }
    let a_b = a.as_bytes();
    let b_b = b.as_bytes();
    (a_b[0] == b'n' || a_b[0] == b's')
        && a_b[1].is_ascii_digit()
        && a_b[2].is_ascii_digit()
        && (b_b[0] == b'e' || b_b[0] == b'w')
        && b_b[1].is_ascii_digit()
        && b_b[2].is_ascii_digit()
}

fn archive_rank(category: &str, stem: &str) -> u8 {
    let n = stem.to_ascii_lowercase();
    match category {
        "vehicles" => {
            if n.contains("cars") {
                90
            } else if n.contains("bike") || n.contains("boat") || n.contains("plane") || n.contains("heli") || n.contains("air") {
                70
            } else {
                40
            }
        }
        "weapons" => {
            if n == "weapons" {
                90
            } else {
                50
            }
        }
        "props" => {
            if n.contains("furniture") || n.contains("ornament") {
                90
            } else if n.contains("fastfood") || n.contains("barrel") || n.contains("light") {
                60
            } else {
                30
            }
        }
        "peds" => {
            if n.contains("fragment") || n.contains("head") || n.contains("player") {
                90
            } else if n.contains("animal") || n.contains("cutscene") {
                70
            } else if n.contains("hand") {
                10
            } else {
                40
            }
        }
        "world" => {
            if n.starts_with("int_") {
                80
            } else if n.contains("merged") {
                70
            } else {
                40
            }
        }
        _ => 0,
    }
}

fn harvest_models(
    session: &RpfSession,
    names: &Names,
    archive: &Archive,
    chain: &[String],
    label: &str,
    category: &str,
    room: usize,
    out: &mut Vec<IndexedModel>,
) {
    if room == 0 {
        return;
    }
    let mut named = Vec::new();
    let mut hashed = Vec::new();
    for (index, entry) in archive.entries.iter().enumerate() {
        let (stem, ext, file) = entry_names(&session.exe, names, entry);
        if !MODEL_EXTS.contains(&ext.as_str()) {
            continue;
        }
        let hit = IndexedModel {
            category: category.to_string(),
            name: file,
            ext,
            archive_label: label.to_string(),
            archive_chain: chain.to_vec(),
            entry_index: index,
            size: entry.size,
        };
        if hex_name(&stem) {
            hashed.push(hit);
        } else {
            named.push(hit);
        }
    }
    named.sort_by(|a, b| a.name.to_ascii_lowercase().cmp(&b.name.to_ascii_lowercase()));
    hashed.sort_by(|a, b| a.name.cmp(&b.name));
    let mut left = room;
    for hit in named.into_iter().chain(hashed) {
        if left == 0 {
            break;
        }
        out.push(hit);
        left -= 1;
    }
}

fn hex_name(name: &str) -> bool {
    let tail = name.rsplit(['\\', '/']).next().unwrap_or(name);
    let stem = tail.rsplit_once('.').map(|(stem, _)| stem).unwrap_or(tail);
    let stem = stem.strip_prefix("0x").unwrap_or(stem);
    stem.len() >= 8 && stem.bytes().all(|b| b.is_ascii_hexdigit())
}

fn hit_dto(m: IndexedModel) -> ModelHitDto {
    ModelHitDto {
        name: m.name,
        ext: m.ext,
        category: m.category,
        archive_label: m.archive_label,
        archive_chain: m.archive_chain,
        entry_index: m.entry_index,
        size: m.size,
    }
}

// Archive is not Clone. The workbench requires ownership, but can share the
// underlying file and reuse the decrypted tables without reopening the chain.
pub fn open_chain(session: &RpfSession, chain: &[String]) -> Result<(Archive, Vec<String>), String> {
    let a = cached_chain(session, chain)?;
    Ok((owned_archive(&a), chain.to_vec()))
}

fn owned_archive(a: &Archive) -> Archive {
    Archive {
        path: a.path.clone(),
        src: Arc::clone(&a.src),
        base: a.base,
        label: a.label.clone(),
        header: vicerpf_core::rpf::Header { raw: a.header.raw },
        entries: a.entries.clone(),
        columns: a.columns.clone(),
        len: a.len,
        toc_chunks: a.toc_chunks.clone(),
        platform: a.platform,
    }
}

pub(crate) fn cached_chain(session: &RpfSession, chain: &[String]) -> Result<Arc<Archive>, String> {
    const MAX_ARCHIVES: usize = 24;
    let root = chain.first().ok_or("archiveChain is empty")?;
    {
        let mut cache = session.archives.lock().map_err(|e| e.to_string())?;
        // An exact hit also works for a deep chain whose root was evicted.
        if let Some(i) = cache.iter().position(|(key, _)| key == chain) {
            let hit = cache.remove(i).unwrap();
            let archive = Arc::clone(&hit.1);
            cache.push_front(hit);
            return Ok(archive);
        }
    }
    let mut parent: Option<Arc<Archive>> = None;
    for depth in 1..=chain.len() {
        let prefix = &chain[..depth];
        let hit = {
            let mut cache = session.archives.lock().map_err(|e| e.to_string())?;
            if let Some(i) = cache.iter().position(|(key, _)| key == prefix) {
                let entry = cache.remove(i).unwrap();
                let archive = Arc::clone(&entry.1);
                cache.push_front(entry);
                Some(archive)
            } else {
                None
            }
        };
        let archive = match hit {
            Some(existing) => existing,
            None => {
                let opened = if let Some(ref archive) = parent {
                    let names = vise_vicerpf::nameset::bundled();
                    let i = find_entry(&session.exe, names, archive, &chain[depth - 1])?;
                    let entry = &archive.entries[i];
                    let (_, _, file) = entry_names(&session.exe, names, entry);
                    archive.nested(&session.exe, entry, &file)
                } else {
                    Archive::open(&session.exe, Path::new(root))
                };
                let opened = Arc::new(opened.map_err(|e| format!("{e:#}"))?);
                let mut cache = session.archives.lock().map_err(|e| e.to_string())?;
                if let Some(i) = cache.iter().position(|(key, _)| key == prefix) {
                    let existing = cache.remove(i).unwrap();
                    let arch = Arc::clone(&existing.1);
                    cache.push_front(existing);
                    arch
                } else {
                    cache.push_front((prefix.to_vec(), Arc::clone(&opened)));
                    cache.truncate(MAX_ARCHIVES);
                    opened
                }
            }
        };
        parent = Some(archive);
    }
    parent.ok_or_else(|| "archiveChain is empty".into())
}

fn find_entry(exe: &Exe, names: &Names, archive: &Archive, token: &str) -> Result<usize, String> {
    let token = token.trim();
    if let Some(rest) = token.strip_prefix('#') {
        let index: usize = rest.parse().map_err(|_| format!("bad index {token}"))?;
        if index >= archive.entries.len() {
            return Err(format!("entry {index} is outside {}", archive.entries.len()));
        }
        return Ok(index);
    }
    let bare = token.rsplit(['\\', '/']).next().unwrap_or(token);
    for (i, entry) in archive.entries.iter().enumerate() {
        let (stem, _, file) = entry_names(exe, names, entry);
        let stem_tail = stem.rsplit(['\\', '/']).next().unwrap_or(&stem);
        let file_tail = file.rsplit(['\\', '/']).next().unwrap_or(&file);
        let hex = format!("{:016x}", entry.name);
        if file.eq_ignore_ascii_case(bare)
            || stem.eq_ignore_ascii_case(bare)
            || file_tail.eq_ignore_ascii_case(bare)
            || stem_tail.eq_ignore_ascii_case(bare)
            || hex.eq_ignore_ascii_case(bare.trim_start_matches("0x"))
        {
            return Ok(i);
        }
    }
    Err(format!("no entry named {token}"))
}

pub fn tree(session: &RpfSession, chain: &[String], query: Option<&str>, filter_kind: Option<&str>) -> Result<RpfTreeResponse, String> {
    let archive = cached_chain(session, chain)?;
    let walked = chain.to_vec();
    let names = vise_vicerpf::nameset::bundled();
    let q = query.unwrap_or("").trim().to_ascii_lowercase();
    let kind_filter = filter_kind.unwrap_or("").trim().to_ascii_lowercase();
    let mut entries = Vec::new();
    for (index, entry) in archive.entries.iter().enumerate() {
        let (_, ext, file) = entry_names(&session.exe, names, entry);
        let is_archive = entry.ty == Some(0) && archive.is_archive(entry);
        let kind = if is_archive { "archive" } else { kind_of(&ext) };
        if !q.is_empty() && !file.to_ascii_lowercase().contains(&q) {
            continue;
        }
        if !kind_filter.is_empty() && kind_filter != "all" && kind != kind_filter {
            continue;
        }
        entries.push(RpfEntryDto {
            entry_index: index,
            name: file,
            hash64: format!("0x{:016x}", entry.name),
            ext,
            kind: kind.into(),
            size: entry.size,
            is_archive,
        });
    }
    let total = entries.len();
    let mut breadcrumbs = Vec::new();
    for i in 0..walked.len() {
        let label = walked[i].rsplit(['\\', '/']).next().unwrap_or(&walked[i]).to_string();
        breadcrumbs.push(CrumbDto {
            label,
            archive_chain: walked[..=i].to_vec(),
        });
    }
    Ok(RpfTreeResponse {
        archive_chain: walked,
        breadcrumbs,
        total,
        entries,
    })
}

pub fn read_entry(session: &RpfSession, chain: &[String], entry_index: usize) -> Result<(Archive, Entry, Vec<u8>, String, String), String> {
    let (archive, entry, bytes, ext, name) = shared_entry(session, chain, entry_index)?;
    Ok((owned_archive(&archive), entry, bytes, ext, name))
}

pub(crate) fn shared_entry(session: &RpfSession, chain: &[String], entry_index: usize) -> Result<(Arc<Archive>, Entry, Vec<u8>, String, String), String> {
    let archive = cached_chain(session, chain)?;
    let entry = archive.entries.get(entry_index).cloned().ok_or("entry index outside the archive")?;
    let names = vise_vicerpf::nameset::bundled();
    let (_, ext, file) = entry_names(&session.exe, names, &entry);
    let bytes = archive.read(&session.exe, &entry).map_err(|e| format!("{e:#}"))?;
    Ok((archive, entry, bytes, ext, file))
}

pub fn decode_drawables(bytes: &[u8], virt: u64) -> Result<Vec<Drawable>, String> {
    model::drawables(bytes, virt as usize).map_err(|e| format!("{e:#}"))
}

fn strongest_weights(joints: [u16; 8], weights: [u8; 8]) -> ([u16; 4], [f32; 4]) {
    let mut order = [0, 1, 2, 3, 4, 5, 6, 7];
    order.sort_by_key(|&i| std::cmp::Reverse(weights[i]));
    let top = [order[0], order[1], order[2], order[3]];
    let sum: f32 = top.iter().map(|&i| f32::from(weights[i])).sum();
    let normalized = if sum > 0.0 {
        top.map(|i| f32::from(weights[i]) / sum)
    } else {
        [1.0, 0.0, 0.0, 0.0]
    };
    (top.map(|i| joints[i]), normalized)
}

pub fn mesh_from_drawables(name: &str, ds: &[Drawable]) -> Result<MeshBuffers, String> {
    let mut positions = Vec::new();
    let mut normals = Vec::new();
    let mut uvs = Vec::new();
    let mut indices = Vec::new();
    let mut joints = Vec::new();
    let mut weights = Vec::new();
    let mut want_n = false;
    let mut want_uv = false;
    let mut want_skin = false;
    for d in ds {
        for g in &d.geometries {
            if !g.normals.is_empty() {
                want_n = true;
            }
            if g.uvs.as_ref().is_some_and(|u| !u.is_empty()) {
                want_uv = true;
            }
            if !g.joints.is_empty() {
                want_skin = true;
            }
        }
    }
    let mut min = [f32::MAX; 3];
    let mut max = [f32::MIN; 3];
    let mut any = false;
    for d in ds {
        for g in &d.geometries {
            let base = positions.len() as u32;
            for (i, p) in g.positions.iter().enumerate() {
                positions.push(*p);
                any = true;
                for k in 0..3 {
                    min[k] = min[k].min(p[k]);
                    max[k] = max[k].max(p[k]);
                }
                if want_n {
                    normals.push(g.normals.get(i).copied().unwrap_or([0.0, 0.0, 1.0]));
                }
                if want_uv {
                    uvs.push(g.uvs.as_ref().and_then(|u| u.get(i)).copied().unwrap_or([0.0, 0.0]));
                }
                if want_skin {
                    let j = g.joints.get(i).copied().unwrap_or([0; 8]);
                    let w = g.weights.get(i).copied().unwrap_or([0; 8]);
                    let (bones, normalized) = strongest_weights(j, w);
                    joints.push(bones);
                    weights.push(normalized);
                }
            }
            for index in &g.indices {
                indices.push(base + *index);
            }
        }
    }
    if !any {
        return Err(format!("{name} has no decoded vertices"));
    }
    Ok(MeshBuffers {
        name: name.into(),
        material: "gta6".into(),
        lod: 0,
        positions,
        normals,
        uvs,
        indices,
        joints,
        weights,
        aabb_min: min,
        aabb_max: max,
    })
}

pub fn detail_of(name: &str, ext: &str, label: &str, size: u64, bytes: &[u8], virt: u64, ds: &[Drawable]) -> ModelDetailDto {
    let mesh = mesh_from_drawables(name, ds).ok();
    let (vertex_count, triangle_count, bounds_min, bounds_max) = match &mesh {
        Some(m) => (m.positions.len(), m.indices.len() / 3, m.aabb_min, m.aabb_max),
        None => (0, 0, [0.0; 3], [0.0; 3]),
    };
    let bone_count = ds.iter().map(|d| d.bones.len()).sum();
    let mut shaders = Vec::new();
    if let Ok(groups) = model::shader_names(bytes, virt as usize) {
        for (i, group) in groups.iter().enumerate() {
            if group.is_empty() {
                shaders.push(format!("shader_{i}"));
            } else {
                shaders.push(group.iter().map(|h| format!("0x{h:08x}")).collect::<Vec<_>>().join(","));
            }
        }
    }
    let mut texture_names = Vec::new();
    for d in ds {
        for hash in d.diffuse.iter().chain(d.bump.iter()).flatten() {
            texture_names.push(format!("{hash:016x}"));
        }
    }
    texture_names.sort();
    texture_names.dedup();
    ModelDetailDto {
        name: name.into(),
        ext: ext.into(),
        archive_label: label.into(),
        size,
        drawable_count: ds.len(),
        vertex_count,
        triangle_count,
        bone_count,
        submeshes: crate::v4::submesh_details(ds, bytes, virt),
        bones: crate::v4::bone_details(ds),
        sibling_ztd: None,
        shaders,
        texture_names,
        bounds_min,
        bounds_max,
    }
}

pub fn document_of(name: &str, ext: &str, bytes: &[u8], virt: u64) -> Result<RpfDocumentDto, String> {
    // The PSO writer validates tags against lowercase hashes. A case-sensitive
    // dictionary hit alone would make its own exported XML fail readback.
    let writable_name = |hash| crate::v4::xml_name(hash)
        .filter(|name| vicerpf_core::hash::joaat(name) == hash);
    let dict = Dict(&writable_name);
    let (format, text, editable) = if bytes.starts_with(b"PSIN") {
        let dom = PsinContainer::parse(bytes).ok().and_then(|parsed| parsed.dom);
        if let Some(dom) = dom.filter(|dom| !dom.nodes.is_empty()) {
            ("XML (PSIN)".into(), dom.to_xml(&Dict(&crate::v4::xml_name)), true)
        } else if let Some(xml) = pso::to_xml(bytes, virt, &dict).map_err(|e| format!("{e:#}"))? {
            ("XML (PSIN)".into(), xml, true)
        } else {
            ("PSIN".into(), String::new(), false)
        }
    } else if let Some(at) = bytes.windows(4).position(|w| w == rbf::MAGIC) {
        let xml = rbf::to_xml(&bytes[at..]).map_err(|e| format!("{e:#}"))?;
        ("XML (RBF0)".into(), xml, true)
    } else if let Ok(Some(xml)) = pso::to_xml(bytes, virt, &dict) {
        ("XML (PSO)".into(), xml, true)
    } else if let Some(text) = std::str::from_utf8(bytes).ok().filter(|s| s.trim_start().starts_with('<')) {
        ("XML (UTF-8)".into(), text.to_string(), true)
    } else if let Some(at) = bytes.windows(5).position(|w| w == b"<?xml" || w == b"<CHan" || w == b"<Item") {
        ("XML (embedded)".into(), String::from_utf8_lossy(&bytes[at..bytes.len().min(at + 4096)]).to_string(), false)
    } else if let Ok(text) = std::str::from_utf8(bytes) {
        if text.chars().take(256).all(|c| c == '\n' || c == '\r' || c == '\t' || !c.is_control()) {
            ("UTF-8".into(), text.to_string(), false)
        } else {
            ("binary".into(), String::new(), false)
        }
    } else {
        ("binary".into(), String::new(), false)
    };
    let hex_len = bytes.len().min(2048);
    Ok(RpfDocumentDto {
        name: name.into(),
        ext: ext.into(),
        format,
        size: bytes.len() as u64,
        editable,
        text,
        hex_bytes: bytes[..hex_len].to_vec(),
    })
}

fn cached_ztd_textures(
    session: &RpfSession,
    chain: &[String],
    entry_index: usize,
) -> Result<Arc<(String, Vec<texture::Texture>)>, String> {
    const MAX_ZTD_DICTS: usize = 8;
    {
        let mut cache = session.ztd_cache.lock().map_err(|e| e.to_string())?;
        if let Some(i) = cache
            .iter()
            .position(|((c, idx), _)| *idx == entry_index && c.as_slice() == chain)
        {
            let hit = cache.remove(i).unwrap();
            let parsed = Arc::clone(&hit.1);
            cache.push_front(hit);
            return Ok(parsed);
        }
    }
    let (_a, entry, bytes, _ext, file) = shared_entry(session, chain, entry_index)?;
    let texs = texture::dictionary(session.exe.platform, &bytes, entry.virt as usize)
        .map_err(|e| format!("{e:#}"))?;
    let built = Arc::new((file, texs));
    let mut cache = session.ztd_cache.lock().map_err(|e| e.to_string())?;
    if let Some(i) = cache
        .iter()
        .position(|((c, idx), _)| *idx == entry_index && c.as_slice() == chain)
    {
        let existing = cache.remove(i).unwrap();
        let parsed = Arc::clone(&existing.1);
        cache.push_front(existing);
        return Ok(parsed);
    }
    cache.push_front(((chain.to_vec(), entry_index), Arc::clone(&built)));
    cache.truncate(MAX_ZTD_DICTS);
    Ok(built)
}

fn px_to_rgba8(image: texture::Image) -> (u32, u32, Vec<u8>) {
    let rgba = match image.kind {
        texture::Px::Rgba8 => image.px,
        texture::Px::Grey16 => image
            .px
            .chunks_exact(2)
            .flat_map(|p| {
                let v = p[1];
                [v, v, v, 255]
            })
            .collect(),
        texture::Px::Rgba16 => image
            .px
            .chunks_exact(8)
            .flat_map(|p| [p[1], p[3], p[5], p[7]])
            .collect(),
    };
    (image.width, image.height, rgba)
}

fn ztd_tex_rgba(
    tex: &texture::Texture,
    max_dim: Option<u32>,
) -> Result<(u32, u32, u32, u32, String, Vec<u8>), String> {
    let (image, mip) = if let Some(cap) = max_dim.filter(|&c| c > 0) {
        texture::preview_pixels(tex, cap).map_err(|e| format!("{e:#}"))?
    } else {
        let lv0 = texture::level0(tex).map_err(|e| format!("{e:#}"))?;
        let img = texture::pixels(tex, &lv0).map_err(|e| format!("{e:#}"))?;
        (img, 0)
    };
    let (w, h, rgba) = px_to_rgba8(image);
    let (w, h, rgba) = commands::resize_rgba_to_max_dim(w, h, rgba, max_dim)?;
    Ok((w, h, mip, tex.levels, format!("dxgi:{}", tex.format.dxgi), rgba))
}

fn ztd_info_from(name: &str, texs: &[texture::Texture]) -> ZtdInfoDto {
    let textures = texs
        .iter()
        .enumerate()
        .map(|(index, t)| ZtdTextureDto {
            index,
            name: t.name.clone(),
            width: t.width,
            height: t.height,
            format: format!("dxgi:{}", t.format.dxgi),
        })
        .collect::<Vec<_>>();
    let count = textures.len();
    ZtdInfoDto {
        name: name.into(),
        count,
        textures,
    }
}

pub fn stage_push(state: &StudioState, item: StagedChange) -> Result<StagedChangeDto, String> {
    let dto = staged_dto(&item);
    let mut staged = state.staged.lock().map_err(|e| e.to_string())?;
    if let Some(previous) = staged.iter_mut().find(|old| old.rel_path == item.rel_path) {
        *previous = item;
    } else {
        staged.push(item);
    }
    Ok(dto)
}

pub fn staged_list(state: &StudioState) -> Result<Vec<StagedChangeDto>, String> {
    Ok(state.staged.lock().map_err(|e| e.to_string())?.iter().map(staged_dto).collect())
}

fn staged_dto(item: &StagedChange) -> StagedChangeDto {
    StagedChangeDto {
        id: item.id.clone(),
        kind: item.kind.clone(),
        title: item.title.clone(),
        target: item.target.clone(),
        source: item.source.clone(),
        size_bytes: item.size_bytes,
    }
}

fn pool_rel(path: &str, game: Option<&Path>) -> Result<String, String> {
    let normalized = path.replace('/', "\\");
    let lower = normalized.to_ascii_lowercase();
    let rel = if let Some(tail) = game.and_then(|root| Path::new(&normalized).strip_prefix(root).ok()) {
        tail.to_string_lossy().into_owned()
    } else if let Some(i) = ["\\pack\\", "\\data\\ttdb\\"].iter().find_map(|part| lower.find(part)) {
        normalized[i + 1..].to_string()
    } else {
        normalized
    };
    if !vise_ttpf::valid_pool_rel(&rel) {
        return Err("expected a game-relative texture pool path".into());
    }
    Ok(rel)
}

pub fn stage_texture(pool_path: &str, key_hex: &str, png_path: &str, _format: &str) -> Result<StagedChange, String> {
    texture_from_pool(Path::new(pool_path), &pool_rel(pool_path, None)?, key_hex, png_path)
}

fn texture_from_pool(path: &Path, rel_pool: &str, key_hex: &str, png_path: &str) -> Result<StagedChange, String> {
    let key = commands::parse_key_hex(key_hex)?;
    let pool = vise_ttpf::TtpfPool::open(path).map_err(|e| e.to_string())?;
    let index = pool.find_by_key(key).ok_or("texture key missing from stock pool")?;
    // The public pool entry omits tiling. Read just its ETPF descriptor.
    let mut file = File::open(path).map_err(|e| e.to_string())?;
    let mut offset = [0; 4];
    file.seek(SeekFrom::Start(16)).and_then(|_| file.read_exact(&mut offset)).map_err(|e| e.to_string())?;
    let directory = u64::from(u32::from_le_bytes(offset)) << 8;
    let mut descriptor = [0; 16];
    file.seek(SeekFrom::Start(directory + 16 + index as u64 * 16))
        .and_then(|_| file.read_exact(&mut descriptor)).map_err(|e| e.to_string())?;
    let (_, _, _, dxgi, _, _, mode, _) = vise_ttpf::descriptor_fields(&descriptor);
    let src = commands::canonical_path(Path::new(png_path))?;
    let image = image::open(&src).map_err(|e| e.to_string())?.to_rgba8();
    let (width, height) = image.dimensions();
    let bytes = rgba_to_dgtex(&image.into_raw(), width, height, dxgi, ACTION_REPLACE, key, rel_pool, mode).map_err(|e| e.to_string())?;
    let size_bytes = bytes.len() as u64;
    let rel = format!("textures/{key:016X}.dgtex");
    Ok(StagedChange {
        id: new_id(),
        kind: "texture".into(),
        title: format!("{key_hex}.dgtex"),
        target: rel_pool.into(),
        source: src.display().to_string(),
        size_bytes,
        rel_path: rel,
        bytes,
        rebuild: None,
    })
}

pub fn stage_model(session: &RpfSession, chain: &[String], entry_index: usize, glb_path: &str) -> Result<StagedChange, String> {
    let (archive, entry, bytes, _ext, file) = shared_entry(session, chain, entry_index)?;
    let glb_file = commands::canonical_path(Path::new(glb_path))?;
    let glb = fs::read(&glb_file).map_err(|e| e.to_string())?;
    let patched = modeledit::apply(&bytes, entry.virt as usize, &glb).map_err(|e| format!("{e:#}"))?;
    let _ = archive;
    let size_bytes = patched.len() as u64;
    let rel = nested_rel(chain, &file);
    Ok(StagedChange {
        id: new_id(),
        kind: "model".into(),
        title: file.clone(),
        target: chain.join(" / "),
        source: glb_file.display().to_string(),
        size_bytes,
        rel_path: rel,
        bytes: patched,
        rebuild: Some(RebuildJob {
            chain: chain.to_vec(),
            entry_index,
            name: entry.name,
            hash32: entry.hash32,
            ty: entry.ty,
            virt: entry.virt,
        }),
    })
}

pub fn stage_xml(session: &RpfSession, chain: &[String], entry_index: usize, xml_text: &str) -> Result<StagedChange, String> {
    let (_, entry, bytes, _ext, file) = shared_entry(session, chain, entry_index)?;
    let mut staged_virt = entry.virt;
    let patched = if bytes.starts_with(rbf::MAGIC) {
        rbf::apply(xml_text).map_err(|e| format!("{e:#}"))?
    } else if bytes.get(0x10..0x14) == Some(b"0DRP") {
        let (built, virt) = pso::build::build(&bytes, entry.virt, xml_text).map_err(|e| format!("{e:#}"))?;
        pso::to_xml(&built, virt, &Dict(&crate::v4::xml_name)).map_err(|e| format!("PSO readback: {e:#}"))?.ok_or("compiled PSO has no root")?;
        staged_virt = virt;
        built
    } else if bytes.starts_with(b"PSIN") {
        pso::apply(&bytes, entry.virt, xml_text).map_err(|e| format!("{e:#}"))?
    } else if std::str::from_utf8(&bytes).is_ok_and(|s| s.trim_start().starts_with('<')) {
        vise_vicerpf::roxmltree::Document::parse(xml_text).map_err(|e| e.to_string())?;
        xml_text.as_bytes().to_vec()
    } else {
        return Err("donor is not editable PSO, PSIN, RBF or UTF-8 XML".into());
    };
    let size_bytes = patched.len() as u64;
    Ok(StagedChange {
        id: new_id(),
        kind: "meta".into(),
        title: file.clone(),
        target: chain.join(" / "),
        source: "editor".into(),
        size_bytes,
        rel_path: nested_rel(chain, &file),
        bytes: patched,
        rebuild: Some(RebuildJob {
            chain: chain.to_vec(),
            entry_index,
            name: entry.name,
            hash32: entry.hash32,
            ty: entry.ty,
            virt: staged_virt,
        }),
    })
}

fn is_stream_asset(file: &str) -> bool {
    let ext = file.rsplit_once('.').map(|(_, ext)| ext).unwrap_or_default();
    matches!(ext.to_ascii_lowercase().as_str(),
        "zdr" | "zft" | "ztd" | "zmap" | "ztyp" | "zmt" | "zbn" | "zdd" | "zcd" | "mrf"
    )
}

fn nested_rel(chain: &[String], file: &str) -> String {
    let leaf = file.rsplit(['\\', '/']).next().unwrap_or(file);
    if is_stream_asset(leaf) {
        return format!("stream/{leaf}");
    }
    // Keep individual entries distinct until all edits to one archive are grouped.
    format!("{}::{file}", chain.join("::"))
}

fn validate_mod_id(id: &str) -> Result<(), String> {
    if id.len() > 64 || !id.as_bytes().first().is_some_and(u8::is_ascii_alphanumeric)
        || !id.bytes().all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_'))
    {
        return Err("Use 1 to 64 ASCII letters, digits, underscores or hyphens, starting with a letter or digit.".into());
    }
    let lower = id.to_ascii_lowercase();
    if matches!(lower.as_str(), "lib" | "examples" | "con" | "prn" | "aux" | "nul")
        || matches!(lower.as_bytes(), [b'c', b'o', b'm', b'1'..=b'9'] | [b'l', b'p', b't', b'1'..=b'9'])
    {
        return Err("reserved mod ID".into());
    }
    Ok(())
}

type Package = std::collections::BTreeMap<String, Vec<u8>>;

fn add_scripts(files: &mut Package) -> Result<bool, String> {
    if files.contains_key("scripts/main.luau") {
        return Ok(true);
    }
    let scripts: Vec<_> = files.keys().filter(|path| {
        path.starts_with("scripts/") && !path.starts_with("scripts/lib/") && path.ends_with(".luau")
    }).cloned().collect();
    if scripts.is_empty() {
        return Ok(false);
    }
    let mut main = String::from(r#"local function run(graph)
    if type(graph) ~= "table" or type(graph.attach) ~= "function" or type(graph.step) ~= "function" then
        return
    end
    local attached = nil
    vise.on_tick(function(dt)
        local ok, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
        if not ok or not vise.native.handle_valid(ped) then
            attached = nil
            return
        end
        if attached ~= ped then
            if graph:attach(ped) == false then return end
            attached = ped
        end
        graph:step(dt)
    end)
end
"#);
    // Package require("@/...") resolves exclusively under scripts/lib.
    for (index, path) in scripts.iter().enumerate() {
        let module = format!("studio_{index}");
        let dest = format!("scripts/lib/{module}.luau");
        if files.contains_key(&dest) {
            return Err(format!("dispatcher module conflicts with {dest}"));
        }
        let source = files[path].clone();
        files.insert(dest, source);
        main.push_str(&format!("run(require(\"@/{module}\"))\n"));
    }
    files.insert("scripts/main.luau".into(), main.into_bytes());
    Ok(true)
}

fn package_files(state: &StudioState, active: Option<&RpfSession>, id: &str) -> Result<Package, String> {
    validate_mod_id(id)?;
    let staged = state.staged.lock().map_err(|e| e.to_string())?.clone();
    let mut files = Package::new();
    let mut groups = std::collections::BTreeMap::<Vec<String>, Vec<Change>>::new();
    for item in staged {
        let mut rel = item.rel_path.replace('\\', "/");
        if let Some(job) = item.rebuild {
            if is_stream_asset(&item.title) {
                rel = nested_rel(&job.chain, &item.title);
            } else {
                groups.entry(job.chain).or_default().push(Change {
                    name: job.name,
                    hash32: job.hash32,
                    ty: job.ty,
                    bytes: item.bytes,
                    raw: false,
                    virt: Some(job.virt),
                });
                continue;
            }
        } else if let Some(tail) = rel.strip_prefix("loose/").or_else(|| rel.strip_prefix("archives/")) {
            rel = format!("overrides/{tail}");
        }
        if rel.contains(':') || rel.split('/').any(|part| matches!(part, "" | "." | "..")) {
            return Err(format!("invalid package path {rel}"));
        }
        if !rel.starts_with("overrides/") && !rel.starts_with("stream/") && matches!(
            rel.rsplit('.').next().unwrap_or_default().to_ascii_lowercase().as_str(),
            "meta" | "xml" | "pso" | "ymt" | "rpf"
        ) {
            rel = format!("overrides/{rel}");
        }
        files.insert(rel, item.bytes);
    }
    if !groups.is_empty() {
        let cached = state.session.lock().map_err(|e| e.to_string())?.clone();
        let session = active.or(cached.as_deref()).ok_or("open the stock archive before rebuilding")?;
        for (chain, changes) in groups {
            let (archive, _) = open_chain(session, &chain)?;
            let name = file_name(Path::new(&archive.label));
            if name.eq_ignore_ascii_case("levels.rpf") && chain.len() == 1 {
                return Err("refusing to rebuild the root levels.rpf".into());
            }
            if !name.to_ascii_lowercase().ends_with(".rpf") || name.contains(':') {
                return Err(format!("invalid archive name {name}"));
            }
            let path = format!("overrides/{name}");
            if files.contains_key(&path) {
                return Err(format!("conflicting archive overrides for {name}"));
            }
            let mut bytes = Vec::new();
            write::rebuild(&session.exe, &archive, changes, &mut bytes).map_err(|e| format!("{e:#}"))?;
            files.insert(path, bytes);
        }
    }
    let has_scripts = add_scripts(&mut files)?;
    let mut manifest = serde_json::json!({
        "schema": "vise.mod.v1",
        "id": id,
        "name": id,
        "version": "1.0.0",
    });
    if has_scripts {
        manifest["entry"] = "scripts/main.luau".into();
    }
    let json = serde_json::to_vec_pretty(&manifest).map_err(|e| e.to_string())?;
    if json.len() > 64 * 1024 {
        return Err("manifest exceeds the 64 KiB runtime limit".into());
    }
    files.insert("vise.mod.json".into(), json);
    Ok(files)
}

fn install_files(state: &StudioState, active: Option<&RpfSession>, runner: &Path, mod_name: &str) -> Result<InstallResultDto, String> {
    validate_mod_id(mod_name)?;
    let mod_dir = runner.join("packages").join(mod_name);
    if active.is_some_and(|session| mod_dir.starts_with(&session.game)) {
        return Err("refusing to write inside the stock game folder".into());
    }
    let files = package_files(state, active, mod_name)?;
    for (rel, bytes) in &files {
        let dest = mod_dir.join(rel);
        fs::create_dir_all(dest.parent().unwrap()).map_err(|e| e.to_string())?;
        fs::write(dest, bytes).map_err(|e| e.to_string())?;
    }
    Ok(InstallResultDto {
        mod_dir: mod_dir.display().to_string(),
        files: files.len(),
        reload: String::new(),
    })
}

pub fn install(state: &StudioState, session: &RpfSession, runner: &Path, mod_name: &str) -> Result<InstallResultDto, String> {
    let mut result = install_files(state, Some(session), runner, mod_name)?;
    result.reload = match crate::commands::devbridge_ping().connected {
        true => crate::commands::devbridge_reload().unwrap_or_else(|err| err),
        false => "DevBridge offline".into(),
    };
    Ok(result)
}

pub fn export_zip(state: &StudioState, mod_name: &str, out: &Path) -> Result<u64, String> {
    let files = package_files(state, None, mod_name)?;
    if let Some(parent) = out.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        }
    }
    let file = File::create(out).map_err(|e| e.to_string())?;
    let mut zip = zip::ZipWriter::new(file);
    let opts = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
    for (rel, bytes) in files {
        zip.start_file(format!("{mod_name}/{rel}"), opts).map_err(|e| e.to_string())?;
        zip.write_all(&bytes).map_err(|e| e.to_string())?;
    }
    zip.finish().map_err(|e| e.to_string())?;
    Ok(fs::metadata(out).map(|m| m.len()).unwrap_or(0))
}

pub fn glb_bytes(name: &str, ds: &[Drawable]) -> Result<Vec<u8>, String> {
    model::glb(name, ds, &mut |_hash| None).map_err(|e| format!("{e:#}"))
}

fn new_id() -> String {
    use std::sync::atomic::{AtomicU64, Ordering};
    static NEXT: AtomicU64 = AtomicU64::new(1);
    format!("stg-{}", NEXT.fetch_add(1, Ordering::Relaxed))
}

pub(crate) fn entry_names(exe: &Exe, names: &Names, entry: &Entry) -> (String, String, String) {
    let stem = names.get(entry.name).map(|s| s.to_string()).unwrap_or_else(|| format!("{:016x}", entry.name));
    let ext = entry.ty.and_then(|ty| exe.ext(ty)).unwrap_or("").trim_start_matches('.').to_string();
    let file = if ext.is_empty() { stem.clone() } else { format!("{stem}.{ext}") };
    (stem, ext, file)
}

fn kind_of(ext: &str) -> &'static str {
    match ext {
        "zdr" | "zdd" | "zft" | "zvert" => "model",
        "ztd" | "dds" | "png" => "texture",
        "zmap" | "ztyp" | "zmt" | "meta" | "xml" | "ymt" | "pso" => "meta",
        "awc" | "rel" | "wav" | "ogg" => "audio",
        _ => "other",
    }
}

fn list_rpfs(game: &Path) -> Vec<PathBuf> {
    let mut out = Vec::new();
    push_rpf_dir(game, &mut out);
    let pack = game.join("pack");
    if let Ok(rd) = fs::read_dir(pack) {
        for entry in rd.flatten() {
            if entry.path().is_dir() {
                push_rpf_dir(&entry.path(), &mut out);
            }
        }
    }
    out.sort();
    out
}

fn push_rpf_dir(dir: &Path, out: &mut Vec<PathBuf>) {
    let Ok(rd) = fs::read_dir(dir) else { return };
    for entry in rd.flatten() {
        let path = entry.path();
        if path.is_dir() {
            continue;
        }
        let name = file_name(&path).to_ascii_lowercase();
        if name.ends_with(".dll") || name.ends_with(".exe") || name.ends_with(".xvd") {
            continue;
        }
        if name.ends_with(".rpf") {
            out.push(path);
        }
    }
}

pub(crate) fn list_ttpf(game: &Path) -> Vec<PathBuf> {
    let mut out = Vec::new();
    walk_ttpf(&game.join("data").join("ttdb"), &mut out, 0);
    let pack = game.join("pack");
    if let Ok(rd) = fs::read_dir(&pack) {
        for entry in rd.flatten() {
            walk_ttpf(&entry.path().join("data").join("ttdb"), &mut out, 0);
        }
    }
    out.sort();
    out
}

fn walk_ttpf(dir: &Path, out: &mut Vec<PathBuf>, depth: u32) {
    if depth > 4 || !dir.is_dir() {
        return;
    }
    let Ok(rd) = fs::read_dir(dir) else { return };
    for entry in rd.flatten() {
        let path = entry.path();
        if path.is_dir() {
            walk_ttpf(&path, out, depth + 1);
        } else if file_name(&path).to_ascii_lowercase().ends_with(".ttpf") {
            out.push(path);
        }
    }
}

pub(crate) fn ttpf_category(path: &Path) -> String {
    let text = path.to_string_lossy().to_ascii_lowercase();
    let relative = text.rsplit("ttdb").next().unwrap_or(&text);
    for part in relative.split(['/', '\\', '_', '.', '-']) {
        match part {
            "ui" | "vehicles" | "weapons" | "peds" | "props" | "terrain" | "interiors"
            | "vfx" | "maps" | "lighting" | "graphics" => return part.into(),
            "ped" => return "peds".into(),
            "prop" => return "props".into(),
            "world" => return "terrain".into(),
            _ => {}
        }
    }
    "other".into()
}

fn rpf_category(name: &str) -> String {
    let n = name.to_ascii_lowercase();
    if n.contains("level") {
        "world".into()
    } else if n.contains("vehicle") {
        "vehicles".into()
    } else if n.contains("anim") {
        "anim".into()
    } else if n.contains("audio") || n.contains("movie") {
        "audio".into()
    } else if n.contains("texture") || n.contains("shader") {
        "textures".into()
    } else {
        "data".into()
    }
}

fn file_name(path: &Path) -> String {
    path.file_name().and_then(|s| s.to_str()).unwrap_or("").to_string()
}

pub fn archive_label(chain: &[String]) -> String {
    chain
        .iter()
        .map(|p| p.rsplit(['\\', '/']).next().unwrap_or(p).to_string())
        .collect::<Vec<_>>()
        .join(" / ")
}

/// Real-file checks used by `--self-test`. Skips quietly when the install is absent.
pub fn append_real_tests(lines: &mut Vec<String>, state: &StudioState) -> Result<(), String> {
    let Some(game) = hint_game() else {
        lines.push("v3 real-file tests skipped (game folder missing)".into());
        return Ok(());
    };
    eprintln!("self-test: bootstrap real game and catalogue");
    let boot = extras(state, Some(&game));
    if !boot.rpf_unlocked {
        return Err(format!("rpfUnlocked=false {}", boot.rpf_status));
    }
    lines.push(format!(
        "rpfUnlocked=true exeFound={} rpfCount={} ttpfCount={} status={}",
        boot.exe_found, boot.rpf_count, boot.ttpf_count, boot.rpf_status
    ));
    let session = session(state, &game)?;
    for name in ["packs.rpf", "common.rpf"] {
        let path = game.join(name);
        let tree = tree(&session, &[path.display().to_string()], None, None)?;
        let sample = tree
            .entries
            .iter()
            .take(4)
            .map(|e| e.name.clone())
            .collect::<Vec<_>>()
            .join(", ");
        lines.push(format!("studio_rpf_tree {name} entries={} sample=[{sample}]", tree.total));
        if tree.total == 0 {
            return Err(format!("{name} decrypted to zero entries"));
        }
    }
    for cat in ["vehicles", "weapons", "props", "peds", "world"] {
        eprintln!("self-test: catalogue {cat}");
        let page = index_models(state, &game, Some(cat), None, 0, 24, Some(true))?;
        if page.total == 0 || page.items.is_empty() {
            return Err(format!("studio_index_models {cat} total=0"));
        }
        let top = page.items.iter().take(3).map(|m| m.name.as_str()).collect::<Vec<_>>().join(", ");
        lines.push(format!("studio_index_models {cat} total={} top=[{top}]", page.total));
        if cat == "vehicles" || cat == "weapons" {
            let mut proved = false;
            for model in &page.items {
                let (_a, entry, bytes, ext, file) = shared_entry(&session, &model.archive_chain, model.entry_index)?;
                let Ok(ds) = decode_drawables(&bytes, entry.virt) else { continue };
                let Ok(mesh) = mesh_from_drawables(&file, &ds) else { continue };
                let tris = mesh.indices.len() / 3;
                if mesh.positions.is_empty() || tris == 0 {
                    continue;
                }
                let vmesh = mesh.to_vmesh1_bytes().map_err(|e| e.to_string())?;
                if &vmesh[..6] != b"VMESH1" {
                    return Err(format!("{cat} {file} VMESH1 magic missing"));
                }
                lines.push(format!(
                    "studio_load_rpf_model_vmesh1 {cat} {file} ext={ext} verts={} tris={} vmesh={}",
                    mesh.positions.len(),
                    tris,
                    vmesh.len()
                ));
                proved = true;
                break;
            }
            if !proved {
                return Err(format!("no indexed {cat} model decoded to vertices and triangles"));
            }
        }
    }
    eprintln!("self-test: document decode");
    let mut xml_hit = None;
    for root in ["common.rpf", "data.rpf"] {
        let path = game.join(root);
        if !path.is_file() {
            continue;
        }
        let listing = tree(&session, &[path.display().to_string()], None, None)?;
        let mut candidates = Vec::new();
        let mut named = Vec::new();
        for entry in &listing.entries {
            let hit = matches!(entry.ext.as_str(), "zmap" | "ztyp" | "zmt" | "meta")
                || entry.name.ends_with(".meta")
                || entry.name.ends_with(".zmap")
                || entry.name.ends_with(".ztyp")
                || entry.name.ends_with(".zmt");
            if hit {
                let slot = (listing.archive_chain.clone(), entry.entry_index);
                if entry.name.contains("zmap") || entry.name.contains("ztyp") || entry.name.contains("zmt") {
                    named.push(slot);
                } else {
                    candidates.push(slot);
                }
            }
        }
        candidates.splice(0..0, named);
        for child in listing.entries.iter().filter(|e| e.is_archive).take(16) {
            let mut chain = listing.archive_chain.clone();
            chain.push(format!("#{}", child.entry_index));
            if let Ok(inner) = tree(&session, &chain, None, None) {
                for entry in &inner.entries {
                    if matches!(entry.ext.as_str(), "zmap" | "ztyp" | "zmt" | "meta") {
                        candidates.push((inner.archive_chain.clone(), entry.entry_index));
                    }
                }
            }
        }
        let mut last_xml = String::new();
        for (chain, index) in candidates.into_iter().take(80) {
            let (_ar, ent, bytes, ext, name) = match shared_entry(&session, &chain, index) {
                Ok(v) => v,
                Err(err) => {
                    last_xml = format!("read {index}: {err}");
                    continue;
                }
            };
            match document_of(&name, &ext, &bytes, ent.virt) {
                Ok(doc) if doc.text.contains('<') => {
                    let sample: String = doc.text.chars().take(80).collect();
                    xml_hit = Some(format!("studio_read_rpf_xml {name} format={} sample={sample:?}", doc.format));
                    break;
                }
                Ok(doc) => {
                    let magic: String = bytes.iter().take(8).map(|b| format!("{b:02x}")).collect::<Vec<_>>().join(" ");
                    last_xml = format!("{name} ext={ext} format={} magic={magic} text_len={}", doc.format, doc.text.len());
                }
                Err(err) => last_xml = format!("{name}: {err}"),
            }
        }
        if xml_hit.is_none() && !last_xml.is_empty() {
            xml_hit = Some(format!("studio_read_rpf_xml pending {last_xml}"));
        }
        if xml_hit.is_some() {
            break;
        }
    }
    match xml_hit {
        Some(line) if !line.contains("pending") => lines.push(line),
        Some(line) => return Err(line),
        None => return Err("studio_read_rpf_xml found no PSO/RBF/PSIN text in common.rpf or data.rpf".into()),
    }
    let ui = game.join("data").join("ttdb").join("ui").join("ttdb_ui.ttpf");
    if ui.is_file() {
        let pool = vise_ttpf::TtpfPool::open(&ui).map_err(|e| e.to_string())?;
        let info = pool.info();
        if info.texture_count != 10013 {
            return Err(format!("ttdb_ui textureCount={}", info.texture_count));
        }
        let decoded = pool.decode_rgba(0, None, Some(32)).map_err(|e| e.to_string())?;
        lines.push(format!(
            "open_ttpf_pool ttdb_ui.ttpf textures={} rgba={}x{}",
            info.texture_count, decoded.width, decoded.height
        ));
    }
    eprintln!("self-test: v4 materials and placements");
    crate::v4::append_real_tests(lines, state, &session)?;
    Ok(())
}

pub fn save_or_dialog(out_path: Option<String>, title: &str, file_name: &str, filter: &str, ext: &str) -> Result<Option<PathBuf>, String> {
    match out_path {
        Some(path) => Ok(Some(PathBuf::from(path))),
        None => Ok(commands::save_dialog(title, file_name, filter, ext)),
    }
}

pub(crate) fn game_from(state: &StudioState) -> Result<PathBuf, String> {
    game_dir_of(state)
        .or_else(hint_game)
        .ok_or_else(|| "no game folder (call set_game_folder)".to_string())
}

fn write_out(path: &Path, bytes: &[u8]) -> Result<(), String> {
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        }
    }
    fs::write(path, bytes).map_err(|e| e.to_string())
}

#[tauri::command]
pub async fn studio_rpf_tree(
    archive_chain: Vec<String>,
    query: Option<String>,
    filter_kind: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<RpfTreeResponse, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        tree(&session, &archive_chain, query.as_deref(), filter_kind.as_deref())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_extract_rpf_entry(
    archive_chain: Vec<String>,
    entry_index: usize,
    out_path: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<ExportResult, String> {
    let state = state.inner().clone();
    let (bytes, file) = tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let (_a, _e, bytes, _ext, file) = shared_entry(&session, &archive_chain, entry_index)?;
        Ok::<_, String>((bytes, file))
    })
    .await
    .map_err(|e| e.to_string())??;
    let dest = save_or_dialog(out_path, "Extract entry", &file, "File", "")?;
    let Some(dest) = dest else {
        return Ok(ExportResult { saved: false, path: None, width: 0, height: 0 });
    };
    let shown = dest.display().to_string();
    tauri::async_runtime::spawn_blocking(move || write_out(&dest, &bytes))
        .await
        .map_err(|e| e.to_string())??;
    Ok(ExportResult {
        saved: true,
        path: Some(shown),
        width: 0,
        height: 0,
    })
}

#[tauri::command]
pub async fn studio_index_models(
    category: Option<String>,
    query: Option<String>,
    offset: usize,
    limit: usize,
    hide_lod_variants: Option<bool>,
    state: tauri::State<'_, StudioState>,
) -> Result<ModelIndexPage, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        index_models(&state, &game, category.as_deref(), query.as_deref(), offset, limit, hide_lod_variants)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_load_rpf_model_vmesh1(
    archive_chain: Vec<String>,
    entry_index: usize,
    state: tauri::State<'_, StudioState>,
) -> Result<tauri::ipc::Response, String> {
    let state = state.inner().clone();
    let packed = tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let (_a, entry, bytes, _ext, file) = shared_entry(&session, &archive_chain, entry_index)?;
        let ds = decode_drawables(&bytes, entry.virt)?;
        let mesh = mesh_from_drawables(&file, &ds)?;
        mesh.to_vmesh1_bytes_with_submeshes(&crate::v4::submesh_ranges(&ds))
            .map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())??;
    Ok(tauri::ipc::Response::new(packed))
}

#[tauri::command]
pub async fn studio_inspect_rpf_model(
    archive_chain: Vec<String>,
    entry_index: usize,
    state: tauri::State<'_, StudioState>,
    cache: tauri::State<'_, crate::state::TtpfCache>,
) -> Result<ModelDetailDto, String> {
    let state = state.inner().clone();
    let cache = cache.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        crate::v4::inspect_model(&state, &cache, &session, &archive_chain, entry_index)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_export_rpf_model_glb(
    archive_chain: Vec<String>,
    entry_index: usize,
    out_path: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<ExportResult, String> {
    let state = state.inner().clone();
    let (file, glb) = tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let (_a, entry, bytes, _ext, file) = shared_entry(&session, &archive_chain, entry_index)?;
        let ds = decode_drawables(&bytes, entry.virt)?;
        let index = crate::v4::texture_index(&state, &game)?;
        let glb = model::glb(&file, &ds, &mut |hash| index.png(hash))
            .map_err(|e| format!("{e:#}"))?;
        Ok::<_, String>((file, glb))
    })
    .await
    .map_err(|e| e.to_string())??;
    let stem = file.rsplit_once('.').map(|(s, _)| s).unwrap_or(&file);
    let dest = save_or_dialog(out_path, "Export glTF", &format!("{stem}.glb"), "glTF", "glb")?;
    let Some(dest) = dest else {
        return Ok(ExportResult { saved: false, path: None, width: 0, height: 0 });
    };
    let shown = dest.display().to_string();
    tauri::async_runtime::spawn_blocking(move || write_out(&dest, &glb))
        .await
        .map_err(|e| e.to_string())??;
    Ok(ExportResult {
        saved: true,
        path: Some(shown),
        width: 0,
        height: 0,
    })
}

#[tauri::command]
pub async fn studio_list_ztd_textures(
    archive_chain: Vec<String>,
    entry_index: usize,
    state: tauri::State<'_, StudioState>,
) -> Result<ZtdInfoDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let cached = cached_ztd_textures(&session, &archive_chain, entry_index)?;
        Ok(ztd_info_from(&cached.0, &cached.1))
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_decode_ztd_texture_vimg1(
    archive_chain: Vec<String>,
    entry_index: usize,
    texture_index: usize,
    max_dim: Option<u32>,
    state: tauri::State<'_, StudioState>,
) -> Result<tauri::ipc::Response, String> {
    let state = state.inner().clone();
    let bytes = tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let cached = cached_ztd_textures(&session, &archive_chain, entry_index)?;
        let tex = cached
            .1
            .get(texture_index)
            .ok_or("texture index outside the dictionary")?;
        let (w, h, mip, mip_count, format, rgba) = ztd_tex_rgba(tex, max_dim)?;
        Ok::<_, String>(commands::pack_vimg1(w, h, mip, mip_count, &format, &rgba))
    })
    .await
    .map_err(|e| e.to_string())??;
    Ok(tauri::ipc::Response::new(bytes))
}

#[tauri::command]
pub async fn studio_export_ztd_png(
    archive_chain: Vec<String>,
    entry_index: usize,
    texture_index: usize,
    out_path: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<ExportResult, String> {
    let state = state.inner().clone();
    let (file, width, height, png) = tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let cached = cached_ztd_textures(&session, &archive_chain, entry_index)?;
        let tex = cached
            .1
            .get(texture_index)
            .ok_or("texture index outside the dictionary")?;
        let lv0 = texture::level0(tex).map_err(|e| format!("{e:#}"))?;
        let png = texture::png(tex, &lv0).map_err(|e| format!("{e:#}"))?;
        Ok::<_, String>((cached.0.clone(), tex.width, tex.height, png))
    })
    .await
    .map_err(|e| e.to_string())??;
    let dest = save_or_dialog(out_path, "Export PNG", &format!("{file}_{texture_index}.png"), "PNG", "png")?;
    let Some(dest) = dest else {
        return Ok(ExportResult { saved: false, path: None, width, height });
    };
    let shown = dest.display().to_string();
    tauri::async_runtime::spawn_blocking(move || write_out(&dest, &png))
        .await
        .map_err(|e| e.to_string())??;
    Ok(ExportResult {
        saved: true,
        path: Some(shown),
        width,
        height,
    })
}

#[tauri::command]
pub async fn studio_read_rpf_xml(
    archive_chain: Vec<String>,
    entry_index: usize,
    state: tauri::State<'_, StudioState>,
) -> Result<RpfDocumentDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let (_a, entry, bytes, ext, file) = shared_entry(&session, &archive_chain, entry_index)?;
        document_of(&file, &ext, &bytes, entry.virt)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_stage_texture_replace(
    pool_path: String,
    key_hex: String,
    png_path: String,
    format: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let item = if let Ok(game) = game_from(&state) {
            let rel = pool_rel(&pool_path, Some(&game))?;
            let path = game.join(&pool_path);
            texture_from_pool(&path, &rel, &key_hex, &png_path)?
        } else {
            stage_texture(&pool_path, &key_hex, &png_path, &format)?
        };
        stage_push(&state, item)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_stage_model_replace(
    archive_chain: Vec<String>,
    entry_index: usize,
    glb_path: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let item = stage_model(&session, &archive_chain, entry_index, &glb_path)?;
        stage_push(&state, item)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_stage_xml_edit(
    archive_chain: Vec<String>,
    entry_index: usize,
    xml_text: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        let item = stage_xml(&session, &archive_chain, entry_index, &xml_text)?;
        stage_push(&state, item)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub fn studio_list_staged(state: tauri::State<'_, StudioState>) -> Result<Vec<StagedChangeDto>, String> {
    staged_list(&state)
}

#[tauri::command]
pub fn studio_remove_staged(id: String, state: tauri::State<'_, StudioState>) -> Result<Vec<StagedChangeDto>, String> {
    state.staged.lock().map_err(|e| e.to_string())?.retain(|item| item.id != id);
    staged_list(&state)
}

#[tauri::command]
pub fn studio_clear_staged(state: tauri::State<'_, StudioState>) -> Result<Vec<StagedChangeDto>, String> {
    state.staged.lock().map_err(|e| e.to_string())?.clear();
    staged_list(&state)
}

#[tauri::command]
pub async fn studio_install_staged(
    runner_path: String,
    mod_name: String,
    state: tauri::State<'_, StudioState>,
) -> Result<InstallResultDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        validate_mod_id(&mod_name)?;
        let game = game_from(&state)?;
        let session = session(&state, &game)?;
        install(&state, &session, Path::new(&runner_path), &mod_name)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_export_staged_zip(
    mod_name: String,
    out_path: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<ExportResult, String> {
    validate_mod_id(&mod_name)?;
    let dest = save_or_dialog(out_path, "Export mod zip", &format!("{mod_name}.zip"), "Zip", "zip")?;
    let Some(dest) = dest else {
        return Ok(ExportResult { saved: false, path: None, width: 0, height: 0 });
    };
    let state = state.inner().clone();
    let shown = dest.display().to_string();
    let size = tauri::async_runtime::spawn_blocking(move || export_zip(&state, &mod_name, &dest))
        .await
        .map_err(|e| e.to_string())??;
    Ok(ExportResult {
        saved: true,
        path: Some(shown),
        width: size as u32,
        height: 0,
    })
}

fn count_dir_files(dir: &Path, depth: u32) -> usize {
    if depth > 4 {
        return 0;
    }
    let Ok(rd) = fs::read_dir(dir) else { return 0 };
    let mut n = 0;
    for entry in rd.flatten() {
        let p = entry.path();
        if p.is_dir() {
            n += count_dir_files(&p, depth + 1);
        } else {
            n += 1;
        }
    }
    n
}

#[tauri::command]
pub fn list_runner_mods(runner_path: String) -> Result<Vec<RunnerModItem>, String> {
    let base = Path::new(&runner_path);
    let mut items = Vec::new();
    for (sub, kind) in [("packages", "package"), ("mods", "folder")] {
        let root = base.join(sub);
        if !root.is_dir() {
            continue;
        }
        let Ok(rd) = fs::read_dir(&root) else { continue };
        for entry in rd.flatten() {
            let path = entry.path();
            if !path.is_dir() {
                continue;
            }
            let dir_name = file_name(&path);
            if dir_name.starts_with('.') {
                continue;
            }
            let manifest_path = path.join("vise.mod.json");
            let has_manifest = manifest_path.is_file();
            let (mut name, mut version, mut file_count) = (dir_name.clone(), String::new(), 0usize);
            if has_manifest {
                if let Ok(raw) = fs::read_to_string(&manifest_path) {
                    if let Ok(val) = serde_json::from_str::<serde_json::Value>(&raw) {
                        if let Some(s) = val.get("name").and_then(|v| v.as_str()).filter(|s| !s.is_empty()) {
                            name = s.to_string();
                        }
                        if let Some(s) = val.get("version").and_then(|v| v.as_str()) {
                            version = s.to_string();
                        }
                        if let Some(arr) = val.get("files").and_then(|v| v.as_array()) {
                            file_count = arr.len();
                        }
                    }
                }
            }
            if file_count == 0 {
                file_count = count_dir_files(&path, 0);
            }
            items.push(RunnerModItem {
                id: dir_name,
                name,
                version,
                file_count,
                kind: kind.to_string(),
                path: path.display().to_string(),
                has_manifest,
            });
        }
    }
    items.sort_by(|a, b| a.kind.cmp(&b.kind).reverse().then(a.name.cmp(&b.name)));
    Ok(items)
}

#[cfg(test)]
mod package_tests {
    use super::*;

    #[test]
    fn all_pool_categories_use_the_ttdb_directory_or_filename() {
        for category in [
            "ui", "vehicles", "weapons", "peds", "props", "terrain", "interiors",
            "vfx", "maps", "lighting", "graphics",
        ] {
            let path = format!("data/ttdb/{category}/pool.ttpf");
            assert_eq!(ttpf_category(Path::new(&path)), category);
            let filename = format!(r"data\ttdb\ttdb_{}_1_3.ttpf", category.to_uppercase());
            assert_eq!(ttpf_category(Path::new(&filename)), category);
        }
        assert_eq!(ttpf_category(Path::new("data/ttdb/misc/unknown.ttpf")), "other");
    }

    #[test]
    fn strongest_four_keep_joint_pairs_and_normalize() {
        let joints = [10, 11, 12, 13, 14, 15, 16, 17];
        let (bones, weights) = strongest_weights(joints, [1, 15, 3, 4, 40, 30, 15, 2]);
        assert_eq!(bones, [14, 15, 11, 16]);
        assert_eq!(weights, [0.4, 0.3, 0.15, 0.15]);
        assert!((weights.iter().sum::<f32>() - 1.0).abs() < 1e-6);
        assert_eq!(strongest_weights(joints, [0; 8]).1, [1., 0., 0., 0.]);
    }

    #[test]
    fn changing_game_folder_discards_the_model_and_pool_indexes() {
        let state = StudioState::new();
        let dir = std::env::temp_dir().join(format!("vise-game-{}-{}", std::process::id(), new_id()));
        fs::create_dir(&dir).unwrap();
        fs::write(dir.join("game_scarlett_master.exe"), []).unwrap();
        *state.model_index.lock().unwrap() = Some(Arc::new(Vec::new()));
        let old = crate::v4::texture_index(&state, &dir).unwrap();
        assert!(Arc::ptr_eq(&old, &crate::v4::texture_index(&state, &dir).unwrap()));
        set_game_dir(&state, &dir).unwrap();
        assert!(state.model_index.lock().unwrap().is_none());
        assert!(state.model_textures.lock().unwrap().game.is_none());
        assert!(!Arc::ptr_eq(&old, &crate::v4::texture_index(&state, &dir).unwrap()));
        fs::remove_file(dir.join("game_scarlett_master.exe")).unwrap();
        fs::remove_dir(dir).unwrap();
    }

    #[test]
    fn archive_counts_need_only_the_fixed_prefix() {
        let path = std::env::temp_dir().join(format!("vise-header-{}-{}", std::process::id(), new_id()));
        let mut raw = [0; 0x28];
        raw[..4].copy_from_slice(b"9FPR");
        raw[0x24..].copy_from_slice(&2078u32.to_le_bytes());
        fs::write(&path, raw).unwrap();
        assert_eq!(rpf_entry_count(&path), 2078);
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn installed_archives_and_pool_tables_are_reused_until_reset() {
        let Some(game) = hint_game() else { return };
        let state = StudioState::new();
        set_game_dir(&state, &game).unwrap();
        let active = session(&state, &game).unwrap();
        let chain = [game.join("common.rpf").display().to_string()];
        let first = cached_chain(&active, &chain).unwrap();
        assert!(Arc::ptr_eq(&first, &cached_chain(&active, &chain).unwrap()));
        let summaries = crate::v4::pool_summaries(&state, &game);
        assert!(!summaries.is_empty());
        assert!(summaries.iter().all(|pool| pool.texture_count > 0));
        let index = crate::v4::texture_index(&state, &game).unwrap();
        assert!(Arc::ptr_eq(&index, &crate::v4::texture_index(&state, &game).unwrap()));
        set_game_dir(&state, &game).unwrap();
        assert!(active.archives.lock().unwrap().is_empty());
        assert!(state.session.lock().unwrap().is_none());
        assert!(state.model_textures.lock().unwrap().game.is_none());
    }

    fn staged(path: &str, bytes: &[u8]) -> StagedChange {
        StagedChange {
            id: new_id(),
            kind: "script".into(),
            title: file_name(Path::new(path)),
            target: path.into(),
            source: "test".into(),
            size_bytes: bytes.len() as u64,
            rel_path: path.into(),
            bytes: bytes.to_vec(),
            rebuild: None,
        }
    }

    #[test]
    fn package_ids_are_bounded_and_portable() {
        for id in ["", "..", "a..b", "-test", "_test", "lib", "EXAMPLES", "Con", "Prn", "aux",
                   "nul", "com1", "LPT9", "a/b", "a b", "?", &"x".repeat(65)] {
            assert!(validate_mod_id(id).is_err(), "{id}");
        }
        for id in ["my-vise-mod", "0_ok", "com10", &"x".repeat(64)] {
            assert!(validate_mod_id(id).is_ok(), "{id}");
        }
    }

    #[test]
    fn pool_paths_preserve_pack_and_drop_the_game_root() {
        assert_eq!(pool_rel(r"F:\gta6\other\data\ttdb\ui\ttdb_ui.ttpf", None).unwrap(),
                   r"data\ttdb\ui\ttdb_ui.ttpf");
        assert_eq!(pool_rel("F:/gta6/pack/one/data/ttdb/ui/a.ttpf", None).unwrap(),
                   r"pack\one\data\ttdb\ui\a.ttpf");
        assert!(pool_rel(r"..\a.ttpf", None).is_err());
    }

    #[test]
    fn staging_replaces_in_place_and_uses_unique_ids() {
        let state = StudioState::new();
        let first = stage_push(&state, staged("scripts/a.luau", b"old")).unwrap();
        let second = stage_push(&state, staged("scripts/b.luau", b"other")).unwrap();
        let latest = stage_push(&state, staged("scripts/a.luau", b"new")).unwrap();
        assert_ne!(first.id, latest.id);
        let queue = state.staged.lock().unwrap();
        assert_eq!(queue.len(), 2);
        assert_eq!(queue[0].bytes, b"new");
        assert_eq!(queue[1].id, second.id);
    }

    #[test]
    fn explicit_entry_and_asset_only_packages() {
        let state = StudioState::new();
        stage_push(&state, staged("textures/a.dgtex", b"asset")).unwrap();
        let files = package_files(&state, None, "demo").unwrap();
        let manifest: serde_json::Value = serde_json::from_slice(&files["vise.mod.json"]).unwrap();
        assert!(manifest.get("entry").is_none());
        stage_push(&state, staged("scripts/main.luau", b"print(1)")).unwrap();
        stage_push(&state, staged("scripts/a.luau", b"print(2)")).unwrap();
        let files = package_files(&state, None, "demo").unwrap();
        assert_eq!(files["scripts/main.luau"], b"print(1)");
        assert_eq!(files.len(), 4);
    }

    #[test]
    fn stream_paths_use_the_entry_leaf_and_meta_edits_stay_distinct() {
        let chain = vec!["levels.rpf".into(), "#2".into()];
        for ext in ["zdr", "zft", "ztd", "zmap", "ztyp", "zmt", "zbn", "zdd", "zcd", "mrf"] {
            assert_eq!(nested_rel(&chain, &format!("dir/car.{ext}")), format!("stream/car.{ext}"));
        }
        assert_ne!(nested_rel(&chain, "one.meta"), nested_rel(&chain, "two.meta"));
    }

    #[test]
    fn install_and_zip_share_runtime_layout() {
        let state = StudioState::new();
        let mut model = staged("archives/vehicles.rpf", b"patched");
        model.title = "cars/comet.zft".into();
        model.rebuild = Some(RebuildJob {
            chain: vec!["missing.rpf".into()],
            entry_index: 0,
            name: 1,
            hash32: None,
            ty: None,
            virt: 0,
        });
        stage_push(&state, model).unwrap();
        stage_push(&state, staged("loose/data/a.xml", b"<a/>")).unwrap();
        stage_push(&state, staged("scripts/a.luau", b"return graph")).unwrap();
        stage_push(&state, staged("scripts/b.luau", b"print(2)")).unwrap();
        stage_push(&state, staged("scripts/b.luau", b"print(3)")).unwrap();

        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join(format!(".vise-{}-{}", std::process::id(), new_id()));
        let zip_path = root.join("demo.zip");
        assert!(install_files(&state, None, &root, "..").is_err());
        assert!(export_zip(&state, "aux", &zip_path).is_err());
        fs::create_dir_all(root.join("packages/.disabled")).unwrap();
        fs::create_dir_all(root.join("packages/.scratch")).unwrap();
        let result = install_files(&state, None, &root, "demo").unwrap();
        assert_eq!(list_runner_mods(root.display().to_string()).unwrap().len(), 1);
        let dir = root.join("packages/demo");
        assert_eq!(fs::read(dir.join("stream/comet.zft")).unwrap(), b"patched");
        assert_eq!(fs::read(dir.join("overrides/data/a.xml")).unwrap(), b"<a/>");
        assert!(!dir.join("archives").exists() && !dir.join("loose").exists());
        let manifest: serde_json::Value = serde_json::from_slice(&fs::read(dir.join("vise.mod.json")).unwrap()).unwrap();
        assert_eq!(manifest["entry"], "scripts/main.luau");
        assert_eq!(manifest["schema"], "vise.mod.v1");
        assert_eq!(manifest["id"], "demo");
        assert!(manifest.get("files").is_none());
        assert!(manifest.get("stream").is_none());
        let main = fs::read_to_string(dir.join("scripts/main.luau")).unwrap();
        assert_eq!(main.matches("run(require(").count(), 2);
        assert!(main.contains("graph:attach") && main.contains("graph:step") && main.contains("vise.on_tick"));

        export_zip(&state, "demo", &zip_path).unwrap();
        let mut zip = zip::ZipArchive::new(File::open(&zip_path).unwrap()).unwrap();
        assert_eq!(zip.len(), result.files);
        let mut seen = std::collections::HashSet::new();
        for index in 0..zip.len() {
            let mut entry = zip.by_index(index).unwrap();
            assert!(seen.insert(entry.name().to_owned()));
            let rel = entry.name().strip_prefix("demo/").unwrap().to_owned();
            let mut bytes = Vec::new();
            entry.read_to_end(&mut bytes).unwrap();
            assert_eq!(bytes, fs::read(dir.join(rel)).unwrap());
        }
        assert!(seen.contains("demo/vise.mod.json"));
        drop(zip);
        fs::remove_dir_all(root).unwrap();
    }
}
