//! Clean-room GTA VI 1.0.2.1 add-on `.zcd` (RSC8 version `0x41`) compiler.
//!
//! Matches `scripts/stream-anim/zcd_write.py` and `docs/custom-animations.md`:
//! emits a loose `.zcd` ready for `mods/stream/addon/<dict>.zcd` with zero
//! stock animation replacement, valid `pgBasePageMap` (+0x08), empty `crTags`
//! (+0x40) & `crProperties` (+0x48), 64-bit `((dict << 32) | clip) % buckets`
//! clip buckets, sorted bone tracks, heading-relative root compensation, and
//! channel kinds 0 / 2 / 4 / 7 with `track_count << 2` sentinel padding.

use serde::Deserialize;
use std::collections::HashMap;
use vise_hash::joaat32;
use vise_studio_api::{StudioError, StudioResult};

const VBASE: u64 = 0x5000_0000;
const MAX_SYSTEM: usize = 0xFFF0;
const RSC8_MAGIC: u32 = 0x3843_5352;
const SYS_FLAGS_LOW: u32 = 0x4;
const GFX_FLAGS_LOW: u32 = 0x1;
const DEFAULT_BITS: u32 = 12;

#[derive(Debug, Clone, Deserialize)]
pub struct VanimSpec {
    pub dict: String,
    #[serde(default = "default_fps")]
    pub fps: f32,
    #[serde(default)]
    pub clips: Vec<VanimClipSpec>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct VanimClipSpec {
    pub name: String,
    #[serde(default)]
    pub fps: Option<f32>,
    #[serde(default)]
    pub frames: Option<usize>,
    #[serde(default = "default_root_space")]
    pub root_space: String,
    #[serde(default)]
    pub tracks: Vec<VanimTrackSpec>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct VanimTrackSpec {
    pub bone: serde_json::Value,
    pub kind: String,
    #[serde(default)]
    pub keyframes: Vec<serde_json::Value>,
}

fn default_fps() -> f32 {
    30.0
}

fn default_root_space() -> String {
    "relative".into()
}

fn track_meta(kind: &str) -> StudioResult<(u32, u32, usize)> {
    match kind {
        "boneRotation" => Ok((0x98E1_750C, 0, 4)),
        "boneTranslation" => Ok((0xF791_A95F, 2, 3)),
        "boneScale" => Ok((0x7AAA_9F60, 2, 3)),
        "genericControl" => Ok((0x2DEE_FADD, 4, 1)),
        _ => Err(StudioError::invalid_format(format!(
            "unknown track kind '{kind}'"
        ))),
    }
}

fn bone_hash(val: &serde_json::Value) -> StudioResult<u32> {
    match val {
        serde_json::Value::Number(n) => {
            let u = n.as_u64().ok_or_else(|| {
                StudioError::invalid_format("bone hash must be a non-negative integer")
            })?;
            u32::try_from(u).map_err(|_| {
                StudioError::invalid_format("bone hash does not fit in u32")
            })
        }
        serde_json::Value::String(s) => {
            let t = s.trim();
            if let Some(hex) = t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")) {
                u32::from_str_radix(hex, 16)
                    .map_err(|_| StudioError::invalid_format(format!("invalid hex bone '{t}'")))
            } else if !t.is_empty() && t.bytes().all(|b| b.is_ascii_digit()) {
                t.parse::<u32>()
                    .map_err(|_| StudioError::invalid_format(format!("invalid bone id '{t}'")))
            } else if !t.is_empty() {
                Ok(joaat32(t))
            } else {
                Err(StudioError::invalid_format("bone name is empty"))
            }
        }
        _ => Err(StudioError::invalid_format(
            "bone must be a bone name, integer ID, or 0x hash",
        )),
    }
}

/// Flip each sample onto the previous sample's hemisphere, then restore `w >= 0`.
///
/// `w == 0` is the only place two stored signs are the same rotation. Crossing
/// that boundary without this pass quantizes a sign jump the decoder cannot undo.
fn align_hemisphere(series: &mut [Vec<f64>]) {
    for i in 1..series.len() {
        if series[i].len() < 4 || series[i - 1].len() < 4 {
            continue;
        }
        let dot = (0..4)
            .map(|c| series[i - 1][c] * series[i][c])
            .sum::<f64>();
        if dot < 0.0 {
            for c in 0..4 {
                series[i][c] = -series[i][c];
            }
            let q = canonical_quat([series[i][0], series[i][1], series[i][2], series[i][3]]);
            series[i] = q.to_vec();
        }
    }
}

fn canonical_quat(xyzw: [f64; 4]) -> [f64; 4] {
    let n = (xyzw[0] * xyzw[0] + xyzw[1] * xyzw[1] + xyzw[2] * xyzw[2] + xyzw[3] * xyzw[3]).sqrt();
    if !n.is_finite() || n == 0.0 {
        return [0.0, 0.0, 0.0, 1.0];
    }
    let mut q = [xyzw[0] / n, xyzw[1] / n, xyzw[2] / n, xyzw[3] / n];
    if q[3] < 0.0 {
        for c in &mut q {
            *c = -*c;
        }
    }
    q
}

fn qmul(a: [f64; 4], b: [f64; 4]) -> [f64; 4] {
    [
        a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
        a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
        a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
    ]
}

fn parse_keyframe(kind: &str, ncomp: usize, raw: &serde_json::Value) -> StudioResult<Vec<f64>> {
    if ncomp == 1 {
        if let Some(n) = raw.as_f64() {
            return Ok(vec![n]);
        }
    }
    let arr = raw
        .as_array()
        .ok_or_else(|| StudioError::invalid_format(format!("{kind} keyframe must be an array")))?;
    if arr.len() < ncomp {
        return Err(StudioError::invalid_format(format!(
            "{kind} keyframe needs {ncomp} numbers"
        )));
    }
    let mut out = Vec::with_capacity(ncomp);
    for v in &arr[..ncomp] {
        let f = v
            .as_f64()
            .filter(|x| x.is_finite())
            .ok_or_else(|| StudioError::invalid_format("keyframe component must be finite"))?;
        out.push(f);
    }
    if kind == "boneRotation" {
        let q = canonical_quat([out[0], out[1], out[2], out[3]]);
        return Ok(q.to_vec());
    }
    Ok(out)
}

fn resample(keys: &[Vec<f64>], frames: usize) -> Vec<Vec<f64>> {
    if keys.len() == frames {
        return keys.to_vec();
    }
    if keys.len() == 1 {
        return vec![keys[0].clone(); frames];
    }
    if frames == 1 {
        return vec![keys[0].clone()];
    }
    let mut out = Vec::with_capacity(frames);
    let last = keys.len() - 1;
    let width = keys[0].len();
    for i in 0..frames {
        let t = (i * last) as f64 / (frames - 1) as f64;
        let a = t.floor() as usize;
        let b = (a + 1).min(last);
        let f = t - a as f64;
        if width == 4 {
            let aq = [keys[a][0], keys[a][1], keys[a][2], keys[a][3]];
            let mut bq = [keys[b][0], keys[b][1], keys[b][2], keys[b][3]];
            let dot = aq[0] * bq[0] + aq[1] * bq[1] + aq[2] * bq[2] + aq[3] * bq[3];
            if dot < 0.0 {
                for c in &mut bq {
                    *c = -*c;
                }
            }
            let mixed = canonical_quat([
                aq[0] * (1.0 - f) + bq[0] * f,
                aq[1] * (1.0 - f) + bq[1] * f,
                aq[2] * (1.0 - f) + bq[2] * f,
                aq[3] * (1.0 - f) + bq[3] * f,
            ]);
            out.push(mixed.to_vec());
        } else {
            let mut mixed = Vec::with_capacity(width);
            for c in 0..width {
                mixed.push(keys[a][c] * (1.0 - f) + keys[b][c] * f);
            }
            out.push(mixed);
        }
    }
    out
}

enum ChanPayload {
    Kind0([f32; 3]),
    Kind2(f32),
    Kind4 {
        nbits: u32,
        quantum: f32,
        offset: f32,
        packed: Vec<u32>,
    },
    Kind7,
}

struct Chan {
    kind: usize,
    track: usize,
    slot: usize,
    payload: ChanPayload,
}

fn quantize(values: &[f64], bits: u32) -> (u32, f32, f32, Vec<u32>) {
    let lo = values.iter().copied().fold(f64::INFINITY, f64::min);
    let hi = values.iter().copied().fold(f64::NEG_INFINITY, f64::max);
    let levels = ((1u64 << bits) - 1) as f64;
    let span = hi - lo;
    if span == 0.0 || levels <= 0.0 {
        return (bits, 0.0, lo as f32, vec![0; values.len()]);
    }
    let quantum = span / levels;
    let packed = values
        .iter()
        .map(|&v| {
            let q = ((v - lo) / quantum).round().clamp(0.0, levels) as u32;
            q
        })
        .collect();
    (bits, quantum as f32, lo as f32, packed)
}

fn build_block(channels: &[Chan], start: usize, frames: usize, track_count: usize) -> Vec<u8> {
    let mut grouped: [Vec<&Chan>; 11] = Default::default();
    for ch in channels {
        grouped[ch.kind].push(ch);
    }
    let mut params = Vec::new();
    let mut bit_rows: Vec<Vec<u8>> = vec![Vec::new(); frames];
    let mut total_bits: usize = 0;

    for (kind, items) in grouped.iter().enumerate() {
        for ch in items {
            match (&ch.payload, kind) {
                (ChanPayload::Kind0(v), 0) => {
                    for c in v {
                        params.extend_from_slice(&c.to_le_bytes());
                    }
                }
                (ChanPayload::Kind2(v), 2) => {
                    params.extend_from_slice(&v.to_le_bytes());
                }
                (
                    ChanPayload::Kind4 {
                        nbits,
                        quantum,
                        offset,
                        packed,
                    },
                    4,
                ) => {
                    params.extend_from_slice(&nbits.to_le_bytes());
                    params.extend_from_slice(&quantum.to_le_bytes());
                    params.extend_from_slice(&offset.to_le_bytes());
                    total_bits += *nbits as usize;
                    for (fi, row) in bit_rows.iter_mut().enumerate() {
                        let word = packed[start + fi];
                        for b in 0..*nbits {
                            row.push(((word >> b) & 1) as u8);
                        }
                    }
                }
                (ChanPayload::Kind7, 7) => {}
                _ => {}
            }
        }
    }

    let (frame_blob, frame_len) = if total_bits == 0 || frames == 0 {
        (Vec::new(), 0usize)
    } else {
        let flen = ((total_bits + 31) / 32) * 4;
        let mut out = vec![0u8; flen * frames];
        for (fi, bits) in bit_rows.iter().enumerate() {
            let base = fi * flen;
            for (i, &bit) in bits.iter().enumerate() {
                if bit != 0 {
                    out[base + (i >> 3)] |= 1 << (i & 7);
                }
            }
        }
        (out, flen)
    };

    let mut tail = Vec::new();
    for items in &grouped {
        tail.extend_from_slice(&(items.len() as u16).to_le_bytes());
    }
    let sentinel = ((track_count & 0x3FFF) as u16) << 2;
    for items in &grouped {
        for ch in items {
            let entry = (((ch.track & 0x3FFF) as u16) << 2) | ((ch.slot & 3) as u16);
            tail.extend_from_slice(&entry.to_le_bytes());
        }
        let pad = (4 - (items.len() % 4)) % 4;
        for _ in 0..pad {
            tail.extend_from_slice(&sentinel.to_le_bytes());
        }
    }

    let mut data = Vec::with_capacity(params.len() + frame_blob.len() + tail.len());
    data.extend_from_slice(&params);
    data.extend_from_slice(&frame_blob);
    data.extend_from_slice(&tail);

    let mut header = Vec::with_capacity(32 + data.len());
    header.extend_from_slice(&0u32.to_le_bytes());
    header.extend_from_slice(&(data.len() as u32).to_le_bytes());
    header.extend_from_slice(&0u32.to_le_bytes());
    header.extend_from_slice(&(params.len() as u32).to_le_bytes());
    header.extend_from_slice(&(data.len() as u32).to_le_bytes());
    header.extend_from_slice(&2u16.to_le_bytes());
    header.extend_from_slice(&(frames as u16).to_le_bytes());
    header.extend_from_slice(&(frame_len as u16).to_le_bytes());
    header.extend_from_slice(&0u16.to_le_bytes());
    header.extend_from_slice(&((total_bits & 0xFFFF) as u16).to_le_bytes());
    header.push(11u8);
    header.push(0u8);
    header.extend_from_slice(&data);
    header
}

struct Img(Vec<u8>);

impl Img {
    fn new() -> Self {
        Self(Vec::new())
    }
    fn align(&mut self, n: usize) {
        while self.0.len() % n != 0 {
            self.0.push(0);
        }
    }
    fn here(&self) -> usize {
        self.0.len()
    }
    fn raw(&mut self, data: &[u8]) -> usize {
        let off = self.0.len();
        self.0.extend_from_slice(data);
        off
    }
    fn zeros(&mut self, n: usize) -> usize {
        let off = self.0.len();
        self.0.resize(off + n, 0);
        off
    }
    fn patch(&mut self, at: usize, data: &[u8]) {
        self.0[at..at + data.len()].copy_from_slice(data);
    }
    fn p64(&mut self, at: usize, off: Option<usize>) {
        let v = off.map(|o| VBASE + o as u64).unwrap_or(0);
        self.patch(at, &v.to_le_bytes());
    }
    fn u16(&mut self, at: usize, v: u16) {
        self.patch(at, &v.to_le_bytes());
    }
    fn u32(&mut self, at: usize, v: u32) {
        self.patch(at, &v.to_le_bytes());
    }
    fn u64(&mut self, at: usize, v: u64) {
        self.patch(at, &v.to_le_bytes());
    }
    fn f32(&mut self, at: usize, v: f32) {
        self.patch(at, &v.to_le_bytes());
    }
}

fn wrap_rsc8(mut system: Vec<u8>) -> StudioResult<Vec<u8>> {
    if system.len() > MAX_SYSTEM {
        return Err(StudioError::invalid_format(format!(
            "compiled .zcd system image is {} bytes (max 0x{MAX_SYSTEM:X})",
            system.len()
        )));
    }
    let pad = (16 - (system.len() % 16)) % 16;
    system.resize(system.len() + pad, 0);
    let version: u32 = 0x1F00 | ((SYS_FLAGS_LOW & 0xF) << 4) | (GFX_FLAGS_LOW & 0xF);
    let sys_flags: u32 = (SYS_FLAGS_LOW & 0x8000_000F) | (system.len() as u32);
    let gfx_flags: u32 = GFX_FLAGS_LOW & 0xF;
    let mut out = Vec::with_capacity(16 + system.len());
    out.extend_from_slice(&RSC8_MAGIC.to_le_bytes());
    out.extend_from_slice(&version.to_le_bytes());
    out.extend_from_slice(&sys_flags.to_le_bytes());
    out.extend_from_slice(&gfx_flags.to_le_bytes());
    out.extend_from_slice(&system);
    Ok(out)
}

/// Compile a `.vanim.json` spec into a standalone add-on `.zcd` (RSC8 `0x41`).
pub fn compile_vanim_spec(spec: &VanimSpec) -> StudioResult<Vec<u8>> {
    let dict_name = spec.dict.trim();
    if dict_name.is_empty() {
        return Err(StudioError::invalid_format("dictionary name is empty"));
    }
    if spec.clips.is_empty() {
        return Err(StudioError::invalid_format("clips list is empty"));
    }
    let bucket_count = 11usize;
    let skel_root_hash = joaat32("skel_root");

    struct PreparedClip {
        hash: u32,
        anim_hash: u32,
        tracks: Vec<(u32, u32, u32)>,
        blocks: Vec<Vec<u8>>,
        frames: usize,
        duration: f32,
        clip_text: String,
        anim_text: String,
        clip_off: usize,
        anim_off: usize,
    }

    let mut prepared = Vec::with_capacity(spec.clips.len());
    for clip in &spec.clips {
        let cname = clip.name.trim();
        if cname.is_empty() {
            return Err(StudioError::invalid_format("clip name is empty"));
        }
        let fps = clip.fps.unwrap_or(spec.fps);
        if !fps.is_finite() || fps <= 0.0 {
            return Err(StudioError::invalid_format(format!("{cname}: fps must be > 0")));
        }
        let root_space = clip.root_space.as_str();
        if !matches!(root_space, "relative" | "native") {
            return Err(StudioError::invalid_format(format!(
                "{cname}: root_space must be relative or native"
            )));
        }
        let mut raw_tracks = clip.tracks.clone();
        if root_space == "relative"
            && !raw_tracks.iter().any(|t| {
                t.kind == "boneRotation"
                    && bone_hash(&t.bone).is_ok_and(|h| h == 0 || h == skel_root_hash)
            })
        {
            raw_tracks.push(VanimTrackSpec {
                bone: serde_json::json!("skel_root"),
                kind: "boneRotation".into(),
                keyframes: vec![serde_json::json!([0.0, 0.0, 0.0, 1.0])],
            });
        }
        let frames = clip.frames.unwrap_or_else(|| {
            raw_tracks
                .iter()
                .map(|t| t.keyframes.len())
                .max()
                .unwrap_or(2)
                .max(2)
        });
        if !(1..=65535).contains(&frames) {
            return Err(StudioError::invalid_format(format!(
                "{cname}: frames must be in 1..=65535"
            )));
        }

        let mut keyed = Vec::with_capacity(raw_tracks.len());
        for tr in &raw_tracks {
            let (kind_hash, fmt, ncomp) = track_meta(&tr.kind)?;
            let bhash = bone_hash(&tr.bone)?;
            keyed.push((kind_hash, bhash, fmt, ncomp, tr));
        }
        keyed.sort_by_key(|item| (item.0, item.1));

        let mut built_tracks = Vec::with_capacity(keyed.len());
        let mut channels = Vec::new();
        for (ti, (kind_hash, bhash, fmt, ncomp, tr)) in keyed.into_iter().enumerate() {
            if tr.keyframes.is_empty() {
                return Err(StudioError::invalid_format(format!(
                    "{cname}: track {ti} has no keyframes"
                )));
            }
            let keys: StudioResult<Vec<Vec<f64>>> = tr
                .keyframes
                .iter()
                .map(|k| parse_keyframe(&tr.kind, ncomp, k))
                .collect();
            let mut series = resample(&keys?, frames);
            if tr.kind == "boneRotation"
                && (bhash == 0 || bhash == skel_root_hash)
                && root_space == "relative"
            {
                for q in &mut series {
                    let comp = canonical_quat(qmul([0.0, 0.0, -1.0, 0.0], [q[0], q[1], q[2], q[3]]));
                    *q = comp.to_vec();
                }
            }
            if tr.kind == "boneRotation" {
                align_hemisphere(&mut series);
            }
            built_tracks.push((bhash, kind_hash, fmt));
            let is_const = series.iter().all(|s| {
                s.iter()
                    .zip(series[0].iter())
                    .all(|(a, b)| (a - b).abs() <= 1e-6)
            });
            if tr.kind == "boneRotation" && is_const {
                channels.push(Chan {
                    kind: 0,
                    track: ti,
                    slot: 0,
                    payload: ChanPayload::Kind0([
                        series[0][0] as f32,
                        series[0][1] as f32,
                        series[0][2] as f32,
                    ]),
                });
                continue;
            }
            let width = if ncomp == 1 { 1 } else { 3 };
            for slot in 0..width {
                let col: Vec<f64> = series.iter().map(|s| s[slot]).collect();
                if col.iter().all(|&v| (v - col[0]).abs() <= 1e-6) {
                    channels.push(Chan {
                        kind: 2,
                        track: ti,
                        slot,
                        payload: ChanPayload::Kind2(col[0] as f32),
                    });
                } else {
                    let (nbits, quantum, offset, packed) = quantize(&col, DEFAULT_BITS);
                    channels.push(Chan {
                        kind: 4,
                        track: ti,
                        slot,
                        payload: ChanPayload::Kind4 {
                            nbits,
                            quantum,
                            offset,
                            packed,
                        },
                    });
                }
            }
            if tr.kind == "boneRotation" {
                channels.push(Chan {
                    kind: 7,
                    track: ti,
                    slot: 3,
                    payload: ChanPayload::Kind7,
                });
            }
        }

        // Adjacent blocks share their boundary sample.
        const BLOCK_FRAMES: usize = 60;
        let blocks = (0..frames.saturating_sub(1).max(1))
            .step_by(BLOCK_FRAMES - 1)
            .map(|start| {
                let count = (frames - start).min(BLOCK_FRAMES);
                build_block(&channels, start, count, built_tracks.len())
            })
            .collect();
        let duration = ((frames.saturating_sub(1)) as f32) / fps;
        let anim_name = format!("{dict_name}@{cname}");
        prepared.push(PreparedClip {
            hash: joaat32(cname),
            anim_hash: joaat32(&anim_name),
            tracks: built_tracks,
            blocks,
            frames,
            duration,
            clip_text: format!("pack:/{cname}.clip"),
            anim_text: format!("pack:/{anim_name}.anim"),
            clip_off: 0,
            anim_off: 0,
        });
    }

    let dict_hash = joaat32(dict_name);
    let anim_dict_name = format!("{dict_name}-0");
    let anim_dict_hash = joaat32(&anim_dict_name);
    let mut img = Img::new();

    let dict_at = img.zeros(0xB0);
    let clip_at: Vec<usize> = (0..prepared.len()).map(|_| img.zeros(0x90)).collect();
    let adict_at = img.zeros(0x70);
    let anim_at: Vec<usize> = (0..prepared.len()).map(|_| img.zeros(0x70)).collect();

    let mut block_arr_at = Vec::with_capacity(prepared.len());
    for clip in &prepared {
        img.align(8);
        block_arr_at.push(img.zeros(8 * clip.blocks.len()));
    }
    let mut track_at = Vec::with_capacity(prepared.len());
    for clip in &prepared {
        img.align(8);
        if clip.tracks.is_empty() {
            track_at.push(img.here());
        } else {
            let mut raw = Vec::with_capacity(clip.tracks.len() * 12);
            for &(b, k, f) in &clip.tracks {
                raw.extend_from_slice(&b.to_le_bytes());
                raw.extend_from_slice(&k.to_le_bytes());
                raw.extend_from_slice(&f.to_le_bytes());
            }
            let off = img.raw(&raw);
            if raw.len() % 8 != 0 {
                img.zeros(8 - (raw.len() % 8));
            }
            track_at.push(off);
        }
    }

    img.align(8);
    let clip_tags_at: Vec<usize> = (0..prepared.len()).map(|_| img.zeros(0x30)).collect();
    let clip_props_at: Vec<usize> = (0..prepared.len()).map(|_| img.zeros(0x30)).collect();
    img.align(8);
    let clip_node_at: Vec<usize> = (0..prepared.len()).map(|_| img.zeros(0x18)).collect();
    let anim_node_at: Vec<usize> = (0..prepared.len()).map(|_| img.zeros(0x18)).collect();
    img.align(8);
    let clip_buckets = img.zeros(8 * bucket_count);
    let anim_buckets = img.zeros(8 * bucket_count);
    let entry_at = img.zeros(0x10);

    let mut part_at = Vec::with_capacity(prepared.len());
    let mut layer_at = Vec::with_capacity(prepared.len());
    for _ in &prepared {
        img.align(8);
        part_at.push(img.zeros(0x18));
        img.align(8);
        layer_at.push(img.zeros(0x38));
    }

    let mut block_at = Vec::with_capacity(prepared.len());
    for clip in &prepared {
        let mut offsets = Vec::with_capacity(clip.blocks.len());
        for block in &clip.blocks {
            img.align(16);
            offsets.push(img.raw(block));
        }
        block_at.push(offsets);
    }

    img.align(16);
    let mut strings: HashMap<String, usize> = HashMap::new();
    let mut add_str = |img: &mut Img, text: &str| -> usize {
        if let Some(&off) = strings.get(text) {
            return off;
        }
        let mut cstr = text.as_bytes().to_vec();
        cstr.push(0);
        let off = img.raw(&cstr);
        strings.insert(text.to_string(), off);
        off
    };

    let name_off = add_str(&mut img, dict_name);
    let adict_name_off = add_str(&mut img, &anim_dict_name);
    for clip in &mut prepared {
        clip.clip_off = add_str(&mut img, &clip.clip_text);
        clip.anim_off = add_str(&mut img, &clip.anim_text);
    }

    img.align(16);
    let page_map_at = img.zeros(0x20);
    img.patch(page_map_at + 0x08, &[1u8]);

    // Dictionary header
    img.p64(dict_at + 0x08, Some(page_map_at));
    img.p64(dict_at + 0x38, Some(name_off));
    img.u16(dict_at + 0x40, dict_name.len() as u16);
    img.u16(dict_at + 0x42, (dict_name.len() + 1) as u16);
    img.u32(dict_at + 0x44, 1);
    img.p64(dict_at + 0x48, Some(clip_buckets));
    img.u32(dict_at + 0x50, bucket_count as u32);
    img.u16(dict_at + 0x58, prepared.len() as u16);
    img.u32(dict_at + 0x5C, 0x0100_0000);
    img.u32(dict_at + 0x68, dict_hash);
    img.u32(dict_at + 0x6C, 2);
    img.p64(dict_at + 0x70, Some(entry_at));
    img.u16(dict_at + 0x78, 1);
    img.u16(dict_at + 0x7A, 1);
    img.u32(dict_at + 0x90, prepared.len() as u32);
    img.u32(dict_at + 0x94, 0x0100_0000);

    // Clip hash buckets: ((dict_hash << 32) | clip_hash) % bucket_count
    let mut next_of: Vec<Option<usize>> = vec![None; prepared.len()];
    let mut slot_head: Vec<Option<usize>> = vec![None; bucket_count];
    for (i, clip) in prepared.iter().enumerate() {
        let key64 = ((dict_hash as u64) << 32) | (clip.hash as u64);
        let slot = (key64 % bucket_count as u64) as usize;
        next_of[i] = slot_head[slot];
        slot_head[slot] = Some(i);
    }
    for (slot, head) in slot_head.iter().enumerate() {
        if let Some(h) = head {
            img.p64(clip_buckets + slot * 8, Some(clip_node_at[*h]));
        }
    }
    for (i, clip) in prepared.iter().enumerate() {
        img.u32(clip_node_at[i], clip.hash);
        img.u32(clip_node_at[i] + 4, dict_hash);
        img.p64(clip_node_at[i] + 0x08, Some(clip_at[i]));
        img.p64(
            clip_node_at[i] + 0x10,
            next_of[i].map(|n| clip_node_at[n]),
        );
    }

    // Anim dictionary
    img.p64(adict_at + 0x38, Some(adict_name_off));
    img.u16(adict_at + 0x40, anim_dict_name.len() as u16);
    img.u16(adict_at + 0x42, (anim_dict_name.len() + 1) as u16);
    img.u32(adict_at + 0x44, 1);
    img.p64(adict_at + 0x48, Some(anim_buckets));
    img.u32(adict_at + 0x50, bucket_count as u32);
    img.u16(adict_at + 0x58, prepared.len() as u16);
    img.u32(adict_at + 0x68, anim_dict_hash);
    img.u32(adict_at + 0x6C, 2);

    let mut anim_next: Vec<Option<usize>> = vec![None; prepared.len()];
    let mut anim_head: Vec<Option<usize>> = vec![None; bucket_count];
    for (i, clip) in prepared.iter().enumerate() {
        let slot = (clip.anim_hash as usize) % bucket_count;
        anim_next[i] = anim_head[slot];
        anim_head[slot] = Some(i);
    }
    for (slot, head) in anim_head.iter().enumerate() {
        if let Some(h) = head {
            img.p64(anim_buckets + slot * 8, Some(anim_node_at[*h]));
        }
    }
    for (i, clip) in prepared.iter().enumerate() {
        img.u32(anim_node_at[i], clip.anim_hash);
        img.u32(anim_node_at[i] + 4, 0);
        img.p64(anim_node_at[i] + 0x08, Some(anim_at[i]));
        img.p64(
            anim_node_at[i] + 0x10,
            anim_next[i].map(|n| anim_node_at[n]),
        );
    }

    img.p64(entry_at, Some(adict_at));
    img.u32(entry_at + 0x08, anim_dict_hash);
    img.u32(entry_at + 0x0C, 1);

    for (i, clip) in prepared.iter().enumerate() {
        let c = clip_at[i];
        img.u32(c + 0x10, 1);
        img.p64(c + 0x18, Some(dict_at));
        img.u32(c + 0x20, 2);
        img.p64(c + 0x28, Some(clip.clip_off));
        img.u16(c + 0x30, clip.clip_text.len() as u16);
        img.u16(c + 0x32, (clip.clip_text.len() + 1) as u16);
        img.u32(c + 0x34, 1);
        img.p64(c + 0x40, Some(clip_tags_at[i]));
        img.p64(c + 0x48, Some(clip_props_at[i]));
        img.p64(clip_tags_at[i] + 0x10, Some(c));
        img.u64(clip_tags_at[i] + 0x20, 1);
        img.p64(clip_props_at[i] + 0x10, Some(c));
        img.u64(clip_props_at[i] + 0x20, 1);
        img.u32(c + 0x58, clip.hash);
        img.u32(c + 0x5C, dict_hash);
        img.p64(c + 0x68, Some(part_at[i]));
        img.u16(c + 0x70, 1);
        img.u16(c + 0x72, 1);
        img.f32(c + 0x78, clip.duration);

        img.p64(part_at[i], Some(layer_at[i]));
        img.u16(part_at[i] + 0x08, 1);
        img.u16(part_at[i] + 0x0A, 1);
        img.f32(part_at[i] + 0x10, clip.duration);

        img.p64(layer_at[i], Some(anim_at[i]));
        img.u32(layer_at[i] + 0x08, clip.anim_hash);
        img.f32(layer_at[i] + 0x28, 0.0);
        img.f32(layer_at[i] + 0x2C, clip.duration);
        img.f32(layer_at[i] + 0x30, 1.0);

        let a = anim_at[i];
        img.u64(a + 0x10, 2);
        img.p64(a + 0x18, Some(adict_at));
        img.u16(a + 0x20, 0x0140);
        img.u16(a + 0x22, 0);
        img.u16(a + 0x24, clip.frames as u16);
        img.u16(a + 0x26, clip.frames as u16);
        img.f32(a + 0x28, clip.duration);
        img.u32(a + 0x2C, 0);
        img.p64(a + 0x30, Some(clip.anim_off));
        img.u32(
            a + 0x48,
            clip.blocks.iter().map(Vec::len).max().unwrap_or(0) as u32,
        );
        img.p64(a + 0x50, Some(block_arr_at[i]));
        img.u16(a + 0x58, clip.blocks.len() as u16);
        img.u16(a + 0x5A, 1);
        if !clip.tracks.is_empty() {
            img.p64(a + 0x60, Some(track_at[i]));
        }
        img.u16(a + 0x68, clip.tracks.len() as u16);
        img.u16(a + 0x6A, clip.tracks.len() as u16);
        for (j, &offset) in block_at[i].iter().enumerate() {
            img.p64(block_arr_at[i] + 8 * j, Some(offset));
        }
    }

    wrap_rsc8(img.0)
}

/// Compile a `.vanim.json` string into add-on `.zcd` bytes + normalized dict name.
pub fn compile_vanim_json(text: &str) -> StudioResult<(String, Vec<u8>)> {
    let spec: VanimSpec = serde_json::from_str(text.trim_start_matches('\u{FEFF}'))
        .map_err(|e| StudioError::invalid_format(format!("invalid .vanim.json: {e}")))?;
    let bytes = compile_vanim_spec(&spec)?;
    Ok((spec.dict.trim().to_string(), bytes))
}

fn bone_rot_quat(rot_deg: [f32; 3], weight: f32) -> [f64; 4] {
    let [rx, ry, rz] = rot_deg.map(|v| (v as f64) * std::f64::consts::PI / 360.0);
    let qz = [0.0, 0.0, rz.sin(), rz.cos()];
    let qy = [0.0, ry.sin(), 0.0, ry.cos()];
    let qx = [rx.sin(), 0.0, 0.0, rx.cos()];
    let q = canonical_quat(qmul(qmul(qz, qy), qx));
    let angle = q[3].clamp(-1.0, 1.0).acos();
    let s = angle.sin();
    if s < 1e-8 {
        [0.0, 0.0, 0.0, 1.0]
    } else {
        let k = (angle * weight as f64).sin() / s;
        canonical_quat([q[0] * k, q[1] * k, q[2] * k, (angle * weight as f64).cos()])
    }
}

fn slerp_quat(a: [f64; 4], mut b: [f64; 4], t: f64) -> [f64; 4] {
    let mut dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if dot < 0.0 {
        dot = -dot;
        for c in &mut b {
            *c = -*c;
        }
    }
    if dot > 0.9995 {
        return canonical_quat([
            a[0] + (b[0] - a[0]) * t,
            a[1] + (b[1] - a[1]) * t,
            a[2] + (b[2] - a[2]) * t,
            a[3] + (b[3] - a[3]) * t,
        ]);
    }
    let theta = dot.clamp(-1.0, 1.0).acos();
    let sin_t = theta.sin();
    let w0 = ((1.0 - t) * theta).sin() / sin_t;
    let w1 = (t * theta).sin() / sin_t;
    canonical_quat([
        a[0] * w0 + b[0] * w1,
        a[1] * w0 + b[1] * w1,
        a[2] * w0 + b[2] * w1,
        a[3] * w0 + b[3] * w1,
    ])
}

/// One authored keyframe from the 3D FK Pose Studio timeline.
#[derive(Debug, Clone)]
pub struct FkAnimKeyframe {
    pub frame: usize,
    pub bones: Vec<(u32, [f32; 3], f32, f32)>,
}

/// Compile a multi-keyframe 3D FK animation timeline into a real add-on `.zcd`.
pub fn compile_fk_anim_zcd(
    dict_name: &str,
    clip_name: &str,
    fps: f32,
    total_frames: usize,
    keyframes: &[FkAnimKeyframe],
) -> StudioResult<Vec<u8>> {
    if keyframes.is_empty() {
        return Err(StudioError::invalid_format(
            "at least one keyframe is required",
        ));
    }
    if !fps.is_finite() || fps <= 0.0 || fps > 120.0 {
        return Err(StudioError::invalid_format("fps must be between 1 and 120"));
    }
    if !(2..=65535).contains(&total_frames) {
        return Err(StudioError::invalid_format(
            "FK timeline must have 2..=65535 frames",
        ));
    }
    let frames = total_frames;
    let mut sorted = keyframes.to_vec();
    sorted.sort_by_key(|k| k.frame);
    // Resolve before collecting tracks so old tag-only and named keys interpolate together.
    for key in &mut sorted {
        for (id, _, _, _) in &mut key.bones {
            if let Some(name) = crate::pose::ped_bone_name(*id) {
                *id = joaat32(name);
            }
        }
    }
    // Validate finite inputs and collect every bone touched across any keyframe.
    let mut active_rot_bones: Vec<u32> = Vec::new();
    let mut active_scale_bones: Vec<u32> = Vec::new();
    for kf in &sorted {
        for &(bone_id, rot_deg, scale, weight) in &kf.bones {
            if !rot_deg.iter().all(|v| v.is_finite()) || !scale.is_finite() || !weight.is_finite() {
                return Err(StudioError::invalid_format(
                    "keyframe values must be finite",
                ));
            }
            if rot_deg.iter().any(|v| v.abs() > 1e-4)
                && weight > 1e-4
                && !active_rot_bones.contains(&bone_id)
            {
                active_rot_bones.push(bone_id);
            }
            if (scale - 1.0).abs() > 1e-4 && weight > 1e-4 && !active_scale_bones.contains(&bone_id)
            {
                active_scale_bones.push(bone_id);
            }
        }
    }

    let bone_at = |kf: &FkAnimKeyframe, id: u32| -> ([f64; 4], f64) {
        if let Some(&(_, rot, scale, weight)) = kf.bones.iter().find(|b| b.0 == id) {
            (
                bone_rot_quat(rot, weight),
                1.0 + (scale as f64 - 1.0) * (weight as f64),
            )
        } else {
            ([0.0, 0.0, 0.0, 1.0], 1.0)
        }
    };

    let sample_frame = |f: usize, id: u32| -> ([f64; 4], f64) {
        if sorted.len() == 1 || f <= sorted[0].frame {
            return bone_at(&sorted[0], id);
        }
        if f >= sorted[sorted.len() - 1].frame {
            return bone_at(&sorted[sorted.len() - 1], id);
        }
        for w in sorted.windows(2) {
            if f >= w[0].frame && f <= w[1].frame {
                let span = (w[1].frame - w[0].frame).max(1) as f64;
                let t = (f - w[0].frame) as f64 / span;
                let (q0, s0) = bone_at(&w[0], id);
                let (q1, s1) = bone_at(&w[1], id);
                return (slerp_quat(q0, q1, t), s0 + (s1 - s0) * t);
            }
        }
        bone_at(&sorted[0], id)
    };

    let mut tracks = Vec::new();
    for bone_id in active_rot_bones {
        let keys: Vec<serde_json::Value> = (0..frames)
            .map(|f| serde_json::json!(sample_frame(f, bone_id).0))
            .collect();
        tracks.push(VanimTrackSpec {
            bone: serde_json::json!(bone_id),
            kind: "boneRotation".into(),
            keyframes: keys,
        });
    }
    for bone_id in active_scale_bones {
        let keys: Vec<serde_json::Value> = (0..frames)
            .map(|f| {
                let s = sample_frame(f, bone_id).1;
                serde_json::json!([s, s, s])
            })
            .collect();
        tracks.push(VanimTrackSpec {
            bone: serde_json::json!(bone_id),
            kind: "boneScale".into(),
            keyframes: keys,
        });
    }

    let spec = VanimSpec {
        dict: dict_name.to_string(),
        fps,
        clips: vec![VanimClipSpec {
            name: clip_name.to_string(),
            fps: Some(fps),
            frames: Some(frames),
            root_space: "relative".into(),
            tracks,
        }],
    };
    compile_vanim_spec(&spec)
}

/// Compile 3D FK Pose bone overrides directly into a ready-to-stream add-on `.zcd`.
pub fn compile_fk_pose_zcd(
    dict_name: &str,
    clip_name: &str,
    bones: &[(u32, [f32; 3], f32, f32)],
) -> StudioResult<Vec<u8>> {
    compile_fk_anim_zcd(
        dict_name,
        clip_name,
        30.0,
        30,
        &[FkAnimKeyframe {
            frame: 0,
            bones: bones.to_vec(),
        }],
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::inspect_zcd;

    #[test]
    fn compiles_vanim_json_and_fk_pose_into_valid_rsc8_zcd() {
        let json = r#"{
            "dict": "custom@wave",
            "fps": 30,
            "clips": [{
                "name": "wave_hi",
                "frames": 10,
                "tracks": [{
                    "bone": "skel_r_upperarm",
                    "kind": "boneRotation",
                    "keyframes": [[0, 0, 0, 1], [0, 0, 0.5, 0.866]]
                }]
            }]
        }"#;
        let (dict, bytes) = compile_vanim_json(json).unwrap();
        assert_eq!(dict, "custom@wave");
        assert_eq!(&bytes[..4], b"RSC8");
        let insp = inspect_zcd(&bytes, "custom@wave.zcd").unwrap();
        assert_eq!(insp.clips.len(), 1);
        assert_eq!(insp.clips[0].frame_count, 10);
        assert_eq!(insp.clips[0].track_count, 2); // skel_r_upperarm + compensated skel_root

        let pose_bytes = compile_fk_pose_zcd(
            "custom@salute",
            "salute_pose",
            &[(40269, [0.0, 45.0, -25.0], 1.0, 1.0)],
        )
        .unwrap();
        let pose_insp = inspect_zcd(&pose_bytes, "custom@salute.zcd").unwrap();
        assert_eq!(pose_insp.clips.len(), 1);
        assert!(pose_insp.clips[0].bone_ids.contains(&0x0295_D8F8));
        assert!(!pose_insp.clips[0].bone_ids.contains(&40269));
    }

    #[test]
    fn long_fk_blocks_repeat_the_boundary_frame() {
        let keys = [0, 120].map(|frame| FkAnimKeyframe {
            frame,
            bones: vec![(
                if frame == 0 {
                    40269
                } else {
                    joaat32("skel_r_upperarm")
                },
                [0.0, -(frame as f32), 0.0],
                1.0,
                1.0,
            )],
        });
        let bytes = compile_fk_anim_zcd("wave", "wave", 30.0, 121, &keys).unwrap();
        let report = inspect_zcd(&bytes, "wave.zcd").unwrap();
        assert_eq!(report.clips[0].track_count, 2);
        assert!(report.clips[0].bone_ids.contains(&joaat32("skel_root")));
        let img = &bytes[16..];
        let anim = 0xB0 + 0x90 + 0x70;
        let ptr =
            |at| u64::from_le_bytes(img[at..at + 8].try_into().unwrap()) as usize - VBASE as usize;
        let word = |at| u16::from_le_bytes(img[at..at + 2].try_into().unwrap()) as usize;
        let table = ptr(anim + 0x50);
        assert_eq!(word(anim + 0x58), 3);
        let mut sum = 0;
        let mut previous = None;
        for i in 0..3 {
            let at = ptr(table + i * 8);
            let count = word(at + 22);
            let stride = word(at + 24);
            let start =
                at + 32 + u32::from_le_bytes(img[at + 12..at + 16].try_into().unwrap()) as usize;
            assert!(stride > 0 && count <= 60);
            if let Some(last) = previous {
                assert_eq!(&img[start..start + stride], last);
            }
            previous = Some(&img[start + (count - 1) * stride..start + count * stride]);
            sum += count;
        }
        assert_eq!(sum, 121 + 3 - 1);
    }

    #[test]
    fn joaat_folds_ascii_and_rejects_hashes_past_u32() {
        assert_eq!(joaat32("SKEL_R_UpperArm"), joaat32("skel_r_upperarm"));
        assert_eq!(
            bone_hash(&serde_json::json!("SKEL_R_UpperArm")).unwrap(),
            joaat32("skel_r_upperarm")
        );
        let huge = r#"{
            "dict": "d",
            "clips": [{
                "name": "c",
                "root_space": "native",
                "tracks": [{
                    "bone": 4294967296,
                    "kind": "boneRotation",
                    "keyframes": [[0, 0, 0, 1]]
                }]
            }]
        }"#;
        let err = compile_vanim_json(huge).unwrap_err();
        assert!(err.detail.contains("u32"), "{}", err.detail);
        let wide = r#"{
            "dict": "d",
            "clips": [{
                "name": "c",
                "root_space": "native",
                "tracks": [{
                    "bone": "0x100000000",
                    "kind": "boneRotation",
                    "keyframes": [[0, 0, 0, 1]]
                }]
            }]
        }"#;
        assert!(compile_vanim_json(wide).is_err());
    }
}
