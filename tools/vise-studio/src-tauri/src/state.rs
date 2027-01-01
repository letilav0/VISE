//! Process state shared by Tauri commands. Headless `--self-test` does not need it.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use crate::v3::{IndexedModel, RpfSession, StagedChange};

use serde::{Deserialize, Serialize};
use vise_hash::NameDict;
use vise_project::StudioProject;
use vise_studio_api::{SceneNodeDto, StudioProjectDto};

pub const APP_NAME: &str = "VISE Studio";
pub const APP_VERSION: &str = "0.5.0";
pub const GAME_BUILD: &str = "1.0.2.1";

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DevBridgeConfig {
    pub host: String,
    pub port: u16,
    pub token: Option<String>,
}

impl Default for DevBridgeConfig {
    fn default() -> Self {
        Self {
            host: "127.0.0.1".into(),
            port: 19660,
            token: None,
        }
    }
}

/// Cached RDS5 pools. Keyed by canonical absolute path.
#[derive(Clone)]
pub struct TtpfCache(
    pub Arc<Mutex<HashMap<String, Arc<vise_ttpf::TtpfPool>>>>,
    pub Arc<Mutex<HashMap<String, Vec<String>>>>,
);

impl TtpfCache {
    pub fn new() -> Self {
        Self(
            Arc::new(Mutex::new(HashMap::new())),
            Arc::new(Mutex::new(HashMap::new())),
        )
    }
}

impl Default for TtpfCache {
    fn default() -> Self {
        Self::new()
    }
}

pub struct StudioStateInner {
    pub project: Mutex<Option<StudioProject>>,
    pub project_hint: Mutex<StudioProjectDto>,
    pub scene: Mutex<SceneNodeDto>,
    pub runner: Mutex<Option<PathBuf>>,
    pub bridge: Mutex<DevBridgeConfig>,
    pub blender_sha: Mutex<Option<String>>,
    pub names: Mutex<NameDict>,
    pub game_override: Mutex<Option<PathBuf>>,
    pub session: Mutex<Option<Arc<RpfSession>>>,
    pub model_index: Mutex<Option<Arc<Vec<IndexedModel>>>>,
    pub staged: Mutex<Vec<StagedChange>>,
    pub model_textures: Mutex<crate::v4::TextureIndex>,
    pub workbench: Mutex<crate::v5_workbench::WorkbenchCache>,
}

#[derive(Clone)]
pub struct StudioState(Arc<StudioStateInner>);

impl std::ops::Deref for StudioState {
    type Target = StudioStateInner;
    fn deref(&self) -> &Self::Target {
        &self.0
    }
}

impl StudioState {
    pub fn new() -> Self {
        let mut names = NameDict::new();
        for name in [
            "calib_cube",
            "calib_pillar",
            "calib_vehicle_proxy",
            "prop_bench_01",
            "WEAPON_PISTOL",
            "sun_col_r",
        ] {
            names.insert_name(name);
        }
        Self(Arc::new(StudioStateInner {
            project: Mutex::new(None),
            project_hint: Mutex::new(StudioProjectDto {
                name: "Untitled".into(),
                root: String::new(),
                packages: Vec::new(),
                active_runner: None,
            }),
            scene: Mutex::new(demo_scene()),
            runner: Mutex::new(None),
            bridge: Mutex::new(crate::commands::fallback_bridge()),
            blender_sha: Mutex::new(None),
            names: Mutex::new(names),
            game_override: Mutex::new(None),
            session: Mutex::new(None),
            model_index: Mutex::new(None),
            staged: Mutex::new(Vec::new()),
            model_textures: Mutex::new(crate::v4::TextureIndex::default()),
            workbench: Mutex::new(crate::v5_workbench::WorkbenchCache::default()),
        }))
    }
}

impl StudioState {
    /// Reads every field so the managed shell state stays live for later commands.
    pub fn retained(&self) -> usize {
        let project = self.project.lock().map(|g| usize::from(g.is_some())).unwrap_or(0);
        let hint = self.project_hint.lock().map(|g| g.name.len() + g.packages.len()).unwrap_or(0);
        let scene = self.scene.lock().map(|g| g.children.len()).unwrap_or(0);
        let runner = self.runner.lock().map(|g| usize::from(g.is_some())).unwrap_or(0);
        let bridge = self.bridge.lock().map(|g| g.port as usize).unwrap_or(0);
        let blender = self.blender_sha.lock().map(|g| usize::from(g.is_some())).unwrap_or(0);
        let names = self.names.lock().map(|g| g.search("calib", 1).len()).unwrap_or(0);
        let game = self.game_override.lock().map(|g| usize::from(g.is_some())).unwrap_or(0);
        let session = self.session.lock().map(|g| usize::from(g.is_some())).unwrap_or(0);
        let models = self.model_index.lock().map(|g| g.as_ref().map(|v| v.len()).unwrap_or(0)).unwrap_or(0);
        let staged = self.staged.lock().map(|g| g.len()).unwrap_or(0);
        project + hint + scene + runner + bridge + blender + names + game + session + models + staged
    }
}

impl Default for StudioState {
    fn default() -> Self {
        Self::new()
    }
}

fn demo_scene() -> SceneNodeDto {
    use vise_studio_api::TransformDto;
    SceneNodeDto {
        name: "root".into(),
        transform: TransformDto {
            translation: [0.0, 0.0, 0.0],
            rotation: [0.0, 0.0, 0.0, 1.0],
            scale: [1.0, 1.0, 1.0],
        },
        entity: None,
        children: vec![SceneNodeDto {
            name: "calib_cube".into(),
            transform: TransformDto {
                translation: [0.0, 0.0, 0.5],
                rotation: [0.0, 0.0, 0.0, 1.0],
                scale: [1.0, 1.0, 1.0],
            },
            entity: None,
            children: Vec::new(),
        }],
    }
}

pub fn lock_err(err: impl std::fmt::Display) -> String {
    format!("state lock: {err}")
}
