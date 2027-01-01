//! Native animation workbench. All IPC DTO fields follow the v5 contract.

const PRESETS_JSON: &str = r#"[{"name":"wave_salute","defaultState":"idle","signals":[{"name":"do_wave","kind":"event","defaultValue":null,"min":0,"max":1},{"name":"saluting","kind":"bool","defaultValue":false,"min":0,"max":1},{"name":"energy","kind":"float","defaultValue":0,"min":0,"max":1}],"states":[{"id":"idle","label":"Idle","x":80,"y":180,"dict":"vise_anim_smoke","clip":"static_pose","speed":1,"loopClip":true,"upperBody":false,"secondary":false,"blendIn":0.25,"blendOut":0.25,"easing":"linear","poseScale":1,"duration":1},{"id":"wave","label":"Wave","x":430,"y":70,"dict":"vise_anim_smoke","clip":"wave_test","speed":1,"loopClip":false,"upperBody":true,"secondary":true,"blendIn":0.2,"blendOut":0.25,"easing":"ease_out","poseScale":1,"duration":2},{"id":"salute","label":"Salute","x":430,"y":310,"dict":"vise_anim_smoke","clip":"salute_test","speed":0.6,"loopClip":true,"upperBody":true,"secondary":true,"blendIn":0.3,"blendOut":0.25,"easing":"smoothstep","poseScale":1,"duration":1.3}],"transitions":[{"id":"t1","from":"idle","to":"wave","event":"do_wave","guards":[],"blendTime":0.2,"priority":10,"exitTime":null,"interruptible":true},{"id":"t2","from":"wave","to":"idle","event":"","guards":[],"blendTime":0.25,"priority":0,"exitTime":0.95,"interruptible":false},{"id":"t3","from":"*","to":"salute","event":"","guards":[{"signal":"saluting","op":"==","value":true},{"signal":"energy","op":">=","value":0.5}],"blendTime":0.3,"priority":20,"exitTime":null,"interruptible":true},{"id":"t4","from":"salute","to":"idle","event":"","guards":[{"signal":"saluting","op":"==","value":false}],"blendTime":0.25,"priority":0,"exitTime":null,"interruptible":true}]},{"name":"locomotion","defaultState":"idle","signals":[{"name":"move","kind":"float","defaultValue":0,"min":0,"max":1},{"name":"sprint","kind":"bool","defaultValue":false,"min":0,"max":1},{"name":"act","kind":"event","defaultValue":null,"min":0,"max":1}],"states":[{"id":"idle","label":"Idle","x":70,"y":190,"dict":"custom@loco","clip":"idle","speed":1,"loopClip":true,"upperBody":false,"secondary":false,"blendIn":0.2,"blendOut":0.2,"easing":"linear","poseScale":1,"duration":1.2},{"id":"walk","label":"Walk","x":390,"y":190,"dict":"custom@loco","clip":"walk","speed":1,"loopClip":true,"upperBody":false,"secondary":false,"blendIn":0.2,"blendOut":0.15,"easing":"ease_in_out","poseScale":1,"duration":0.9},{"id":"run","label":"Run","x":710,"y":70,"dict":"custom@loco","clip":"run","speed":1,"loopClip":true,"upperBody":false,"secondary":false,"blendIn":0.15,"blendOut":0.15,"easing":"ease_out","poseScale":1,"duration":0.6},{"id":"action","label":"Action","x":710,"y":320,"dict":"custom@loco","clip":"action","speed":1,"loopClip":false,"upperBody":true,"secondary":true,"blendIn":0.1,"blendOut":0.2,"easing":"ease_in","poseScale":1,"duration":1.1}],"transitions":[{"id":"t1","from":"idle","to":"walk","event":"","guards":[{"signal":"move","op":">=","value":0.15}],"blendTime":0.2,"priority":0,"exitTime":null,"interruptible":true},{"id":"t2","from":"walk","to":"idle","event":"","guards":[{"signal":"move","op":"<","value":0.15}],"blendTime":0.2,"priority":0,"exitTime":null,"interruptible":true},{"id":"t3","from":"walk","to":"run","event":"","guards":[{"signal":"sprint","op":"==","value":true},{"signal":"move","op":">=","value":0.6}],"blendTime":0.15,"priority":5,"exitTime":null,"interruptible":true},{"id":"t4","from":"run","to":"walk","event":"","guards":[{"signal":"sprint","op":"==","value":false}],"blendTime":0.15,"priority":0,"exitTime":null,"interruptible":true},{"id":"t5","from":"*","to":"action","event":"act","guards":[],"blendTime":0.1,"priority":20,"exitTime":null,"interruptible":true},{"id":"t6","from":"action","to":"idle","event":"","guards":[],"blendTime":0.2,"priority":0,"exitTime":0.9,"interruptible":false}]}]"#;

use crate::state::StudioState;
use crate::v3::{self, StagedChange, StagedChangeDto};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::{HashMap, HashSet};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{IpAddr, SocketAddr, TcpStream};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};

const MAX_FILE: usize = 16 * 1024 * 1024;
const MAX_HTTP: usize = 4 * 1024 * 1024;
type AssetCache = Mutex<HashMap<PathBuf, Arc<AssetIndex>>>;
type FilterCache = Mutex<HashMap<(String, String), Arc<Vec<usize>>>>;
struct AssetIndex {
    items: Vec<AnimAssetItem>,
    search: Vec<String>,
    zcd_count: usize,
    mrf_count: usize,
    filters: FilterCache,
}
impl AssetIndex {
    fn new(items: Vec<AnimAssetItem>) -> Self {
        let search = items
            .iter()
            .map(|a| format!("{}\n{}", a.name, a.archive_label).to_ascii_lowercase())
            .collect();
        let zcd_count = items.iter().filter(|a| a.ext == "zcd").count();
        let mrf_count = items.iter().filter(|a| a.ext == "mrf").count();
        Self {
            items,
            search,
            zcd_count,
            mrf_count,
            filters: Mutex::new(HashMap::new()),
        }
    }
}
static ASSETS: OnceLock<AssetCache> = OnceLock::new();

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimAssetItem {
    pub name: String,
    pub ext: String,
    pub archive_chain: Vec<String>,
    pub entry_index: usize,
    pub archive_label: String,
    pub size: u64,
}
#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimAssetPage {
    pub total: usize,
    pub offset: usize,
    pub limit: usize,
    pub zcd_count: usize,
    pub mrf_count: usize,
    pub items: Vec<AnimAssetItem>,
}
#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ZcdClipDto {
    pub name: String,
    pub hash_hex: String,
    pub duration: f32,
    pub frame_count: u32,
    pub track_count: u32,
    pub bone_ids: Vec<u32>,
}
#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ZcdInspectDto {
    pub name: String,
    pub valid: bool,
    pub clip_count: usize,
    pub clips: Vec<ZcdClipDto>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimGraphDto {
    pub name: String,
    pub default_state: String,
    #[serde(default)]
    pub signals: Vec<AnimSignalDto>,
    #[serde(default)]
    pub states: Vec<AnimStateDto>,
    #[serde(default)]
    pub transitions: Vec<AnimTransitionDto>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimSignalDto {
    pub name: String,
    pub kind: String,
    #[serde(default)]
    pub default_value: Value,
    #[serde(default)]
    pub min: Option<f64>,
    #[serde(default)]
    pub max: Option<f64>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimStateDto {
    pub id: String,
    pub label: String,
    pub x: f64,
    pub y: f64,
    pub dict: String,
    pub clip: String,
    pub speed: f64,
    pub loop_clip: bool,
    pub upper_body: bool,
    pub secondary: bool,
    pub blend_in: f64,
    pub blend_out: f64,
    pub easing: String,
    pub pose_scale: f64,
    pub duration: f64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub node_kind: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub leaf_info: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub raw_hash: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub parent_id: Option<String>,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimGuardDto {
    pub signal: String,
    pub op: String,
    pub value: Value,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimTransitionDto {
    pub id: String,
    pub from: String,
    pub to: String,
    #[serde(default)]
    pub event: String,
    #[serde(default)]
    pub guards: Vec<AnimGuardDto>,
    pub blend_time: f64,
    pub priority: f64,
    #[serde(default)]
    pub exit_time: Option<f64>,
    pub interruptible: bool,
}
#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct MrfInspectDto {
    pub name: String,
    pub valid: bool,
    pub node_count: usize,
    pub transition_count: usize,
    pub parameter_count: usize,
    pub report_summary: String,
    pub graph: AnimGraphDto,
}
#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimExportResultDto {
    pub ok: bool,
    pub warnings: Vec<String>,
    pub filename: String,
    pub luau: String,
}
#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct AnimFileExportDto {
    pub saved: bool,
    pub path: Option<String>,
    pub filename: String,
    pub byte_size: usize,
}
#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FkBoneOverrideDto {
    #[serde(default)]
    pub bone_id: u32,
    pub bone_name: Option<String>,
    pub rot_deg: [f32; 3],
    pub scale: f32,
    pub weight: f32,
}
impl FkBoneOverrideDto {
    fn track_id(&self) -> u32 {
        // The clip compiler resolves legacy numeric tags against the same rig as live FK.
        self.bone_name
            .as_deref()
            .map(str::trim)
            .filter(|name| !name.is_empty())
            .map(vise_hash::joaat32)
            .unwrap_or(self.bone_id)
    }
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FkKeyframeDto {
    pub frame: usize,
    pub bones: Vec<FkBoneOverrideDto>,
}

fn scan_archive(
    session: &v3::RpfSession,
    chain: &[String],
    label: &str,
    depth: usize,
    out: &mut Vec<AnimAssetItem>,
) -> Result<(), String> {
    let tree = v3::tree(session, chain, None, None)?;
    for e in tree.entries {
        if e.ext.eq_ignore_ascii_case("zcd") || e.ext.eq_ignore_ascii_case("mrf") {
            out.push(AnimAssetItem {
                name: e.name,
                ext: e.ext.to_ascii_lowercase(),
                archive_chain: chain.to_vec(),
                entry_index: e.entry_index,
                archive_label: label.into(),
                size: e.size,
            });
        } else if e.is_archive && depth < 6 {
            let mut nested = chain.to_vec();
            nested.push(format!("#{}", e.entry_index));
            scan_archive(
                session,
                &nested,
                &format!("{label} / {}", e.name),
                depth + 1,
                out,
            )?;
        }
    }
    Ok(())
}
fn asset_page(
    index: &AssetIndex,
    kind: Option<&str>,
    query: Option<&str>,
    offset: usize,
    limit: usize,
) -> Result<AnimAssetPage, String> {
    let kind = kind.unwrap_or("all").trim().to_ascii_lowercase();
    if !matches!(kind.as_str(), "all" | "zcd" | "mrf") {
        return Err("kind must be all, zcd, or mrf".into());
    }
    let query = query.unwrap_or("").trim().to_ascii_lowercase();
    if query.len() > 1024 {
        return Err("animation query exceeds 1024 bytes".into());
    }
    let key = (kind, query);
    let mut filters = index.filters.lock().map_err(|e| e.to_string())?;
    let matches = if let Some(cached) = filters.get(&key) {
        Arc::clone(cached)
    } else {
        let matched = Arc::new(
            index
                .items
                .iter()
                .enumerate()
                .filter(|(i, a)| {
                    (key.0 == "all" || a.ext == key.0)
                        && (key.1.is_empty() || index.search[*i].contains(&key.1))
                })
                .map(|(i, _)| i)
                .collect::<Vec<_>>(),
        );
        // Bound interactive-query memory while retaining recent repeated pages.
        if filters.len() >= 64 {
            filters.clear();
        }
        filters.insert(key, Arc::clone(&matched));
        matched
    };
    drop(filters);
    Ok(AnimAssetPage {
        total: matches.len(),
        offset,
        limit,
        zcd_count: index.zcd_count,
        mrf_count: index.mrf_count,
        items: matches
            .iter()
            .skip(offset)
            .take(limit)
            .map(|i| index.items[*i].clone())
            .collect(),
    })
}
#[tauri::command]
pub async fn studio_index_anim_assets(
    kind: Option<String>,
    query: Option<String>,
    offset: usize,
    limit: usize,
    state: tauri::State<'_, StudioState>,
) -> Result<AnimAssetPage, String> {
    let game = v3::game_from(&state)?;
    let session = v3::session(&state, &game)?;
    tauri::async_runtime::spawn_blocking(move || {
        let key = game.canonicalize().map_err(|e| e.to_string())?;
        let cached = {
            let cache = ASSETS
                .get_or_init(|| Mutex::new(HashMap::new()))
                .lock()
                .map_err(|e| e.to_string())?;
            cache.get(&key).map(Arc::clone)
        };
        let items = match cached {
            Some(existing) => existing,
            None => {
                let root = game.join("anim.rpf");
                let mut entries = Vec::new();
                scan_archive(
                    &session,
                    &[root.to_string_lossy().into_owned()],
                    "anim.rpf",
                    0,
                    &mut entries,
                )?;
                entries.sort_by_cached_key(|a| {
                    let stem = Path::new(&a.name)
                        .file_stem()
                        .and_then(|s| s.to_str())
                        .unwrap_or("");
                    let is_hex_hash =
                        stem.len() == 16 && stem.bytes().all(|b| b.is_ascii_hexdigit());
                    (
                        is_hex_hash,
                        std::cmp::Reverse(if a.ext == "mrf" { a.size } else { 0 }),
                        a.name.to_ascii_lowercase(),
                        a.archive_label.clone(),
                        a.entry_index,
                    )
                });
                let built = Arc::new(AssetIndex::new(entries));
                let mut cache = ASSETS
                    .get_or_init(|| Mutex::new(HashMap::new()))
                    .lock()
                    .map_err(|e| e.to_string())?;
                Arc::clone(cache.entry(key).or_insert_with(|| Arc::clone(&built)))
            }
        };
        asset_page(&items, kind.as_deref(), query.as_deref(), offset, limit)
    })
    .await
    .map_err(|err| err.to_string())?
}
fn local_bytes(path: &str, ext: &str) -> Result<(String, Vec<u8>), String> {
    let p = Path::new(path);
    if !p
        .extension()
        .is_some_and(|e| e.to_string_lossy().eq_ignore_ascii_case(ext))
    {
        return Err(format!("expected .{ext} file"));
    }
    let file = std::fs::File::open(p).map_err(|e| e.to_string())?;
    let metadata = file.metadata().map_err(|e| e.to_string())?;
    if !metadata.is_file() {
        return Err("path is not a file".into());
    }
    if metadata.len() > MAX_FILE as u64 {
        return Err("animation file exceeds 16 MiB".into());
    }
    let mut bytes = Vec::new();
    file.take((MAX_FILE + 1) as u64)
        .read_to_end(&mut bytes)
        .map_err(|e| e.to_string())?;
    if bytes.len() > MAX_FILE {
        return Err("animation file exceeds 16 MiB".into());
    }
    Ok((
        p.file_name()
            .ok_or("missing filename")?
            .to_string_lossy()
            .into_owned(),
        bytes,
    ))
}
fn rpf_bytes_with_session(
    session: &Arc<v3::RpfSession>,
    chain: &[String],
    index: usize,
    ext: &str,
) -> Result<(String, Vec<u8>), String> {
    let archive = v3::cached_chain(session, chain)?;
    let entry = archive
        .entries
        .get(index)
        .ok_or("entry index outside archive")?;
    let names = vise_vicerpf::nameset::bundled();
    let (_, actual_ext, name) = v3::entry_names(&session.exe, names, entry);
    if !actual_ext.eq_ignore_ascii_case(ext) || entry.size > MAX_FILE as u64 {
        return Err(format!("expected .{ext} entry no larger than 16 MiB"));
    }
    let mut bytes = archive
        .read(&session.exe, entry)
        .map_err(|e| format!("{e:#}"))?;
    if bytes.len() > MAX_FILE {
        return Err("invalid animation entry or size".into());
    }
    // RPF resources are returned as a raw system/graphics image, not a loose RSC8 file.
    if ext == "zcd" && !bytes.starts_with(b"RSC8") {
        let split = usize::try_from(entry.virt).map_err(|e| e.to_string())?;
        if split > bytes.len() {
            return Err("resource system size exceeds entry bytes".into());
        }
        bytes = vise_rsc8::pack_uncompressed(0x41, &bytes[..split], &bytes[split..]);
    }
    Ok((name, bytes))
}
fn rpf_bytes(
    state: &StudioState,
    chain: &[String],
    index: usize,
    ext: &str,
) -> Result<(String, Vec<u8>), String> {
    let session = v3::session(state, &v3::game_from(state)?)?;
    rpf_bytes_with_session(&session, chain, index, ext)
}
fn zcd_dto(name: String, bytes: &[u8]) -> Result<ZcdInspectDto, String> {
    let parsed = vise_clip::inspect_zcd(bytes, &name).map_err(|e| e.to_string())?;
    let clips = parsed
        .clips
        .into_iter()
        .map(|c| ZcdClipDto {
            name: c.name,
            hash_hex: format!("0x{:08x}", c.hash),
            duration: c.duration,
            frame_count: c.frame_count,
            track_count: c.track_count,
            bone_ids: c.bone_ids,
        })
        .collect::<Vec<_>>();
    Ok(ZcdInspectDto {
        name,
        valid: parsed.support != vise_studio_api::SupportBadge::Mount,
        clip_count: clips.len(),
        clips,
    })
}
#[tauri::command]
pub async fn studio_inspect_rpf_zcd(
    archive_chain: Vec<String>,
    entry_index: usize,
    state: tauri::State<'_, StudioState>,
) -> Result<ZcdInspectDto, String> {
    let game = v3::game_from(&state)?;
    let session = v3::session(&state, &game)?;
    tauri::async_runtime::spawn_blocking(move || {
        let (name, bytes) = rpf_bytes_with_session(&session, &archive_chain, entry_index, "zcd")?;
        zcd_dto(name, &bytes)
    })
    .await
    .map_err(|err| err.to_string())?
}
#[tauri::command]
pub async fn studio_inspect_local_zcd(path: String) -> Result<ZcdInspectDto, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let (name, bytes) = local_bytes(&path, "zcd")?;
        zcd_dto(name, &bytes)
    })
    .await
    .map_err(|err| err.to_string())?
}
// Clean-room MIT vocabulary of standard RAGE MoVE v19 / game animation terms.
static MRF_VOCAB: OnceLock<HashMap<u32, &'static str>> = OnceLock::new();

fn mrf_vocab() -> &'static HashMap<u32, &'static str> {
    MRF_VOCAB.get_or_init(|| {
        const TERMS: &[&str] = &[
            // Core MoVE node & structure names
            "StateMachine", "MotionTree", "Root", "Main", "Network", "Default", "Base", "Master",
            "State", "Clip", "Blend", "Blend2", "BlendN", "Add", "Add2", "AddN", "Merge",
            "Merge2", "MergeN", "Filter", "Expression", "Extrapolate", "Capture", "JointLimit",
            "Mirror", "Pose", "Tail", "Output", "Input", "Frame", "Identity", "Invalid", "Proxy",
            "Reference", "Subnetwork", "Operator", "Parameter", "ClipSet", "Anim", "Animation",
            "Motion", "Transition", "Custom", "Generic", "Single", "Fallback", "Empty", "None",
            // Lifecycle / flow states
            "Entry", "Enter", "Exit", "Intro", "Outro", "Idle", "Loop", "Start", "Stop", "Begin",
            "End", "Init", "Active", "Inactive", "On", "Off", "Open", "Close", "Opening",
            "Closing", "Opened", "Closed", "Ready", "Finish", "Finished", "Complete", "Cancel",
            "Abort", "Reset", "Pause", "Resume", "Interrupt", "Interruptible", "OneShot",
            "Primary", "Secondary", "Tertiary", "UpperBody", "LowerBody", "FullBody", "Additive",
            "Override", "Overlay", "Layer", "Retarget", "PreRender",
            // Locomotion & traversal
            "Locomotion", "Stand", "Standing", "Walk", "Walking", "Run", "Running", "Sprint",
            "Sprinting", "Crouch", "Crouching", "Prone", "Move", "Moving", "Strafe", "Turn",
            "Turning", "Pivot", "Align", "Facing", "Jump", "Jumping", "TakeOff", "InAir", "Air",
            "Fall", "Falling", "Land", "Landing", "Climb", "Climbing", "Vault", "Mantle", "Swim",
            "Swimming", "Dive", "Diving", "Parachute", "Freefall", "Glide", "Deploy", "Slide",
            "Ragdoll", "Balance", "Stumble", "Recover", "Relax", "Grab", "Look", "Burning",
            "Left", "Right", "Up", "Down", "Forward", "Backward", "Front", "Back",
            // Weapons & combat
            "Weapon", "Aim", "Aiming", "Fire", "Firing", "Shoot", "Shooting", "Reload",
            "Reloading", "Equip", "Unequip", "Holster", "Hold", "Melee", "Throw", "Cover",
            "BlindFire", "Peek", "Scope", "Zoom", "Recoil", "Bolt", "Pump", "Cock", "DryFire",
            "Chamber", "Ammo", "ClipEmpty", "HasWeapon", "IsAiming", "IsFiring", "IsReloading",
            // Vehicles & seats
            "Vehicle", "Object", "Ped", "Seat", "Sit", "Sitting", "Drive", "Driving", "Driver",
            "Passenger", "Turret", "Door", "Steer", "Steering", "Lean", "Accelerate", "Brake",
            "Reverse", "Gear", "Shift", "Horn", "Shuffle", "Jack", "Bail", "Eject",
            // Facial & gestures
            "Facial", "Viseme", "Mood", "Blink", "Talk", "Talking", "Speak", "Gesture", "Wave",
            "Salute", "Point", "React", "Reaction", "Pain", "Death", "Dead", "Injured",
            // Signals / parameters
            "Request", "Flag", "Event", "Bool", "Float", "Int", "Hash", "Speed", "Rate", "Phase",
            "Weight", "Direction", "Heading", "Pitch", "Yaw", "Roll", "Time", "Duration",
            "BlendIn", "BlendOut", "ExitTime", "ClipFinished", "AnimFinished", "Looped",
            "IsMoving", "IsCrouching", "IsSprinting", "IsJumping", "IsFalling", "IsInWater",
            "IsInVehicle", "IsDead", "IsRagdoll", "OnGround", "Sprinkler", "Spray", "Spraying",
            // VISE smoke identifiers
            "vise_anim_smoke", "static_pose", "wave_test",
        ];
        const EXTRA_TERMS: &str = "
ActionClip ActionState ActiveLook AdditiveGesture AimAction AimMotion AimSweep AimWeapon AimsweepIntro
AlignMeleeVehicles AngleBlend AnimClip AnimRequest AnimsceneClip ArmweightLeft ArmweightRight
BackBase BackGeneric BackHigh BackLow BackMedium BaseClip BasePose BaseSweep BlendClip BlendDirection
BlendPhase BlendoutTransition BodyBlend CarriedTransition ClipEnter ClipExit ClipExitleft ClipInterrupt
ClipLoop ClipLow ClipOneshot ClipPhase ClipSm ClipSteering ClipTarget CloseRight ClosedLeft
Current DefaultFace DefaultGrip DeployClip Disabled DistrictShot DoCapture DoorInteraction DropClip
EjectClip Enable Enabled EndClip EnterClip EnterClipIn EnterFinished EnterMale EventLooped ExitClip
ExitMale ExitMotion FacialGeneric FacialOneshot FallAction FallRate FallSm FallState FallingClip
FallingWeight FbIk FilterBlend FilterId FireVariation FrontBase FrontBrake FrontGeneric FrontHigh
FrontLow FrontMedium FrontToLeft FrontToRight FullLean FullYaw GenericClip GestureClip GestureRequest
GetupBlend GetupClip GripAnim GripClip GripRequest GripTransition HasJumploop HasLean HipfireIntro
HitreactClip HoldPose IdleBlend IdleClip IdleClipIn IdlePhaseIn IdleRate IdleSm IdleTransition
IkActive IkAim IkHorse ImpactPose InjuredBase InjuredState InjuredVariation InputClip InputPose
InterruptClip InterruptExit IntroPhase IntroPhaseIn IntroRate IsStrafing JumpClip JumpMotion
LayerRequest LeanBlend LeanLeft LeanRight LeftBase LeftGeneric LeftGrip LeftHigh LeftLow LeftMedium
LeftToFront LeftToIdle LefthandClip LefthandPose LegOut LegsWeight LocomotionCarry LongFall
LookMotiontree LookState LoopClip LoopEject LoopMotion LoopingClip LowClip LowDoor LowLodBase
LowerbodyClip MeleeImpact MeleeResult MergeAction MotionEnter MotionExit MotionIntro MotionLoop
MotionState MotionType NoAdditive NoAnim NoClip NoClipExit NoIk NoLean NoLook NoLowerbody NoOneshot
NoPose NoUpper OnImpact OnSm OneshotBlend OneshotClip OneshotOverride OngroundState OpenLeft
OpenRight OutroType OverlayClip OverlayOff OverlayOn PanicWeight ParachutePitch Ped1 Ped2 PedState
PhaseId PhaseOut PhaseOutput PhaseThrottle PlayClip PlayMotion PlayRecover PoseLefthand PoseRighthand
PostImpact PreImpact RateId ReCoverstate ReStart ReactLook ReactionClip ReferenceClip RelaxPose
RequestAdditive RequestAlive RequestClip RequestDead RequestFacial RequestOneshot RequestOnground
RequestOutro RequestRagdoll RequestReact RequestRoll RequestStumble RetargetEnabled RightBase
RightGeneric RightHigh RightLeg RightLow RightMedium RightToFront RightToIdle RightarmBlend
RighthandClip RighthandIk RighthandPose RollSm SetClip ShortFall SingleAnim SingleClip SitDown
SitEnabled SportsBase SportsPhaseIn SportsRateIn StartBase StartFrame StartGeneric StartHigh
StartIntro StartLow StartMedium StartOutro StartPose StartSm StaticPose StopRequest SubnetworkState
SweepBlend SweepClip SweepIntro SweepLowHigh SweepRequest SweepStart SweepWeight TargetClip
TargetState Task TransitionPhase TransitionRequest TransitionState TriggerAction TurnSm UpperbodyClip
UpperbodyOff UpperbodyOn UseClip UseFrame UseGrip UseHipfire UseMotion Useblend2 UserightGrip
VehiclePrerender VehicleSteering VerticalWeight VisemeBlend VisemeClip WalkingFwd YawHeight
YawLean acceleration action additive_on additives aim_0 aim_sm aimweights alive anim_clip anim_on
anticipate_stop approach base_clip biped blend3 blend4 blendweight brace brake_rear
ccw clip_enter clip_exit clip_interrupt clip_loop clip_low controller core creature_mammal creatures
crumple customer cw dancer data deceleration disable dismissive door_end door_start drop_enabled
eject_enabled enter_idle explosion facial_off facial_on facialidle filter_low flinch flinch_fwd
flinch_left flinch_right gestures gestures_state gun handsup headlook high
high_loop hitreact horse idle_loop idle_sm idle_transition idles ik ik_0 impact instances_ambient_up_hold
inwater layer0_off layer0_on layer1 layer1_off layer1_on layer2_off layer2_on
layer_on layer_request layers leftfoot lefthand lefthand_run leg_l leg_r legacy loco loop_pressed
low low_loop male medium mid mid_loop motion_align
motion_end motion_exit motion_on motion_outro motion_transition neutral_cover_outro_loop
no_leg no_upper nothing on_merge parachuting playbackrate player reach ready_idle recover_alive
recover_dead recovered regular relieved reverse_enter reverse_exit reverse_loop right_arm rightfoot
righthand_run rpg run_left run_right run_start run_stop script secondary_on secondary_transition
settle shared shl_rh_prop shoot_parachuteclose sit_leg small sn_swim_in_seat snake source state_out
swapweapon sweep sweep_active sweep_run sweep_walk terrain throttle transition_off transition_on
transitions turnrate use_upper variation_blend vault_fullbody walk_left walk_right
walk_start walk_stop work yawsweep_3dir_inputclips
";
        let mut map = HashMap::with_capacity(TERMS.len() + 512);
        for &term in TERMS {
            map.entry(vise_hash::joaat32(term)).or_insert(term);
        }
        for term in EXTRA_TERMS.split_whitespace() {
            map.entry(vise_hash::joaat32(term)).or_insert(term);
        }
        map
    })
}

fn known_mrf_name(hash: u32) -> Option<&'static str> {
    mrf_vocab().get(&hash).copied()
}

fn mrf_label(hash: u32, extra: &HashMap<u32, String>) -> String {
    if let Some(name) = known_mrf_name(hash) {
        return name.to_string();
    }
    if let Some(name) = extra.get(&hash) {
        return name.clone();
    }
    format!("0x{hash:08x}")
}

fn ensure_signal(graph: &mut AnimGraphDto, name: &str, kind: &str) {
    if graph.signals.iter().any(|s| s.name == name) {
        return;
    }
    graph.signals.push(AnimSignalDto {
        name: name.to_string(),
        kind: kind.to_string(),
        default_value: match kind {
            "bool" => json!(false),
            "event" => Value::Null,
            _ => json!(0),
        },
        min: Some(0.0),
        max: Some(1.0),
    });
}

fn round3(v: f64) -> f64 {
    (v * 1000.0).round() / 1000.0
}

fn layout_graph(graph: &mut AnimGraphDto) {
    let n = graph.states.len();
    if n == 0 {
        return;
    }
    let idx_by_id: HashMap<String, usize> = graph
        .states
        .iter()
        .enumerate()
        .map(|(i, s)| (s.id.clone(), i))
        .collect();
    let mut adj: Vec<Vec<usize>> = vec![Vec::new(); n];
    for t in &graph.transitions {
        if let (Some(&u), Some(&v)) = (idx_by_id.get(&t.from), idx_by_id.get(&t.to)) {
            if u != v && !adj[u].contains(&v) {
                adj[u].push(v);
            }
        }
    }
    let mut depth: Vec<Option<usize>> = vec![None; n];
    let mut q = std::collections::VecDeque::new();
    let root = idx_by_id.get(&graph.default_state).copied().unwrap_or(0);
    depth[root] = Some(0);
    q.push_back(root);
    while let Some(u) = q.pop_front() {
        let d = depth[u].unwrap_or(0);
        for &v in &adj[u] {
            if depth[v].is_none() {
                depth[v] = Some(d + 1);
                q.push_back(v);
            }
        }
    }
    // Group disconnected components cleanly to the right or below.
    let mut next_comp_col = depth.iter().flatten().copied().max().unwrap_or(0) + 1;
    for start in 0..n {
        if depth[start].is_some() {
            continue;
        }
        depth[start] = Some(next_comp_col);
        q.push_back(start);
        let mut max_d = next_comp_col;
        while let Some(u) = q.pop_front() {
            let d = depth[u].unwrap_or(next_comp_col);
            max_d = max_d.max(d);
            for &v in &adj[u] {
                if depth[v].is_none() {
                    depth[v] = Some(d + 1);
                    q.push_back(v);
                }
            }
        }
        next_comp_col = max_d + 1;
    }

    let mut cols: HashMap<usize, Vec<usize>> = HashMap::new();
    for (i, d) in depth.iter().enumerate() {
        cols.entry(d.unwrap_or(0)).or_default().push(i);
    }
    let max_rows = cols.values().map(Vec::len).max().unwrap_or(1);
    let row_gap = 156.0;
    let col_gap = 330.0;
    let total_h = (max_rows.saturating_sub(1)) as f64 * row_gap;
    for (col, indices) in cols {
        let col_h = (indices.len().saturating_sub(1)) as f64 * row_gap;
        let y0 = 80.0 + (total_h - col_h) * 0.5;
        for (row, idx) in indices.into_iter().enumerate() {
            graph.states[idx].x = 70.0 + col as f64 * col_gap;
            graph.states[idx].y = (y0 + row as f64 * row_gap).round();
        }
    }
}

fn mrf_dto(name: String, bytes: &[u8], dict_name: Option<String>) -> Result<MrfInspectDto, String> {
    let parsed = vise_clip::inspect_mrf_details(bytes, &name).map_err(|e| e.to_string())?;
    let stem = Path::new(&name)
        .file_stem()
        .unwrap_or_default()
        .to_string_lossy()
        .into_owned();
    let mut extra_names: HashMap<u32, String> = HashMap::new();
    if !stem.is_empty() {
        extra_names.insert(vise_hash::joaat32(&stem), stem.clone());
    }
    let graph_name = known_mrf_name(parsed.name_hash)
        .map(str::to_string)
        .unwrap_or_else(|| stem.clone());
    let dict = dict_name
        .filter(|s| !s.trim().is_empty())
        .unwrap_or_else(|| graph_name.clone());
    let mut graph = AnimGraphDto {
        name: graph_name,
        default_state: String::new(),
        signals: Vec::new(),
        states: Vec::new(),
        transitions: Vec::new(),
    };
    // 1. Typed signal definitions (countC)
    for (hash, raw_kind) in &parsed.signals {
        let kind = match raw_kind {
            0 => "bool",
            1 => "float",
            2 => "int",
            4 => "hash",
            7 => "event",
            _ => continue,
        };
        let sig_name = mrf_label(*hash, &extra_names);
        ensure_signal(&mut graph, &sig_name, kind);
    }
    // 2. Request triggers (arrA) and bool flags (arrB)
    for &hash in &parsed.requests {
        let sig_name = mrf_label(hash, &extra_names);
        ensure_signal(&mut graph, &sig_name, "event");
    }
    for &hash in &parsed.flags {
        let sig_name = mrf_label(hash, &extra_names);
        ensure_signal(&mut graph, &sig_name, "bool");
    }

    let has_pointer_transitions = !parsed.transitions.is_empty();
    let node_by_off: HashMap<usize, &vise_clip::MrfNodeInspect> =
        parsed.nodes.iter().map(|n| (n.offset, n)).collect();
    let initial_offsets: HashSet<usize> = parsed
        .machines
        .iter()
        .filter_map(|m| m.initial_offset)
        .collect();
    let trans_offsets: HashSet<usize> = parsed
        .transitions
        .iter()
        .flat_map(|t| [t.from_offset, t.to_offset])
        .collect();

    if !parsed.nodes.is_empty() && (!parsed.machines.is_empty() || has_pointer_transitions) {
        // Determine which structured nodes to display on the canvas:
        // - Always include every state (type 0x16) that is a child of a machine or participates in a transition.
        // - Include StateMachine / InlineStateMachine nodes that participate in transitions or serve as sub-machines.
        // - Skip a trivial root MotionTree wrapper at offset 0 if it has no transitions and just wraps a single StateMachine.
        let skip_root_wrapper = parsed.nodes.first().is_some_and(|root| {
            root.offset == 0
                && root.type_id == 0x16
                && root.child_offsets.len() == 1
                && !trans_offsets.contains(&0)
                && node_by_off
                    .get(&root.child_offsets[0])
                    .is_some_and(|c| matches!(c.type_id, 1 | 3))
        });

        let mut offset_to_id: HashMap<usize, String> = HashMap::new();
        let mut used_ids: HashSet<String> = HashSet::new();
        let primary_init_off = parsed
            .machines
            .first()
            .and_then(|m| m.initial_offset);

        // First pass: assign clean unique IDs to included nodes.
        let mut included: Vec<&vise_clip::MrfNodeInspect> = Vec::new();
        for node in &parsed.nodes {
            if skip_root_wrapper && node.offset == 0 {
                continue;
            }
            // Skip a top-level StateMachine wrapper if it has 0 transitions of its own
            // and is purely a container for its child states (e.g., sprinkler.mrf root SM).
            let is_top_sm_wrapper = matches!(node.type_id, 1 | 3)
                && !trans_offsets.contains(&node.offset)
                && (node.parent_offset.is_none() || (skip_root_wrapper && node.parent_offset == Some(0)))
                && !node.child_offsets.is_empty();
            if is_top_sm_wrapper {
                continue;
            }
            included.push(node);
        }
        // Fallback if everything was filtered out (e.g., 0-child machine).
        if included.is_empty() {
            included.extend(parsed.nodes.iter());
        }

        for node in &included {
            let base = mrf_label(node.name_hash, &extra_names);
            let id = if used_ids.insert(base.clone()) {
                base.clone()
            } else {
                let mut k = 2usize;
                loop {
                    let cand = format!("{base}_{k}");
                    if used_ids.insert(cand.clone()) {
                        break cand;
                    }
                    k += 1;
                }
            };
            offset_to_id.insert(node.offset, id);
        }

        for node in &included {
            let id = offset_to_id[&node.offset].clone();
            let label = mrf_label(node.name_hash, &extra_names);
            let is_entry = primary_init_off == Some(node.offset)
                || (primary_init_off.is_none() && initial_offsets.contains(&node.offset));
            let node_kind = if is_entry {
                "entry"
            } else if matches!(node.type_id, 1 | 3) {
                if node.parent_offset.is_some() {
                    "submachine"
                } else {
                    "statemachine"
                }
            } else if node.type_name == "MotionTree" {
                "motiontree"
            } else {
                "state"
            };
            let leaf_info = node.leaf_type_name.map(|kind| {
                if let Some(lh) = node.leaf_name_hash {
                    format!("{kind} · {}", mrf_label(lh, &extra_names))
                } else {
                    kind.to_string()
                }
            }).or_else(|| {
                if matches!(node.type_id, 1 | 3) {
                    Some(format!("{} · {} states", node.type_name, node.child_offsets.len()))
                } else if !node.record_hashes.is_empty() {
                    Some(format!("{} records", node.record_hashes.len()))
                } else {
                    None
                }
            });
            let parent_id = node
                .parent_offset
                .and_then(|po| offset_to_id.get(&po).cloned());
            graph.states.push(AnimStateDto {
                id: id.clone(),
                label,
                clip: node
                    .leaf_name_hash
                    .map(|h| mrf_label(h, &extra_names))
                    .unwrap_or_else(|| id.clone()),
                dict: dict.clone(),
                x: 80.0,
                y: 120.0,
                speed: 1.0,
                loop_clip: is_entry,
                upper_body: false,
                secondary: node.type_id == 3,
                blend_in: 0.25,
                blend_out: 0.25,
                easing: "linear".into(),
                pose_scale: 1.0,
                duration: 1.0,
                node_kind: Some(node_kind.to_string()),
                leaf_info,
                raw_hash: Some(format!("0x{:08x}", node.name_hash)),
                parent_id,
            });
        }

        graph.default_state = primary_init_off
            .and_then(|o| offset_to_id.get(&o).cloned())
            .or_else(|| graph.states.first().map(|s| s.id.clone()))
            .unwrap_or_default();

        // Add all real decoded pointer transitions.
        let mut seen_edges: HashSet<(String, String, String)> = HashSet::new();
        for tr in &parsed.transitions {
            let (Some(from_id), Some(to_id)) = (
                offset_to_id.get(&tr.from_offset).cloned(),
                offset_to_id.get(&tr.to_offset).cloned(),
            ) else {
                continue;
            };
            let mut event = String::new();
            let mut guards = Vec::new();
            let mut exit_time = None;
            for cond in &tr.conditions {
                let sig = if cond.signal_hash != 0 {
                    mrf_label(cond.signal_hash, &extra_names)
                } else {
                    String::new()
                };
                match cond.kind_id {
                    2 | 4 => {
                        if !sig.is_empty() {
                            ensure_signal(&mut graph, &sig, "event");
                            if event.is_empty() {
                                event = sig;
                            } else {
                                guards.push(AnimGuardDto {
                                    signal: sig,
                                    op: "==".into(),
                                    value: json!(true),
                                });
                            }
                        }
                    }
                    3 => {
                        if !sig.is_empty() {
                            ensure_signal(&mut graph, &sig, "bool");
                            guards.push(AnimGuardDto {
                                signal: sig,
                                op: "==".into(),
                                value: json!(cond.flags == 0),
                            });
                        }
                    }
                    0 => {
                        if !sig.is_empty() {
                            ensure_signal(&mut graph, &sig, "float");
                            if let Some(lo) = cond.float_a {
                                guards.push(AnimGuardDto {
                                    signal: sig.clone(),
                                    op: ">=".into(),
                                    value: json!(round3(lo as f64)),
                                });
                            }
                            if let Some(hi) = cond.float_b {
                                guards.push(AnimGuardDto {
                                    signal: sig,
                                    op: "<=".into(),
                                    value: json!(round3(hi as f64)),
                                });
                            }
                        }
                    }
                    1 => {
                        if !sig.is_empty() {
                            ensure_signal(&mut graph, &sig, "float");
                            if let Some(hi) = cond.float_b {
                                guards.push(AnimGuardDto {
                                    signal: sig,
                                    op: ">".into(),
                                    value: json!(round3(hi as f64)),
                                });
                            }
                        }
                    }
                    5..=8 => {
                        if !sig.is_empty() {
                            ensure_signal(&mut graph, &sig, "float");
                            let op = match cond.kind_id {
                                5 => ">",
                                6 => ">=",
                                7 => "<",
                                _ => "<=",
                            };
                            guards.push(AnimGuardDto {
                                signal: sig,
                                op: op.into(),
                                value: json!(round3(cond.float_a.unwrap_or(0.0) as f64)),
                            });
                        }
                    }
                    9 | 10 => {
                        if !sig.is_empty() {
                            ensure_signal(&mut graph, &sig, "int");
                            guards.push(AnimGuardDto {
                                signal: sig,
                                op: if cond.kind_id == 9 { "==" } else { "!=" }.into(),
                                value: json!(cond.int_val.unwrap_or(0)),
                            });
                        }
                    }
                    12 => {
                        if let Some(v) = cond.float_a {
                            exit_time = Some(round3((v as f64).clamp(0.0, 1.0)));
                        }
                    }
                    14 => {
                        if !sig.is_empty() {
                            ensure_signal(&mut graph, &sig, "event");
                            if event.is_empty() {
                                event = sig;
                            }
                        }
                    }
                    _ => {}
                }
            }
            let dedup_key = (
                from_id.clone(),
                to_id.clone(),
                format!("{event}|{}", guards.len()),
            );
            if seen_edges.insert(dedup_key) {
                graph.transitions.push(AnimTransitionDto {
                    id: format!("t{}", graph.transitions.len() + 1),
                    from: from_id,
                    to: to_id,
                    event,
                    guards,
                    blend_time: round3((tr.blend_time as f64).clamp(0.0, 5.0)),
                    priority: 0.0,
                    exit_time,
                    interruptible: true,
                });
            }
        }

        // Connect parent sub-machines to their initial child state if both are on the canvas
        // and no direct edge already links them, so sub-machine entry is visible.
        for sm in &parsed.machines {
            if let (Some(sm_id), Some(init_off)) = (offset_to_id.get(&sm.offset), sm.initial_offset) {
                if let Some(init_id) = offset_to_id.get(&init_off) {
                    if sm_id != init_id
                        && !graph
                            .transitions
                            .iter()
                            .any(|t| t.from == *sm_id && t.to == *init_id)
                    {
                        graph.transitions.push(AnimTransitionDto {
                            id: format!("t{}", graph.transitions.len() + 1),
                            from: sm_id.clone(),
                            to: init_id.clone(),
                            event: String::new(),
                            guards: Vec::new(),
                            blend_time: 0.0,
                            priority: 0.0,
                            exit_time: None,
                            interruptible: true,
                        });
                    }
                }
            }
        }

        // Legacy synthetic fallback (for smoke tests using old flat transition_words layout).
        if graph.transitions.is_empty() {
            if let Some(machine) = parsed.machines.first() {
                let mut pending = None;
                let mut edges = HashSet::new();
                for hash in &machine.transition_words {
                    if machine.states.contains(hash) && *hash != machine.initial_state {
                        pending = Some(*hash);
                        continue;
                    }
                    if parsed.signals.iter().any(|(h, _)| h == hash)
                        || parsed.requests.contains(hash)
                    {
                        if let Some(target) = pending.take() {
                            if edges.insert((target, *hash)) {
                                graph.transitions.push(AnimTransitionDto {
                                    id: format!("t{}", graph.transitions.len() + 1),
                                    from: graph.default_state.clone(),
                                    to: mrf_label(target, &extra_names),
                                    event: mrf_label(*hash, &extra_names),
                                    guards: Vec::new(),
                                    blend_time: 0.25,
                                    priority: 0.0,
                                    exit_time: None,
                                    interruptible: true,
                                });
                            }
                        }
                    }
                }
            }
        }
    } else if !parsed.nodes.is_empty() {
        // Pure MotionTree / blend-tree MoVE network (0 state machines):
        // render root MotionTree, its decoded leaf motion node, and record bindings.
        let mut used_ids: HashSet<String> = HashSet::new();
        let alloc_id = |base: String, used: &mut HashSet<String>| -> String {
            if used.insert(base.clone()) {
                return base;
            }
            let mut k = 2usize;
            loop {
                let cand = format!("{base}_{k}");
                if used.insert(cand.clone()) {
                    return cand;
                }
                k += 1;
            }
        };
        for node in &parsed.nodes {
            let label = mrf_label(node.name_hash, &extra_names);
            let root_id = alloc_id(label.clone(), &mut used_ids);
            let is_first = graph.states.is_empty();
            let leaf_info = node.leaf_type_name.map(|kind| {
                if let Some(lh) = node.leaf_name_hash {
                    format!("{kind} · {}", mrf_label(lh, &extra_names))
                } else {
                    kind.to_string()
                }
            });
            graph.states.push(AnimStateDto {
                id: root_id.clone(),
                label,
                clip: node
                    .leaf_name_hash
                    .map(|h| mrf_label(h, &extra_names))
                    .unwrap_or_else(|| root_id.clone()),
                dict: dict.clone(),
                x: 80.0,
                y: 120.0,
                speed: 1.0,
                loop_clip: is_first,
                upper_body: false,
                secondary: false,
                blend_in: 0.25,
                blend_out: 0.25,
                easing: "linear".into(),
                pose_scale: 1.0,
                duration: 1.0,
                node_kind: Some(if is_first { "motiontree" } else { "state" }.into()),
                leaf_info,
                raw_hash: Some(format!("0x{:08x}", node.name_hash)),
                parent_id: None,
            });
            // Add decoded leaf motion node as a connected child node!
            if let (Some(lkind), Some(lhash)) = (node.leaf_type_name, node.leaf_name_hash) {
                let llabel = mrf_label(lhash, &extra_names);
                let lid = alloc_id(format!("{lkind}_{llabel}"), &mut used_ids);
                graph.states.push(AnimStateDto {
                    id: lid.clone(),
                    label: llabel.clone(),
                    clip: llabel,
                    dict: dict.clone(),
                    x: 360.0,
                    y: 120.0,
                    speed: 1.0,
                    loop_clip: false,
                    upper_body: false,
                    secondary: false,
                    blend_in: 0.25,
                    blend_out: 0.25,
                    easing: "linear".into(),
                    pose_scale: 1.0,
                    duration: 1.0,
                    node_kind: Some("leaf".into()),
                    leaf_info: Some(lkind.to_string()),
                    raw_hash: Some(format!("0x{lhash:08x}")),
                    parent_id: Some(root_id.clone()),
                });
                graph.transitions.push(AnimTransitionDto {
                    id: format!("t{}", graph.transitions.len() + 1),
                    from: root_id.clone(),
                    to: lid,
                    event: String::new(),
                    guards: Vec::new(),
                    blend_time: 0.0,
                    priority: 0.0,
                    exit_time: None,
                    interruptible: true,
                });
            }
            // Add decoded record binding slots (up to 8) connected to the MotionTree.
            for &rhash in node.record_hashes.iter().take(8) {
                let rlabel = mrf_label(rhash, &extra_names);
                let rid = alloc_id(rlabel.clone(), &mut used_ids);
                graph.states.push(AnimStateDto {
                    id: rid.clone(),
                    label: rlabel.clone(),
                    clip: rlabel,
                    dict: dict.clone(),
                    x: 360.0,
                    y: 260.0,
                    speed: 1.0,
                    loop_clip: false,
                    upper_body: false,
                    secondary: false,
                    blend_in: 0.25,
                    blend_out: 0.25,
                    easing: "linear".into(),
                    pose_scale: 1.0,
                    duration: 1.0,
                    node_kind: Some("record".into()),
                    leaf_info: Some("MotionTree Binding".into()),
                    raw_hash: Some(format!("0x{rhash:08x}")),
                    parent_id: Some(root_id.clone()),
                });
                graph.transitions.push(AnimTransitionDto {
                    id: format!("t{}", graph.transitions.len() + 1),
                    from: root_id.clone(),
                    to: rid,
                    event: String::new(),
                    guards: Vec::new(),
                    blend_time: 0.0,
                    priority: 0.0,
                    exit_time: None,
                    interruptible: true,
                });
            }
        }
        if let Some(first) = graph.states.first() {
            graph.default_state = first.id.clone();
        }
    }

    layout_graph(&mut graph);

    let summary = if parsed.machines.is_empty() {
        format!(
            "MoVE v19 blend network: {} nodes, {} signals, {} links.",
            graph.states.len(),
            graph.signals.len(),
            graph.transitions.len()
        )
    } else {
        format!(
            "MoVE v19: {} nodes ({} machines), {} signals, {} transitions.",
            graph.states.len(),
            parsed.machines.len(),
            graph.signals.len(),
            graph.transitions.len()
        )
    };
    Ok(MrfInspectDto {
        name,
        valid: true,
        node_count: parsed.node_count.max(graph.states.len()),
        transition_count: graph.transitions.len(),
        parameter_count: graph.signals.len(),
        report_summary: summary,
        graph,
    })
}
#[tauri::command]
pub async fn studio_inspect_rpf_mrf(
    archive_chain: Vec<String>,
    entry_index: usize,
    dict_name: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<MrfInspectDto, String> {
    let game = v3::game_from(&state)?;
    let session = v3::session(&state, &game)?;
    tauri::async_runtime::spawn_blocking(move || {
        let (name, bytes) = rpf_bytes_with_session(&session, &archive_chain, entry_index, "mrf")?;
        mrf_dto(name, &bytes, dict_name)
    })
    .await
    .map_err(|err| err.to_string())?
}
#[tauri::command]
pub async fn studio_inspect_local_mrf(
    path: String,
    dict_name: Option<String>,
) -> Result<MrfInspectDto, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let (name, bytes) = local_bytes(&path, "mrf")?;
        mrf_dto(name, &bytes, dict_name)
    })
    .await
    .map_err(|err| err.to_string())?
}
#[tauri::command]
pub fn studio_anim_presets() -> Vec<AnimGraphDto> {
    serde_json::from_str(PRESETS_JSON).expect("embedded, tested animation presets")
}

fn lua_string(s: &str) -> String {
    let mut out = String::from("\"");
    for c in s.chars() {
        match c {
            '\\' => out.push_str("\\\\"),
            '"' => out.push_str("\\\""),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if c.is_control() => out.push_str(&format!("\\{:03}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}
fn lua_key(s: &str) -> String {
    const KEYWORDS: &[&str] = &[
        "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "if", "in",
        "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while",
        "continue", "type", "export",
    ];
    let mut chars = s.chars();
    let valid = chars
        .next()
        .is_some_and(|c| c.is_ascii_alphabetic() || c == '_')
        && chars.all(|c| c.is_ascii_alphanumeric() || c == '_');
    if valid && !KEYWORDS.contains(&s) {
        s.to_string()
    } else {
        format!("[{}]", lua_string(s))
    }
}
fn finite(n: f64, label: &str) -> Result<(), String> {
    if n.is_finite() {
        Ok(())
    } else {
        Err(format!("{label} must be finite"))
    }
}
fn clamp(
    n: &mut f64,
    lo: f64,
    hi: f64,
    label: &str,
    warnings: &mut Vec<String>,
) -> Result<(), String> {
    finite(*n, label)?;
    if *n < lo || *n > hi {
        warnings.push(format!("{label} {n} clamped to [{lo}, {hi}]"));
        *n = n.clamp(lo, hi);
    }
    Ok(())
}
fn signal_kind(kind: &str) -> Result<&'static str, String> {
    match kind {
        "bool" | "boolean" => Ok("bool"),
        "float" | "number" => Ok("float"),
        "int" | "integer" => Ok("int"),
        "hash" => Ok("hash"),
        "event" | "trigger" | "request" => Ok("event"),
        _ => Err(format!("unknown signal kind {kind:?}")),
    }
}
fn signal_value(kind: &str, value: &Value) -> Result<Value, String> {
    match kind {
        "event" => Ok(Value::Null),
        "bool" => match value {
            Value::Null => Ok(json!(false)),
            Value::Bool(_) => Ok(value.clone()),
            _ => Err("bool value must be boolean".into()),
        },
        "hash" if value.is_string() => {
            let s = value.as_str().unwrap_or_default();
            let hex = s
                .strip_prefix("0x")
                .or_else(|| s.strip_prefix("0X"))
                .ok_or("hash must be a u32 or 0x hex literal")?;
            if hex.is_empty() || hex.len() > 8 || !hex.chars().all(|c| c.is_ascii_hexdigit()) {
                return Err("invalid hash literal".into());
            }
            Ok(json!(s.to_ascii_lowercase()))
        }
        _ => {
            let n = if value.is_null() {
                0.0
            } else {
                value.as_f64().ok_or("signal value must be numeric")?
            };
            finite(n, "signal value")?;
            if matches!(kind, "int" | "hash") && n.fract() != 0.0 {
                return Err("int/hash value must be integral".into());
            }
            if kind == "hash" && !(0.0..=u32::MAX as f64).contains(&n) {
                return Err("hash value outside u32 range".into());
            }
            Ok(json!(n))
        }
    }
}
fn lua_value(v: &Value) -> Result<String, String> {
    match v {
        Value::Bool(b) => Ok(b.to_string()),
        Value::Number(n) => Ok(n.as_f64().ok_or("invalid number")?.to_string()),
        Value::String(s) => Ok(lua_string(s)),
        _ => Err("expected scalar Luau value".into()),
    }
}
fn lua_default(s: &AnimSignalDto) -> Result<String, String> {
    if s.kind == "hash" {
        if let Some(hex) = s.default_value.as_str() {
            return Ok(hex.to_string());
        }
    }
    lua_value(&s.default_value)
}
fn normalize(mut g: AnimGraphDto) -> Result<(AnimGraphDto, Vec<String>), String> {
    let mut warnings = Vec::new();
    g.name = g.name.trim().to_string();
    if g.name.is_empty() {
        g.name = "anim_graph".into();
    }
    if g.states.is_empty() {
        return Err("graph needs at least one state".into());
    }
    let mut ids = HashSet::new();
    for s in &mut g.states {
        s.id = s.id.trim().to_string();
        if s.id.is_empty() || !ids.insert(s.id.clone()) {
            return Err("empty or duplicate state id".into());
        }
        s.dict = s.dict.trim().to_string();
        s.clip = s.clip.trim().to_string();
        if s.dict.is_empty() || s.clip.is_empty() {
            warnings.push(format!("state {} has a missing clip or dictionary", s.id));
        }
        for (n, label) in [
            (s.x, "x"),
            (s.y, "y"),
            (s.pose_scale, "poseScale"),
            (s.duration, "duration"),
        ] {
            finite(n, label)?;
        }
        if s.duration <= 0.0 {
            return Err(format!("state {} duration must be > 0", s.id));
        }
        clamp(
            &mut s.speed,
            0.05,
            8.0,
            &format!("state {} speed", s.id),
            &mut warnings,
        )?;
        clamp(&mut s.blend_in, 0.0, 1.0, "blendIn", &mut warnings)?;
        clamp(&mut s.blend_out, 0.0, 1.0, "blendOut", &mut warnings)?;
        match s.easing.as_str() {
            "ease_in_out" => s.easing = "smoothstep".into(),
            "linear" | "ease_in" | "ease_out" | "smoothstep" => (),
            _ => {
                warnings.push(format!("state {} easing replaced with linear", s.id));
                s.easing = "linear".into();
            }
        }
    }
    if !ids.contains(&g.default_state) {
        warnings.push("default state missing; using first state".into());
        g.default_state = g.states[0].id.clone();
    }
    let mut kinds = HashMap::new();
    for s in &mut g.signals {
        s.name = s.name.trim().to_string();
        s.kind = signal_kind(&s.kind)?.into();
        if s.name.is_empty() || kinds.insert(s.name.clone(), s.kind.clone()).is_some() {
            return Err("empty or duplicate signal name".into());
        }
        s.default_value = signal_value(&s.kind, &s.default_value)?;
        for n in [s.min, s.max].into_iter().flatten() {
            finite(n, "signal range")?;
        }
        if matches!((s.min, s.max), (Some(a), Some(b)) if a > b) {
            return Err("signal min exceeds max".into());
        }
    }
    for t in &mut g.transitions {
        if (t.from != "*" && !ids.contains(&t.from)) || !ids.contains(&t.to) {
            return Err(format!("transition {} references unknown state", t.id));
        }
        finite(t.priority, "priority")?;
        clamp(&mut t.blend_time, 0.0, 1.0, "blendTime", &mut warnings)?;
        if !t.interruptible && t.exit_time.is_none() {
            t.exit_time = Some(1.0);
        }
        if let Some(n) = &mut t.exit_time {
            clamp(n, 0.0, 1.0, "exitTime", &mut warnings)?;
        }
        for guard in &mut t.guards {
            if !["==", "!=", "~=", ">", ">=", "<", "<="].contains(&guard.op.as_str()) {
                return Err(format!("unsupported guard operator {}", guard.op));
            }
            if guard.signal.trim().is_empty() {
                return Err("guard signal is required".into());
            }
            let kind = kinds.get(&guard.signal);
            if kind.is_none() {
                warnings.push(format!("guard signal {} is not declared", guard.signal));
            }
            guard.value = if kind.is_some_and(|k| k == "event") {
                match guard.value {
                    Value::Bool(_) => guard.value.clone(),
                    Value::Null => json!(true),
                    _ => return Err("event guard must be boolean".into()),
                }
            } else {
                signal_value(kind.map(String::as_str).unwrap_or("float"), &guard.value)?
            };
        }
        if !t.event.is_empty() && !kinds.contains_key(&t.event) {
            warnings.push(format!("event {} is not declared", t.event));
        }
    }
    g.transitions.retain(|t| {
        if t.from == t.to {
            warnings.push(format!("transition {} is a self-edge and is dropped", t.id));
            false
        } else {
            true
        }
    });
    let mut reachable = HashSet::from([g.default_state.clone()]);
    loop {
        let previous = reachable.len();
        for t in &g.transitions {
            if t.from == "*" || reachable.contains(&t.from) {
                reachable.insert(t.to.clone());
            }
        }
        if previous == reachable.len() {
            break;
        }
    }
    for s in &g.states {
        if !reachable.contains(&s.id) {
            warnings.push(format!("state {} is unreachable", s.id));
        }
    }
    Ok((g, warnings))
}
// The footer uses the reference tool's canonical schema, so its graph_from_export
// can round-trip native exports as well as its own. IPC remains camelCase.
fn canonical_graph(g: &AnimGraphDto) -> Value {
    json!({"name":g.name,"default":g.default_state,"dict":g.states[0].dict,
        "params":g.signals.iter().map(|s| {
            let mut p = json!({"name":s.name,"type":s.kind});
            if s.kind != "event" { p["default"] = s.default_value.clone(); } p
        }).collect::<Vec<_>>(),
        "states":g.states.iter().map(|s| json!({"name":s.id,"x":s.x,"y":s.y,"dict":s.dict,"clip":s.clip,"speed":s.speed,"loop":s.loop_clip,"upper_body":s.upper_body,"secondary":s.secondary,"blend_in":s.blend_in,"blend_out":s.blend_out,"ease":s.easing,"pose_scale":s.pose_scale,"duration":s.duration})).collect::<Vec<_>>(),
        "transitions":g.transitions.iter().map(|t| {
            let mut e = json!({"from":t.from,"to":t.to,"conditions":t.guards.iter().map(|c| json!({"param":c.signal,"op":c.op,"value":c.value})).collect::<Vec<_>>(),"blend":t.blend_time,"interruptible":t.interruptible,"priority":t.priority});
            if !t.event.is_empty() { e["trigger"] = json!(t.event); }
            if let Some(n) = t.exit_time { e["exit_time"] = json!(n); } e
        }).collect::<Vec<_>>()})
}
fn export_graph(graph: AnimGraphDto) -> Result<AnimExportResultDto, String> {
    let (g, warnings) = normalize(graph)?;
    let mut lines = vec![
        "--!strict".to_string(),
        "-- VISE Anim Studio export.".into(),
        "-- Requires scripts/lib/anim_graph.luau.".into(),
        "-- Attach a ped and call graph:step(dt) from a tick callback.".into(),
        "local AnimGraph = require(\"anim_graph\")".into(),
        String::new(),
        "local graph = AnimGraph.new({".into(),
        format!("    name = {},", lua_string(&g.name)),
        format!("    default = {},", lua_string(&g.default_state)),
        "    params = {".into(),
    ];
    for s in &g.signals {
        lines.push(format!("        -- kind={}", s.kind));
        let body = match s.kind.as_str() {
            "event" => "{ type = \"trigger\" }".into(),
            "bool" => format!("{{ type = \"boolean\", default = {} }}", lua_default(s)?),
            _ => format!("{{ type = \"number\", default = {} }}", lua_default(s)?),
        };
        lines.push(format!("        {} = {body},", lua_key(&s.name)));
    }
    lines.extend(["    },".into(), "    states = {".into()]);
    for s in &g.states {
        lines.extend([
            format!("        -- @x={} @y={}", s.x, s.y),
            format!("        {} = {{", lua_key(&s.id)),
            format!(
                "            clip = {{ dict = {}, name = {} }},",
                lua_string(&s.dict),
                lua_string(&s.clip)
            ),
            format!("            loop = {},", s.loop_clip),
            format!("            rate = {},", s.speed),
            format!("            duration = {},", s.duration),
            format!("            blend_in = {},", s.blend_in),
            format!("            blend_out = {},", s.blend_out),
            format!("            ease = {},", lua_string(&s.easing)),
            format!("            upper_body = {},", s.upper_body),
            format!("            secondary = {},", s.secondary),
            format!("            pose_scale = {},", s.pose_scale),
        ]);
        if s.pose_scale != 1.0 {
            lines.extend([
                "            pose_overrides = {".into(),
                format!(
                    "                skel_root = {{ scale = {}, weight = 1 }},",
                    s.pose_scale
                ),
                "            },".into(),
            ]);
        }
        lines.push("        },".into());
    }
    lines.extend(["    },".into(), "    transitions = {".into()]);
    for t in &g.transitions {
        lines.extend([
            "        {".into(),
            format!("            from = {},", lua_string(&t.from)),
            format!("            to = {},", lua_string(&t.to)),
        ]);
        if !t.event.is_empty() {
            lines.push(format!("            trigger = {},", lua_string(&t.event)));
        }
        if !t.guards.is_empty() {
            lines.push("            when = {".into());
            for c in &t.guards {
                lines.push(format!(
                    "                {{ param = {}, op = {}, value = {} }},",
                    lua_string(&c.signal),
                    lua_string(&c.op),
                    lua_value(&c.value)?
                ));
            }
            lines.push("            },".into());
        }
        lines.extend([
            format!("            priority = {},", t.priority),
            format!("            blend = {},", t.blend_time),
            format!("            interruptible = {},", t.interruptible),
        ]);
        if let Some(n) = t.exit_time {
            lines.extend([
                "            has_exit_time = true,".into(),
                format!("            exit_time = {n},"),
            ]);
        }
        lines.push("        },".into());
    }
    lines.extend([
        "    },".into(),
        "})".into(),
        String::new(),
        "return graph".into(),
        String::new(),
        format!(
            "-- studio-graph {}",
            serde_json::to_string(&canonical_graph(&g)).map_err(|e| e.to_string())?
        ),
        String::new(),
    ]);
    let mut stem = String::new();
    for c in g.name.chars() {
        if c.is_ascii_alphanumeric() || c == '_' {
            stem.push(c);
        } else if !stem.ends_with('_') {
            stem.push('_');
        }
    }
    let stem = stem.trim_matches('_');
    let filename = format!("{}.luau", if stem.is_empty() { "anim_graph" } else { stem });
    Ok(AnimExportResultDto {
        ok: true,
        warnings,
        filename,
        luau: lines.join("\n"),
    })
}
#[tauri::command]
pub fn studio_export_anim_graph_luau(graph: AnimGraphDto) -> Result<AnimExportResultDto, String> {
    export_graph(graph)
}
#[tauri::command]
pub fn studio_stage_anim_graph(
    graph: AnimGraphDto,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto, String> {
    stage_graph(graph, &state)
}
fn safe_anim_stem(raw: &str, fallback: &str) -> String {
    let mut out = String::new();
    for c in raw.trim().chars() {
        if c.is_ascii_alphanumeric() || matches!(c, '_' | '-' | '@') {
            out.push(c);
        } else if !out.ends_with('_') && !out.is_empty() {
            out.push('_');
        }
    }
    let trimmed = out.trim_matches('_');
    if trimmed.is_empty() {
        fallback.to_string()
    } else {
        trimmed.chars().take(80).collect()
    }
}
fn compile_graph_to_mrf_bytes(graph: &AnimGraphDto) -> Result<(String, Vec<u8>), String> {
    let (g, _warnings) = normalize(graph.clone())?;
    let spec = vise_clip::MrfCompileSpec {
        name: g.name.clone(),
        default_state: g.default_state.clone(),
        signals: g
            .signals
            .iter()
            .map(|s| vise_clip::MrfCompileSignal {
                name: s.name.clone(),
                kind: s.kind.clone(),
            })
            .collect(),
        states: g
            .states
            .iter()
            .map(|s| vise_clip::MrfCompileState {
                id: s.id.clone(),
                clip: s.clip.clone(),
            })
            .collect(),
        transitions: g
            .transitions
            .iter()
            .map(|t| vise_clip::MrfCompileTransition {
                from: t.from.clone(),
                to: t.to.clone(),
                event: t.event.clone(),
                guards: t
                    .guards
                    .iter()
                    .map(|gd| vise_clip::MrfCompileGuard {
                        signal: gd.signal.clone(),
                        op: gd.op.clone(),
                        bool_val: gd.value.as_bool(),
                        num_val: gd.value.as_f64().or_else(|| {
                            let literal = gd.value.as_str()?.strip_prefix("0x")?;
                            u32::from_str_radix(literal, 16).ok().map(f64::from)
                        }),
                    })
                    .collect(),
                blend_time: t.blend_time as f32,
                exit_time: t.exit_time.map(|v| v as f32),
            })
            .collect(),
    };
    let bytes = vise_clip::compile_mrf_graph(&spec).map_err(|e| e.to_string())?;
    // Self-verify compiled MoVE v19 binary before returning.
    vise_clip::inspect_mrf_details(&bytes, &g.name).map_err(|e| e.to_string())?;
    let stem = safe_anim_stem(&g.name, "custom_graph");
    Ok((format!("{stem}.mrf"), bytes))
}
#[tauri::command]
pub fn studio_export_anim_mrf(graph: AnimGraphDto) -> Result<AnimFileExportDto, String> {
    let (filename, bytes) = compile_graph_to_mrf_bytes(&graph)?;
    let Some(dest) = crate::commands::save_dialog(
        "Export Add-on MoVE v19 Graph (.mrf)",
        &filename,
        "MoVE v19 Network",
        "mrf",
    ) else {
        return Ok(AnimFileExportDto {
            saved: false,
            path: None,
            filename,
            byte_size: bytes.len(),
        });
    };
    std::fs::write(&dest, &bytes).map_err(|e| e.to_string())?;
    Ok(AnimFileExportDto {
        saved: true,
        path: Some(dest.display().to_string()),
        filename,
        byte_size: bytes.len(),
    })
}
fn stage_addon_mrf(graph: AnimGraphDto, state: &StudioState) -> Result<StagedChangeDto, String> {
    let (filename, bytes) = compile_graph_to_mrf_bytes(&graph)?;
    let rel_path = format!("stream/addon/{filename}");
    static NEXT_MRF_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
    v3::stage_push(
        state,
        StagedChange {
            id: format!(
                "addon-mrf-{}-{}",
                std::process::id(),
                NEXT_MRF_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
            ),
            kind: "anim".into(),
            title: format!("Add-on {filename}"),
            target: rel_path.clone(),
            source: "MoVE v19 Add-on Compiler (non-replacing)".into(),
            size_bytes: bytes.len() as u64,
            rel_path,
            bytes,
            rebuild: None,
        },
    )
}
#[tauri::command]
pub async fn studio_stage_addon_mrf(
    graph: AnimGraphDto,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || stage_addon_mrf(graph, &state))
        .await
        .map_err(|e| e.to_string())?
}
#[tauri::command]
pub async fn studio_export_rpf_anim(
    archive_chain: Vec<String>,
    entry_index: usize,
    ext: String,
    state: tauri::State<'_, StudioState>,
) -> Result<AnimFileExportDto, String> {
    let clean_ext = ext.trim().to_ascii_lowercase();
    if !matches!(clean_ext.as_str(), "mrf" | "zcd") {
        return Err("only .mrf and .zcd exports are supported".into());
    }
    let state = state.inner().clone();
    let ext_for_read = clean_ext.clone();
    let (name, bytes) = tauri::async_runtime::spawn_blocking(move || {
        rpf_bytes(&state, &archive_chain, entry_index, &ext_for_read)
    })
    .await
    .map_err(|e| e.to_string())??;
    let filter = if clean_ext == "mrf" {
        "MoVE v19 Network"
    } else {
        "Clip Dictionary (.zcd)"
    };
    let Some(dest) = crate::commands::save_dialog(
        &format!("Export {name}"),
        &name,
        filter,
        &clean_ext,
    ) else {
        return Ok(AnimFileExportDto {
            saved: false,
            path: None,
            filename: name,
            byte_size: bytes.len(),
        });
    };
    let byte_size = bytes.len();
    let shown = dest.display().to_string();
    tauri::async_runtime::spawn_blocking(move || std::fs::write(&dest, &bytes).map_err(|e| e.to_string()))
        .await
        .map_err(|e| e.to_string())??;
    Ok(AnimFileExportDto {
        saved: true,
        path: Some(shown),
        filename: name,
        byte_size,
    })
}
#[tauri::command]
pub async fn studio_import_vanim_json(path: String) -> Result<ZcdInspectDto, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let p = Path::new(&path);
        let raw = std::fs::read_to_string(p).map_err(|e| e.to_string())?;
        if raw.len() > MAX_FILE {
            return Err("animation JSON exceeds 16 MiB".into());
        }
        let (dict, bytes) = vise_clip::compile_vanim_json(&raw).map_err(|e| e.to_string())?;
        let stem = safe_anim_stem(&dict, "custom_anim");
        zcd_dto(format!("{stem}.zcd"), &bytes)
    })
    .await
    .map_err(|e| e.to_string())?
}
#[tauri::command]
pub async fn studio_export_vanim_to_zcd(path: String) -> Result<AnimFileExportDto, String> {
    let (filename, bytes) = tauri::async_runtime::spawn_blocking(move || {
        let raw = std::fs::read_to_string(Path::new(&path)).map_err(|e| e.to_string())?;
        if raw.len() > MAX_FILE {
            return Err("animation JSON exceeds 16 MiB".into());
        }
        let (dict, bytes) = vise_clip::compile_vanim_json(&raw).map_err(|e| e.to_string())?;
        let filename = format!("{}.zcd", safe_anim_stem(&dict, "custom_anim"));
        Ok::<_, String>((filename, bytes))
    })
    .await
    .map_err(|e| e.to_string())??;
    let Some(dest) = crate::commands::save_dialog(
        "Export Add-on Clip Dictionary (.zcd)",
        &filename,
        "Clip Dictionary (.zcd)",
        "zcd",
    ) else {
        return Ok(AnimFileExportDto {
            saved: false,
            path: None,
            filename,
            byte_size: bytes.len(),
        });
    };
    let byte_size = bytes.len();
    let shown = dest.display().to_string();
    tauri::async_runtime::spawn_blocking(move || std::fs::write(&dest, &bytes).map_err(|e| e.to_string()))
        .await
        .map_err(|e| e.to_string())??;
    Ok(AnimFileExportDto {
        saved: true,
        path: Some(shown),
        filename,
        byte_size,
    })
}
fn stage_local_addon_anim(path: &str, state: &StudioState) -> Result<StagedChangeDto, String> {
    let p = Path::new(path);
    let ext = p
        .extension()
        .and_then(|e| e.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    let (filename, bytes, source_label) = match ext.as_str() {
        "json" => {
            let raw = std::fs::read_to_string(p).map_err(|e| e.to_string())?;
            if raw.len() > MAX_FILE {
                return Err("animation JSON exceeds 16 MiB".into());
            }
            let (dict, zcd) = vise_clip::compile_vanim_json(&raw).map_err(|e| e.to_string())?;
            vise_clip::inspect_zcd(&zcd, &dict).map_err(|e| e.to_string())?;
            (
                format!("{}.zcd", safe_anim_stem(&dict, "custom_anim")),
                zcd,
                "Compiled .vanim.json Add-on (non-replacing)".to_string(),
            )
        }
        "zcd" => {
            let (name, zcd) = local_bytes(path, "zcd")?;
            vise_clip::inspect_zcd(&zcd, &name).map_err(|e| e.to_string())?;
            let stem = safe_anim_stem(
                Path::new(&name)
                    .file_stem()
                    .and_then(|s| s.to_str())
                    .unwrap_or("custom_anim"),
                "custom_anim",
            );
            (
                format!("{stem}.zcd"),
                zcd,
                "Custom .zcd Add-on (non-replacing)".to_string(),
            )
        }
        "mrf" => {
            let (name, mrf) = local_bytes(path, "mrf")?;
            vise_clip::inspect_mrf_details(&mrf, &name).map_err(|e| e.to_string())?;
            let stem = safe_anim_stem(
                Path::new(&name)
                    .file_stem()
                    .and_then(|s| s.to_str())
                    .unwrap_or("custom_graph"),
                "custom_graph",
            );
            (
                format!("{stem}.mrf"),
                mrf,
                "Custom .mrf Add-on (non-replacing)".to_string(),
            )
        }
        _ => {
            return Err("expected .zcd, .mrf, or .vanim.json file".into());
        }
    };
    let rel_path = format!("stream/addon/{filename}");
    static NEXT_LOCAL_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
    v3::stage_push(
        state,
        StagedChange {
            id: format!(
                "addon-anim-{}-{}",
                std::process::id(),
                NEXT_LOCAL_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
            ),
            kind: "anim".into(),
            title: format!("Add-on {filename}"),
            target: rel_path.clone(),
            source: source_label,
            size_bytes: bytes.len() as u64,
            rel_path,
            bytes,
            rebuild: None,
        },
    )
}
#[tauri::command]
pub async fn studio_stage_local_addon_anim(
    path: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || stage_local_addon_anim(&path, &state))
        .await
        .map_err(|e| e.to_string())?
}
fn compile_pose_zcd_bytes(
    name: &str,
    bones: &[FkBoneOverrideDto],
    fps: Option<f32>,
    total_frames: Option<usize>,
    keyframes: Option<&[FkKeyframeDto]>,
) -> Result<(String, Vec<u8>), String> {
    let stem = safe_anim_stem(name, "custom_pose");
    let bytes = if let Some(kfs) = keyframes.filter(|k| !k.is_empty()) {
        let converted: Vec<vise_clip::FkAnimKeyframe> = kfs
            .iter()
            .map(|kf| vise_clip::FkAnimKeyframe {
                frame: kf.frame,
                bones: kf
                    .bones
                    .iter()
                    .map(|b| (b.track_id(), b.rot_deg, b.scale, b.weight))
                    .collect(),
            })
            .collect();
        vise_clip::compile_fk_anim_zcd(
            &stem,
            &stem,
            fps.unwrap_or(30.0),
            total_frames.unwrap_or(30),
            &converted,
        )
        .map_err(|e| e.to_string())?
    } else {
        let tuple_bones: Vec<(u32, [f32; 3], f32, f32)> = bones
            .iter()
            .map(|b| (b.track_id(), b.rot_deg, b.scale, b.weight))
            .collect();
        vise_clip::compile_fk_pose_zcd(&stem, &stem, &tuple_bones).map_err(|e| e.to_string())?
    };
    vise_clip::inspect_zcd(&bytes, &stem).map_err(|e| e.to_string())?;
    Ok((format!("{stem}.zcd"), bytes))
}
#[tauri::command]
pub async fn studio_export_zcd_from_pose(
    name: String,
    bones: Vec<FkBoneOverrideDto>,
    fps: Option<f32>,
    total_frames: Option<usize>,
    keyframes: Option<Vec<FkKeyframeDto>>,
) -> Result<AnimFileExportDto, String> {
    let (filename, bytes) = tauri::async_runtime::spawn_blocking(move || {
        compile_pose_zcd_bytes(&name, &bones, fps, total_frames, keyframes.as_deref())
    })
    .await
    .map_err(|e| e.to_string())??;
    let Some(dest) = crate::commands::save_dialog(
        "Export Custom Animation Clip Dictionary (.zcd)",
        &filename,
        "Clip Dictionary (.zcd)",
        "zcd",
    ) else {
        return Ok(AnimFileExportDto {
            saved: false,
            path: None,
            filename,
            byte_size: bytes.len(),
        });
    };
    let byte_size = bytes.len();
    let shown = dest.display().to_string();
    tauri::async_runtime::spawn_blocking(move || std::fs::write(&dest, &bytes).map_err(|e| e.to_string()))
        .await
        .map_err(|e| e.to_string())??;
    Ok(AnimFileExportDto {
        saved: true,
        path: Some(shown),
        filename,
        byte_size,
    })
}
fn stage_addon_zcd_from_pose(
    name: &str,
    bones: &[FkBoneOverrideDto],
    fps: Option<f32>,
    total_frames: Option<usize>,
    keyframes: Option<&[FkKeyframeDto]>,
    state: &StudioState,
) -> Result<StagedChangeDto, String> {
    let (filename, bytes) = compile_pose_zcd_bytes(name, bones, fps, total_frames, keyframes)?;
    let rel_path = format!("stream/addon/{filename}");
    static NEXT_POSE_ZCD_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
    v3::stage_push(
        state,
        StagedChange {
            id: format!(
                "addon-zcd-{}-{}",
                std::process::id(),
                NEXT_POSE_ZCD_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
            ),
            kind: "anim".into(),
            title: format!("Add-on {filename}"),
            target: rel_path.clone(),
            source: "3D FK Anim Studio (non-replacing add-on)".into(),
            size_bytes: bytes.len() as u64,
            rel_path,
            bytes,
            rebuild: None,
        },
    )
}
#[tauri::command]
pub async fn studio_stage_addon_zcd_from_pose(
    name: String,
    bones: Vec<FkBoneOverrideDto>,
    fps: Option<f32>,
    total_frames: Option<usize>,
    keyframes: Option<Vec<FkKeyframeDto>>,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        stage_addon_zcd_from_pose(&name, &bones, fps, total_frames, keyframes.as_deref(), &state)
    })
    .await
    .map_err(|e| e.to_string())?
}
fn stage_graph(graph: AnimGraphDto, state: &StudioState) -> Result<StagedChangeDto, String> {
    let export = export_graph(graph)?;
    let rel_path = format!("scripts/{}", export.filename);
    let bytes = export.luau.into_bytes();
    static NEXT_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
    v3::stage_push(
        state,
        StagedChange {
            id: format!(
                "anim-{}-{}",
                std::process::id(),
                NEXT_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
            ),
            kind: "script".into(),
            title: export.filename,
            target: rel_path.clone(),
            source: "Native Animation Toolkit".into(),
            size_bytes: bytes.len() as u64,
            rel_path,
            bytes,
            rebuild: None,
        },
    )
}
#[tauri::command]
pub fn studio_stage_fk_pose(
    name: String,
    bones: Vec<FkBoneOverrideDto>,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto, String> {
    stage_fk_pose(&name, bones, &state)
}
fn stage_fk_pose(
    name: &str,
    bones: Vec<FkBoneOverrideDto>,
    state: &StudioState,
) -> Result<StagedChangeDto, String> {
    if name.is_empty()
        || name.len() > 80
        || !name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-')
    {
        return Err("Pose name must contain 1–80 letters, digits, underscores or hyphens".into());
    }
    let bytes = vise_clip::FkAnimKeyframe {
        frame: 0,
        bones: bones
            .iter()
            .map(|b| (b.track_id(), b.rot_deg, b.scale, b.weight))
            .collect(),
    }
    .to_staged_pose_luau()
    .map_err(|e| e.to_string())?
    .into_bytes();
    let rel_path = format!("scripts/{name}.luau");
    static NEXT_FK_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
    v3::stage_push(
        state,
        StagedChange {
            id: format!(
                "fk-{}-{}",
                std::process::id(),
                NEXT_FK_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
            ),
            kind: "script".into(),
            title: format!("{name}.luau"),
            target: rel_path.clone(),
            source: "FK Pose Studio".into(),
            size_bytes: bytes.len() as u64,
            rel_path,
            bytes,
            rebuild: None,
        },
    )
}
#[tauri::command]
pub fn studio_build_fk_pose_luau(bones: Vec<FkBoneOverrideDto>) -> Result<String, String> {
    vise_clip::FkAnimKeyframe {
        frame: 0,
        bones: bones
            .iter()
            .map(|b| (b.track_id(), b.rot_deg, b.scale, b.weight))
            .collect(),
    }
    .to_pose_luau()
    .map_err(|e| e.to_string())
}

const PED_SOURCE: &str = "local ok_ped, ped = pcall(vise.native.call, \"PLAYER::PLAYER_PED_ID\", \"->h\")\nif not ok_ped or ped == nil then\n    return { ok = false, error = \"no player ped\" }\nend\n";
fn build_read(graph: AnimGraphDto) -> Result<String, String> {
    let (g, _) = normalize(graph)?;
    let mut code = format!("{PED_SOURCE}local api = vise.anim\nlocal board = api.graph\nlocal signals = {{}}\nlocal playing = {{}}\n");
    for s in &g.signals {
        if s.kind == "event" {
            continue;
        }
        let key = lua_string(&s.name);
        code.push_str(&format!("do\n    local ok_value, value = pcall(board.get_{}, ped, {key})\n    signals[{key}] = {{ ok = ok_value, value = value, type = {} }}\nend\n", s.kind, lua_string(&s.kind)));
    }
    for s in &g.states {
        code.push_str(&format!("do\n    local ok_play, value = pcall(api.is_playing, ped, {}, {})\n    playing[{}] = ok_play and value == true\nend\n", lua_string(&s.dict), lua_string(&s.clip), lua_string(&s.id)));
    }
    code.push_str("return { ok = true, signals = signals, playing = playing }\n");
    Ok(code)
}
fn text_field<'a>(payload: &'a Value, key: &str) -> Result<&'a str, String> {
    payload
        .get(key)
        .and_then(Value::as_str)
        .filter(|s| !s.trim().is_empty())
        .ok_or_else(|| format!("{key} is required"))
}
fn build_push(action: &str, payload: &Value) -> Result<String, String> {
    let name = if action == "transition" {
        payload
            .get("state")
            .and_then(Value::as_str)
            .or_else(|| payload.get("name").and_then(Value::as_str))
            .filter(|s| !s.trim().is_empty())
            .ok_or("state is required")?
    } else {
        text_field(payload, "name")?
    };
    let key = lua_string(name.trim());
    let mut code = format!("{PED_SOURCE}local board = vise.anim.graph\n");
    match action {
        "set" => {
            let kind = signal_kind(text_field(payload, "type")?)?;
            if kind == "event" { return Err("use action event for event signals".into()); }
            let value = payload.get("value").unwrap_or(&Value::Null);
            let rendered = if kind == "hash" && value.is_string() { lua_string(value.as_str().unwrap_or_default()) } else { lua_value(&signal_value(kind, value)?)? };
            code.push_str(&format!("local wrote = board.set_{kind}(ped, {key}, {rendered})\nreturn {{ ok = wrote == true, wrote = wrote == true }}\n"));
        }
        "event" => code.push_str(&format!("local signaled = board.send_signal(ped, {key})\nlocal triggered = board.trigger_event(ped, {key})\nreturn {{ ok = true, signal = signaled == true, event = triggered == true }}\n")),
        "transition" => {
            code.push_str(&format!("local moved = board.request_transition(ped, {key}, true)\n"));
            if let Some(raw) = payload.get("clipState").or_else(|| payload.get("clip_state")) {
                let mut s = studio_anim_presets().remove(0).states.remove(0);
                s.id = name.into(); s.dict = raw.get("dict").and_then(Value::as_str).unwrap_or("").into();
                s.clip = raw.get("clip").and_then(Value::as_str).unwrap_or("").into();
                if !s.dict.is_empty() && !s.clip.is_empty() {
                    for (camel, snake, target) in [("blendIn", "blend_in", &mut s.blend_in), ("blendOut", "blend_out", &mut s.blend_out), ("speed", "rate", &mut s.speed)] {
                        if let Some(value) = raw.get(camel).or_else(|| raw.get(snake)) { *target = value.as_f64().ok_or_else(|| format!("{camel} must be numeric"))?; }
                    }
                    for (camel, snake, target) in [("loopClip", "loop", &mut s.loop_clip), ("upperBody", "upper_body", &mut s.upper_body), ("secondary", "secondary", &mut s.secondary)] {
                        if let Some(value) = raw.get(camel).or_else(|| raw.get(snake)) { *target = value.as_bool().ok_or_else(|| format!("{camel} must be boolean"))?; }
                    }
                    let graph = AnimGraphDto { name: "live".into(), default_state: s.id.clone(), signals: vec![], states: vec![s], transitions: vec![] };
                    let (g, _) = normalize(graph)?; let s = &g.states[0];
                    code.push_str(&format!("local ok_play, result = pcall(vise.anim.play, ped, {}, {}, {{ blend_in = {}, blend_out = {}, rate = {}, loop = {}, upper_body = {}, secondary = {} }})\nlocal play_status = nil\nif ok_play and type(result) == \"table\" then\n    play_status = result.status\nend\nreturn {{ ok = true, transition = moved == true, play_status = play_status }}\n", lua_string(&s.dict), lua_string(&s.clip), s.blend_in, s.blend_out, s.speed, s.loop_clip, s.upper_body, s.secondary));
                    return Ok(code);
                }
            }
            code.push_str("return { ok = true, transition = moved == true, play_status = nil }\n");
        }
        _ => return Err(format!("unknown sync action {action:?}")),
    }
    Ok(code)
}
#[derive(Debug)]
struct BridgeOrigin {
    origin: String,
    host_header: String,
    address: SocketAddr,
}
fn bridge_origin(url: &str) -> Result<BridgeOrigin, String> {
    // No URL normalization, DNS, proxies, userinfo or redirects. Only exact hosts.
    let authority = url
        .strip_prefix("http://")
        .ok_or("DevBridge requires an http loopback origin")?
        .strip_suffix('/')
        .unwrap_or_else(|| url.strip_prefix("http://").unwrap_or_default());
    if authority.is_empty()
        || authority.chars().any(|c| {
            c.is_whitespace() || c.is_control() || matches!(c, '/' | '?' | '#' | '@' | '\\')
        })
    {
        return Err("DevBridge URL must be a bare loopback origin".into());
    }
    let (host, port) = if let Some(rest) = authority.strip_prefix('[') {
        let (host, suffix) = rest.split_once(']').ok_or("invalid IPv6 authority")?;
        let port = if suffix.is_empty() {
            80
        } else {
            suffix
                .strip_prefix(':')
                .ok_or("invalid port")?
                .parse::<u16>()
                .map_err(|_| "invalid port")?
        };
        (host, port)
    } else if let Some((host, port)) = authority.split_once(':') {
        (host, port.parse::<u16>().map_err(|_| "invalid port")?)
    } else {
        (authority, 80)
    };
    if port == 0 {
        return Err("invalid port".into());
    }
    let ip = match host {
        "localhost" | "127.0.0.1" => IpAddr::from([127, 0, 0, 1]),
        "::1" => IpAddr::V6(std::net::Ipv6Addr::LOCALHOST),
        _ => return Err("DevBridge host must be 127.0.0.1, localhost, or ::1".into()),
    };
    Ok(BridgeOrigin {
        origin: format!("http://{authority}"),
        host_header: authority.into(),
        address: SocketAddr::new(ip, port),
    })
}
fn http_json(
    origin: &BridgeOrigin,
    token: &str,
    path: &str,
    body: Option<&Value>,
    timeout: Duration,
) -> Result<(u16, Value), String> {
    if !matches!(path, "/v1/health" | "/v1/eval" | "/v1/scripts") {
        return Err("DevBridge route refused".into());
    }
    if token.chars().any(|c| c.is_control()) {
        return Err("invalid DevBridge bearer token".into());
    }
    let mut stream = TcpStream::connect_timeout(&origin.address, Duration::from_millis(1500))
        .map_err(|e| e.to_string())?;
    stream
        .set_read_timeout(Some(timeout))
        .map_err(|e| e.to_string())?;
    stream
        .set_write_timeout(Some(timeout))
        .map_err(|e| e.to_string())?;
    let payload = body
        .map(serde_json::to_vec)
        .transpose()
        .map_err(|e| e.to_string())?
        .unwrap_or_default();
    let method = if body.is_some() { "POST" } else { "GET" };
    let mut header = format!("{method} {path} HTTP/1.1\r\nHost: {}\r\nAccept: application/json\r\nUser-Agent: vise-studio-native\r\nConnection: close\r\n", origin.host_header);
    if !token.is_empty() {
        header.push_str(&format!("Authorization: Bearer {token}\r\n"));
    }
    if body.is_some() {
        header.push_str(&format!(
            "Content-Type: application/json; charset=utf-8\r\nContent-Length: {}\r\n",
            payload.len()
        ));
    }
    header.push_str("\r\n");
    stream
        .write_all(header.as_bytes())
        .and_then(|_| stream.write_all(&payload))
        .map_err(|e| e.to_string())?;
    let deadline = Instant::now() + timeout;
    let mut reader = BufReader::new(stream);
    let mut headers = Vec::new();
    loop {
        if Instant::now() > deadline {
            return Err("DevBridge response timed out".into());
        }
        let before = headers.len();
        reader
            .by_ref()
            .take((32 * 1024 + 1 - headers.len()) as u64)
            .read_until(b'\n', &mut headers)
            .map_err(|e| e.to_string())?;
        if headers.len() > 32 * 1024 {
            return Err("DevBridge headers too large".into());
        }
        if headers.len() == before {
            return Err("truncated DevBridge headers".into());
        }
        if headers.ends_with(b"\r\n\r\n") {
            break;
        }
    }
    let head = std::str::from_utf8(&headers).map_err(|e| e.to_string())?;
    let status = head
        .lines()
        .next()
        .and_then(|s| s.split_whitespace().nth(1))
        .and_then(|s| s.parse::<u16>().ok())
        .ok_or("invalid HTTP status")?;
    if (300..400).contains(&status) {
        return Err(format!("DevBridge redirect refused ({status})"));
    }
    let mut length = None;
    let mut chunked = false;
    for line in head.lines().skip(1) {
        if let Some((k, v)) = line.split_once(':') {
            if k.eq_ignore_ascii_case("content-length") {
                let n = v
                    .trim()
                    .parse::<usize>()
                    .map_err(|_| "invalid content length")?;
                if length.replace(n).is_some() {
                    return Err("duplicate content length".into());
                }
            }
            if k.eq_ignore_ascii_case("transfer-encoding") {
                if v.trim().eq_ignore_ascii_case("chunked") {
                    chunked = true;
                } else {
                    return Err("unsupported HTTP transfer encoding".into());
                }
            }
        }
    }
    if chunked && length.is_some() {
        return Err("ambiguous HTTP response framing".into());
    }
    if length.is_some_and(|n| n > MAX_HTTP) {
        return Err("DevBridge response too large".into());
    }
    let mut bytes = Vec::new();
    if chunked {
        loop {
            if Instant::now() > deadline {
                return Err("DevBridge response timed out".into());
            }
            let mut line = Vec::new();
            reader
                .by_ref()
                .take(1025)
                .read_until(b'\n', &mut line)
                .map_err(|e| e.to_string())?;
            if line.len() > 1024 || !line.ends_with(b"\r\n") {
                return Err("invalid HTTP chunk header".into());
            }
            let size = usize::from_str_radix(
                std::str::from_utf8(&line)
                    .map_err(|e| e.to_string())?
                    .split(';')
                    .next()
                    .unwrap_or("")
                    .trim(),
                16,
            )
            .map_err(|_| "invalid HTTP chunk size")?;
            if size == 0 {
                break;
            }
            if size > MAX_HTTP - bytes.len() {
                return Err("DevBridge response too large".into());
            }
            let start = bytes.len();
            bytes.resize(start + size, 0);
            reader
                .read_exact(&mut bytes[start..])
                .map_err(|e| e.to_string())?;
            let mut crlf = [0; 2];
            reader.read_exact(&mut crlf).map_err(|e| e.to_string())?;
            if crlf != *b"\r\n" {
                return Err("invalid HTTP chunk terminator".into());
            }
        }
    } else if let Some(length) = length {
        bytes.resize(length, 0);
        reader.read_exact(&mut bytes).map_err(|e| e.to_string())?;
    } else {
        reader
            .take((MAX_HTTP + 1) as u64)
            .read_to_end(&mut bytes)
            .map_err(|e| e.to_string())?;
        if bytes.len() > MAX_HTTP {
            return Err("DevBridge response too large".into());
        }
    }
    let value = if bytes.is_empty() {
        json!({})
    } else {
        serde_json::from_slice(&bytes).map_err(|e| format!("DevBridge returned non-JSON: {e}"))?
    };
    Ok((status, value))
}
fn live_sync(
    action: &str,
    payload: Value,
    origin: &BridgeOrigin,
    token: &str,
) -> Result<Value, String> {
    let timeout_ms = payload
        .get("timeoutMs")
        .or_else(|| payload.get("timeout_ms"))
        .and_then(Value::as_i64)
        .unwrap_or(2000)
        .clamp(50, 10000);
    let (path, body) = match action {
        "status" => ("/v1/health", None),
        "scripts" => ("/v1/scripts", None),
        "read" | "set" | "event" | "transition" | "eval" => {
            let code = match action {
                "eval" => text_field(&payload, "code")?.to_string(),
                "read" => build_read(
                    serde_json::from_value(
                        payload.get("graph").cloned().ok_or("graph is required")?,
                    )
                    .map_err(|e| e.to_string())?,
                )?,
                _ => build_push(action, &payload)?,
            };
            if code.trim().is_empty() || code.contains('\0') || code.len() > 256 * 1024 {
                return Err(
                    "eval source must be nonempty, have no NUL bytes, and be at most 256 KiB"
                        .into(),
                );
            }
            (
                "/v1/eval",
                Some(json!({"code":code,"timeout_ms":timeout_ms})),
            )
        }
        _ => return Err(format!("unknown sync action {action:?}")),
    };
    let timeout = if action == "status" {
        Duration::from_millis(1500)
    } else {
        Duration::from_millis((timeout_ms + 1000).max(3000) as u64)
    };
    match http_json(origin, token, path, body.as_ref(), timeout) {
        Ok((status, value)) => {
            let ok = (200..300).contains(&status);
            let mut result = json!({"ok":ok,"reachable": if action == "status" { ok } else { true },"devbridge":origin.origin,"httpStatus":status,"action":action});
            result[if action == "status" {
                "health"
            } else if action == "scripts" {
                "scripts"
            } else {
                "result"
            }] = value;
            Ok(result)
        }
        Err(error) => Ok(
            json!({"ok":false,"reachable":false,"devbridge":origin.origin,"error":error,"action":action}),
        ),
    }
}
#[tauri::command]
pub async fn studio_anim_live_sync(action: String, payload: Value, state: tauri::State<'_, StudioState>) -> Result<Value, String> {
    let settings = crate::commands::active_devbridge_settings(&state, None);
    let host = if settings.host == "::1" { "[::1]" } else { &settings.host };
    let origin = bridge_origin(&format!("http://{host}:{}", settings.port))?;
    let token = settings.token.unwrap_or_default();
    tauri::async_runtime::spawn_blocking(move || live_sync(&action, payload, &origin, &token))
        .await
        .map_err(|err| err.to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::TcpListener;
    use std::thread;

    #[test]
    fn presets_keep_reference_states_guards_and_layout() {
        let presets = studio_anim_presets();
        assert_eq!(presets.len(), 2);
        assert_eq!(
            (
                presets[0].states.len(),
                presets[0].transitions.len(),
                presets[0].signals.len()
            ),
            (3, 4, 3)
        );
        assert_eq!(presets[0].states[1].clip, "wave_test");
        assert_eq!(presets[0].states[2].dict, "vise_anim_smoke");
        assert_eq!(presets[0].transitions[2].guards[1].value, json!(0.5));
        assert_eq!(
            (presets[1].states.len(), presets[1].transitions.len()),
            (4, 6)
        );
        assert_eq!(presets[1].states[2].dict, "custom@loco");
        assert_eq!(presets[1].transitions[5].exit_time, Some(0.9));
        let dto = serde_json::to_value(&presets[0]).unwrap();
        assert!(dto.get("defaultState").is_some());
        assert!(dto["states"][0].get("loopClip").is_some());
        assert!(dto["signals"][0].get("defaultValue").is_some());
        assert!(dto["transitions"][0].get("blendTime").is_some());
    }
    #[test]
    fn export_clamps_easing_pose_and_exit_time_with_canonical_footer() {
        let mut g = studio_anim_presets().remove(1);
        g.states[0].speed = 20.0;
        g.states[0].blend_in = -2.0;
        g.states[0].blend_out = 3.0;
        g.states[0].pose_scale = 1.2;
        g.transitions[0].interruptible = false;
        g.transitions[0].exit_time = None;
        let result = export_graph(g).unwrap();
        assert!(result.luau.starts_with("--!strict\n"));
        assert!(result
            .luau
            .contains("local AnimGraph = require(\"anim_graph\")"));
        assert!(result.luau.contains("rate = 8,"));
        assert!(result.luau.contains("blend_in = 0,"));
        assert!(result.luau.contains("blend_out = 1,"));
        assert!(result.luau.contains("ease = \"smoothstep\""));
        assert!(result
            .luau
            .contains("skel_root = { scale = 1.2, weight = 1 }"));
        assert!(result
            .luau
            .contains("has_exit_time = true,\n            exit_time = 1,"));
        assert!(result.luau.contains("return graph\n\n-- studio-graph "));
        let footer = result
            .luau
            .lines()
            .find_map(|s| s.strip_prefix("-- studio-graph "))
            .unwrap();
        let canonical: Value = serde_json::from_str(footer).unwrap();
        assert_eq!(canonical["states"][0]["speed"], json!(8.0));
        assert_eq!(canonical["params"][0]["type"], "float");
        assert_eq!(result.warnings.len(), 3);
    }
    #[test]
    fn strings_keywords_and_filename_cannot_inject_luau_or_paths() {
        assert_eq!(lua_key("end"), "[\"end\"]");
        assert_eq!(lua_key("good_id"), "good_id");
        assert_eq!(lua_string("\0\u{1}\"\\\n"), "\"\\000\\001\\\"\\\\\\n\"");
        let mut g = studio_anim_presets().remove(0);
        g.name = "../../bad\nname".into();
        g.states[0].clip = "\"); error(\"injected\") --\nmore".into();
        let e = export_graph(g).unwrap();
        assert!(e.filename.ends_with(".luau"));
        assert!(!e.filename.contains(['/', '\\']));
        assert!(!e.filename.contains(".."));
        assert!(e.luau.contains("\\\"); error(\\\"injected\\\") --\\n"));
    }
    #[test]
    fn invalid_graphs_fail_and_missing_clips_unreachable_states_warn() {
        let base = studio_anim_presets().remove(0);
        let mut g = base.clone();
        g.states[1].id = g.states[0].id.clone();
        assert!(export_graph(g).is_err());
        let mut g = base.clone();
        g.states[0].x = f64::NAN;
        assert!(export_graph(g).is_err());
        let mut g = base.clone();
        g.transitions[0].to = "missing".into();
        assert!(export_graph(g).is_err());
        let mut g = base.clone();
        g.transitions[0].guards.push(AnimGuardDto {
            signal: "energy".into(),
            op: "or error()".into(),
            value: json!(1),
        });
        assert!(export_graph(g).is_err());
        let mut g = base;
        g.transitions.clear();
        g.states[0].clip.clear();
        let e = export_graph(g).unwrap();
        assert!(e.warnings.iter().any(|s| s.contains("missing clip")));
        assert!(e.warnings.iter().any(|s| s.contains("unreachable")));
    }
    #[test]
    fn pagination_filters_before_offset_and_keeps_global_counts() {
        let entries = (0..6)
            .map(|i| AnimAssetItem {
                name: format!("clip{i}"),
                ext: if i % 2 == 0 { "zcd" } else { "mrf" }.into(),
                archive_chain: vec!["anim.rpf".into()],
                entry_index: i,
                archive_label: "anim.rpf".into(),
                size: 10,
            })
            .collect::<Vec<_>>();
        let index = AssetIndex::new(entries);
        let p = asset_page(&index, Some("mrf"), Some("CLIP"), 1, 1).unwrap();
        assert_eq!(
            (p.total, p.zcd_count, p.mrf_count, p.offset, p.limit),
            (3, 3, 3, 1, 1)
        );
        assert_eq!(p.items[0].entry_index, 3);
        assert!(asset_page(&index, Some("bad"), None, 0, 2).is_err());
        assert!(asset_page(&index, None, None, usize::MAX, 2)
            .unwrap()
            .items
            .is_empty());
    }
    #[test]
    fn loopback_origin_refuses_url_and_header_tricks() {
        for url in [
            "http://127.0.0.1:19660",
            "http://localhost:19660/",
            "http://[::1]:19660",
        ] {
            assert!(bridge_origin(url).is_ok(), "{url}");
        }
        for url in [
            "https://127.0.0.1",
            "http://127.0.0.1.evil:19660",
            "http://2130706433",
            "http://0x7f000001",
            "http://127.0.0.1@evil",
            "http://localhost/path",
            "http://localhost?x",
            "http://localhost#x",
            "http://localhost:0",
            "http://localhost\r\nX-Evil: 1",
            "http://192.168.1.1",
        ] {
            assert!(bridge_origin(url).is_err(), "{url}");
        }
    }
    fn mock_bridge(response: Vec<u8>) -> (BridgeOrigin, thread::JoinHandle<String>) {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let origin = bridge_origin(&format!(
            "http://127.0.0.1:{}",
            listener.local_addr().unwrap().port()
        ))
        .unwrap();
        let task = thread::spawn(move || {
            let (socket, _) = listener.accept().unwrap();
            socket
                .set_read_timeout(Some(Duration::from_secs(3)))
                .unwrap();
            let mut reader = BufReader::new(socket);
            let mut request = String::new();
            loop {
                let mut line = String::new();
                reader.read_line(&mut line).unwrap();
                request.push_str(&line);
                if line == "\r\n" {
                    break;
                }
            }
            let length = request
                .lines()
                .find_map(|s| s.strip_prefix("Content-Length: "))
                .and_then(|s| s.parse::<usize>().ok())
                .unwrap_or(0);
            let mut body = vec![0; length];
            reader.read_exact(&mut body).unwrap();
            request.push_str(std::str::from_utf8(&body).unwrap());
            reader.get_mut().write_all(&response).unwrap();
            request
        });
        (origin, task)
    }
    #[test]
    fn bridge_status_and_eval_send_only_expected_routes_and_bearer() {
        let body = br#"{"version":"test"}"#;
        let (origin, task) = mock_bridge(
            format!(
                "HTTP/1.1 200 OK\r\nContent-Length: {}\r\n\r\n{}",
                body.len(),
                std::str::from_utf8(body).unwrap()
            )
            .into_bytes(),
        );
        let result = live_sync("status", json!({}), &origin, "secret").unwrap();
        assert_eq!(result["reachable"], true);
        assert_eq!(result["health"]["version"], "test");
        let request = task.join().unwrap();
        assert!(request.starts_with("GET /v1/health HTTP/1.1"));
        assert!(request.contains("Authorization: Bearer secret\r\n"));
        let (origin, task) =
            mock_bridge(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}".to_vec());
        let result = live_sync(
            "eval",
            json!({"code":"return 1","timeoutMs":50000}),
            &origin,
            "",
        )
        .unwrap();
        assert_eq!(result["ok"], true);
        let request = task.join().unwrap();
        assert!(request.starts_with("POST /v1/eval HTTP/1.1"));
        assert!(request.contains("\"timeout_ms\":10000"));
    }
    #[test]
    fn bridge_handles_chunks_redirects_size_limits_and_offline() {
        let (origin, task) = mock_bridge(
            b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n".to_vec(),
        );
        assert_eq!(
            live_sync("status", json!({}), &origin, "").unwrap()["reachable"],
            true
        );
        task.join().unwrap();
        for response in [
            b"HTTP/1.1 302 Found\r\nLocation: http://example.com/\r\nContent-Length: 0\r\n\r\n"
                .to_vec(),
            b"HTTP/1.1 200 OK\r\nContent-Length: 99999999\r\n\r\n".to_vec(),
        ] {
            let (origin, task) = mock_bridge(response);
            assert_eq!(
                live_sync("status", json!({}), &origin, "").unwrap()["reachable"],
                false
            );
            task.join().unwrap();
        }
        let socket = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = socket.local_addr().unwrap().port();
        drop(socket);
        let origin = bridge_origin(&format!("http://127.0.0.1:{port}")).unwrap();
        assert_eq!(
            live_sync("status", json!({}), &origin, "").unwrap()["reachable"],
            false
        );
        assert!(live_sync("eval", json!({"code":"return '\u{0}'"}), &origin, "").is_err());
        assert!(live_sync("invalid", json!({}), &origin, "").is_err());
    }
    #[test]
    fn live_source_reads_and_writes_reference_apis_with_escaped_names() {
        let code = build_read(studio_anim_presets().remove(0)).unwrap();
        assert!(code.contains("PLAYER::PLAYER_PED_ID"));
        assert!(code.contains("board.get_bool"));
        assert!(code.contains("api.is_playing"));
        let code = build_push("set", &json!({"type":"int","name":"speed\"\n","value":2})).unwrap();
        assert!(code.contains("board.set_int(ped, \"speed\\\"\", 2)"));
        assert!(build_push("set", &json!({"type":"int","name":"x","value":2.5})).is_err());
        let code = build_push("event", &json!({"name":"wave"})).unwrap();
        assert!(code.contains("board.send_signal"));
        assert!(code.contains("board.trigger_event"));
        let code = build_push("transition", &json!({"state":"wave","clipState":{"dict":"vise_anim_smoke","clip":"wave_test","upperBody":true,"loopClip":false}})).unwrap();
        assert!(code.contains("board.request_transition"));
        assert!(code.contains("pcall(vise.anim.play"));
        assert!(code.contains("upper_body = true"));
    }
    #[test]
    fn fk_staging_preserves_script_and_rejects_paths_atomically() {
        let state = StudioState::new();
        let bones = || {
            vec![FkBoneOverrideDto {
                bone_name: None,
                bone_id: 45509,
                rot_deg: [10.0, 20.0, 30.0],
                scale: 1.2,
                weight: 0.7,
            }]
        };
        let dto = stage_fk_pose("wave_pose", bones(), &state).unwrap();
        let queue = state.staged.lock().unwrap();
        assert_eq!(dto.kind, "script");
        assert_eq!(queue[0].rel_path, "scripts/wave_pose.luau");
        let expected = vise_clip::FkAnimKeyframe {
            frame: 0,
            bones: bones()
                .iter()
                .map(|b| (b.track_id(), b.rot_deg, b.scale, b.weight))
                .collect(),
        }
        .to_staged_pose_luau()
        .unwrap();
        assert_eq!(queue[0].bytes, expected.as_bytes());
        assert!(expected.contains("vise.on_tick"));
        assert_eq!(dto.size_bytes, queue[0].bytes.len() as u64);
        drop(queue);
        for name in ["", "../escape", "a/b", "a\\b", "pose.luau"] {
            assert!(stage_fk_pose(name, bones(), &state).is_err());
        }
        let mut invalid = bones();
        invalid[0].weight = 2.0;
        assert!(stage_fk_pose("invalid", invalid, &state).is_err());
        assert_eq!(state.staged.lock().unwrap().len(), 1);
    }
    #[test]
    fn hex_hash_guards_keep_all_32_bits() {
        let mut graph = studio_anim_presets().remove(0);
        graph.signals.push(AnimSignalDto {
            name: "clip_hash".into(),
            kind: "hash".into(),
            default_value: json!("0x00000000"),
            min: None,
            max: None,
        });
        graph.transitions[0].guards.push(AnimGuardDto {
            signal: "clip_hash".into(),
            op: "==".into(),
            value: json!("0xFEDCBA98"),
        });
        let (name, bytes) = compile_graph_to_mrf_bytes(&graph).unwrap();
        let details = vise_clip::inspect_mrf_details(&bytes, &name).unwrap();
        assert!(details
            .transitions
            .iter()
            .flat_map(|t| &t.conditions)
            .any(|c| c.kind_id == 9 && c.int_val == Some(0xFEDC_BA98u32 as i32)));
    }

    #[test]
    fn fk_preserves_rotation_scale_weight_and_rejects_nonfinite() {
        let code = studio_build_fk_pose_luau(vec![FkBoneOverrideDto {
            bone_name: None,
            bone_id: 40269,
            rot_deg: [0.0, 0.0, 90.0],
            scale: 1.2,
            weight: 0.5,
        }])
        .unwrap();
        assert!(code.contains("PLAYER::PLAYER_PED_ID"));
        assert!(code.contains("vise.anim.pose.set_many"));
        assert!(code.contains("\"skel_r_upperarm\""));
        let named: FkBoneOverrideDto = serde_json::from_value(json!({
            "boneName": "SKEL_R_UpperArm", "rotDeg": [0, -75, 0], "scale": 1, "weight": 1
        }))
        .unwrap();
        let (_, bytes) = compile_pose_zcd_bytes("named", &[named], None, None, None).unwrap();
        let named_clip = vise_clip::inspect_zcd(&bytes, "named.zcd").unwrap();
        assert!(named_clip.clips[0].bone_ids.contains(&0x0295_D8F8));
        let rest: FkBoneOverrideDto = serde_json::from_value(json!({
            "boneName": "SKEL_Pelvis", "rotDeg": [0,0,0], "scale": 1, "weight": 1
        }))
        .unwrap();
        assert_eq!(rest.track_id(), vise_hash::joaat32("skel_pelvis"));
        assert!(!studio_build_fk_pose_luau(vec![rest])
            .unwrap()
            .contains("pose.set"));
        assert!(code.contains("scale = 1.2, weight = 0.5"));
        assert!(code.contains("z = 0.70710677"));
        assert!(studio_build_fk_pose_luau(vec![FkBoneOverrideDto {
            bone_name: None,
            bone_id: 1,
            rot_deg: [f32::NAN, 0.0, 0.0],
            scale: 1.0,
            weight: 1.0
        }])
        .is_err());
    }
    #[test]
    fn local_upload_limits_and_extensions_are_enforced() {
        let path = std::env::temp_dir().join(format!("vise-anim-limit-{}.mrf", std::process::id()));
        let file = std::fs::File::create(&path).unwrap();
        file.set_len((MAX_FILE + 1) as u64).unwrap();
        drop(file);
        let result = local_bytes(path.to_str().unwrap(), "mrf");
        std::fs::remove_file(&path).unwrap();
        assert!(result.unwrap_err().contains("16 MiB"));
        assert!(local_bytes("wrong.txt", "mrf")
            .unwrap_err()
            .contains("expected .mrf"));
    }
    #[test]
    fn mrf_raw_signal_types_match_reference_instead_of_legacy_graph_aliases() {
        let mut bytes = vec![0u8; 0x20];
        bytes[..4].copy_from_slice(b"MoVE");
        bytes[4..8].copy_from_slice(&19u32.to_le_bytes());
        bytes[0x18..0x1c].copy_from_slice(&12u32.to_le_bytes());
        bytes.extend_from_slice(&0u32.to_le_bytes()); // count A
        bytes.extend_from_slice(&0u32.to_le_bytes()); // count B
        bytes.extend_from_slice(&0u32.to_le_bytes()); // field34
        bytes.extend_from_slice(&5u32.to_le_bytes());
        for (id, kind) in [(1u32, 0u8), (2, 1), (3, 2), (4, 4), (5, 7)] {
            bytes.extend_from_slice(&id.to_le_bytes());
            bytes.push(kind);
        }
        bytes.extend_from_slice(&[0u8; 10]);
        let report = mrf_dto("network.mrf".into(), &bytes, None).unwrap();
        assert_eq!(
            report
                .graph
                .signals
                .iter()
                .map(|s| s.kind.as_str())
                .collect::<Vec<_>>(),
            vec!["bool", "float", "int", "hash", "event"]
        );
        assert!(report.graph.states.is_empty());
        assert!(report.report_summary.contains("blend network"));
    }
    #[test]
    fn staging_queues_the_complete_script_and_keeps_validation_atomic() {
        let state = StudioState::new();
        let g = studio_anim_presets().remove(0);
        let dto = stage_graph(g.clone(), &state).unwrap();
        assert_eq!(dto.kind, "script");
        let queue = state.staged.lock().unwrap();
        assert_eq!(queue.len(), 1);
        assert_eq!(queue[0].rel_path, "scripts/wave_salute.luau");
        assert!(queue[0].rebuild.is_none());
        assert_eq!(
            queue[0].bytes,
            export_graph(g.clone()).unwrap().luau.as_bytes()
        );
        assert_eq!(dto.size_bytes, queue[0].bytes.len() as u64);
        drop(queue);
        let mut invalid = g;
        invalid.states.clear();
        assert!(stage_graph(invalid, &state).is_err());
        assert_eq!(state.staged.lock().unwrap().len(), 1);
    }
    #[test]
    fn addon_mrf_and_pose_zcd_stage_non_replacing_without_touching_stock_archives() {
        let state = StudioState::new();
        let preset = studio_anim_presets().remove(0);
        let mrf_dto_staged = stage_addon_mrf(preset.clone(), &state).unwrap();
        assert_eq!(mrf_dto_staged.target, "stream/addon/wave_salute.mrf");
        let zcd_dto_staged = stage_addon_zcd_from_pose(
            "custom@salute",
            &[FkBoneOverrideDto {
                bone_name: None,
                bone_id: 40269,
                rot_deg: [0.0, 45.0, -25.0],
                scale: 1.0,
                weight: 1.0,
            }],
            Some(30.0),
            Some(45),
            Some(&[
                FkKeyframeDto {
                    frame: 0,
                    bones: vec![FkBoneOverrideDto {
                        bone_name: None,
                        bone_id: 40269,
                        rot_deg: [0.0, 10.0, 0.0],
                        scale: 1.0,
                        weight: 1.0,
                    }],
                },
                FkKeyframeDto {
                    frame: 44,
                    bones: vec![FkBoneOverrideDto {
                        bone_name: None,
                        bone_id: 40269,
                        rot_deg: [0.0, 65.0, -25.0],
                        scale: 1.0,
                        weight: 1.0,
                    }],
                },
            ]),
            &state,
        )
        .unwrap();
        assert_eq!(zcd_dto_staged.target, "stream/addon/custom@salute.zcd");
        let queue = state.staged.lock().unwrap();
        assert_eq!(queue.len(), 2);
        assert!(queue.iter().all(|c| c.rebuild.is_none()));
        assert_eq!(&queue[0].bytes[..4], b"MoVE");
        assert_eq!(&queue[1].bytes[..4], b"RSC8");
        // Verify round-trip back through our own inspectors.
        let mrf_rt = vise_clip::inspect_mrf_details(&queue[0].bytes, "wave_salute.mrf").unwrap();
        assert_eq!(mrf_rt.machines.len(), 1);
        assert_eq!(mrf_rt.machines[0].states.len(), 3);
        let zcd_rt = vise_clip::inspect_zcd(&queue[1].bytes, "custom@salute.zcd").unwrap();
        assert_eq!(zcd_rt.clips.len(), 1);
        assert!(zcd_rt.clips[0].bone_ids.contains(&0x0295_D8F8));
    }
    #[test]
    fn staged_fk_pose_script_retries_on_tick_until_ped_is_ready() {
        let state = StudioState::new();
        let dto = stage_fk_pose(
            "salute_pose",
            vec![FkBoneOverrideDto {
                bone_name: None,
                bone_id: 40269,
                rot_deg: [0.0, -45.0, 0.0],
                scale: 1.0,
                weight: 1.0,
            }],
            &state,
        )
        .unwrap();
        assert_eq!(dto.target, "scripts/salute_pose.luau");
        let queue = state.staged.lock().unwrap();
        let script = std::str::from_utf8(&queue[0].bytes).unwrap();
        assert!(script.contains("vise.on_tick(function()"));
        assert!(script.contains("PLAYER::PLAYER_PED_ID"));
        assert!(script.contains("applied = true"));
        assert!(script.contains("vise.anim.pose.set_many(ped, bones)"));
    }
    #[test]
    fn real_anim_rpf_index_and_inspect_when_installed() {
        let game = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK");
        if !game.join("anim.rpf").is_file() {
            return;
        }
        let state = StudioState::new();
        *state.game_override.lock().unwrap() = Some(game.to_path_buf());
        let session = v3::session(&state, game).unwrap();
        let mut entries = Vec::new();
        scan_archive(
            &session,
            &[game.join("anim.rpf").to_string_lossy().into_owned()],
            "anim.rpf",
            0,
            &mut entries,
        )
        .unwrap();
        let index = AssetIndex::new(entries.clone());
        let page = asset_page(&index, None, None, 0, 5).unwrap();
        assert!(page.zcd_count > 0);
        assert!(page.mrf_count > 0);
        eprintln!(
            "real anim.rpf: {} ZCD, {} MRF",
            page.zcd_count, page.mrf_count
        );
        for ext in ["mrf", "zcd"] {
            let candidates = entries
                .iter()
                .filter(|a| a.ext == ext && a.size <= MAX_FILE as u64)
                .take(32);
            let mut parsed = 0;
            let mut failures = Vec::new();
            for asset in candidates {
                let result = rpf_bytes(&state, &asset.archive_chain, asset.entry_index, ext)
                    .and_then(|(name, bytes)| {
                        if ext == "mrf" {
                            mrf_dto(name, &bytes, None).map(|m| {
                                assert!(m.valid);
                            })
                        } else {
                            zcd_dto(name, &bytes).and_then(|z| {
                                if z.valid {
                                    Ok(())
                                } else {
                                    Err("unsupported clip dictionary layout".into())
                                }
                            })
                        }
                    });
                match result {
                    Ok(()) => {
                        parsed += 1;
                        break;
                    }
                    Err(error) => failures.push(format!("{}: {error}", asset.name)),
                }
            }
            assert!(parsed > 0, "no real {ext} file parsed: {failures:?}");
        }
        let started = Instant::now();
        for _ in 0..100 {
            asset_page(&index, Some("mrf"), Some("idle"), 0, 20).unwrap();
        }
        eprintln!("cached filters average: {:?}", started.elapsed() / 100);
    }

    #[test]
    fn real_mrf_networks_decode_states_signals_and_transitions_when_installed() {
        let game = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK");
        if !game.join("anim.rpf").is_file() {
            return;
        }
        let state = StudioState::new();
        *state.game_override.lock().unwrap() = Some(game.to_path_buf());
        let session = v3::session(&state, game).unwrap();
        let mut entries = Vec::new();
        scan_archive(
            &session,
            &[game.join("anim.rpf").to_string_lossy().into_owned()],
            "anim.rpf",
            0,
            &mut entries,
        )
        .unwrap();
        let by_name: HashMap<String, &AnimAssetItem> = entries
            .iter()
            .filter(|e| e.ext == "mrf")
            .map(|e| (e.name.to_ascii_lowercase(), e))
            .collect();
        for (target, min_states, min_trans, min_sigs) in [
            ("sprinkler.mrf", 3usize, 3usize, 2usize),
            ("weapon.mrf", 6, 5, 8),
            ("vehicle.mrf", 4, 2, 5),
            ("jumping.mrf", 2, 1, 0),
            ("falling.mrf", 2, 1, 0),
        ] {
            let item = by_name.get(target).expect("missing stock mrf");
            let (name, bytes) =
                rpf_bytes(&state, &item.archive_chain, item.entry_index, "mrf").unwrap();
            let dto = mrf_dto(name, &bytes, None).unwrap();
            eprintln!("DECODED {target}: {}", dto.report_summary);
            assert!(dto.valid, "{target}");
            assert!(
                dto.graph.states.len() >= min_states,
                "{target}: got {} states, expected >= {min_states}",
                dto.graph.states.len()
            );
            assert!(
                dto.graph.transitions.len() >= min_trans,
                "{target}: got {} transitions, expected >= {min_trans}",
                dto.graph.transitions.len()
            );
            assert!(
                dto.graph.signals.len() >= min_sigs,
                "{target}: got {} signals, expected >= {min_sigs}",
                dto.graph.signals.len()
            );
        }
    }
}
