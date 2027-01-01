use crate::models::{
    env_value, format_size, is_core_plugin_name, EnvMap, InstalledBundle, ManagerReleaseInfo,
    ReleaseInfo, RunnerInstall, APP_NAME, APP_VERSION,
};
use crate::settings::{self, ManagerSettings};
use crate::shortcuts::{self, ShortcutPlace};
use crate::{library, saves, models::{ViseError, ViseResult}};
use crate::{bundle, hub, i18n, ini_edit, log_tail, mods, presets, protocol, runners, self_update, updater};
use base64::Engine;
use chrono::Local;
use once_cell::sync::Lazy;
use regex::Regex;
use serde_json::{json, Map, Value};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Arc, Mutex};
use tauri::{AppHandle, Emitter, Manager};

const MAX_ACTIVITY_ENTRIES: usize = 250;
const MAX_UPLOAD_BYTES: usize = 256 * 1024 * 1024;

static SELECTED_SUFFIX_RE: Lazy<Regex> =
    Lazy::new(|| Regex::new(r"(?i)\s*\(selected\)\s*$").unwrap());
static MD_LINK_RE: Lazy<Regex> =
    Lazy::new(|| Regex::new(r"\[([^\]]+)\]\(([^)]+)\)").unwrap());
static MD_HTTP_LINK_RE: Lazy<Regex> =
    Lazy::new(|| Regex::new(r"\[([^\]]+)\]\((https?://[^)]+)\)").unwrap());
static MD_BOLD_RE: Lazy<Regex> = Lazy::new(|| Regex::new(r"\*\*([^*]+)\*\*").unwrap());
static MD_CODE_RE: Lazy<Regex> = Lazy::new(|| Regex::new(r"`([^`]+)`").unwrap());
static BULLET_RE: Lazy<Regex> = Lazy::new(|| Regex::new(r"^[-*•]\s+").unwrap());

fn guided_ini_fields() -> Value {
    json!([
        {
            "group": "Runtime",
            "section": "vise",
            "key": "log_level",
            "title": "Log verbosity",
            "description": "Controls how much diagnostic output VISE writes to vise.log.",
            "kind": "select",
            "options": ["error", "warn", "info", "debug", "trace"],
            "default": "info"
        },
        {
            "group": "Runtime",
            "section": "vise",
            "key": "tick_hz",
            "title": "Fixed tick rate (Hz)",
            "description": "Script updates per second when game_tick is set to fixed.",
            "kind": "number",
            "min": 1,
            "max": 240,
            "default": "60"
        },
        {
            "group": "Runtime",
            "section": "vise",
            "key": "game_tick",
            "title": "Game tick cadence",
            "description": "Step scripts once per rendered frame or on a fixed timer.",
            "kind": "select",
            "options": ["frame", "fixed"],
            "default": "frame"
        },
        {
            "group": "Runtime",
            "section": "vise",
            "key": "check_updates",
            "title": "In-game update check",
            "description": "Notify inside the game when a newer VISE build is published.",
            "kind": "bool",
            "default": "true"
        },
        {
            "group": "In-Game",
            "section": "vise",
            "key": "enable_overlay",
            "title": "VISE overlay",
            "description": "Enable the in-game VISE overlay and HUD menu.",
            "kind": "bool",
            "default": "true"
        },
        {
            "group": "In-Game",
            "section": "vise",
            "key": "hide_cursor",
            "title": "Hide system cursor",
            "description": "Keep the Windows pointer hidden during active gameplay.",
            "kind": "bool",
            "default": "false"
        },
        {
            "group": "In-Game",
            "section": "vise",
            "key": "auto_skip_intro",
            "title": "Skip intro logos",
            "description": "Jump straight past opening splash screens on launch.",
            "kind": "bool",
            "default": "false"
        },
        {
            "group": "Luau Runtime",
            "section": "vise",
            "key": "enable_luau_watch",
            "title": "Hot-reload scripts",
            "description": "Automatically reload modified .luau scripts while the game runs.",
            "kind": "bool",
            "default": "true"
        },
        {
            "group": "Luau Runtime",
            "section": "luau",
            "key": "max_scripts",
            "title": "Max concurrent scripts",
            "description": "Upper limit on loaded Luau scripts per session.",
            "kind": "number",
            "min": 1,
            "max": 512,
            "default": "64"
        }
    ])
}

fn clean_runner_title(label: &str) -> (String, bool) {
    let is_default = SELECTED_SUFFIX_RE.is_match(label);
    let clean = SELECTED_SUFFIX_RE.replace(label, "").trim().to_string();
    if clean.is_empty() {
        (label.to_string(), is_default)
    } else {
        (clean, is_default)
    }
}

fn html_escape(src: &str) -> String {
    let mut out = String::with_capacity(src.len());
    for ch in src.chars() {
        match ch {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&#x27;"),
            _ => out.push(ch),
        }
    }
    out
}

fn strip_md_inline(text: &str) -> String {
    let s = MD_LINK_RE.replace_all(text, "$1");
    let s = MD_BOLD_RE.replace_all(&s, "$1");
    let s = MD_CODE_RE.replace_all(&s, "$1");
    s.trim().to_string()
}

pub fn extract_release_highlights(notes: &str, max_items: usize) -> Vec<String> {
    if notes.trim().is_empty() {
        return Vec::new();
    }
    let mut highlights = Vec::new();
    let mut in_code = false;
    for raw_line in notes.lines() {
        let line = raw_line.trim();
        if line.starts_with("```") {
            in_code = !in_code;
            continue;
        }
        if in_code || line.is_empty() {
            continue;
        }
        if line.starts_with('|')
            || line.starts_with('<')
            || line.starts_with("---")
            || line.starts_with('#')
        {
            continue;
        }
        if BULLET_RE.is_match(line) {
            let cleaned = strip_md_inline(&BULLET_RE.replace(line, ""));
            if cleaned.len() >= 4 {
                highlights.push(cleaned);
            }
        } else if highlights.is_empty()
            && line.len() >= 12
            && !line.to_ascii_lowercase().starts_with("sha256")
        {
            let cleaned = strip_md_inline(line);
            if !cleaned.is_empty() {
                highlights.push(cleaned);
            }
        }
        if highlights.len() >= max_items {
            break;
        }
    }
    highlights
}

pub fn render_release_notes_html(notes: &str) -> String {
    if notes.trim().is_empty() {
        return "<p class='rn-empty'>No release notes published for this tag.</p>".to_string();
    }
    let inline_fmt = |src: &str| -> String {
        let esc = html_escape(src);
        let esc = MD_HTTP_LINK_RE.replace_all(
            &esc,
            r#"<a href="$2" class="rn-link" data-external="$2">$1</a>"#,
        );
        let esc = MD_BOLD_RE.replace_all(&esc, "<strong>$1</strong>");
        let esc = MD_CODE_RE.replace_all(&esc, "<code>$1</code>");
        esc.into_owned()
    };

    let mut parts: Vec<String> = Vec::new();
    let mut in_list = false;
    let mut in_code = false;
    for raw_line in notes.lines() {
        let line = raw_line.trim();
        if line.starts_with("```") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            if !in_code {
                parts.push("<pre class='rn-code'><code>".into());
                in_code = true;
            } else {
                parts.push("</code></pre>".into());
                in_code = false;
            }
            continue;
        }
        if in_code {
            parts.push(format!("{}\n", html_escape(raw_line)));
            continue;
        }
        if line.is_empty() {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            continue;
        }
        if line.starts_with('|') {
            continue;
        }
        if let Some(rest) = line.strip_prefix("### ") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push(format!("<h4>{}</h4>", inline_fmt(rest)));
        } else if let Some(rest) = line.strip_prefix("## ") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push(format!("<h3>{}</h3>", inline_fmt(rest)));
        } else if let Some(rest) = line.strip_prefix("# ") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push(format!("<h2>{}</h2>", inline_fmt(rest)));
        } else if BULLET_RE.is_match(line) {
            if !in_list {
                parts.push("<ul>".into());
                in_list = true;
            }
            let body = BULLET_RE.replace(line, "");
            parts.push(format!("<li>{}</li>", inline_fmt(&body)));
        } else if line.starts_with("---") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push("<hr>".into());
        } else {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push(format!("<p>{}</p>", inline_fmt(line)));
        }
    }
    if in_list {
        parts.push("</ul>".into());
    }
    if in_code {
        parts.push("</code></pre>".into());
    }
    if parts.is_empty() {
        "<p class='rn-empty'>No release notes published.</p>".to_string()
    } else {
        parts.join("\n")
    }
}

struct HubInstallOutcome {
    record: hub::HubInstalledEntry,
    saved_path: Option<PathBuf>,
    retention_warning: Option<String>,
}

struct BridgeState {
    env: Option<EnvMap>,
    settings_path: Option<PathBuf>,
    work_dir: PathBuf,
    hub_override: Option<String>,
    settings: ManagerSettings,
    installs: Vec<RunnerInstall>,
    active_id: Option<String>,
    release: Option<ReleaseInfo>,
    manager_release: Option<ManagerReleaseInfo>,
    manager_dismissed: bool,
    busy_count: usize,
    busy_label: String,
    busy_key: String,
    busy_vars: Value,
    i18n_catalog: i18n::LocaleCatalog,
    system_locales: Vec<String>,
    activity: Vec<Value>,
    startup_slug: Option<String>,
    ui_ready: bool,
    app_handle: Option<AppHandle>,
}

#[derive(Clone)]
pub struct ManagerBridge {
    inner: Arc<Mutex<BridgeState>>,
    library_lock: Arc<Mutex<()>>,
}

impl ManagerBridge {
    pub fn new(
        env: Option<EnvMap>,
        settings_path: Option<PathBuf>,
        startup_slug: Option<String>,
    ) -> Self {
        let resolved_settings_path = settings_path.or_else(|| {
            env.as_ref()
                .map(|m| settings::default_settings_path(Some(m)))
        });
        let work_dir = settings::updates_work_dir(env.as_ref());
        let hub_override = env_value(env.as_ref(), "VISE_HUB_URL");
        let loaded = settings::load_settings(resolved_settings_path.as_deref(), env.as_ref());
        let system_locales = i18n::detect_system_locales(env.as_ref());
        let i18n_catalog = i18n::load_locale_catalog(env.as_ref(), None);

        let bridge = Self {
            library_lock: Arc::new(Mutex::new(())),
            inner: Arc::new(Mutex::new(BridgeState {
                env,
                settings_path: resolved_settings_path,
                work_dir,
                hub_override,
                settings: loaded,
                installs: Vec::new(),
                active_id: None,
                release: None,
                manager_release: None,
                manager_dismissed: false,
                busy_count: 0,
                busy_label: String::new(),
                busy_key: String::new(),
                busy_vars: Value::Null,
                i18n_catalog,
                system_locales,
                activity: Vec::new(),
                startup_slug,
                ui_ready: false,
                app_handle: None,
            })),
        };
        bridge.refresh_installs_sync(None);
        bridge
    }

    pub fn attach_app(&self, handle: AppHandle) {
        if let Ok(mut st) = self.inner.lock() {
            st.app_handle = Some(handle);
        }
    }

    pub fn auto_check_on_startup(&self) {
        let should = self
            .inner
            .lock()
            .map(|st| st.settings.auto_check_updates)
            .unwrap_or(true);
        if should {
            let _ = self.check_updates();
        }
    }

    fn emit(&self, event: &str, payload: Value) {
        let handle = self
            .inner
            .lock()
            .ok()
            .and_then(|st| st.app_handle.clone());
        if let Some(app) = handle {
            let _ = app.emit("vise-event", json!({ "event": event, "payload": payload }));
        }
    }

    fn log(&self, message: impl Into<String>, level: &str) {
        let msg = message.into();
        let entry = json!({
            "time": Local::now().format("%H:%M:%S").to_string(),
            "level": level,
            "message": msg,
        });
        if let Ok(mut st) = self.inner.lock() {
            st.activity.push(entry.clone());
            if st.activity.len() > MAX_ACTIVITY_ENTRIES {
                let drop_n = st.activity.len() - MAX_ACTIVITY_ENTRIES;
                st.activity.drain(0..drop_n);
            }
        }
        self.emit("activity", entry);
    }

    fn save_settings(&self) {
        let (s, p, env) = match self.inner.lock() {
            Ok(st) => (st.settings.clone(), st.settings_path.clone(), st.env.clone()),
            Err(_) => return,
        };
        let _ = settings::save_settings(&s, p.as_deref(), env.as_ref());
    }

    fn hub_url(&self) -> String {
        let raw = self
            .inner
            .lock()
            .map(|st| {
                st.hub_override
                    .clone()
                    .unwrap_or_else(|| st.settings.hub_url.clone())
            })
            .unwrap_or_else(|_| settings::DEFAULT_HUB_URL.to_string());
        hub::normalize_hub_url(&raw).unwrap_or_else(|_| settings::DEFAULT_HUB_URL.to_string())
    }

    fn default_work_dir(&self) -> PathBuf {
        self.inner
            .lock()
            .map(|st| st.work_dir.clone())
            .unwrap_or_else(|_| settings::updates_work_dir(None))
    }

    fn work_dir(&self) -> PathBuf {
        self.inner
            .lock()
            .map(|st| settings::effective_work_dir(&st.settings.download_dir, st.env.as_ref()))
            .unwrap_or_else(|_| settings::updates_work_dir(None))
    }

    fn keep_downloaded_mods(&self) -> bool {
        self.inner
            .lock()
            .map(|st| st.settings.keep_downloaded_mods)
            .unwrap_or(false)
    }

    fn preferred_download_picker_dir(&self) -> Option<PathBuf> {
        let (dl, game, active_runner) = {
            let st = self.inner.lock().ok()?;
            let active = st
                .active_id
                .as_deref()
                .and_then(|id| st.installs.iter().find(|i| i.id == id))
                .or_else(|| st.installs.first())
                .map(|i| i.runner_dir.clone());
            (
                st.settings.download_dir.clone(),
                st.settings.game_dir.clone(),
                active,
            )
        };
        if !dl.is_empty() {
            let p = PathBuf::from(&dl);
            if p.is_dir() {
                return Some(p);
            }
        }
        if let Some(runner) = active_runner {
            if let Some(parent) = runner.parent() {
                if parent.is_dir() {
                    return Some(parent.to_path_buf());
                }
            }
        }
        if !game.is_empty() {
            let gp = PathBuf::from(&game);
            if let Some(parent) = gp.parent() {
                if parent.is_dir() {
                    return Some(parent.to_path_buf());
                }
            }
            if gp.is_dir() {
                return Some(gp);
            }
        }
        None
    }

    fn check_download_dir_not_runner(&self, candidate: &Path) -> Result<(), String> {
        let is_same_or_inside = |path: &Path, root: &Path| -> bool {
            let ck = runners::norm_path_key(path);
            let rk = runners::norm_path_key(root);
            if ck == rk {
                return true;
            }
            let sep = if cfg!(windows) { '\\' } else { '/' };
            let prefix = if rk.ends_with(sep) {
                rk
            } else {
                format!("{}{}", rk, sep)
            };
            ck.starts_with(&prefix)
        };
        let installs = self
            .inner
            .lock()
            .map(|st| st.installs.clone())
            .unwrap_or_default();
        for inst in &installs {
            if runners::same_path(candidate, &inst.runner_dir)
                || ["mods", "plugins", "scripts", "packages"]
                    .iter()
                    .any(|sub| is_same_or_inside(candidate, &inst.runner_dir.join(sub)))
            {
                return Err(
                    "Choose a separate folder for downloads, not a runner folder or its mod folders."
                        .to_string(),
                );
            }
        }
        Ok(())
    }

    fn refresh_installs_sync(&self, preselect: Option<&Path>) {
        let (env, custom_paths, ignored, game_dir, last_runner, current_active) = match self.inner.lock() {
            Ok(st) => (
                st.env.clone(),
                st.settings.custom_runners.clone(),
                st.settings.ignored_runner_keys.clone(),
                st.settings.game_dir.clone(),
                st.settings.last_runner.clone(),
                st.active_id.clone(),
            ),
            Err(_) => return,
        };

        let (detected, found) = runners::detect_visible_runners(env.as_ref(), &custom_paths, Path::new(&game_dir), &ignored);
        let found = found.map(|p| p.to_string_lossy().into_owned()).unwrap_or_default();
        if found != game_dir {
            self.inner.lock().unwrap().settings.game_dir = found;
            self.save_settings();
        }

        let mut next_active: Option<String> = None;
        if let Some(target_dir) = preselect {
            next_active = detected
                .iter()
                .find(|i| runners::same_path(&i.runner_dir, target_dir))
                .map(|i| i.id.clone());
        }
        if next_active.is_none() {
            if let Some(cur) = current_active {
                if detected.iter().any(|i| i.id == cur) {
                    next_active = Some(cur);
                }
            }
        }
        if next_active.is_none() && !last_runner.is_empty() {
            let last_p = runners::current_runner_path(Path::new(&last_runner));
            next_active = detected
                .iter()
                .find(|i| runners::same_path(&i.runner_dir, &last_p))
                .map(|i| i.id.clone());
        }
        if next_active.is_none() {
            next_active = detected.first().map(|i| i.id.clone());
        }

        if let Ok(mut st) = self.inner.lock() {
            st.installs = detected;
            st.active_id = next_active;
        }
    }

    fn get_install(&self, runner_id: Option<&str>) -> Option<RunnerInstall> {
        let st = self.inner.lock().ok()?;
        let wanted = runner_id
            .filter(|s| !s.trim().is_empty())
            .map(|s| s.to_string())
            .or_else(|| st.active_id.clone());
        if let Some(id) = wanted {
            if let Some(found) = st.installs.iter().find(|i| i.id == id) {
                return Some(found.clone());
            }
        }
        st.installs.first().cloned()
    }

    fn run_bg<F>(&self, label: impl Into<String>, key: &str, vars: Value, f: F)
    where
        F: FnOnce(ManagerBridge) + Send + 'static,
    {
        let label_s = label.into();
        let key_s = key.to_string();
        {
            if let Ok(mut st) = self.inner.lock() {
                st.busy_count += 1;
                st.busy_label = label_s.clone();
                st.busy_key = key_s.clone();
                st.busy_vars = vars.clone();
            }
        }
        self.emit(
            "busy",
            json!({ "busy": true, "label": label_s, "key": key_s, "vars": vars }),
        );
        let me = self.clone();
        std::thread::spawn(move || {
            f(me.clone());
            let still_busy = {
                if let Ok(mut st) = me.inner.lock() {
                    st.busy_count = st.busy_count.saturating_sub(1);
                    if st.busy_count == 0 {
                        st.busy_label.clear();
                        st.busy_key.clear();
                        st.busy_vars = Value::Null;
                    }
                    (
                        st.busy_count > 0,
                        st.busy_label.clone(),
                        st.busy_key.clone(),
                        st.busy_vars.clone(),
                    )
                } else {
                    (false, String::new(), String::new(), Value::Null)
                }
            };
            me.emit(
                "busy",
                json!({
                    "busy": still_busy.0,
                    "label": still_busy.1,
                    "key": still_busy.2,
                    "vars": still_busy.3,
                }),
            );
            let state = me.get_state();
            me.emit("state", state);
        });
    }

    fn serialize_install(
        &self,
        install: &RunnerInstall,
        release: Option<&ReleaseInfo>,
        env: Option<&EnvMap>,
    ) -> Value {
        let bundle: InstalledBundle = runners::inspect_install(&install.runner_dir);
        let (title, is_default) = clean_runner_title(&install.label);
        let (needs_update, update_reason) = if let Some(rel) = release {
            let plan = updater::plan_update(install, &bundle, rel);
            (plan.needs_update, plan.reason)
        } else {
            (false, String::new())
        };

        let is_script_hook = updater::is_script_hook_install(install).is_some();
        let hook_dll_file = install.runner_dir.join("vise_kelvaroq_hook.dll");
        let has_hook_dll = hook_dll_file.is_file();
        let hook_dll_path = if has_hook_dll {
            hook_dll_file.to_string_lossy().to_string()
        } else {
            String::new()
        };
        let has_proxy_files = install.runner_dir.join("xinput1_4.dll").is_file()
            || install.runner_dir.join("xinput1_4.dll.off").is_file();
        let installed = bundle.version.is_some() || has_proxy_files || has_hook_dll;
        let plugins_all = mods::list_plugins(&install.runner_dir);
        let user_plugin_count = plugins_all
            .iter()
            .filter(|p| !is_core_plugin_name(&p.name))
            .count();
        let core_plugin_count = plugins_all.len().saturating_sub(user_plugin_count);
        let existing = mods::summarize_existing_mods(&install.runner_dir);
        let loose_asset_count = existing.grouped_loose_assets;
        let asset_count = existing.packages + loose_asset_count;
        let raw_asset_file_count =
            existing.models + existing.textures + existing.anims + existing.stream + existing.overrides;
        let is_native_mode = runners::is_native_mode_dir(&install.runner_dir);
        let has_exe = runners::find_launch_target(
            &install.runner_dir,
            install.runner_exe.as_deref(),
            install.launcher_dir.as_deref(),
            env,
        )
        .is_some();

        let (status, status_label) = if !installed {
            ("not_installed".to_string(), "Not installed".to_string())
        } else if needs_update {
            if let Some(rel) = release {
                (
                    "update_available".to_string(),
                    format!("Update to {}", rel.version),
                )
            } else {
                ("installed".to_string(), "Installed".to_string())
            }
        } else if bundle.version.is_some() {
            ("up_to_date".to_string(), "Up to date".to_string())
        } else {
            ("installed".to_string(), "Installed".to_string())
        };

        let mut result = json!({
            "id": install.id,
            "launcher": install.launcher,
            "title": title,
            "raw_label": install.label,
            "is_default": is_default,
            "is_custom": install.is_custom,
            "is_native_mode": is_native_mode,
            "is_script_hook": is_script_hook,
            "hook_dll_path": hook_dll_path,
            "layout_warning": runners::layout_warning(&install.runner_dir),
            "runner_dir": install.runner_dir.to_string_lossy(),
            "runner_exe": install.runner_exe.as_ref().map(|p| p.to_string_lossy().to_string()).unwrap_or_default(),
            "has_exe": has_exe,
            "installed": installed,
            "version": bundle.version.unwrap_or_default(),
            "abi": bundle.abi.unwrap_or_default(),
            "target_build": bundle.target_build.unwrap_or_else(|| "1.0.2.1".to_string()),
            "proxy_enabled": bundle.enabled,
            "has_proxy_files": has_proxy_files,
            "has_ini": bundle.has_ini,
            "has_log": bundle.has_log,
            "plugin_count": bundle.plugin_count,
            "disabled_plugin_count": bundle.disabled_plugin_count,
            "user_plugin_count": user_plugin_count,
            "core_plugin_count": core_plugin_count,
            "script_count": bundle.script_count,
            "disabled_script_count": bundle.disabled_script_count,
            "asset_count": asset_count,
            "loose_asset_count": loose_asset_count,
            "raw_asset_file_count": raw_asset_file_count,
            "model_count": existing.models,
            "texture_count": existing.textures,
            "package_count": existing.packages,
            "override_count": existing.overrides,
            "legacy_mods_asi_count": existing.legacy_mods_asi,
            "existing_mod_count": existing.grouped_total,
            "manifest_error": bundle.error.unwrap_or_default(),
            "needs_update": needs_update,
            "update_reason": update_reason,
            "status": status,
            "status_label": status_label,
        });
        result["launch_modes"] = json!(runners::launch_mode_options(&install.runner_dir));
        result
    }

    fn serialize_release(rel: Option<&ReleaseInfo>) -> Value {
        let Some(r) = rel else { return Value::Null };
        let published: String = r.published_at.chars().take(10).collect();
        json!({
            "tag": r.tag,
            "version": r.version,
            "name": if r.name.is_empty() { format!("VISE {}", r.tag) } else { r.name.clone() },
            "html_url": r.html_url,
            "published_at": published,
            "asset_name": r.asset_name,
            "asset_size": r.asset_size,
            "asset_size_label": if r.asset_size > 0 { format_size(r.asset_size) } else { String::new() },
            "highlights": extract_release_highlights(&r.notes, 5),
            "notes_html": render_release_notes_html(&r.notes),
        })
    }

    fn serialize_manager_release(
        mrel: Option<&ManagerReleaseInfo>,
        dismissed: bool,
    ) -> Value {
        let Some(m) = mrel else { return Value::Null };
        if dismissed || !self_update::is_manager_update_available(APP_VERSION, m) {
            return Value::Null;
        }
        json!({
            "tag": m.tag,
            "version": m.version,
            "asset_name": m.asset_name,
            "asset_size_label": if m.asset_size > 0 { format_size(m.asset_size) } else { String::new() },
            "html_url": m.html_url,
            "is_frozen": true,
        })
    }

    pub fn get_state(&self) -> Value {
        let (installs, active_id, release, mrel, dismissed, busy, busy_label, busy_key, busy_vars, i18n_summary, activity, settings_val, env) = {
            let st = self.inner.lock().unwrap();
            let mut s_val = serde_json::to_value(&st.settings).unwrap_or_else(|_| json!({}));
            let hurl = hub::normalize_hub_url(
                st.hub_override.as_deref().unwrap_or(&st.settings.hub_url),
            )
            .unwrap_or_else(|_| settings::DEFAULT_HUB_URL.to_string());
            if let Some(obj) = s_val.as_object_mut() {
                obj.insert("hub_url".into(), Value::String(hurl));
            }
            let i18n_summary = st
                .i18n_catalog
                .serialize_summary(&st.settings.language, &st.system_locales);
            (
                st.installs.clone(),
                st.active_id.clone(),
                st.release.clone(),
                st.manager_release.clone(),
                st.manager_dismissed,
                st.busy_count > 0,
                st.busy_label.clone(),
                st.busy_key.clone(),
                st.busy_vars.clone(),
                i18n_summary,
                st.activity.clone(),
                s_val,
                st.env.clone(),
            )
        };

        let installs_data: Vec<Value> = installs
            .iter()
            .map(|inst| self.serialize_install(inst, release.as_ref(), env.as_ref()))
            .collect();
        let active = active_id.or_else(|| {
            installs_data
                .first()
                .and_then(|v| v.get("id").and_then(Value::as_str).map(|s| s.to_string()))
        });
        let update_count = installs_data
            .iter()
            .filter(|v| {
                v.get("installed").and_then(Value::as_bool).unwrap_or(false)
                    && v.get("needs_update").and_then(Value::as_bool).unwrap_or(false)
            })
            .count();

        let active_inst = active
            .as_deref()
            .and_then(|id| installs.iter().find(|i| i.id == id))
            .or_else(|| installs.first());
        let conflict_count = active_inst
            .and_then(|inst| presets::detect_enabled_conflicts(&inst.runner_dir).ok())
            .map(|v| v.len())
            .unwrap_or(0);

        let default_download_dir = self.default_work_dir();
        let effective_download_dir = self.work_dir();

        json!({
            "app": {
                "name": APP_NAME,
                "version": APP_VERSION,
                "frozen": true,
                "protocol_registered": protocol::is_protocol_registered(),
                "start_menu_shortcut": shortcuts::shortcut_exists(ShortcutPlace::StartMenu),
                "desktop_shortcut": shortcuts::shortcut_exists(ShortcutPlace::Desktop),
            },
            "game_dir": settings_val["game_dir"],
            "game_dir_valid": settings_val["game_dir"].as_str().and_then(|s| runners::valid_game_dir(Path::new(s))).is_some(),
            "download_dir": settings_val["download_dir"],
            "effective_download_dir": effective_download_dir.to_string_lossy(),
            "default_download_dir": default_download_dir.to_string_lossy(),
            "settings": settings_val,
            "installs": installs_data,
            "active_id": active,
            "update_count": update_count,
            "conflict_count": conflict_count,
            "release": Self::serialize_release(release.as_ref()),
            "manager_release": Self::serialize_manager_release(mrel.as_ref(), dismissed),
            "busy": busy,
            "busy_label": busy_label,
            "busy_key": busy_key,
            "busy_vars": busy_vars,
            "i18n": i18n_summary,
            "activity": activity,
        })
    }

    // -----------------------------------------------------------------------
    // Window Controls & OS Shell Helpers
    // -----------------------------------------------------------------------

    pub fn focus_window(&self) {
        let handle = self.inner.lock().ok().and_then(|s| s.app_handle.clone());
        if let Some(app) = handle {
            if let Some(w) = app.get_webview_window("main") {
                let _ = w.unminimize();
                let _ = w.show();
                let _ = w.set_focus();
            }
        }
    }

    pub fn window_minimize(&self) -> Value {
        if let Some(app) = self.inner.lock().ok().and_then(|s| s.app_handle.clone()) {
            if let Some(w) = app.get_webview_window("main") {
                let _ = w.minimize();
            }
        }
        json!({ "ok": true })
    }

    pub fn window_toggle_maximize(&self) -> Value {
        if let Some(app) = self.inner.lock().ok().and_then(|s| s.app_handle.clone()) {
            if let Some(w) = app.get_webview_window("main") {
                let is_max = w.is_maximized().unwrap_or(false);
                if is_max {
                    let _ = w.unmaximize();
                } else {
                    let _ = w.maximize();
                }
            }
        }
        json!({ "ok": true })
    }

    pub fn window_close(&self) -> Value {
        if let Some(app) = self.inner.lock().ok().and_then(|s| s.app_handle.clone()) {
            if let Some(w) = app.get_webview_window("main") {
                let _ = w.close();
            }
        }
        json!({ "ok": true })
    }

    pub fn open_external_url(&self, url: &str) -> Value {
        let trimmed = url.trim();
        if !trimmed.starts_with("https://") && !trimmed.starts_with("http://") {
            return json!({ "ok": false, "error": "Only http(s) URLs can be opened." });
        }
        #[cfg(windows)]
        let res = Command::new("cmd")
            .args(["/c", "start", "", trimmed])
            .spawn();
        #[cfg(not(windows))]
        let res = Command::new("xdg-open").arg(trimmed).spawn();
        match res {
            Ok(_) => json!({ "ok": true }),
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn open_av_exclusions(&self) -> Value {
        if !cfg!(windows) {
            return json!({ "ok": false, "error": "Windows Security is only available on Windows." });
        }
        match Command::new("explorer").arg("windowsdefender://exclusions/").spawn() {
            Ok(_) => json!({ "ok": true }),
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    fn t_text(&self, key: &str) -> String {
        let Ok(st) = self.inner.lock() else {
            return key.to_string();
        };
        let active = i18n::resolve_active_locale(
            &st.settings.language,
            &st.i18n_catalog,
            &st.system_locales,
        );
        st.i18n_catalog.text(&active, key)
    }

    fn show_antivirus_help(&self, err: &ViseError, targets: Vec<(&str, PathBuf)>, retry: Value) {
        let mut items = vec![json!({ "kind": "folder", "path": self.work_dir() })];
        items.extend(targets.iter().map(|(kind, path)| {
            let norm = kind.to_ascii_lowercase();
            json!({ "kind": norm, "path": path })
        }));
        self.emit(
            "antivirus_blocked",
            json!({ "message": err.message, "items": items, "retry": retry }),
        );
    }

    pub fn open_path(&self, target_path: Option<&str>) -> Value {
        let target = match target_path.filter(|s| !s.trim().is_empty()) {
            Some(p) => PathBuf::from(p),
            None => match self.get_install(None) {
                Some(i) => i.runner_dir,
                None => return json!({ "ok": false, "error": "No runner selected." }),
            },
        };
        if !target.exists() {
            return json!({ "ok": false, "error": format!("Path does not exist: {}", target.display()) });
        }
        #[cfg(windows)]
        let res = Command::new("explorer").arg(&target).spawn();
        #[cfg(not(windows))]
        let res = Command::new("xdg-open").arg(&target).spawn();
        match res {
            Ok(_) => json!({ "ok": true }),
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn reveal_file(&self, file_path: &str) -> Value {
        let path = PathBuf::from(file_path);
        if !path.exists() {
            return json!({ "ok": false, "error": format!("File not found: {}", path.display()) });
        }
        #[cfg(windows)]
        let res = Command::new("explorer")
            .arg("/select,")
            .arg(&path)
            .spawn();
        #[cfg(not(windows))]
        let res = Command::new("xdg-open")
            .arg(path.parent().unwrap_or(&path))
            .spawn();
        match res {
            Ok(_) => json!({ "ok": true }),
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    // -----------------------------------------------------------------------
    // Runners
    // -----------------------------------------------------------------------

    pub fn refresh_runners(&self) -> Value {
        self.refresh_installs_sync(None);
        let n = self.inner.lock().map(|s| s.installs.len()).unwrap_or(0);
        self.log(format!("Detected {} runner installation(s).", n), "info");
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn select_runner(&self, runner_id: &str) -> Value {
        {
            let mut st = self.inner.lock().unwrap();
            let Some(found) = st.installs.iter().find(|i| i.id == runner_id).cloned() else {
                return json!({ "ok": false, "error": format!("Runner not found: {}", runner_id) });
            };
            st.active_id = Some(found.id);
            st.settings.last_runner = found.runner_dir.to_string_lossy().to_string();
        }
        self.save_settings();
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn add_custom_runner_path(&self, folder_path: &str) -> Value {
        let install = match runners::add_custom_runner(Path::new(folder_path)) {
            Ok(i) => i,
            Err(e) => return json!({ "ok": false, "error": e.to_string() }),
        };
        // Keep the selected package so a rescan can follow runtime layout changes.
        let source = install
            .source_path
            .as_deref()
            .unwrap_or(&install.runner_dir);
        let source = if source.is_file() {
            source.parent().unwrap_or(source)
        } else {
            source
        };
        let path_str = install.runner_dir.to_string_lossy().to_string();
        {
            let mut st = self.inner.lock().unwrap();
            if !st
                .settings
                .custom_runners
                .iter()
                .any(|p| runners::same_path(Path::new(p), source))
            {
                st.settings
                    .custom_runners
                    .push(source.to_string_lossy().into_owned());
            }
            let key = runners::norm_path_key(&install.runner_dir);
            st.settings.ignored_runner_keys.retain(|k| k != &key);
            st.settings.last_runner = path_str;
        }
        self.save_settings();
        self.refresh_installs_sync(Some(&install.runner_dir));
        self.log(
            format!("Added custom runner folder: {}", install.runner_dir.display()),
            "info",
        );
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state, "runner_id": install.id })
    }

    pub fn add_custom_runner_dialog(&self) -> Value {
        let Some(folder) = rfd::FileDialog::new()
            .set_title(&self.t_text("dlg.select_runner"))
            .pick_folder()
        else {
            return json!({ "ok": false, "cancelled": true });
        };
        self.add_custom_runner_path(&folder.to_string_lossy())
    }

    pub fn ignore_runner(&self, id: Option<&str>) -> Value {
        let Some(install) = self.get_install(id).filter(|i| Some(i.id.as_str()) == id) else {
            return json!({"ok": false, "error": "Runner not found."});
        };
        if install.is_custom {
            return self.remove_custom_runner(Some(&install.id));
        }
        let key = runners::norm_path_key(&install.runner_dir);
        let mut st = self.inner.lock().unwrap();
        if !st.settings.ignored_runner_keys.contains(&key) {
            st.settings.ignored_runner_keys.push(key);
        }
        drop(st);
        self.save_settings();
        self.refresh_runners()
    }

    pub fn restore_ignored_runner(&self, key: &str) -> Value {
        self.inner.lock().unwrap().settings.ignored_runner_keys.retain(|k| k != key);
        self.save_settings();
        self.refresh_runners()
    }

    pub fn remove_custom_runner(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id)
            .filter(|i| runner_id.is_none_or(|id| id == i.id)) else {
            return json!({ "ok": false, "error": "Only custom runner folders can be removed." });
        };
        if !install.is_custom && install.detected_by != "sibling-scan" {
            return json!({ "ok": false, "error": "Only custom runner folders can be removed." });
        }
        {
            let mut st = self.inner.lock().unwrap();
            st.settings
                .custom_runners
                .retain(|p| {
                    let path = Path::new(p);
                    !runners::same_path(&runners::current_runner_path(path), &install.runner_dir)
                        && !install.source_path.as_deref().is_some_and(|src| runners::same_path(path, src))
                });
            if st.active_id.as_deref() == Some(install.id.as_str()) {
                st.active_id = None;
            }
        }
        self.save_settings();
        self.refresh_installs_sync(None);
        self.log(
            format!("Removed custom runner folder: {}", install.runner_dir.display()),
            "info",
        );
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn set_game_dir(&self, path: Option<&str>) -> Value {
        let folder = path.map(PathBuf::from).or_else(|| rfd::FileDialog::new()
            .set_title(&self.t_text("dlg.select_game")).pick_folder());
        let Some(folder) = folder else { return json!({"ok":false,"cancelled":true}) };
        let Some(valid) = runners::valid_game_dir(&folder) else {
            return json!({"ok":false,"error":"Choose the GTA VI folder containing game_scarlett_master.exe."});
        };
        {
            let mut st = self.inner.lock().unwrap();
            let mut settings = st.settings.clone();
            settings.game_dir = valid.to_string_lossy().into_owned();
            if let Err(e) = settings::save_settings(&settings, st.settings_path.as_deref(), st.env.as_ref()) {
                return json!({"ok":false,"error":e.to_string()});
            }
            st.settings = settings;
        }
        self.refresh_installs_sync(None);
        let state = self.get_state();
        self.emit("state",state.clone());
        json!({"ok":true,"state":state})
    }

    pub fn set_download_dir(&self, path: Option<&str>) -> Value {
        let next_value = match path {
            Some(raw) if raw.trim().is_empty() => String::new(),
            Some(raw) => {
                let valid = match settings::validate_download_dir(Path::new(raw)) {
                    Ok(p) => p,
                    Err(e) => return json!({ "ok": false, "error": e.to_string() }),
                };
                if let Err(msg) = self.check_download_dir_not_runner(&valid) {
                    return json!({ "ok": false, "error": msg });
                }
                valid.to_string_lossy().into_owned()
            }
            None => {
                let mut dlg = rfd::FileDialog::new()
                    .set_title(&self.t_text("dlg.select_download_dir"));
                if let Some(start) = self.preferred_download_picker_dir() {
                    dlg = dlg.set_directory(start);
                }
                let Some(folder) = dlg.pick_folder() else {
                    return json!({ "ok": false, "cancelled": true });
                };
                let valid = match settings::validate_download_dir(&folder) {
                    Ok(p) => p,
                    Err(e) => return json!({ "ok": false, "error": e.to_string() }),
                };
                if let Err(msg) = self.check_download_dir_not_runner(&valid) {
                    return json!({ "ok": false, "error": msg });
                }
                valid.to_string_lossy().into_owned()
            }
        };
        {
            let mut st = self.inner.lock().unwrap();
            let mut next_settings = st.settings.clone();
            next_settings.download_dir = next_value.clone();
            if let Err(e) = settings::save_settings(
                &next_settings,
                st.settings_path.as_deref(),
                st.env.as_ref(),
            ) {
                return json!({ "ok": false, "error": e.to_string() });
            }
            st.settings = next_settings;
        }
        if next_value.is_empty() {
            self.log("Reset download location to default.", "info");
        } else {
            self.log(format!("Set download location: {}", next_value), "info");
        }
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn open_download_folder(&self) -> Value {
        let dir = self.work_dir();
        if let Err(e) = fs::create_dir_all(&dir) {
            return json!({ "ok": false, "error": e.to_string() });
        }
        self.open_path(Some(&dir.to_string_lossy()))
    }

    pub fn launch_runner(&self, runner_id: Option<&str>) -> Value {
        let _lock = self.library_lock.lock().unwrap();
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let env = self.inner.lock().ok().and_then(|s| s.env.clone());
        let settings = self.inner.lock().unwrap().settings.clone();
        match runners::launch_runner_process(
            &install.runner_dir,
            install.runner_exe.as_deref(),
            install.launcher_dir.as_deref(),
            env.as_ref(),
            Some(Path::new(&settings.game_dir)),
            settings.launch_mode.get(&install.id).map(String::as_str),
        ) {
            Ok(v) => {
                let exe = v.get("exe").and_then(Value::as_str).unwrap_or("runner");
                self.log(format!("Launched {}", exe), "info");
                v
            }
            Err(e) => json!({ "ok": false, "error": e.to_string(), "error_code": e.kind }),
        }
    }

    // -----------------------------------------------------------------------
    // Updates & Self-Update
    // -----------------------------------------------------------------------

    pub fn check_updates(&self) -> Value {
        self.run_bg("Checking for updates", "busy.checking_updates", json!({}), |me| {
            let hub_url = me.hub_url();
            me.log("Checking GitHub for latest VISE release...", "info");
            match updater::fetch_latest_release(Some(&hub_url)) {
                Ok(rel) => {
                    let ver = rel.version.clone();
                    if let Ok(mut st) = me.inner.lock() {
                        st.release = Some(rel);
                    }
                    me.log(format!("Latest VISE release: v{}", ver), "info");
                }
                Err(e) => {
                    let msg = e.to_string();
                    me.log(format!("Release check failed: {}", msg), "error");
                    me.emit(
                        "toast",
                        json!({
                            "tone": "error",
                            "message": format!("Update check failed: {}", msg),
                            "key": "toast.update_check_failed",
                            "vars": { "error": msg }
                        }),
                    );
                }
            }
            match self_update::fetch_latest_manager_release(Some(&hub_url)) {
                Ok(Some(mrel)) => {
                    let ver = mrel.version.clone();
                    if let Ok(mut st) = me.inner.lock() {
                        st.manager_release = Some(mrel);
                    }
                    me.log(format!("VISE Manager v{} is available.", ver), "info");
                }
                Ok(None) => {}
                Err(e) => {
                    me.log(format!("Manager update check skipped: {}", e), "warn");
                }
            }
        });
        json!({ "ok": true, "started": true })
    }

    pub fn update_runner(&self, runner_id: Option<&str>, force: bool) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let mut running = updater::find_running_runner_processes(&install.runner_dir);
        if running.is_empty() && updater::is_script_hook_install(&install).is_some() {
            if let Some(ref ld) = install.launcher_dir {
                running = updater::find_running_runner_processes(ld);
            }
        }
        if !running.is_empty() {
            let msg = format!(
                "Close running runner ({}) before updating VISE.",
                running.join(", ")
            );
            self.log(&msg, "warn");
            return json!({ "ok": false, "error": msg });
        }
        let (title, _) = clean_runner_title(&install.label);
        self.run_bg(format!("Updating {}", title), "busy.updating_runner", json!({ "name": title }), move |me| {
            let hub_url = me.hub_url();
            let mut release = me.inner.lock().ok().and_then(|s| s.release.clone());
            if release.is_none() {
                me.log("Fetching latest VISE release info...", "info");
                match updater::fetch_latest_release(Some(&hub_url)) {
                    Ok(r) => {
                        if let Ok(mut st) = me.inner.lock() {
                            st.release = Some(r.clone());
                        }
                        release = Some(r);
                    }
                    Err(e) => {
                        let msg = e.to_string();
                        me.log(format!("Update failed: {}", msg), "error");
                        me.emit("toast", json!({ "tone": "error", "message": msg }));
                        return;
                    }
                }
            }
            let rel = release.unwrap();
            let cur_bundle = runners::inspect_install(&install.runner_dir);
            let plan = updater::plan_update(&install, &cur_bundle, &rel);
            if !plan.needs_update && !force {
                let msg = format!("{} is already on VISE {}.", title, rel.version);
                me.log(&msg, "info");
                me.emit(
                    "toast",
                    json!({
                        "tone": "info",
                        "message": msg,
                        "key": "toast.already_on_version",
                        "vars": { "name": title, "version": rel.version }
                    }),
                );
                return;
            }
            let work_dir = me.work_dir();
            let cb_me = me.clone();
            let cb = move |line: &str| cb_me.log(line, "info");
            match updater::perform_update(&install, &rel, &work_dir, force, Some(&cb)) {
                Ok(res) if res.ok => {
                    let action = if force {
                        "Reinstalled"
                    } else if plan.current_version.is_none() {
                        "Installed"
                    } else {
                        "Updated"
                    };
                    let mut notes = Vec::new();
                    if !res.migrated_mods.is_empty() {
                        notes.push(format!("migrated {} mod item(s)", res.migrated_mods.len()));
                    }
                    if !res.parked_conflicts.is_empty() {
                        notes.push(format!("parked {} conflict(s)", res.parked_conflicts.len()));
                    }
                    if res.existing_summary.grouped_total > 0 && res.migrated_mods.is_empty() {
                        notes.push(format!(
                            "preserved {} existing mod/asset item(s)",
                            res.existing_summary.grouped_total
                        ));
                    }
                    let suffix = if notes.is_empty() {
                        String::new()
                    } else {
                        format!(" ({})", notes.join(", "))
                    };
                    let to_ver = res.to_version.unwrap_or_else(|| rel.version.clone());
                    let hook_host = updater::is_script_hook_install(&install);
                    let msg = if let Some(host) = hook_host {
                        let tab_hint = if host == "Coroq" {
                            "add vise_kelvaroq_hook.dll in Coroq's Mods tab (Add a mod...)"
                        } else {
                            "VISE registered the script hook in Kelvaroq settings"
                        };
                        format!("{} VISE {} for {} — {}.", action, to_ver, host, tab_hint)
                    } else {
                        format!("{} VISE {} in {}{}.", action, to_ver, title, suffix)
                    };
                    me.log(&msg, "success");
                    let action_key = if force {
                        "toast.action_reinstalled"
                    } else if plan.current_version.is_none() {
                        "toast.action_installed"
                    } else {
                        "toast.action_updated"
                    };
                    if let Some(host) = hook_host {
                        let key = if host == "Coroq" {
                            "toast.runner_hook_coroq"
                        } else {
                            "toast.runner_hook_kelvaroq"
                        };
                        me.emit(
                            "toast",
                            json!({
                                "tone": "success",
                                "message": msg,
                                "key": key,
                                "vars": { "action": me.t_text(action_key), "version": to_ver, "host": host }
                            }),
                        );
                    } else {
                        me.emit(
                            "toast",
                            json!({
                                "tone": "success",
                                "message": msg,
                                "key": "toast.runner_action_done",
                                "vars": { "action": me.t_text(action_key), "version": to_ver, "name": title }
                            }),
                        );
                    }
                    if hook_host == Some("Coroq") && plan.current_version.is_none() {
                        let has_ui = me
                            .inner
                            .lock()
                            .ok()
                            .and_then(|s| s.app_handle.as_ref().map(|_| ()))
                            .is_some();
                        let hook_path = install.runner_dir.join("vise_kelvaroq_hook.dll");
                        if has_ui && hook_path.is_file() {
                            let _ = me.reveal_file(&hook_path.to_string_lossy());
                        }
                    }
                }
                Ok(res) => {
                    let err = res.error.unwrap_or_else(|| "Update failed.".to_string());
                    me.log(format!("Update failed: {}", err), "error");
                    me.emit("toast", json!({ "tone": "error", "message": err }));
                }
                Err(e) => {
                    let err = e.to_string();
                    me.log(format!("Update failed: {}", err), "error");
                    if e.is_antivirus() {
                        me.show_antivirus_help(
                            &e,
                            vec![("Folder", install.runner_dir.clone())],
                            json!(["update_runner", install.id, force]),
                        );
                    } else {
                        me.emit("toast", json!({ "tone": "error", "message": err }));
                    }
                }
            }
        });
        json!({ "ok": true, "started": true })
    }

    pub fn update_all_runners(&self) -> Value {
        let installs = self
            .inner
            .lock()
            .map(|s| s.installs.clone())
            .unwrap_or_default();
        if installs.is_empty() {
            return json!({ "ok": false, "error": "No runner installations detected." });
        }
        self.run_bg("Updating all installations", "busy.updating_all", json!({}), move |me| {
            let hub_url = me.hub_url();
            let mut release = me.inner.lock().ok().and_then(|s| s.release.clone());
            if release.is_none() {
                match updater::fetch_latest_release(Some(&hub_url)) {
                    Ok(r) => {
                        if let Ok(mut st) = me.inner.lock() {
                            st.release = Some(r.clone());
                        }
                        release = Some(r);
                    }
                    Err(e) => {
                        let err = e.to_string();
                        me.log(format!("Update All failed: {}", err), "error");
                        me.emit("toast", json!({ "tone": "error", "message": err }));
                        return;
                    }
                }
            }
            let rel = release.unwrap();
            let work_dir = me.work_dir();
            let mut updated = 0usize;
            let mut failed = 0usize;
            let mut blocked = None;
            let mut blocked_dirs = Vec::new();
            for inst in installs {
                let b = runners::inspect_install(&inst.runner_dir);
                let installed = b.version.is_some()
                    || inst.runner_dir.join("xinput1_4.dll").is_file()
                    || inst.runner_dir.join("xinput1_4.dll.off").is_file()
                    || inst.runner_dir.join("vise_kelvaroq_hook.dll").is_file();
                if !installed {
                    continue;
                }
                let plan = updater::plan_update(&inst, &b, &rel);
                if !plan.needs_update {
                    continue;
                }
                let cb_me = me.clone();
                let cb = move |line: &str| cb_me.log(line, "info");
                match updater::perform_update(&inst, &rel, &work_dir, false, Some(&cb)) {
                    Ok(r) if r.ok => updated += 1,
                    Ok(r) => {
                        failed += 1;
                        me.log(
                            format!("{}: {}", inst.label, r.error.unwrap_or_default()),
                            "error",
                        );
                    }
                    Err(e) => {
                        failed += 1;
                        me.log(format!("{}: {}", inst.label, e), "error");
                        if e.is_antivirus() {
                            blocked_dirs.push(("Folder", inst.runner_dir.clone()));
                            blocked.get_or_insert(e);
                        }
                    }
                }
            }
            if updated > 0 && failed == 0 {
                let msg = format!("Updated {} installation(s) to VISE {}.", updated, rel.version);
                me.log(&msg, "success");
                me.emit(
                    "toast",
                    json!({
                        "tone": "success",
                        "message": msg,
                        "key": "toast.update_all_done",
                        "vars": { "count": updated, "version": rel.version }
                    }),
                );
            } else if failed > 0 {
                let msg = format!("Updated {}, {} failed. Check Activity for details.", updated, failed);
                me.log(&msg, "warn");
                me.emit(
                    "toast",
                    json!({
                        "tone": "warn",
                        "message": msg,
                        "key": "toast.update_all_partial",
                        "vars": { "updated": updated, "failed": failed }
                    }),
                );
            } else {
                let msg = format!("All installations are already on VISE {}.", rel.version);
                me.log(&msg, "info");
                me.emit(
                    "toast",
                    json!({
                        "tone": "info",
                        "message": msg,
                        "key": "toast.update_all_current",
                        "vars": { "version": rel.version }
                    }),
                );
            }
            if let Some(e) = blocked {
                me.show_antivirus_help(&e, blocked_dirs, json!(["update_all_runners"]));
            }
        });
        json!({ "ok": true, "started": true })
    }

    pub fn uninstall_runner(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let mut running = updater::find_running_runner_processes(&install.runner_dir);
        if running.is_empty() && updater::is_script_hook_install(&install).is_some() {
            if let Some(ref ld) = install.launcher_dir {
                running = updater::find_running_runner_processes(ld);
            }
        }
        if !running.is_empty() {
            let msg = format!(
                "Close running runner ({}) before uninstalling VISE.",
                running.join(", ")
            );
            self.log(&msg, "warn");
            return json!({ "ok": false, "error": msg });
        }
        let (title, _) = clean_runner_title(&install.label);
        self.run_bg("Uninstalling VISE", "busy.uninstalling", json!({}), move |me| {
            let work_dir = me.work_dir();
            match updater::uninstall_vise(&install.runner_dir, &work_dir) {
                Ok(_) => {
                    let msg = format!("Uninstalled VISE from {} (mods & config preserved).", title);
                    me.log(&msg, "success");
                    me.emit(
                        "toast",
                        json!({
                            "tone": "success",
                            "message": msg,
                            "key": "toast.uninstalled",
                            "vars": { "name": title }
                        }),
                    );
                }
                Err(e) => {
                    let err = e.to_string();
                    me.log(format!("Uninstall failed: {}", err), "error");
                    me.emit("toast", json!({ "tone": "error", "message": err }));
                }
            }
        });
        json!({ "ok": true, "started": true })
    }

    pub fn dismiss_manager_update(&self) -> Value {
        if let Ok(mut st) = self.inner.lock() {
            st.manager_dismissed = true;
        }
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn apply_manager_update(&self) -> Value {
        let Some(mrel) = self.inner.lock().ok().and_then(|s| s.manager_release.clone()) else {
            return json!({ "ok": false, "error": "No Manager update available." });
        };
        let ver = mrel.version.clone();
        self.run_bg(format!("Updating VISE Manager to v{}", ver), "busy.updating_manager", json!({ "version": ver }), move |me| {
            let work_dir = me.work_dir();
            match self_update::stage_manager_update(&mrel, &work_dir) {
                Ok(staged) => {
                    me.log(format!("Staged VISE Manager v{}. Relaunching...", ver), "success");
                    if let Err(e) = self_update::launch_self_update_helper(&staged) {
                        let err = e.to_string();
                        me.log(format!("Manager update launch failed: {}", err), "error");
                        me.emit("toast", json!({ "tone": "error", "message": err }));
                        return;
                    }
                    if let Some(app) = me.inner.lock().ok().and_then(|s| s.app_handle.clone()) {
                        app.exit(0);
                    }
                    std::thread::sleep(std::time::Duration::from_millis(500));
                    std::process::exit(0);
                }
                Err(e) => {
                    let err = e.to_string();
                    me.log(format!("Manager update failed: {}", err), "error");
                    if e.is_antivirus() {
                        let exe = self_update::installed_exe().map(|p| ("File", p));
                        me.show_antivirus_help(&e, exe.into_iter().collect(), json!(["apply_manager_update"]));
                    } else {
                        me.emit("toast", json!({ "tone": "error", "message": err }));
                    }
                }
            }
        });
        json!({ "ok": true, "started": true })
    }

    // -----------------------------------------------------------------------
    // Proxy & Mods
    // -----------------------------------------------------------------------

    pub fn set_proxy_enabled(&self, enabled: bool, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::set_proxy_enabled(&install.runner_dir, enabled) {
            Ok(active) => {
                let (title, _) = clean_runner_title(&install.label);
                self.log(
                    format!(
                        "VISE proxy {} for {}.",
                        if active { "enabled" } else { "disabled" },
                        title
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({ "ok": true, "enabled": active, "state": state })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn get_mods(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": true, "plugins": [], "scripts": [], "assets": [], "runner_dir": "" });
        };
        let plugins: Vec<Value> = mods::list_plugins(&install.runner_dir)
            .into_iter()
            .map(|p| {
                json!({
                    "name": p.name,
                    "kind": "plugin",
                    "is_core": is_core_plugin_name(&p.name),
                    "enabled": p.enabled,
                    "size": p.size,
                    "size_label": format_size(p.size),
                    "path": p.path.to_string_lossy(),
                })
            })
            .collect();
        let scripts: Vec<Value> = mods::list_scripts(&install.runner_dir)
            .into_iter()
            .map(|s| {
                json!({
                    "name": s.name,
                    "kind": "script",
                    "enabled": s.enabled,
                    "size": s.size,
                    "size_label": format_size(s.size),
                    "path": s.path.to_string_lossy(),
                    "relative": s.relative,
                })
            })
            .collect();
        let assets: Vec<Value> = mods::list_assets(&install.runner_dir)
            .into_iter()
            .map(|a| {
                let mut obj = Map::new();
                obj.insert("name".into(), json!(a.name));
                obj.insert("kind".into(), json!("asset"));
                obj.insert("category".into(), json!(a.category));
                obj.insert("enabled".into(), json!(a.enabled));
                obj.insert("size".into(), json!(a.size));
                obj.insert("size_label".into(), json!(format_size(a.size)));
                obj.insert("path".into(), json!(a.path.to_string_lossy()));
                obj.insert("relative".into(), json!(a.relative));
                obj.insert("detail".into(), json!(a.detail));
                obj.insert("toggleable".into(), json!(a.toggleable));
                if a.category == "package" {
                    let contents = mods::inspect_package_contents(&a.path, a.enabled);
                    obj.insert("contents".into(), contents);
                }
                Value::Object(obj)
            })
            .collect();

        json!({
            "ok": true,
            "runner_id": install.id,
            "runner_dir": install.runner_dir.to_string_lossy(),
            "plugins": plugins,
            "scripts": scripts,
            "assets": assets,
        })
    }

    pub fn toggle_asset(
        &self,
        category: &str,
        relative: &str,
        enabled: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::toggle_asset(&install.runner_dir, category, relative, enabled) {
            Ok(item) => {
                self.log(
                    format!(
                        "{} {} {}.",
                        item.category,
                        item.name,
                        if item.enabled { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": item.enabled,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn toggle_asset_group(
        &self,
        items: &Value,
        enabled: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let Some(arr) = items.as_array() else {
            return json!({ "ok": false, "error": "No assets provided for group toggle." });
        };
        let mut pairs = Vec::with_capacity(arr.len());
        for raw in arr {
            if let Some(tuple) = raw.as_array() {
                if tuple.len() == 2 {
                    let c = tuple[0].as_str().unwrap_or_default().to_string();
                    let r = tuple[1].as_str().unwrap_or_default().to_string();
                    pairs.push((c, r));
                    continue;
                }
            }
            if let Some(obj) = raw.as_object() {
                if let (Some(c), Some(r)) = (
                    obj.get("category").and_then(Value::as_str),
                    obj.get("relative").and_then(Value::as_str),
                ) {
                    pairs.push((c.to_string(), r.to_string()));
                    continue;
                }
            }
            return json!({ "ok": false, "error": "Invalid asset item in group toggle." });
        }
        match mods::toggle_asset_group(&install.runner_dir, &pairs, enabled) {
            Ok(count) => {
                self.log(
                    format!(
                        "{} {} asset(s).",
                        if enabled { "Enabled" } else { "Disabled" },
                        count
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": enabled,
                    "count": count,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn toggle_package_subitem(
        &self,
        pkg_id: &str,
        sub_category: &str,
        sub_relative: &str,
        enabled: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::toggle_package_subitem(
            &install.runner_dir,
            pkg_id,
            sub_category,
            sub_relative,
            enabled,
        ) {
            Ok(sub) => {
                let is_on = sub.get("enabled").and_then(Value::as_bool).unwrap_or(enabled);
                self.log(
                    format!(
                        "Package {} {}/{} {}.",
                        pkg_id,
                        sub_category,
                        sub_relative,
                        if is_on { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": is_on,
                    "item": sub,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn toggle_plugin(&self, name: &str, enabled: bool, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::toggle_plugin(&install.runner_dir, name, enabled) {
            Ok(item) => {
                self.log(
                    format!(
                        "Plugin {} {}.",
                        item.name,
                        if item.enabled { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": item.enabled,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn toggle_script(&self, name: &str, enabled: bool, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::toggle_script(&install.runner_dir, name, enabled) {
            Ok(item) => {
                self.log(
                    format!(
                        "Script {} {}.",
                        item.name,
                        if item.enabled { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": item.enabled,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn install_mod_path(
        &self,
        source_path: &str,
        overwrite: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let src = Path::new(source_path);
        match mods::install_mod_file(&install.runner_dir, src, overwrite, None) {
            Ok((installed, skipped)) => {
                let skip_note = if skipped.is_empty() {
                    String::new()
                } else {
                    format!(" ({} non-runtime skipped)", skipped.len())
                };
                let fname = src
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or(source_path);
                self.log(
                    format!(
                        "Installed {} mod file(s) from {}{}.",
                        installed.len(),
                        fname,
                        skip_note
                    ),
                    "success",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "installed": installed,
                    "skipped_files": skipped,
                    "skipped_count": skipped.len(),
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn install_mod_upload(
        &self,
        filename: &str,
        content_b64: &str,
        overwrite: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let safe_name = Path::new(filename)
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("");
        if safe_name.is_empty() || safe_name == "." || safe_name == ".." {
            return json!({ "ok": false, "error": "Invalid dropped filename." });
        }
        let Ok(raw) = base64::engine::general_purpose::STANDARD.decode(content_b64) else {
            return json!({ "ok": false, "error": "Could not decode dropped file data." });
        };
        if raw.len() > MAX_UPLOAD_BYTES {
            return json!({ "ok": false, "error": "Dropped file exceeds 256 MB limit." });
        }
        let work_dir = self.work_dir();
        if let Err(e) = fs::create_dir_all(&work_dir) {
            return json!({
                "ok": false,
                "error": format!("Download folder '{}' is not accessible: {}", work_dir.display(), e)
            });
        }
        let tmp = match tempfile::Builder::new().prefix(".upload-").tempdir_in(&work_dir) {
            Ok(dir) => dir,
            Err(e) => {
                return json!({
                    "ok": false,
                    "error": format!("Download folder '{}' is not writable: {}", work_dir.display(), e)
                });
            }
        };
        let staged = tmp.path().join(safe_name);
        if let Err(e) = fs::write(&staged, &raw) {
            return json!({ "ok": false, "error": e.to_string() });
        }
        self.install_mod_path(&staged.to_string_lossy(), overwrite, Some(&install.id))
    }

    pub fn browse_and_install_mod(&self, runner_id: Option<&str>) -> Value {
        let Some(files) = rfd::FileDialog::new()
            .set_title(&self.t_text("dlg.install_mods"))
            .add_filter(
                &self.t_text("dlg.filter_vise_mods"),
                &[
                    "asi", "luau", "dgtex", "json", "zip", "vmod", "zft", "zdr", "ztd", "zcd",
                    "zdd", "zbn", "zmap", "ztyp", "zmt",
                ],
            )
            .add_filter(&self.t_text("dlg.filter_all"), &["*"])
            .pick_files()
        else {
            return json!({ "ok": false, "cancelled": true });
        };
        let mut all_installed: Vec<Value> = Vec::new();
        let mut all_skipped: Vec<Value> = Vec::new();
        let mut errors: Vec<String> = Vec::new();
        for p in files {
            let res = self.install_mod_path(&p.to_string_lossy(), true, runner_id);
            if res.get("ok").and_then(Value::as_bool).unwrap_or(false) {
                if let Some(a) = res.get("installed").and_then(Value::as_array) {
                    all_installed.extend(a.iter().cloned());
                }
                if let Some(a) = res.get("skipped_files").and_then(Value::as_array) {
                    all_skipped.extend(a.iter().cloned());
                }
            } else {
                let name = p
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or("file");
                let err = res
                    .get("error")
                    .and_then(Value::as_str)
                    .unwrap_or("Install failed");
                errors.push(format!("{}: {}", name, err));
            }
        }
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({
            "ok": errors.is_empty(),
            "installed": all_installed,
            "skipped_files": all_skipped,
            "skipped_count": all_skipped.len(),
            "errors": errors,
            "mods": self.get_mods(runner_id),
            "state": state,
        })
    }

    // -----------------------------------------------------------------------
    // Deep Links & VISE Mod Hub (vise.website)
    // -----------------------------------------------------------------------

    pub fn take_startup_slug(&self) -> Value {
        let mut st = self.inner.lock().unwrap();
        st.ui_ready = true;
        let slug = st.startup_slug.take();
        json!({ "slug": slug })
    }

    pub fn handle_deep_link(&self, slug: &str) {
        let Ok(clean) = hub::validate_slug(slug) else {
            return;
        };
        let ready = {
            let mut st = self.inner.lock().unwrap();
            if !st.ui_ready {
                st.startup_slug = Some(clean.clone());
            }
            st.ui_ready
        };
        self.focus_window();
        if ready {
            self.emit("deep_link", json!({ "slug": clean }));
        }
    }

    pub fn register_protocol(&self) -> Value {
        match protocol::register_vise_protocol(None) {
            Ok(_) => {
                let state = self.get_state();
                self.emit("state", state);
                json!({ "ok": true })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn create_shortcut(&self, place: &str) -> Value {
        let Some(place) = ShortcutPlace::parse(place) else {
            return json!({ "ok": false, "error": "Unknown shortcut location." });
        };
        match shortcuts::create_shortcut(place) {
            Ok(_) => json!({ "ok": true, "state": self.get_state() }),
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn get_hub_mod(&self, slug: &str) -> Value {
        let hub_url = self.hub_url();
        let mut item = match hub::fetch_hub_mod(&hub_url, slug) {
            Ok(v) => v,
            Err(e) => return json!({ "ok": false, "error": e.to_string() }),
        };
        let ledger = self
            .get_install(None)
            .map(|r| hub::load_installed_hub_mods(&r.runner_dir))
            .unwrap_or_default();
        let record = ledger.get(slug);
        if let Some(obj) = item.as_object_mut() {
            obj.insert("installed".into(), json!(record.is_some()));
            let has_upd = record.map(|rec| hub::changed(rec, &Value::Object(obj.clone()))).unwrap_or(false);
            obj.insert("update_available".into(), json!(has_upd));
        }
        json!({ "ok": true, "item": item })
    }

    pub fn check_hub_updates(&self) -> Value {
        let hub_url = self.hub_url();
        let ledger = self
            .get_install(None)
            .map(|r| hub::load_installed_hub_mods(&r.runner_dir))
            .unwrap_or_default();
        let installed_list: Vec<Value> = ledger
            .values()
            .filter_map(|v| serde_json::to_value(v).ok())
            .collect();
        match hub::check_updates_for_ledger(&hub_url, &ledger) {
            Ok(updates) => json!({ "ok": true, "updates": updates, "installed": installed_list }),
            Err(e) => json!({
                "ok": false,
                "installed": installed_list,
                "error": e.to_string(),
            }),
        }
    }

    pub fn uninstall_hub_mod(&self, slug: &str, runner_id: Option<&str>) -> Value {
        let Some(runner) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "Select an installation first." });
        };
        if let Some(rid) = runner_id.filter(|s| !s.is_empty()) {
            if runner.id != rid {
                return json!({ "ok": false, "error": "Select an installation first." });
            }
        }
        match hub::uninstall_hub_mod(&runner.runner_dir, slug) {
            Ok(_) => {
                let state = self.get_state();
                self.emit("state", state);
                json!({ "ok": true })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn browse_hub_mods(
        &self,
        query: &str,
        category: &str,
        mod_type: &str,
        sort: &str,
        page: u32,
        limit: u32,
        runner_id: Option<&str>,
    ) -> Value {
        let hub_url = self.hub_url();
        let ledger = self
            .get_install(runner_id)
            .map(|r| hub::load_installed_hub_mods(&r.runner_dir))
            .unwrap_or_default();
        let mut catalog = match hub::fetch_hub_catalog(
            &hub_url, query, category, mod_type, sort, page, limit,
        ) {
            Ok(c) => c,
            Err(e) => {
                return json!({
                    "ok": false,
                    "hub_url": hub_url,
                    "error": e.to_string(),
                    "items": [],
                    "page": 1,
                    "pages": 1,
                    "total": 0,
                });
            }
        };
        if let Some(items) = catalog.get_mut("items").and_then(Value::as_array_mut) {
            for item in items.iter_mut() {
                let slug = item
                    .get("slug")
                    .and_then(Value::as_str)
                    .unwrap_or("")
                    .to_string();
                let record = ledger.get(&slug);
                let has_upd = record.map(|r| hub::changed(r, item)).unwrap_or(false);
                if let Some(obj) = item.as_object_mut() {
                    obj.insert("installed".into(), json!(record.is_some()));
                    obj.insert("update_available".into(), json!(has_upd));
                }
            }
        }
        if let Some(obj) = catalog.as_object_mut() {
            obj.insert("ok".into(), json!(true));
        }
        catalog
    }

    fn retain_hub_download(
        work_dir: &Path,
        staged: &Path,
        slug: &str,
        version: &str,
        file_name: &str,
    ) -> Result<PathBuf, String> {
        let mods_archive_dir = work_dir.join("mods");
        fs::create_dir_all(&mods_archive_dir).map_err(|e| {
            format!(
                "Could not create mod downloads folder '{}': {}",
                mods_archive_dir.display(),
                e
            )
        })?;
        let archive_name =
            hub::kept_archive_filename(slug, version, file_name).map_err(|e| e.to_string())?;
        let dest = mods_archive_dir.join(&archive_name);
        let mut src = fs::File::open(staged).map_err(|e| {
            format!(
                "Could not read staged mod file '{}': {}",
                staged.display(),
                e
            )
        })?;
        let mut tmp_file = tempfile::Builder::new()
            .prefix(".retain-")
            .tempfile_in(&mods_archive_dir)
            .map_err(|e| {
                format!(
                    "Could not stage downloaded mod file in '{}': {}",
                    mods_archive_dir.display(),
                    e
                )
            })?;
        std::io::copy(&mut src, &mut tmp_file).map_err(|e| {
            format!(
                "Could not save downloaded mod file to '{}': {}",
                dest.display(),
                e
            )
        })?;
        tmp_file.as_file().sync_all().map_err(|e| {
            format!(
                "Could not flush downloaded mod file to '{}': {}",
                dest.display(),
                e
            )
        })?;
        tmp_file.persist(&dest).map_err(|e| {
            format!(
                "Could not replace downloaded mod file '{}': {}",
                dest.display(),
                e.error
            )
        })?;
        Ok(dest)
    }

    fn install_hub_item(
        install: &RunnerInstall,
        base: &str,
        slug: &str,
        download_url: &str,
        expected_sha256: &str,
        file_name: &str,
        work_dir: &Path,
        keep_archive: bool,
    ) -> Result<HubInstallOutcome, String> {
        let item = hub::fetch_hub_mod(base, slug).map_err(|e| e.to_string())?;
        let item_dl = item
            .get("download_url")
            .and_then(Value::as_str)
            .unwrap_or("");
        let item_fn = item
            .get("file_name")
            .and_then(Value::as_str)
            .unwrap_or("");
        let item_sha = item
            .get("sha256")
            .and_then(Value::as_str)
            .unwrap_or("");
        if (!download_url.is_empty() && download_url != item_dl)
            || (!file_name.is_empty() && file_name != item_fn)
            || (!expected_sha256.is_empty()
                && !item_sha.is_empty()
                && !expected_sha256.eq_ignore_ascii_case(item_sha))
        {
            return Err("Mod details changed. Refresh the Hub and try again.".into());
        }
        fs::create_dir_all(work_dir).map_err(|e| {
            format!(
                "Download folder '{}' is not accessible: {}",
                work_dir.display(),
                e
            )
        })?;
        let tmp = tempfile::Builder::new()
            .prefix(".hub-staging-")
            .tempdir_in(work_dir)
            .map_err(|e| {
                format!(
                    "Download folder '{}' is not writable: {}",
                    work_dir.display(),
                    e
                )
            })?;
        let staged = tmp.path().join("package");
        let pin_sha = if !item_sha.is_empty() {
            item_sha
        } else {
            expected_sha256
        };
        hub::download_and_verify_mod(
            item_dl,
            (!pin_sha.is_empty()).then_some(pin_sha),
            &staged,
            hub::MAX_HUB_MOD_BYTES,
            300,
        )
        .map_err(|e| e.to_string())?;
        let record = hub::install_hub_package(&install.runner_dir, &item, &staged)
            .map_err(|e| e.to_string())?;
        let (saved_path, retention_warning) = if keep_archive {
            match Self::retain_hub_download(work_dir, &staged, &record.slug, &record.version, item_fn) {
                Ok(path) => (Some(path), None),
                Err(warn) => (None, Some(warn)),
            }
        } else {
            (None, None)
        };
        Ok(HubInstallOutcome {
            record,
            saved_path,
            retention_warning,
        })
    }

    pub fn install_hub_mod(
        &self,
        slug: String,
        download_url: String,
        expected_sha256: String,
        file_name: String,
        runner_id: Option<String>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id.as_deref()) else {
            return json!({ "ok": false, "error": "Select a GTA VI installation first." });
        };
        if let Some(rid) = runner_id.as_deref().filter(|s| !s.is_empty()) {
            if install.id != rid {
                return json!({ "ok": false, "error": "Select a GTA VI installation first." });
            }
        }
        let slug_ret = slug.clone();
        self.run_bg(format!("Installing {}", slug), "busy.installing_mod", json!({ "name": slug }), move |me| {
            let base = me.hub_url();
            let work_dir = me.work_dir();
            let keep_archive = me.keep_downloaded_mods();
            let res = Self::install_hub_item(
                &install,
                &base,
                &slug,
                &download_url,
                &expected_sha256,
                &file_name,
                &work_dir,
                keep_archive,
            );

            match res {
                Ok(outcome) => {
                    let record = outcome.record;
                    let fc = record.files.len();
                    let sc = record.skipped_files.len();
                    let unit = if fc == 1 { "file" } else { "files" };
                    let detail = if sc > 0 {
                        format!("{} {}, {} skipped", fc, unit, sc)
                    } else {
                        format!("{} {}", fc, unit)
                    };
                    let msg = format!("Installed {} ({})", record.title, detail);
                    me.log(&msg, "success");
                    if let Some(ref saved_file) = outcome.saved_path {
                        me.log(format!("Saved downloaded mod file to {}", saved_file.display()), "info");
                    }
                    me.emit(
                        "toast",
                        json!({
                            "tone": "success",
                            "message": msg,
                            "key": "toast.hub_installed",
                            "vars": { "name": record.title, "count": fc, "skipped": sc }
                        }),
                    );
                    if let Some(ref warn) = outcome.retention_warning {
                        let warn_msg = format!(
                            "Installed {}, but could not keep downloaded mod file: {}",
                            record.title, warn
                        );
                        me.log(&warn_msg, "warn");
                        me.emit("toast", json!({ "tone": "warn", "message": warn_msg }));
                    }
                    let mut rec_val = serde_json::to_value(&record).unwrap_or_else(|_| json!({ "slug": slug }));
                    if let (Some(warn), Some(obj)) = (outcome.retention_warning.as_ref(), rec_val.as_object_mut()) {
                        obj.insert("retention_warning".into(), json!(warn));
                    }
                    me.emit("hub_installed", rec_val);
                }
                Err(err) => {
                    me.log(format!("Failed to install {}: {}", slug, err), "error");
                    me.emit("toast", json!({ "tone": "error", "message": err }));
                    me.emit("hub_install_failed", json!({ "slug": slug, "error": err }));
                }
            }
        });
        json!({ "ok": true, "started": true, "slug": slug_ret })
    }

    // -----------------------------------------------------------------------
    // Presets, Config, Preferences, Logs & Support Bundle
    // -----------------------------------------------------------------------

    pub fn get_presets(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": true, "presets": [], "conflicts": [], "mods_dir": "" });
        };
        let mods_root = install.runner_dir.join("mods");
        let items = presets::list_presets(&install.runner_dir).unwrap_or_default();
        let conflicts = presets::detect_enabled_conflicts(&install.runner_dir).unwrap_or_default();
        json!({
            "ok": true,
            "runner_id": install.id,
            "mods_dir": mods_root.to_string_lossy(),
            "presets": items.into_iter().map(|p| json!({
                "id": p.id,
                "title": p.title,
                "description": p.description,
                "group": p.group,
                "enabled": p.enabled,
                "default_enabled": p.default_enabled,
                "patch_count": p.patches.len(),
                "patches": p.patches,
                "missing_patches": p.missing_patches,
                "relative_dir": p.relative_dir,
            })).collect::<Vec<_>>(),
            "conflicts": conflicts,
        })
    }

    pub fn toggle_preset(&self, preset_id: &str, enabled: bool, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match presets::toggle_preset(&install.runner_dir, preset_id, enabled) {
            Ok(_) => {
                self.log(
                    format!(
                        "Preset {} {}.",
                        preset_id,
                        if enabled { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "data": self.get_presets(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn get_config(&self, runner_id: Option<&str>) -> Value {
        let fields = guided_ini_fields();
        let Some(install) = self.get_install(runner_id) else {
            return json!({
                "ok": true,
                "has_runner": false,
                "path": "",
                "exists": false,
                "raw": "",
                "fields": fields,
                "values": {},
            });
        };
        let ini_path = install.runner_dir.join("vise.ini");
        let exists = ini_path.is_file();
        let raw = if exists {
            match fs::read_to_string(&ini_path) {
                Ok(s) => s,
                Err(e) => return json!({ "ok": false, "error": e.to_string() }),
            }
        } else {
            String::new()
        };
        let doc = ini_edit::IniDocument::parse(&raw);
        let mut values = Map::new();
        if let Some(arr) = fields.as_array() {
            for f in arr {
                let sec = f.get("section").and_then(Value::as_str).unwrap_or("vise");
                let key = f.get("key").and_then(Value::as_str).unwrap_or("");
                let def = f.get("default").and_then(Value::as_str).unwrap_or("");
                let val = doc.get(sec, key).unwrap_or_else(|| def.to_string());
                values.insert(format!("{}.{}", sec, key), Value::String(val));
            }
        }
        json!({
            "ok": true,
            "has_runner": true,
            "runner_id": install.id,
            "path": ini_path.to_string_lossy(),
            "exists": exists,
            "raw": raw.trim_start_matches('\u{FEFF}'),
            "fields": fields,
            "values": values,
        })
    }

    pub fn save_config_guided(&self, values: &Value, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let Some(map) = values.as_object() else {
            return json!({ "ok": false, "error": "Invalid config values." });
        };
        let ini_path = install.runner_dir.join("vise.ini");
        let raw = if ini_path.is_file() {
            fs::read_to_string(&ini_path).unwrap_or_default()
        } else {
            String::new()
        };
        let mut doc = ini_edit::IniDocument::parse(&raw);
        let fields = guided_ini_fields();
        if let Some(arr) = fields.as_array() {
            for f in arr {
                let sec = f.get("section").and_then(Value::as_str).unwrap_or("vise");
                let key = f.get("key").and_then(Value::as_str).unwrap_or("");
                let def = f.get("default").and_then(Value::as_str).unwrap_or("");
                let kind = f.get("kind").and_then(Value::as_str).unwrap_or("");
                let compound = format!("{}.{}", sec, key);
                let Some(val) = map.get(&compound) else {
                    continue;
                };
                let str_val = if kind == "bool" {
                    let b = match val {
                        Value::Bool(b) => *b,
                        Value::String(s) => !matches!(
                            s.trim().to_ascii_lowercase().as_str(),
                            "" | "false" | "0" | "no" | "off"
                        ),
                        Value::Number(n) => n.as_i64().unwrap_or(0) != 0,
                        _ => false,
                    };
                    if b { "true".to_string() } else { "false".to_string() }
                } else {
                    match val {
                        Value::String(s) => s.trim().to_string(),
                        other => other.to_string(),
                    }
                };
                let existing = doc.get(sec, key);
                if existing.is_none() && str_val == def {
                    continue;
                }
                if existing.as_deref() != Some(str_val.as_str()) {
                    if let Err(e) = doc.set(sec, key, &str_val) {
                        return json!({ "ok": false, "error": e.to_string() });
                    }
                }
            }
        }
        if let Err(e) = doc.save(&ini_path) {
            return json!({ "ok": false, "error": e.to_string() });
        }
        let (title, _) = clean_runner_title(&install.label);
        self.log(format!("Saved vise.ini for {}.", title), "success");
        json!({ "ok": true, "config": self.get_config(Some(&install.id)) })
    }

    pub fn save_config_raw(&self, raw_text: &str, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let ini_path = install.runner_dir.join("vise.ini");
        let existing = if ini_path.is_file() {
            fs::read_to_string(&ini_path).unwrap_or_default()
        } else {
            String::new()
        };
        let prefix = if existing.starts_with('\u{FEFF}') && !raw_text.starts_with('\u{FEFF}') {
            "\u{FEFF}"
        } else {
            ""
        };
        let full = format!("{}{}", prefix, raw_text);
        let doc = ini_edit::IniDocument::parse(&full);
        if let Err(e) = doc.save(&ini_path) {
            return json!({ "ok": false, "error": e.to_string() });
        }
        let (title, _) = clean_runner_title(&install.label);
        self.log(format!("Saved raw vise.ini for {}.", title), "success");
        json!({ "ok": true, "config": self.get_config(Some(&install.id)) })
    }

    pub fn get_i18n(&self) -> Value {
        let st = self.inner.lock().unwrap();
        let mut payload = st
            .i18n_catalog
            .serialize_bundle(&st.settings.language, &st.system_locales);
        if let Some(obj) = payload.as_object_mut() {
            obj.insert("ok".into(), Value::Bool(true));
        }
        payload
    }

    pub fn reload_locales(&self) -> Value {
        let (env, system_locales) = {
            let st = self.inner.lock().unwrap();
            (st.env.clone(), i18n::detect_system_locales(st.env.as_ref()))
        };
        let catalog = i18n::load_locale_catalog(env.as_ref(), None);
        let mut i18n_payload = {
            let mut st = self.inner.lock().unwrap();
            st.i18n_catalog = catalog;
            st.system_locales = system_locales;
            st.i18n_catalog
                .serialize_bundle(&st.settings.language, &st.system_locales)
        };
        if let Some(obj) = i18n_payload.as_object_mut() {
            obj.insert("ok".into(), Value::Bool(true));
        }
        self.emit("i18n", i18n_payload.clone());
        let state = self.get_state();
        if let Some(obj) = i18n_payload.as_object_mut() {
            obj.insert("state".into(), state);
        }
        i18n_payload
    }

    pub fn open_locales_folder(&self) -> Value {
        let dir = {
            let st = self.inner.lock().unwrap();
            i18n::manager_locales_dir(st.env.as_ref())
        };
        if let Err(e) = fs::create_dir_all(&dir) {
            return json!({ "ok": false, "error": e.to_string() });
        }
        self.open_path(Some(&dir.to_string_lossy()))
    }

    pub fn update_preferences(&self, prefs: &Value) -> Value {
        let Some(map) = prefs.as_object() else {
            return json!({ "ok": false, "error": "Invalid preferences." });
        };
        let validated_download_dir = if let Some(dl_dir) = map.get("download_dir").and_then(Value::as_str) {
            if dl_dir.trim().is_empty() {
                Some(String::new())
            } else {
                let valid = match settings::validate_download_dir(Path::new(dl_dir)) {
                    Ok(p) => p,
                    Err(e) => return json!({ "ok": false, "error": e.to_string() }),
                };
                if let Err(msg) = self.check_download_dir_not_runner(&valid) {
                    return json!({ "ok": false, "error": msg });
                }
                Some(valid.to_string_lossy().into_owned())
            }
        } else {
            None
        };
        let mut language_changed = false;
        {
            let mut st = self.inner.lock().unwrap();
            let mut next_settings = st.settings.clone();
            if let Some(theme) = map.get("theme").and_then(Value::as_str) {
                next_settings.theme = settings::normalize_theme(theme);
            }
            if let Some(lang) = map.get("language").and_then(Value::as_str) {
                let next = settings::normalize_language(lang);
                if next != next_settings.language {
                    next_settings.language = next;
                    language_changed = true;
                }
            }
            if let Some(auto) = map.get("auto_check_updates").and_then(Value::as_bool) {
                next_settings.auto_check_updates = auto;
            }
            if let Some(keep) = map.get("keep_downloaded_mods").and_then(Value::as_bool) {
                next_settings.keep_downloaded_mods = keep;
            }
            if let Some(dl) = validated_download_dir {
                next_settings.download_dir = dl;
            }
            if let Some(hurl) = map.get("hub_url").and_then(Value::as_str) {
                match hub::normalize_hub_url(hurl) {
                    Ok(clean) => next_settings.hub_url = clean,
                    Err(e) => return json!({ "ok": false, "error": e.to_string() }),
                }
            }
            if let Err(e) = settings::save_settings(
                &next_settings,
                st.settings_path.as_deref(),
                st.env.as_ref(),
            ) {
                return json!({ "ok": false, "error": e.to_string() });
            }
            st.settings = next_settings;
        }
        let i18n_bundle = if language_changed {
            let bundle = self.get_i18n();
            self.emit("i18n", bundle.clone());
            Some(bundle)
        } else {
            None
        };
        let state = self.get_state();
        self.emit("state", state.clone());
        let mut resp = json!({ "ok": true, "state": state });
        if let Some(bundle) = i18n_bundle {
            resp["i18n"] = bundle;
        }
        resp
    }

    pub fn open_settings_folder(&self) -> Value {
        let dir = {
            let st = self.inner.lock().unwrap();
            st.settings_path
                .clone()
                .unwrap_or_else(|| settings::default_settings_path(st.env.as_ref()))
                .parent()
                .map(Path::to_path_buf)
                .unwrap_or_else(|| PathBuf::from("."))
        };
        let _ = fs::create_dir_all(&dir);
        self.open_path(Some(&dir.to_string_lossy()))
    }

    pub fn get_logs(&self, runner_id: Option<&str>, max_lines: usize) -> Value {
        let empty_summary = json!({
            "total": 0, "ERROR": 0, "WARN": 0, "INFO": 0, "DEBUG": 0, "TRACE": 0, "OTHER": 0
        });
        let Some(install) = self.get_install(runner_id) else {
            return json!({
                "ok": true, "exists": false, "path": "", "lines": [], "summary": empty_summary
            });
        };
        let log_path = install.runner_dir.join("vise.log");
        if !log_path.is_file() {
            return json!({
                "ok": true,
                "runner_id": install.id,
                "exists": false,
                "path": log_path.to_string_lossy(),
                "lines": [],
                "summary": empty_summary,
            });
        }
        let parsed = match log_tail::read_log_tail(&log_path, max_lines) {
            Ok(v) => v,
            Err(e) => return json!({ "ok": false, "error": e.to_string() }),
        };
        let summary = log_tail::summarize_log(&parsed);
        json!({
            "ok": true,
            "runner_id": install.id,
            "exists": true,
            "path": log_path.to_string_lossy(),
            "lines": parsed,
            "summary": summary,
        })
    }

    pub fn export_support_bundle(
        &self,
        dest_path: Option<&str>,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let target = match dest_path.filter(|s| !s.trim().is_empty()) {
            Some(p) => PathBuf::from(p),
            None => {
                let default_name = bundle::default_report_name(&install.runner_dir);
                let mut dlg = rfd::FileDialog::new()
                    .set_title(&self.t_text("dlg.export_bundle"))
                    .set_file_name(&default_name)
                    .add_filter(&self.t_text("dlg.filter_zip"), &["zip"]);
                if let Ok(st) = self.inner.lock() {
                    if !st.settings.export_dir.is_empty() {
                        let d = PathBuf::from(&st.settings.export_dir);
                        if d.is_dir() {
                            dlg = dlg.set_directory(d);
                        }
                    }
                }
                let Some(chosen) = dlg.save_file() else {
                    return json!({ "ok": false, "cancelled": true });
                };
                chosen
            }
        };
        let (title, _) = clean_runner_title(&install.label);
        match bundle::export_support_bundle(&install.runner_dir, &target, APP_VERSION, &title) {
            Ok(info) => {
                let exported_path = info
                    .get("path")
                    .and_then(Value::as_str)
                    .map(PathBuf::from)
                    .unwrap_or(target);
                if let Some(parent) = exported_path.parent() {
                    if let Ok(mut st) = self.inner.lock() {
                        st.settings.export_dir = parent.to_string_lossy().to_string();
                    }
                    self.save_settings();
                }
                let fname = exported_path
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or("support-bundle.zip")
                    .to_string();
                self.log(format!("Exported sanitized support bundle: {}", fname), "success");
                json!({ "ok": true, "path": exported_path.to_string_lossy(), "filename": fname })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn clear_activity(&self) -> Value {
        if let Ok(mut st) = self.inner.lock() {
            st.activity.clear();
        }
        json!({ "ok": true })
    }

    // -----------------------------------------------------------------------
    // Unified IPC Dispatcher (matches every callApi(...) in web/app.js)
    // -----------------------------------------------------------------------

    fn library_call(&self, method: &str, args: &[Value], runner_index: usize) -> Value {
        let _lock = self.library_lock.lock().unwrap();
        let call = || -> ViseResult<Value> {
            let arg = |idx: usize| args.get(idx).and_then(Value::as_str).unwrap_or_default();
            let flag = |idx: usize| args.get(idx).and_then(Value::as_bool).unwrap_or(false);
            let (env, mut installs, active) = {
                let st = self.inner.lock().unwrap();
                (st.env.clone(), st.installs.clone(), st.active_id.clone())
            };
            for install in &mut installs {
                install.label = clean_runner_title(&install.label).0;
            }
            let active = active.or_else(|| installs.first().map(|i| i.id.clone()));
            let base = settings::default_settings_path(env.as_ref()).parent().unwrap().to_owned();
            let vault = saves::Vault { base };
            let id = arg(0);
            match method {
                "get_all_saves" => {
                    saves::add_standalone(&mut installs, env.as_ref());
                    return Ok(vault.all_saves(&installs, active.as_deref(), env.as_ref()));
                }
                "rename_snapshot" => { vault.rename(id, arg(1))?; return Ok(json!({})); }
                "delete_snapshot" => {
                    vault.delete(id, args.get(1).and_then(Value::as_str))?;
                    return Ok(json!({}));
                }
                "import_saves_zip_to_vault" => return Ok(json!({"snapshot_id":vault.import_zip(Path::new(id),arg(1))?})),
                "export_saves_zip" if !id.is_empty() && id != "live" && arg(2).is_empty() => {
                    vault.export(id,Path::new(arg(1)))?;
                    return Ok(json!({}));
                }
                "get_saves" | "backup_saves" | "restore_snapshot" | "copy_saves" | "export_saves_zip"
                | "import_saves_zip" | "backup_saves_named" | "restore_snapshot_to" | "copy_saves_between"
                | "delete_live_save_slot" | "delete_live_saves" => saves::add_standalone(&mut installs,env.as_ref()),
                _ => {}
            }
            let resolve = |key: &str| {
                installs.iter().find(|i| i.id == key)
                    .ok_or_else(|| ViseError::runner("Select an available installation."))
            };
            let explicit = matches!(method, "backup_saves_named" | "restore_snapshot_to" | "copy_saves_between"
                | "delete_live_saves" | "delete_live_save_slot");
            let key = arg(runner_index);
            let install = resolve(if !explicit && key.is_empty() { active.as_deref().unwrap_or("") } else { key })?;
            let store = saves::Saves { install, installs:&installs, vault:&vault, env:env.as_ref() };
            let profiles = || library::Library::new(&store);
            match method {
                "get_profiles" => profiles()?.list(),
                "capture_profile" => profiles()?.capture(id, flag(1), flag(2), arg(4), arg(5)),
                "rename_profile" | "duplicate_profile" => profiles()?.rename(id, arg(1), method == "duplicate_profile"),
                "delete_profile" => profiles()?.delete(id),
                "apply_profile" => profiles()?.apply(id),
                "export_profile" => profiles()?.export(id, Path::new(arg(1))),
                "import_profile" => profiles()?.import(Path::new(id)),
                "import_hub_collection" => {
                    let path = Path::new(id);
                    let slugs = library::collection(path)?;
                    // Bind confirmation to the exact list previewed in the UI.
                    if args.get(2) != Some(&json!(slugs)) { return Ok(json!({"slugs":slugs})); }
                    saves::guard(install)?;
                    let url = self.hub_url();
                    let work_dir = self.work_dir();
                    let keep_archive = self.keep_downloaded_mods();
                    let mut warnings = Vec::new();
                    for slug in &slugs {
                        let outcome = Self::install_hub_item(
                            install,
                            &url,
                            slug,
                            "",
                            "",
                            "",
                            &work_dir,
                            keep_archive,
                        )?;
                        if let Some(saved_file) = outcome.saved_path {
                            self.log(
                                format!("Saved downloaded mod file to {}", saved_file.display()),
                                "info",
                            );
                        }
                        if let Some(warn) = outcome.retention_warning {
                            let warn_msg = format!(
                                "Installed {}, but could not keep downloaded mod file: {}",
                                outcome.record.title, warn
                            );
                            self.log(&warn_msg, "warn");
                            warnings.push(warn_msg);
                        }
                    }
                    let title = path.file_stem().and_then(|s| s.to_str()).unwrap_or("Collection");
                    let mut profile = profiles()?.capture(title, false, false, "", "")?;
                    if !warnings.is_empty() {
                        if let Some(obj) = profile.as_object_mut() {
                            obj.insert("warnings".into(), json!(warnings));
                        }
                    }
                    Ok(profile)
                }
                "get_saves" => store.list_slots(),
                "backup_saves" => Ok(json!({"snapshot_id":store.backup(id)?})),
                "backup_saves_named" => Ok(json!({"snapshot_id":store.backup(arg(1))?})),
                "restore_snapshot" | "restore_snapshot_to" => Ok(json!({"safety_id":store.restore(id)?})),
                "delete_live_save_slot" => Ok(json!({"safety_id":store.delete_live(Some(arg(1)))?})),
                "delete_live_saves" => Ok(json!({"safety_id":store.delete_live(None)?})),
                "copy_saves" | "copy_saves_between" => {
                    let target = resolve(if method == "copy_saves" { id } else { arg(1) })?;
                    if target.id == install.id { return Err(ViseError::runner("Choose a different installation.")); }
                    let dst = saves::Saves { install:target, ..store };
                    Ok(json!({"safety_id":store.copy_to(&dst)?}))
                }
                "export_saves_zip" => { store.export_zip(id, Path::new(arg(1)), None)?; Ok(json!({})) }
                "import_saves_zip" => Ok(json!({"safety_id":store.import_zip(Path::new(id))?})),
                "set_launch_mode" => {
                    let mut st = self.inner.lock().unwrap();
                    let mut next = st.settings.clone();
                    if id == "auto" {
                        next.launch_mode.remove(&install.id);
                    } else if runners::launch_mode_options(&install.runner_dir).contains(&id) {
                        next.launch_mode.insert(install.id.clone(), id.into());
                    } else { return Err(ViseError::runner("Launch mode unavailable for this installation.")); }
                    settings::save_settings(&next, st.settings_path.as_deref(), env.as_ref())?;
                    st.settings = next;
                    Ok(json!({}))
                }
                _ => unreachable!(),
            }
        };
        match call() {
            Ok(mut v) => { v["ok"] = json!(true); v }
            Err(err) => json!({"ok":false,"error":err.to_string(),"error_code":err.kind}),
        }
    }

    fn library_dialog(&self, kind: &str, save: bool) -> Value {
        let dialog = rfd::FileDialog::new();
        let dialog = match kind {
            "saves" => dialog.add_filter(&self.t_text("dlg.filter_saves"), &["zip"]).set_file_name("saves.zip"),
            "collection" => dialog.add_filter(&self.t_text("dlg.filter_collection"), &["json"]),
            "linked" => dialog.add_filter(&self.t_text("dlg.filter_linked"), &["zip"]).set_file_name("profile.zip"),
            "profile" if save => dialog.add_filter(&self.t_text("dlg.filter_profile"), &["json"]).set_file_name("profile.json"),
            "profile" => dialog.add_filter(&self.t_text("dlg.filter_profile"), &["json", "zip"]),
            _ => return json!({"ok":false,"error":"Unknown file type."}),
        };
        match if save { dialog.save_file() } else { dialog.pick_file() } {
            Some(path) => json!({"ok":true,"path":path}),
            None => json!({"ok":false,"cancelled":true}),
        }
    }

    pub fn dispatch(&self, method: &str, args: &[Value]) -> Value {
        let str_arg = |idx: usize| -> Option<&str> {
            args.get(idx).and_then(Value::as_str)
        };
        let bool_arg = |idx: usize, default: bool| -> bool {
            args.get(idx).and_then(Value::as_bool).unwrap_or(default)
        };
        let u32_arg = |idx: usize, default: u32| -> u32 {
            args.get(idx)
                .and_then(Value::as_u64)
                .map(|n| n as u32)
                .unwrap_or(default)
        };

        match method {
            "window_minimize" => self.window_minimize(),
            "window_toggle_maximize" => self.window_toggle_maximize(),
            "window_close" => self.window_close(),
            "open_external_url" => self.open_external_url(str_arg(0).unwrap_or("")),
            "get_state" => self.get_state(),
            "refresh_runners" => self.refresh_runners(),
            "select_runner" => self.select_runner(str_arg(0).unwrap_or("")),
            "add_custom_runner_path" => self.add_custom_runner_path(str_arg(0).unwrap_or("")),
            "add_custom_runner_dialog" => self.add_custom_runner_dialog(),
            "ignore_runner" => self.ignore_runner(str_arg(0)),
            "restore_ignored_runner" => self.restore_ignored_runner(str_arg(0).unwrap_or_default()),
            "remove_custom_runner" => self.remove_custom_runner(str_arg(0)),
            "open_path" => self.open_path(str_arg(0)),
            "open_av_exclusions" => self.open_av_exclusions(),
            "reveal_file" => self.reveal_file(str_arg(0).unwrap_or("")),
            "set_game_dir" => self.set_game_dir(str_arg(0)),
            "set_download_dir" => self.set_download_dir(str_arg(0)),
            "open_download_folder" => self.open_download_folder(),
            "launch_runner" => self.launch_runner(str_arg(0)),
            "library_dialog" => self.library_dialog(str_arg(0).unwrap_or(""), bool_arg(1, false)),
            "get_profiles" | "get_saves" | "get_all_saves" | "backup_saves_named" | "rename_snapshot"
            | "copy_saves_between" | "delete_live_save_slot" | "delete_live_saves" | "import_saves_zip_to_vault"
                => self.library_call(method, args, 0),
            "delete_profile" | "apply_profile" | "import_profile" | "import_hub_collection"
            | "backup_saves" | "restore_snapshot" | "restore_snapshot_to" | "delete_snapshot" | "copy_saves"
            | "import_saves_zip" | "set_launch_mode" => self.library_call(method, args, 1),
            "rename_profile" | "duplicate_profile" | "export_profile" | "export_saves_zip"
                => self.library_call(method, args, 2),
            "capture_profile" => self.library_call(method, args, 3),
            "check_updates" => self.check_updates(),
            "update_runner" => self.update_runner(str_arg(0), bool_arg(1, false)),
            "update_all_runners" => self.update_all_runners(),
            "uninstall_runner" => self.uninstall_runner(str_arg(0)),
            "dismiss_manager_update" => self.dismiss_manager_update(),
            "apply_manager_update" => self.apply_manager_update(),
            "set_proxy_enabled" => self.set_proxy_enabled(bool_arg(0, true), str_arg(1)),
            "get_mods" => self.get_mods(str_arg(0)),
            "toggle_asset" => self.toggle_asset(
                str_arg(0).unwrap_or(""),
                str_arg(1).unwrap_or(""),
                bool_arg(2, true),
                str_arg(3),
            ),
            "toggle_asset_group" => self.toggle_asset_group(
                args.first().unwrap_or(&Value::Null),
                bool_arg(1, true),
                str_arg(2),
            ),
            "toggle_package_subitem" => self.toggle_package_subitem(
                str_arg(0).unwrap_or(""),
                str_arg(1).unwrap_or(""),
                str_arg(2).unwrap_or(""),
                bool_arg(3, true),
                str_arg(4),
            ),
            "toggle_plugin" => self.toggle_plugin(
                str_arg(0).unwrap_or(""),
                bool_arg(1, true),
                str_arg(2),
            ),
            "toggle_script" => self.toggle_script(
                str_arg(0).unwrap_or(""),
                bool_arg(1, true),
                str_arg(2),
            ),
            "install_mod_path" => self.install_mod_path(
                str_arg(0).unwrap_or(""),
                bool_arg(1, true),
                str_arg(2),
            ),
            "install_mod_upload" => self.install_mod_upload(
                str_arg(0).unwrap_or(""),
                str_arg(1).unwrap_or(""),
                bool_arg(2, true),
                str_arg(3),
            ),
            "browse_and_install_mod" => self.browse_and_install_mod(str_arg(0)),
            "take_startup_slug" => self.take_startup_slug(),
            "register_protocol" => self.register_protocol(),
            "create_shortcut" => self.create_shortcut(str_arg(0).unwrap_or("")),
            "get_hub_mod" => self.get_hub_mod(str_arg(0).unwrap_or("")),
            "check_hub_updates" => self.check_hub_updates(),
            "uninstall_hub_mod" => self.uninstall_hub_mod(str_arg(0).unwrap_or(""), str_arg(1)),
            "browse_hub_mods" => self.browse_hub_mods(
                str_arg(0).unwrap_or(""),
                str_arg(1).unwrap_or(""),
                str_arg(2).unwrap_or(""),
                str_arg(3).unwrap_or("trending"),
                u32_arg(4, 1),
                u32_arg(5, 24),
                str_arg(6),
            ),
            "install_hub_mod" => self.install_hub_mod(
                str_arg(0).unwrap_or("").to_string(),
                str_arg(1).unwrap_or("").to_string(),
                str_arg(2).unwrap_or("").to_string(),
                str_arg(3).unwrap_or("").to_string(),
                str_arg(4).map(|s| s.to_string()),
            ),
            "get_presets" => self.get_presets(str_arg(0)),
            "toggle_preset" => self.toggle_preset(
                str_arg(0).unwrap_or(""),
                bool_arg(1, true),
                str_arg(2),
            ),
            "get_config" => self.get_config(str_arg(0)),
            "save_config_guided" => self.save_config_guided(
                args.first().unwrap_or(&Value::Null),
                str_arg(1),
            ),
            "save_config_raw" => self.save_config_raw(str_arg(0).unwrap_or(""), str_arg(1)),
            "get_i18n" => self.get_i18n(),
            "reload_locales" => self.reload_locales(),
            "open_locales_folder" => self.open_locales_folder(),
            "update_preferences" => self.update_preferences(args.first().unwrap_or(&Value::Null)),
            "open_settings_folder" => self.open_settings_folder(),
            "get_logs" => self.get_logs(str_arg(0), u32_arg(1, 2000) as usize),
            "export_support_bundle" => self.export_support_bundle(str_arg(0), str_arg(1)),
            "clear_activity" => self.clear_activity(),
            other => json!({ "ok": false, "error": format!("Unknown bridge method: {}", other) }),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn picker_validates_persists_and_discovers_nearby_packages() {
        let tmp = tempfile::tempdir().unwrap();
        let game = tmp.path().join("Games/Title");
        let darner = tmp.path().join("Games/Darner");
        let mut env = EnvMap::new();
        env.insert("LOCALAPPDATA".into(),tmp.path().join("local").to_string_lossy().into_owned());
        fs::create_dir_all(&game).unwrap();
        fs::create_dir_all(&darner).unwrap();
        fs::write(darner.join("darner.exe"),b"MZ").unwrap();
        let bridge = ManagerBridge::new(Some(env.clone()),None,None);
        assert_eq!(bridge.set_game_dir(Some(&game.to_string_lossy()))["ok"],false);
        fs::write(game.join("game_scarlett_master.exe"),b"MZ").unwrap();
        let result = bridge.set_game_dir(Some(&game.to_string_lossy()));
        assert_eq!(result["state"]["game_dir_valid"],true);
        let state = ManagerBridge::new(Some(env),None,None).get_state();
        assert!(runners::same_path(Path::new(state["game_dir"].as_str().unwrap()),&game));
        assert_eq!(state["installs"].as_array().unwrap().len(),1);
        assert_eq!(state["installs"][0]["is_custom"],false);
    }

    #[test]
    fn custom_runner_keeps_its_family_and_selection_across_an_lmb_upgrade() {
        let tmp = tempfile::tempdir().unwrap();
        let mut env = EnvMap::new();
        let local = tmp.path().join("local");
        env.insert("LOCALAPPDATA".into(), local.to_string_lossy().into_owned());
        let other = local.join("Darner");
        fs::create_dir_all(&other).unwrap();
        fs::write(other.join("darner.exe"), b"MZ").unwrap();
        let package = tmp.path().join("portable");
        let bin = package.join("bin");
        fs::create_dir_all(&bin).unwrap();
        fs::write(package.join("larp-launcher.exe"), b"MZ").unwrap();
        fs::write(bin.join("larp.exe"), b"MZ").unwrap();

        let open = || ManagerBridge::new(Some(env.clone()), None, None);
        let bridge = open();
        let added = bridge.add_custom_runner_path(&package.to_string_lossy());
        assert_eq!(added["ok"], true);
        let old = bridge.get_install(None).unwrap();
        assert_eq!(old.launcher, "LMB");
        assert!(runners::same_path(&old.runner_dir, &bin));

        fs::write(package.join("larp.exe"), b"MZ").unwrap();
        let reloaded = open();
        let active = reloaded.get_install(None).unwrap();
        assert_eq!(active.launcher, "LMB Native");
        assert!(!active.is_custom);
        assert_eq!(active.detected_by,"sibling-scan");
        assert!(runners::same_path(&active.runner_dir, &package));
        assert_eq!(reloaded.remove_custom_runner(None)["ok"], true);
        assert_eq!(open().get_state()["installs"].as_array().unwrap().len(), 1);
    }

    #[test]
    fn bridge_isolates_settings_and_groups_stream_addon_assets() {
        let tmp = tempfile::tempdir().unwrap();
        let local = tmp.path().join("local");
        let roaming = tmp.path().join("roaming");
        let runner = local
            .join("VIctoryBogdy")
            .join("launcher")
            .join("versions")
            .join("v3.0.0");
        fs::create_dir_all(runner.join("mods").join("stream").join("addon")).unwrap();
        fs::write(runner.join("victory-amd.exe"), b"MZ").unwrap();
        fs::write(runner.join("xinput1_4.dll"), b"MZ").unwrap();
        fs::write(
            runner.join("vise-bundle.json"),
            r#"{"schema":"vise.bundle_manifest.v1","version":"1.0.0","abi":"1.10","target_build":"1.0.2.1","platform":"windows-x64"}"#,
        )
        .unwrap();
        for i in 0..60 {
            fs::write(
                runner
                    .join("mods")
                    .join("stream")
                    .join("addon")
                    .join(format!("prop_{:03}.zdr", i)),
                b"RSC8",
            )
            .unwrap();
        }

        let mut env = EnvMap::new();
        env.insert("LOCALAPPDATA".into(), local.to_string_lossy().to_string());
        env.insert("APPDATA".into(), roaming.to_string_lossy().to_string());

        let bridge = ManagerBridge::new(Some(env), None, None);
        let state = bridge.dispatch("get_state", &[]);
        let installs = state["installs"].as_array().unwrap();
        assert_eq!(installs.len(), 1);
        assert_eq!(installs[0]["asset_count"], json!(1));
        assert_eq!(installs[0]["raw_asset_file_count"], json!(60));

        // Saving preferences writes ONLY into the injected temp LOCALAPPDATA, never real user profile.
        let pref = bridge.dispatch("update_preferences", &[json!({ "sound_effects": false })]);
        assert_eq!(pref["ok"], json!(true));
        assert!(local.join("VISE").join("manager-settings.json").is_file());
    }

    #[test]
    fn download_dir_validates_persists_blocks_runner_roots_and_resets() {
        let tmp = tempfile::tempdir().unwrap();
        let local = tmp.path().join("local");
        let runner = tmp.path().join("GameDrive").join("VODKA");
        let custom_dl = tmp.path().join("GameDrive").join("VISE-Downloads");
        fs::create_dir_all(runner.join("mods")).unwrap();
        fs::write(runner.join("vodka.exe"), b"MZ").unwrap();

        let mut env = EnvMap::new();
        env.insert("LOCALAPPDATA".into(), local.to_string_lossy().to_string());

        let bridge = ManagerBridge::new(Some(env.clone()), None, None);
        assert_eq!(
            bridge.add_custom_runner_path(&runner.to_string_lossy())["ok"],
            json!(true)
        );

        // Runner root and its mod subfolders are rejected to avoid colliding with live mods/.
        assert_eq!(
            bridge.set_download_dir(Some(&runner.to_string_lossy()))["ok"],
            json!(false)
        );
        assert_eq!(
            bridge.set_download_dir(Some(&runner.join("mods").to_string_lossy()))["ok"],
            json!(false)
        );
        assert_eq!(bridge.set_download_dir(Some("relative/path"))["ok"], json!(false));

        // Setting a dedicated folder on the same drive succeeds, persists, and updates work_dir().
        let set_res = bridge.dispatch("set_download_dir", &[json!(custom_dl.to_string_lossy())]);
        assert_eq!(set_res["ok"], json!(true));
        assert!(custom_dl.is_dir());
        assert!(runners::same_path(&bridge.work_dir(), &custom_dl));
        assert!(runners::same_path(
            Path::new(set_res["state"]["effective_download_dir"].as_str().unwrap()),
            &custom_dl
        ));

        // keep_downloaded_mods persists via update_preferences.
        let keep_res = bridge.dispatch(
            "update_preferences",
            &[json!({ "keep_downloaded_mods": true })],
        );
        assert_eq!(keep_res["ok"], json!(true));
        assert_eq!(
            keep_res["state"]["settings"]["keep_downloaded_mods"],
            json!(true)
        );

        // Reloading from disk preserves both download_dir and keep_downloaded_mods.
        let reloaded = ManagerBridge::new(Some(env), None, None);
        let reloaded_state = reloaded.get_state();
        assert!(runners::same_path(
            Path::new(reloaded_state["settings"]["download_dir"].as_str().unwrap()),
            &custom_dl
        ));
        assert_eq!(reloaded_state["settings"]["keep_downloaded_mods"], json!(true));

        // Resetting download_dir returns to the default work directory.
        let reset_res = reloaded.dispatch("set_download_dir", &[json!("")]);
        assert_eq!(reset_res["ok"], json!(true));
        assert_eq!(reset_res["state"]["settings"]["download_dir"], json!(""));
        assert!(runners::same_path(
            &reloaded.work_dir(),
            &reloaded.default_work_dir()
        ));
    }

    #[test]
    fn hub_install_stages_in_download_dir_and_honors_keep_toggle() {
        use sha2::{Digest, Sha256};
        use std::io::{BufRead, BufReader, Write};
        use std::net::TcpListener;
        use std::sync::atomic::{AtomicBool, Ordering};

        let payload = b"print('hello from hub')\n".to_vec();
        let sha = hex::encode(Sha256::digest(&payload));

        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        listener.set_nonblocking(true).unwrap();
        let stop = Arc::new(AtomicBool::new(false));
        let stop_bg = stop.clone();
        let payload_bg = payload.clone();
        let sha_bg = sha.clone();
        let handle = std::thread::spawn(move || {
            while !stop_bg.load(Ordering::Relaxed) {
                if let Ok((mut stream, _)) = listener.accept() {
                    let _ = stream.set_nonblocking(false);
                    let mut reader = BufReader::new(stream.try_clone().unwrap());
                    let mut line = String::new();
                    let _ = reader.read_line(&mut line);
                    let path = line.split_whitespace().nth(1).unwrap_or("/");
                    loop {
                        let mut hdr = String::new();
                        if reader.read_line(&mut hdr).unwrap_or(0) == 0 || hdr == "\r\n" || hdr == "\n" {
                            break;
                        }
                    }
                    if path == "/api/v1/mods/hello-hub" {
                        let body = serde_json::to_vec(&json!({
                            "slug": "hello-hub",
                            "title": "Hello Hub",
                            "latest_version": "1.2.0",
                            "file_name": "script.luau",
                            "sha256": sha_bg,
                        }))
                        .unwrap();
                        let resp = format!(
                            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            body.len()
                        );
                        let _ = stream.write_all(resp.as_bytes());
                        let _ = stream.write_all(&body);
                    } else if path == "/api/v1/mods/hello-hub/download" {
                        let resp = format!(
                            "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nX-Mod-SHA256: {}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            sha_bg,
                            payload_bg.len()
                        );
                        let _ = stream.write_all(resp.as_bytes());
                        let _ = stream.write_all(&payload_bg);
                    }
                    let _ = stream.flush();
                } else {
                    std::thread::sleep(std::time::Duration::from_millis(10));
                }
            }
        });

        let base = format!("http://127.0.0.1:{}", addr.port());
        let tmp = tempfile::tempdir().unwrap();
        let runner_dir = tmp.path().join("VODKA");
        let download_dir = tmp.path().join("GameDriveDownloads");
        fs::create_dir_all(&runner_dir).unwrap();
        fs::create_dir_all(&download_dir).unwrap();
        let install = RunnerInstall {
            id: "vodka".into(),
            launcher: "VODKA".into(),
            label: "VODKA".into(),
            runner_dir: runner_dir.clone(),
            ..Default::default()
        };

        // 1. Default keep_archive=false: installs cleanly and removes temporary download.
        let out1 = ManagerBridge::install_hub_item(
            &install,
            &base,
            "hello-hub",
            "",
            "",
            "",
            &download_dir,
            false,
        )
        .unwrap();
        assert_eq!(out1.record.slug, "hello-hub");
        assert!(out1.saved_path.is_none());
        assert!(out1.retention_warning.is_none());
        assert!(runner_dir.join("scripts/script.luau").is_file());
        assert!(!download_dir.join("mods").exists());
        assert!(!download_dir.join("hub-staging").exists());
        assert_eq!(fs::read_dir(&download_dir).unwrap().count(), 0);

        // 2. keep_archive=true: keeps verified file inside <download_dir>/mods/.
        let out2 = ManagerBridge::install_hub_item(
            &install,
            &base,
            "hello-hub",
            "",
            "",
            "",
            &download_dir,
            true,
        )
        .unwrap();
        assert_eq!(out2.record.slug, "hello-hub");
        assert!(out2.retention_warning.is_none());
        let kept = out2.saved_path.expect("expected kept download path");
        let expected_name = hub::kept_archive_filename("hello-hub", "1.2.0", "script.luau").unwrap();
        assert_eq!(kept, download_dir.join("mods").join(&expected_name));
        assert_eq!(fs::read(&kept).unwrap(), payload);
        assert!(!download_dir.join("hub-staging").exists());
        let top_entries: Vec<_> = fs::read_dir(&download_dir)
            .unwrap()
            .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
            .collect();
        assert_eq!(top_entries, vec!["mods"]);

        // 3. Retention failure (regular file blocking <download_dir>/mods) is non-fatal:
        //    the committed install still succeeds and returns a retention warning.
        let blocked_dir = tmp.path().join("BlockedDownloads");
        fs::create_dir_all(&blocked_dir).unwrap();
        fs::write(blocked_dir.join("mods"), b"not-a-directory").unwrap();
        let out3 = ManagerBridge::install_hub_item(
            &install,
            &base,
            "hello-hub",
            "",
            "",
            "",
            &blocked_dir,
            true,
        )
        .unwrap();
        assert_eq!(out3.record.slug, "hello-hub");
        assert!(out3.saved_path.is_none());
        assert!(out3.retention_warning.is_some());
        assert!(runner_dir.join("scripts/script.luau").is_file());
        assert_eq!(fs::read(blocked_dir.join("mods")).unwrap(), b"not-a-directory");
        let blocked_entries: Vec<_> = fs::read_dir(&blocked_dir)
            .unwrap()
            .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
            .collect();
        assert_eq!(blocked_entries, vec!["mods"]);

        // 4. Collection import also completes and captures a profile with warnings when retention fails.
        let local = tmp.path().join("local_col");
        let col_runner = tmp.path().join("VODKA-Col");
        fs::create_dir_all(&col_runner).unwrap();
        fs::write(col_runner.join("vodka.exe"), b"MZ").unwrap();
        let mut env = EnvMap::new();
        env.insert("LOCALAPPDATA".into(), local.to_string_lossy().to_string());
        env.insert("VISE_HUB_URL".into(), base.clone());
        let bridge = ManagerBridge::new(Some(env), None, None);
        let added = bridge.add_custom_runner_path(&col_runner.to_string_lossy());
        let runner_id = added["runner_id"].as_str().unwrap().to_string();
        assert_eq!(
            bridge.set_download_dir(Some(&blocked_dir.to_string_lossy()))["ok"],
            json!(true)
        );
        assert_eq!(
            bridge.dispatch("update_preferences", &[json!({ "keep_downloaded_mods": true })])["ok"],
            json!(true)
        );
        let col_path = tmp.path().join("my-pack.json");
        fs::write(
            &col_path,
            serde_json::to_vec(&json!({
                "schema": "vise.hub_collection.v1",
                "slugs": ["hello-hub"]
            }))
            .unwrap(),
        )
        .unwrap();
        let col_res = bridge.dispatch(
            "import_hub_collection",
            &[json!(col_path.to_string_lossy()), json!(runner_id), json!(["hello-hub"])],
        );
        assert_eq!(col_res["ok"], json!(true));
        assert!(col_res["id"].as_str().is_some_and(|s| !s.is_empty()));
        assert_eq!(col_res["warnings"].as_array().map(|a| a.len()), Some(1));
        assert!(col_runner.join("scripts/script.luau").is_file());

        stop.store(true, Ordering::Relaxed);
        let _ = handle.join();
    }

    #[test]
    fn retain_hub_download_replaces_atomically_and_preserves_existing_on_failure() {
        let tmp = tempfile::tempdir().unwrap();
        let work_dir = tmp.path().join("downloads");
        let staged_v1 = tmp.path().join("v1.luau");
        let staged_v2 = tmp.path().join("v2.luau");
        fs::write(&staged_v1, b"version 1").unwrap();
        fs::write(&staged_v2, b"version 2").unwrap();

        let dest = ManagerBridge::retain_hub_download(
            &work_dir,
            &staged_v1,
            "hello-hub",
            "1.0.0",
            "script.luau",
        )
        .unwrap();
        assert_eq!(fs::read(&dest).unwrap(), b"version 1");

        // Preparation failure (missing staged file) leaves the existing archive intact with no temp files.
        let missing = tmp.path().join("missing.luau");
        assert!(ManagerBridge::retain_hub_download(
            &work_dir,
            &missing,
            "hello-hub",
            "1.0.0",
            "script.luau",
        )
        .is_err());
        assert_eq!(fs::read(&dest).unwrap(), b"version 1");
        assert_eq!(fs::read_dir(work_dir.join("mods")).unwrap().count(), 1);

        // Successful replacement overwrites atomically and leaves no temp files behind.
        let replaced = ManagerBridge::retain_hub_download(
            &work_dir,
            &staged_v2,
            "hello-hub",
            "1.0.0",
            "script.luau",
        )
        .unwrap();
        assert_eq!(replaced, dest);
        assert_eq!(fs::read(&dest).unwrap(), b"version 2");
        assert_eq!(fs::read_dir(work_dir.join("mods")).unwrap().count(), 1);
    }

    #[test]
    fn update_preferences_propagates_save_error_without_mutating_state() {
        let tmp = tempfile::tempdir().unwrap();
        let blocked_settings_root = tmp.path().join("blocked");
        // Put a regular file where LOCALAPPDATA/VISE would be created so save_settings fails.
        fs::create_dir_all(&blocked_settings_root).unwrap();
        fs::write(blocked_settings_root.join("VISE"), b"not-a-dir").unwrap();

        let mut env = EnvMap::new();
        env.insert(
            "LOCALAPPDATA".into(),
            blocked_settings_root.to_string_lossy().to_string(),
        );
        let bridge = ManagerBridge::new(Some(env), None, None);
        assert_eq!(bridge.keep_downloaded_mods(), false);

        let res = bridge.dispatch(
            "update_preferences",
            &[json!({ "keep_downloaded_mods": true, "theme": "midnight" })],
        );
        assert_eq!(res["ok"], json!(false));
        assert!(res["error"].as_str().is_some_and(|s| !s.is_empty()));
        assert_eq!(bridge.keep_downloaded_mods(), false);
        assert_eq!(bridge.get_state()["settings"]["theme"], json!("vice-dusk"));
    }
}

#[cfg(test)]
mod library_tests {
    use super::*;
    use std::io::Write;

    const TREE: &str =
        "7952987A/saves/0009000000000001/00000000-0000-0000-0000-00007952987a/SARC0000~abc/v1";
    fn put(path: &Path, data: &str) {
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, data).unwrap();
    }
    fn fixture() -> (tempfile::TempDir, ManagerBridge) {
        let tmp = tempfile::tempdir().unwrap();
        let env = EnvMap::from([("LOCALAPPDATA".into(), tmp.path().display().to_string())]);
        let b = ManagerBridge::new(Some(env), None, None);
        let mut installs = vec![];
        for id in ["src", "dst"] {
            let dir = tmp.path().join(id);
            let slot = dir.join("data").join(TREE);
            put(&slot.join("0"), id);
            put(&slot.join("manifest"), "manifest");
            put(&dir.join("data/7952987A/settings.ini"), id);
            installs.push(RunnerInstall {
                id: id.into(),
                runner_dir: dir,
                label: id.into(),
                ..Default::default()
            });
        }
        b.inner.lock().unwrap().installs = installs;
        (tmp, b)
    }
    fn ok(b: &ManagerBridge, op: &str, args: Value) -> Value {
        let v = b.dispatch(op, args.as_array().unwrap());
        assert_eq!(v["ok"], true, "{op}: {v}");
        v
    }

    #[test]
    fn global_scan_groups_shared_roots_and_keeps_empty_active_build() {
        let (tmp, b) = fixture();
        let root = tmp.path();
        put(
            &root.join("VIctoryBogdy/data").join(TREE).join("0"),
            "standalone",
        );
        fs::create_dir_all(root.join("darner/native")).unwrap();
        put(
            &root.join("darner/Start-Darner.cmd"),
            "set \"DARNER_HOME=%~dp0fresh\"",
        );
        {
            let mut state = b.inner.lock().unwrap();
            let mut alias = state.installs[0].clone();
            alias.id = "alias".into();
            alias.runner_dir.push(".");
            state.installs.push(alias);
            state.installs.push(RunnerInstall {
                id: "fresh".into(),
                label: "Darner Native".into(),
                runner_dir: root.join("darner/native"),
                ..Default::default()
            });
            state.active_id = Some("fresh".into());
        }
        let scan = ok(&b, "get_all_saves", json!([]));
        let builds = scan["builds"].as_array().unwrap();
        assert_eq!(builds.len(), 4);
        for item in &builds[1..] {
            assert_eq!(item["has_saves"], true);
            assert_eq!(item["slot_count"], 1);
            assert!(item["newest_mtime"].is_string());
            assert_eq!(item["slots"][0]["container"], "SARC0000~abc");
            assert_eq!(item["slots"][0]["is_story_slot"], true);
        }
        assert_eq!(builds[0]["is_active"], true);
        assert_eq!(builds[0]["has_saves"], false);
        assert_eq!(ok(&b, "get_saves", json!([]))["slots"], json!([]));
        assert_eq!(
            b.dispatch("copy_saves_between", &[json!("src"), json!("alias")])["ok"],
            false
        );
        let copy = ok(
            &b,
            "copy_saves_between",
            json!(["standalone-victorybogdy", "fresh"]),
        );
        assert!(copy["safety_id"].is_null());
        assert_eq!(
            fs::read(root.join("darner/fresh/data").join(TREE).join("0")).unwrap(),
            b"standalone"
        );
    }

    #[test]
    fn named_backup_renames_restores_across_builds_and_deletes_only_the_backup() {
        let (tmp, b) = fixture();
        let id = ok(&b, "backup_saves_named", json!(["src", "Story"]))["snapshot_id"].clone();
        ok(&b, "rename_snapshot", json!([id, "Main Story 60%"]));
        let entry = &ok(&b, "get_all_saves", json!([]))["vault"][0];
        assert_eq!(entry["name"], "Main Story 60%");
        assert_eq!(entry["source_install_id"], "src");
        assert_eq!(entry["source_label"], "src");
        assert_eq!(entry["total_bytes"], 11);
        assert_eq!(entry["slots_summary"], json!(["Slot 1"]));
        assert_eq!(entry["is_safety_backup"], false);
        let res = ok(&b, "restore_snapshot_to", json!([id, "dst"]));
        let vault = tmp.path().join("VISE/save-vault");
        let safety = vault.join(res["safety_id"].as_str().unwrap());
        assert_eq!(fs::read(safety.join(TREE).join("0")).unwrap(), b"dst");
        ok(&b, "delete_snapshot", json!([id]));
        assert!(!vault.join(id.as_str().unwrap()).exists());
        assert_eq!(
            ok(&b, "get_all_saves", json!([]))["vault"][0]["is_safety_backup"],
            true
        );
        assert_eq!(
            fs::read(tmp.path().join("dst/data").join(TREE).join("0")).unwrap(),
            b"src"
        );
    }

    #[test]
    fn vault_zip_import_without_installs_and_profile_link_are_inert_until_apply() {
        let (tmp, b) = fixture();
        let zip = tmp.path().join("story.zip");
        ok(&b, "export_saves_zip", json!(["live", zip, "src"]));
        let installs = std::mem::take(&mut b.inner.lock().unwrap().installs);
        let id = ok(&b, "import_saves_zip_to_vault", json!([zip, "Imported"]))["snapshot_id"].clone();
        assert_eq!(
            ok(&b, "get_all_saves", json!([]))["vault"][0]["name"],
            "Imported"
        );
        ok(
            &b,
            "export_saves_zip",
            json!([id, tmp.path().join("out.zip")]),
        );
        b.inner.lock().unwrap().installs = installs;
        ok(
            &b,
            "capture_profile",
            json!(["Linked", false, false, "dst", "", id]),
        );
        let chunk = tmp.path().join("dst/data").join(TREE).join("0");
        assert_eq!(fs::read(&chunk).unwrap(), b"dst");
        ok(&b, "apply_profile", json!(["linked", "dst"]));
        assert_eq!(fs::read(chunk).unwrap(), b"src");
    }

    #[test]
    fn legacy_backups_remain_addressable_even_with_colliding_ids() {
        let (tmp, b) = fixture();
        let base = tmp.path().join("VISE");
        let id = "20250101T020304Z-story";
        for source in ["src", "dst"] {
            let dir = base.join("save-snapshots").join(source).join(id);
            let key = ok(&b, "backup_saves", json!(["Story", source]))["snapshot_id"].clone();
            fs::create_dir_all(dir.parent().unwrap()).unwrap();
            fs::rename(base.join("save-vault").join(key.as_str().unwrap()), &dir).unwrap();
            let file = dir.join("manifest.json");
            let mut m: Value = serde_json::from_slice(&fs::read(&file).unwrap()).unwrap();
            m["id"] = json!(id);
            m.as_object_mut().unwrap().remove("slots_summary");
            m.as_object_mut().unwrap().remove("content_sha256");
            fs::write(file, serde_json::to_vec(&m).unwrap()).unwrap();
        }
        let scan = ok(&b, "get_all_saves", json!([]));
        assert_eq!(scan["vault"].as_array().unwrap().len(), 2);
        assert_eq!(b.dispatch("delete_snapshot", &[json!(id)])["ok"], false);
        let key = format!("legacy:src:{id}");
        ok(&b, "rename_snapshot", json!([key, "Renamed"]));
        let old = ok(&b, "get_saves", json!(["src"]));
        assert_eq!(old["snapshots"][0]["id"], id);
        assert_eq!(old["snapshots"][0]["name"], "Renamed");
        ok(&b, "restore_snapshot_to", json!([key, "dst"]));
        assert_eq!(
            fs::read(tmp.path().join("dst/data").join(TREE).join("0")).unwrap(),
            b"src"
        );
        ok(&b, "delete_snapshot", json!([key]));
        assert!(base.join("save-snapshots/dst").join(id).exists());
    }

    #[test]
    fn live_deletions_preserve_full_safety_backups_and_ignore_untrusted_paths() {
        let (tmp, b) = fixture();
        let data = tmp.path().join("src/data");
        let other = TREE.replace("SARC0000", "SARC0001");
        put(&data.join(&other).join("0"), "other");
        for key in ["../dst", "", "SARC0000", "SARC0000~wrong"] {
            assert_eq!(
                b.dispatch("delete_live_save_slot", &[json!("src"), json!(key)])["ok"],
                false
            );
        }
        let vault = tmp.path().join("VISE/save-vault");
        assert!(!vault.exists());
        let res = ok(&b, "delete_live_save_slot", json!(["src", "SARC0000~abc"]));
        let safety = vault.join(res["safety_id"].as_str().unwrap());
        assert_eq!(fs::read(safety.join(TREE).join("0")).unwrap(), b"src");
        assert_eq!(fs::read(safety.join(&other).join("0")).unwrap(), b"other");
        assert!(!data.join(TREE).parent().unwrap().exists());
        assert!(data.join(&other).exists());
        let res = ok(&b, "delete_live_saves", json!(["src"]));
        let safety = vault.join(res["safety_id"].as_str().unwrap());
        assert_eq!(fs::read(safety.join(&other).join("0")).unwrap(), b"other");
        assert_eq!(ok(&b, "get_saves", json!(["src"]))["slots"], json!([]));
        assert_eq!(
            fs::read(data.join("7952987A/settings.ini")).unwrap(),
            b"src"
        );
        assert_eq!(
            ok(&b, "get_all_saves", json!([]))["vault"]
                .as_array()
                .unwrap()
                .len(),
            2
        );
    }

    #[test]
    fn duplicate_container_names_require_an_account_and_bad_builds_are_isolated() {
        let (tmp, b) = fixture();
        let data = tmp.path().join("src/data");
        let second = TREE.replace("0009000000000001", "second");
        put(&data.join(&second).join("0"), "other");
        put(&tmp.path().join("dst/data/7952987A/saves/bad"), "unexpected file");
        let scan = ok(&b, "get_all_saves", json!([]));
        assert_eq!(scan["builds"][0]["slot_count"], 2);
        assert!(scan["builds"][1]["error"].is_string());
        let args = [json!("src"), json!("SARC0000~abc")];
        assert_eq!(b.dispatch("delete_live_save_slot", &args)["ok"], false);
        let key = &scan["builds"][0]["slots"][0]["id"];
        ok(&b, "delete_live_save_slot", json!(["src", key]));
        assert!(!data.join(TREE).exists());
        assert_eq!(fs::read(data.join(second).join("0")).unwrap(), b"other");
    }

    #[test]
    fn backup_failure_prevents_delete_and_same_size_corruption_blocks_restore() {
        let (tmp, b) = fixture();
        let vault = tmp.path().join("VISE/save-vault");
        put(&vault, "blocked");
        assert_eq!(b.dispatch("delete_live_saves", &[json!("dst")])["ok"], false);
        fs::remove_file(&vault).unwrap();
        let result = ok(&b, "backup_saves_named", json!(["src", "Clean"]));
        let id = &result["snapshot_id"];
        put(&vault.join(id.as_str().unwrap()).join(TREE).join("0"), "bad");
        let restore = b.dispatch("restore_snapshot_to", &[id.clone(), json!("dst")]);
        assert_eq!(restore["ok"], false);
        assert!(restore["error"].as_str().unwrap().contains("modified"));
        assert_eq!(fs::read(tmp.path().join("dst/data").join(TREE).join("0")).unwrap(), b"dst");
    }

    #[test]
    fn backup_restore_retains_mutated_bytes_and_replaces_whole_tree() {
        let (tmp, b) = fixture();
        let slot = tmp.path().join("src/data").join(TREE);
        let list = ok(&b, "get_saves", json!(["src"]));
        assert_eq!(list["slots"][0]["label"], "Slot 1");
        assert_eq!(list["slots"][0]["file_count"], 2);
        let snapshot = ok(&b, "backup_saves", json!(["Story", "src"]))["snapshot_id"].clone();
        put(&slot.join("0"), "mutated");
        put(&slot.join("1"), "extra");
        let safety = ok(&b, "restore_snapshot", json!([snapshot, "src"]))["safety_id"].clone();
        assert_ne!(snapshot, safety);
        assert_eq!(fs::read(slot.join("0")).unwrap(), b"src");
        assert!(!slot.join("1").exists());
        let dir = tmp
            .path()
            .join("VISE/save-vault")
            .join(safety.as_str().unwrap());
        assert_eq!(fs::read(dir.join(TREE).join("0")).unwrap(), b"mutated");
        assert!(!dir.join("7952987A/settings.ini").exists());
        let m: Value =
            serde_json::from_slice(&fs::read(dir.join("manifest.json")).unwrap()).unwrap();
        assert!(m["name"].as_str().unwrap().starts_with("pre-restore-"));
        assert_eq!(m["sha256"].as_str().unwrap().len(), 64);
        assert_eq!(m["file_count"], 3);
    }

    #[test]
    fn copy_preserves_accounts_and_skips_settings_with_target_safety() {
        let (tmp, b) = fixture();
        let dst = tmp.path().join("dst/data");
        let safety = ok(&b, "copy_saves_between", json!(["src", "dst"]))["safety_id"].clone();
        assert_eq!(fs::read(dst.join(TREE).join("0")).unwrap(), b"src");
        assert_eq!(fs::read(dst.join("7952987A/settings.ini")).unwrap(), b"dst");
        assert_eq!(
            fs::read(
                tmp.path()
                    .join("VISE/save-vault")
                    .join(safety.as_str().unwrap())
                    .join(TREE)
                    .join("0")
            )
            .unwrap(),
            b"dst"
        );
        assert_eq!(
            b.dispatch("copy_saves", &[json!("unknown"), json!("src")])["ok"],
            false
        );
    }

    #[test]
    fn mismatched_xuid_or_scid_writes_nothing() {
        for part in ["00000000-0000-0000-0000-00007952987a", "0009000000000001"] {
            let (tmp, b) = fixture();
            let dir = tmp.path().join("dst/data");
            let account = dir.join(TREE.split_once(part).unwrap().0);
            fs::rename(account.join(part), account.join("other")).unwrap();
            let result = b.dispatch("copy_saves", &[json!("dst"), json!("src")]);
            assert_eq!(result["ok"], false);
            let err = result["error"].as_str().unwrap();
            assert!(err.contains("other") && err.contains(part), "{err}");
            assert!(!tmp.path().join("VISE/save-vault").exists());
            assert_eq!(
                fs::read(dir.join(TREE.replace(part, "other")).join("0")).unwrap(),
                b"dst"
            );
        }
    }

    #[test]
    fn zip_roundtrip_and_traversal_rejection() {
        let (tmp, b) = fixture();
        let zip = tmp.path().join("saves.zip");
        ok(&b, "export_saves_zip", json!(["live", zip, "src"]));
        ok(&b, "import_saves_zip", json!([zip, "dst"]));
        assert_eq!(
            fs::read(tmp.path().join("dst/data").join(TREE).join("0")).unwrap(),
            b"src"
        );
        for path in [
            "saves/../../escape",
            "saves/abc/../user/slot~123/v1/0",
            r"saves\..\outside",
            "saves/scid/xuid/name~a/v1/A:stream",
        ] {
            let mut w = zip::ZipWriter::new(fs::File::create(&zip).unwrap());
            w.start_file(path, zip::write::SimpleFileOptions::default())
                .unwrap();
            w.write_all(b"bad").unwrap();
            drop(w.finish().unwrap());
            assert_eq!(
                b.dispatch("import_saves_zip", &[json!(zip), json!("src")])["ok"],
                false
            );
            assert_eq!(b.dispatch("import_saves_zip_to_vault", &[json!(zip),json!("Bad")])["ok"], false);
            let vault = ok(&b,"get_all_saves",json!([]))["vault"].clone();
            assert_eq!(vault.as_array().unwrap().len(),1);
            assert_eq!(vault[0]["source_install_id"],"dst");
        }
    }

    #[test]
    fn profile_switch_preserves_unlisted_mods_radio_groups_and_ini_comments() {
        let (tmp, b) = fixture();
        let dir = tmp.path().join("src");
        put(&dir.join("plugins/A.asi"), "A");
        put(&dir.join("scripts/file.luau"), "script");
        put(&dir.join("scripts/lib/module.luau"), "module");
        put(&dir.join("mods/stream/prop.zdr"), "asset");
        put(&dir.join("packages/pack/stream/car.zdr"), "car");
        put(&dir.join("vise.ini"), "[vise]\nenable_save_blob=true\n");
        for id in ["alpha", "beta"] {
            put(&dir.join(format!("mods/patches/{id}/preset.json")),&json!({
                "schema":"vise.xml_preset.v1","id":id,"title":id,"group":"radio","default_enabled":id=="alpha","patches":["p.vpatch.json"]
            }).to_string());
        }
        ok(&b, "capture_profile", json!(["On", false, true, "src"]));
        mods::toggle_plugin(&dir, "A.asi", false).unwrap();
        mods::toggle_script(&dir, "file.luau", false).unwrap();
        mods::toggle_asset(&dir, "model", "prop.zdr", false).unwrap();
        mods::toggle_package_subitem(&dir, "pack", "stream", "car.zdr", false).unwrap();
        presets::toggle_preset(&dir, "beta", true).unwrap();
        ok(&b, "capture_profile", json!(["Off", false, false, "src"]));
        put(&dir.join("plugins/B.asi"), "B");
        put(
            &dir.join("vise.ini"),
            "[vise]\nenable_save_blob=false ; keep\nother=42\n",
        );
        for id in ["on", "off", "on"] {
            let on = id == "on";
            ok(&b, "apply_profile", json!([id, "src"]));
            assert_eq!(dir.join("plugins/A.asi").exists(), on);
            assert_eq!(dir.join("plugins/.disabled/A.asi").exists(), !on);
            assert_eq!(dir.join("scripts/file.luau").exists(), on);
            assert_eq!(dir.join("mods/stream/prop.zdr").exists(), on);
            assert_eq!(dir.join("packages/pack/stream/car.zdr").exists(), on);
            assert_eq!(fs::read(dir.join("plugins/B.asi")).unwrap(), b"B");
            assert!(dir.join("scripts/lib/module.luau").is_file());
            let enabled: Vec<_> = presets::list_presets(&dir)
                .unwrap()
                .into_iter()
                .filter(|p| p.enabled)
                .map(|p| p.id)
                .collect();
            assert_eq!(enabled, [if on { "alpha" } else { "beta" }]);
        }
        let ini = fs::read_to_string(dir.join("vise.ini")).unwrap();
        assert!(ini.contains("true ; keep") && ini.contains("other=42"));
        assert_eq!(ok(&b, "get_profiles", json!(["src"]))["active"], "on");
        assert_eq!(ok(&b, "get_profiles", json!(["dst"]))["active"], "");
        let file = tmp.path().join("p.json");
        ok(&b, "export_profile", json!(["on", file, "src"]));
        ok(&b, "import_profile", json!([file, "dst"]));
        ok(&b, "duplicate_profile", json!(["on", "Copy", "dst"]));
        ok(&b, "rename_profile", json!(["copy", "Renamed", "dst"]));
        ok(&b, "delete_profile", json!(["on", "dst"]));
        assert_eq!(
            ok(&b, "get_profiles", json!(["dst"]))["profiles"][0]["name"],
            "Renamed"
        );
    }

    #[test]
    fn linked_profile_import_is_inert_until_apply() {
        let (tmp, b) = fixture();
        let zip = tmp.path().join("story.zip");
        ok(&b, "capture_profile", json!(["Story", true, false, "src"]));
        ok(&b, "export_profile", json!(["story", zip, "src"]));
        ok(&b, "import_profile", json!([zip, "dst"]));
        let chunk = tmp.path().join("dst/data").join(TREE).join("0");
        assert_eq!(fs::read(&chunk).unwrap(), b"dst");
        ok(&b, "apply_profile", json!(["story", "dst"]));
        assert_eq!(fs::read(&chunk).unwrap(), b"src");
        ok(&b, "delete_profile", json!(["story", "dst"]));
        assert_eq!(
            ok(&b, "get_saves", json!(["dst"]))["snapshots"]
                .as_array()
                .unwrap()
                .len(),
            2
        );
    }

    #[test]
    fn data_roots_match_launcher_settings() {
        let tmp = tempfile::tempdir().unwrap();
        let env = EnvMap::from([("LOCALAPPDATA".into(), tmp.path().display().to_string())]);
        for (runner, file, text, data) in [
            (
                "VIctoryBogdy/launcher/versions/v3.0.0",
                "",
                "",
                "VIctoryBogdy/data",
            ),
            (
                "ReVIctory",
                "ReVIctory/Launch-ReVIctory.bat",
                r#"set "VICTORY_DATA_DIR=%~dp0storage""#,
                "ReVIctory/storage",
            ),
            (
                "Victory",
                "Victory/victory.toml",
                "[paths]\ndata_dir='player'",
                "Victory/player",
            ),
            (
                "Vesper/vesper",
                "Vesper/vesper/launcher.json",
                r#"{"paths":{"dataDir":"custom"}}"#,
                "Vesper/vesper/custom",
            ),
            (
                "Macko/amd",
                "Macko/PLAY.cmd",
                r#"set "HUSTLER_AMD_HOME=%~dp0user""#,
                "Macko/user/data",
            ),
            (
                "Darner/native",
                "Darner/Start-Darner.cmd",
                "set \"DARNER_HOME=%~dp0DarnerData\"\nset \"DARNER_DATA_DIR=%DARNER_HOME%\\data\"",
                "Darner/DarnerData/data",
            ),
            (
                "Moonshot",
                "Moonshot/lmb.toml",
                "[meta]\ndata_dir='old'\n[overrides]\nLARP_DATA_DIR='new'",
                "Moonshot/new",
            ),
            ("Larp/bin", "", "", "Larp/data"),
            (
                "Vodka",
                "Vodka/launcher-config.json",
                r#"{"paths":{"dataDir":"user"}}"#,
                "Vodka/user",
            ),
        ] {
            let runner_dir = tmp.path().join(runner);
            fs::create_dir_all(&runner_dir).unwrap();
            if !file.is_empty() {
                put(&tmp.path().join(file), text);
            }
            let data = tmp.path().join(data);
            fs::create_dir_all(if runner.starts_with("Darner") {
                data.clone()
            } else {
                data.join("7952987A")
            })
            .unwrap();
            let i = RunnerInstall {
                runner_dir,
                ..Default::default()
            };
            assert_eq!(
                saves::resolve_save_root(&i, Some(&env)).unwrap(),
                Some(data),
                "{runner}"
            );
        }
    }

    #[test]
    fn fresh_install_skips_empty_safety_snapshot() {
        let (tmp, b) = fixture();
        let data = tmp.path().join("dst/data");
        fs::rename(data.join("7952987A"), tmp.path().join("old")).unwrap();
        let list = ok(&b, "get_saves", json!(["dst"]));
        assert_eq!(list["slots"], json!([]));
        assert_eq!(Path::new(list["root"].as_str().unwrap()), data);
        ok(&b, "copy_saves", json!(["dst", "src"]));
        let list = ok(&b, "get_saves", json!(["dst"]));
        assert_eq!(list["snapshots"], json!([]));
        assert_eq!(fs::read(data.join(TREE).join("0")).unwrap(), b"src");
    }

    #[cfg(windows)]
    #[test]
    fn active_install_process_blocks_save_writes() {
        use std::os::windows::process::CommandExt;
        let (tmp, b) = fixture();
        let exe = tmp.path().join("dst/larp.exe");
        fs::copy(
            Path::new(&std::env::var_os("SystemRoot").unwrap()).join("System32/ping.exe"),
            &exe,
        )
        .unwrap();
        let mut process = Command::new(exe)
            .args(["-n", "10", "127.0.0.1"])
            .creation_flags(0x08000000)
            .stdout(std::process::Stdio::null())
            .spawn()
            .unwrap();
        let result = b.dispatch("copy_saves", &[json!("dst"), json!("src")]);
        let refused = [
            b.dispatch("delete_live_saves", &[json!("dst")]),
            b.dispatch("delete_live_save_slot", &[json!("dst"), json!("SARC0000~abc")]),
            b.dispatch("copy_saves_between", &[json!("dst"), json!("src")]),
            b.dispatch("copy_saves_between", &[json!("src"), json!("dst")]),
        ];
        let _ = process.kill();
        process.wait().unwrap();
        for response in refused {
            assert_eq!(response["ok"], false);
            assert!(response["error"].as_str().unwrap().contains("larp.exe"));
        }
        assert_eq!(result["ok"], false);
        assert!(
            result["error"].as_str().unwrap().contains("larp.exe"),
            "{result}"
        );
        assert!(!tmp.path().join("VISE/save-vault").exists());
    }

    #[test]
    fn reparse_data_directory_is_refused() {
        let (tmp, b) = fixture();
        let dir = tmp.path().join("src");
        let target = dir.join("real");
        let data = dir.join("data");
        fs::rename(&data, &target).unwrap();
        #[cfg(windows)]
        assert!(Command::new("cmd.exe")
            .args(["/d", "/c", "mklink", "/J"])
            .arg(&data)
            .arg(&target)
            .output()
            .unwrap()
            .status
            .success());
        #[cfg(unix)]
        std::os::unix::fs::symlink(&target, &data).unwrap();
        let v = b.dispatch("backup_saves", &[json!("bad"), json!("src")]);
        assert_eq!(v["ok"], false);
        assert!(v["error"].as_str().unwrap().contains("reparse"));
        assert!(!tmp.path().join("VISE/save-vault").exists());
    }

    #[test]
    fn launch_preferences_persist_per_install() {
        let (tmp, b) = fixture();
        put(&tmp.path().join("src/LarpSandwich.exe"), "MZ");
        put(&tmp.path().join("src/START.cmd"), "");
        ok(&b, "set_launch_mode", json!(["launcher", "src"]));
        let env = b.inner.lock().unwrap().env.clone();
        assert_eq!(
            settings::load_settings(None, env.as_ref()).launch_mode["src"],
            "launcher"
        );
        assert_eq!(
            b.dispatch("set_launch_mode", &[json!("native"), json!("dst")])["ok"],
            false
        );
        ok(&b, "set_launch_mode", json!(["auto", "src"]));
        assert!(settings::load_settings(None, env.as_ref())
            .launch_mode
            .is_empty());
    }

    #[test]
    fn i18n_follows_system_persists_choice_and_reloads_external_packs() {
        let tmp = tempfile::tempdir().unwrap();
        let mut env = EnvMap::new();
        env.insert(
            "LOCALAPPDATA".into(),
            tmp.path().join("local").to_string_lossy().into_owned(),
        );
        env.insert("LC_ALL".into(), "zh_CN.UTF-8".into());
        let b = ManagerBridge::new(Some(env.clone()), None, None);
        let initial = ok(&b, "get_i18n", json!([]));
        assert_eq!(initial["setting"], "auto");
        assert_eq!(initial["active"], "zh-CN");
        assert_eq!(initial["messages"]["nav.play"], "开始游戏");

        let switched = ok(&b, "update_preferences", json!([{ "language": "en" }]));
        assert_eq!(switched["state"]["i18n"]["active"], "en");
        assert_eq!(switched["i18n"]["messages"]["nav.play"], "Play");
        assert_eq!(settings::load_settings(None, Some(&env)).language, "en");

        // Drop a new locale file at runtime without rebuilding.
        let ext = i18n::manager_locales_dir(Some(&env));
        fs::create_dir_all(&ext).unwrap();
        put(
            &ext.join("fr.json"),
            r#"{"_meta":{"name":"Français","englishName":"French"},"messages":{"nav.play":"Jouer"}}"#,
        );
        let reloaded = ok(&b, "reload_locales", json!([]));
        assert!(reloaded["locales"]
            .as_array()
            .unwrap()
            .iter()
            .any(|l| l["code"] == "fr" && l["source"] == "external"));
        let fr = ok(&b, "update_preferences", json!([{ "language": "fr" }]));
        assert_eq!(fr["i18n"]["active"], "fr");
        assert_eq!(fr["i18n"]["messages"]["nav.play"], "Jouer");
        // Missing key falls back to English bundle.
        assert!(fr["i18n"]["fallback_messages"]["nav.mods"].is_string());
    }
}
