//! `.zcd` clip dictionary. RSC8 version nibble `0x41`, system base `0x50000000`.
//!
//! The walk follows `scripts/stream-anim/zcd_inspect.py`: dictionary buckets,
//! `crClip` kind 2, one layer animation, and the 12-byte track rows.
//! [`decode_clip_keyframes`] reads the sequence blocks themselves: static
//! quaternion / vector / float channels, raw floats, and quantized floats,
//! then stitches the one-frame overlap used by multi-block clips.

use vise_rsc8::unpack_loose;
use vise_studio_api::{ClipSummary, StudioError, StudioResult, SupportBadge};

const VBASE: u64 = 0x5000_0000;
const CLIP_VERSION: u8 = 0x41;

/// Clip summary plus dictionary counts the frozen DTO does not store.
#[derive(Debug, Clone, PartialEq)]
pub struct ClipInspect {
    pub clips: Vec<ClipDetail>,
    pub summary: ClipSummary,
    pub clip_count: u32,
    pub track_count: u32,
    pub bone_ids: Vec<u32>,
    pub version_nibble: u8,
    pub support: SupportBadge,
}

/// Per-clip metadata; aggregate fields on `ClipInspect` remain unchanged.
#[derive(Debug, Clone, PartialEq)]
pub struct ClipDetail {
    pub name: String,
    pub hash: u32,
    pub duration: f32,
    pub frame_count: u32,
    pub track_count: u32,
    pub bone_ids: Vec<u32>,
}

/// Inspect a loose `.zcd`.
///
/// [`SupportBadge::View`] when at least one bone track was read.
/// [`SupportBadge::Donor`] when clips were walked and they have no tracks.
/// [`SupportBadge::Mount`] when the file is RSC8 `0x41` and the dictionary
/// body is not a clip dictionary this reader understands.
pub fn inspect_zcd(bytes: &[u8], name: &str) -> StudioResult<ClipInspect> {
    let image = unpack_loose(bytes)?;
    let nibble = version_nibble(&image.header.resource_type).unwrap_or(0);
    if nibble != CLIP_VERSION {
        return Err(StudioError::invalid_format(format!(
            "resource version nibble is {nibble:#04x}; ClipStore expects 0x41"
        )));
    }
    let sys = image.system_bytes.as_slice();
    match walk(sys) {
        Some(found) => Ok(finish(name, nibble, found)),
        None => Ok(ClipInspect {
            clips: Vec::new(),
            summary: ClipSummary {
                name: name.to_string(),
                duration: 0.0,
                frame_count: 0,
                bone_count: 0,
                additive: false,
            },
            clip_count: 0,
            track_count: 0,
            bone_ids: Vec::new(),
            version_nibble: nibble,
            support: SupportBadge::Mount,
        }),
    }
}

struct Found {
    clips: Vec<ClipDetail>,
    duration: f32,
    frame_count: u32,
    bone_ids: Vec<u32>,
    additive: bool,
    clip_count: u32,
}

fn finish(name: &str, nibble: u8, found: Found) -> ClipInspect {
    let mut unique = found.bone_ids.clone();
    unique.sort_unstable();
    unique.dedup();
    let support = if !found.bone_ids.is_empty() {
        SupportBadge::View
    } else if found.clip_count > 0 {
        SupportBadge::Donor
    } else {
        SupportBadge::Mount
    };
    ClipInspect {
        clips: found.clips,
        summary: ClipSummary {
            name: name.to_string(),
            duration: found.duration,
            frame_count: found.frame_count,
            bone_count: unique.len() as u32,
            additive: found.additive,
        },
        clip_count: found.clip_count,
        track_count: found.bone_ids.len() as u32,
        bone_ids: found.bone_ids,
        version_nibble: nibble,
        support,
    }
}

fn walk(sys: &[u8]) -> Option<Found> {
    if sys.len() < 0xB0 {
        return None;
    }
    sp(sys, 0x08)?;
    let buckets = u32(sys, 0x50)?;
    if buckets == 0 || buckets > 4096 {
        return None;
    }
    let table = sp(sys, 0x48)?;
    let mut found = Found {
        clips: Vec::new(),
        duration: 0.0,
        frame_count: 0,
        bone_ids: Vec::new(),
        additive: false,
        clip_count: 0,
    };
    let mut seen_obj = Vec::new();
    for slot in 0..buckets as usize {
        let mut node = match sp(sys, table + slot * 8) {
            Some(n) => n,
            None => continue,
        };
        let mut guard = 0u32;
        while guard < 4096 {
            guard += 1;
            if node + 0x18 > sys.len() {
                return None;
            }
            let key = u32(sys, node)?;
            let pad = u32(sys, node + 4)?;
            let expect = (((u64::from(pad) << 32) | u64::from(key)) % u64::from(buckets)) as u32;
            if expect != slot as u32 {
                return None;
            }
            let obj = sp(sys, node + 8)?;
            if !seen_obj.contains(&obj) {
                seen_obj.push(obj);
                let before_frames = found.frame_count;
                let before_tracks = found.bone_ids.len();
                read_clip(sys, obj, &mut found)?;
                let name = sp(sys, obj + 0x28)
                    .and_then(|start| {
                        let tail = sys.get(start..start.saturating_add(256).min(sys.len()))?;
                        let end = tail.iter().position(|b| *b == 0)?;
                        Some(String::from_utf8_lossy(&tail[..end]).into_owned())
                    })
                    .unwrap_or_else(|| format!("0x{key:08x}"));
                let name = name
                    .strip_prefix("pack:/")
                    .and_then(|s| s.strip_suffix(".clip"))
                    .unwrap_or(&name)
                    .to_string();
                found.clips.push(ClipDetail {
                    name,
                    hash: u32(sys, obj + 0x58)?,
                    duration: f32(sys, obj + 0x78)?,
                    frame_count: found.frame_count - before_frames,
                    track_count: (found.bone_ids.len() - before_tracks) as u32,
                    bone_ids: found.bone_ids[before_tracks..].to_vec(),
                });
            }
            match sp(sys, node + 0x10) {
                Some(next) => node = next,
                None => break,
            }
        }
    }
    Some(found)
}

fn read_clip(sys: &[u8], off: usize, found: &mut Found) -> Option<()> {
    if off + 0x90 > sys.len() {
        return None;
    }
    if u32(sys, off + 0x20)? != 2 {
        return None;
    }
    sp(sys, off + 0x40)?;
    sp(sys, off + 0x48)?;
    let duration = f32(sys, off + 0x78)?;
    if !duration.is_finite() {
        return None;
    }
    if found.clip_count == 0 {
        found.duration = duration;
    }
    found.clip_count += 1;
    let parts_n = u16(sys, off + 0x70)? as usize;
    if parts_n == 0 {
        return Some(());
    }
    if parts_n > 64 {
        return None;
    }
    let parts = sp(sys, off + 0x68)?;
    for pi in 0..parts_n {
        let part = parts + pi * 0x18;
        if part + 0x18 > sys.len() {
            return None;
        }
        let layers_n = u16(sys, part + 0x08)? as usize;
        if layers_n == 0 {
            continue;
        }
        if layers_n > 64 {
            return None;
        }
        let layers = sp(sys, part)?;
        for li in 0..layers_n {
            let layer = layers + li * 0x38;
            if layer + 0x38 > sys.len() {
                return None;
            }
            let anim = sp(sys, layer)?;
            read_anim(sys, anim, found)?;
        }
    }
    Some(())
}

fn read_anim(sys: &[u8], off: usize, found: &mut Found) -> Option<()> {
    if off + 0x70 > sys.len() {
        return None;
    }
    let flags = u16(sys, off + 0x20)?;
    if flags & 1 != 0 {
        found.additive = true;
    }
    let frames = u32::from(u16(sys, off + 0x24)?);
    found.frame_count = found.frame_count.saturating_add(frames);
    let track_count = u16(sys, off + 0x68)? as usize;
    if track_count == 0 {
        return Some(());
    }
    if track_count > 1024 {
        return None;
    }
    let tracks = sp(sys, off + 0x60)?;
    for i in 0..track_count {
        let row = tracks + i * 12;
        let bone = u32(sys, row)?;
        found.bone_ids.push(bone);
    }
    Some(())
}

fn version_nibble(resource_type: &str) -> Option<u8> {
    let hex = resource_type.rsplit('/').next()?;
    u8::from_str_radix(hex, 16).ok()
}

fn sp(sys: &[u8], at: usize) -> Option<usize> {
    let p = u64(sys, at)?;
    if p == 0 {
        return None;
    }
    if (VBASE..VBASE + sys.len() as u64).contains(&p) {
        Some((p - VBASE) as usize)
    } else {
        None
    }
}

fn u16(buf: &[u8], at: usize) -> Option<u16> {
    Some(u16::from_le_bytes(buf.get(at..at + 2)?.try_into().ok()?))
}

fn u32(buf: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_le_bytes(buf.get(at..at + 4)?.try_into().ok()?))
}

fn u64(buf: &[u8], at: usize) -> Option<u64> {
    Some(u64::from_le_bytes(buf.get(at..at + 8)?.try_into().ok()?))
}

fn f32(buf: &[u8], at: usize) -> Option<f32> {
    Some(f32::from_le_bytes(buf.get(at..at + 4)?.try_into().ok()?))
}

const KIND_ROTATION: u32 = 0x98E1_750C;
const KIND_TRANSLATION: u32 = 0xF791_A95F;
const KIND_SCALE: u32 = 0x7AAA_9F60;
const KIND_GENERIC: u32 = 0x2DEE_FADD;
const MAX_TRACKS: usize = 1024;
const MAX_BLOCKS: usize = 4096;

/// Structural view of one loose `.zcd`. Channel samples live on [`DecodedClip`].
#[derive(Debug, Clone, PartialEq)]
pub struct ParsedZcd {
    pub version_nibble: u8,
    pub clips: Vec<ParsedClip>,
}

/// One clip dictionary entry, in bucket-walk order.
#[derive(Debug, Clone, PartialEq)]
pub struct ParsedClip {
    pub name: String,
    pub hash: u32,
    pub duration: f32,
    pub frame_count: u32,
    pub tracks: Vec<ParsedTrack>,
}

/// Track header before channel samples are expanded.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ParsedTrack {
    pub bone_hash: u32,
    pub bone_name: Option<&'static str>,
    pub kind_hash: u32,
    pub format: u32,
}

/// One clip with rotation, translation, scale, and scalar tracks evaluated per frame.
#[derive(Debug, Clone, PartialEq)]
pub struct DecodedClip {
    pub name: String,
    pub hash: u32,
    pub duration: f32,
    pub frame_count: u32,
    pub tracks: Vec<DecodedTrack>,
}

/// Bone track. `samples.len()` is [`DecodedClip::frame_count`].
#[derive(Debug, Clone, PartialEq)]
pub struct DecodedTrack {
    pub bone_hash: u32,
    /// `Some` when `bone_hash` is a known ped-skeleton tag or the JOAAT32 of its name.
    pub bone_name: Option<&'static str>,
    pub kind_hash: u32,
    pub format: u32,
    pub samples: Vec<TrackSample>,
}

/// One evaluated frame. Rotation is xyzw with `w` reconstructed when the block stores a derived channel.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum TrackSample {
    Rotation([f32; 4]),
    Vec3([f32; 3]),
    Scalar(f32),
}

/// Walk a loose `.zcd` and return clip headers in bucket-walk order.
pub fn parse(bytes: &[u8]) -> Result<ParsedZcd, String> {
    Ok(load(bytes)?.0)
}

/// Decode rotation and translation (and scale / generic) tracks for one clip.
///
/// `clip_index` follows the same bucket walk as [`parse`]. A multi-block animation
/// repeats the last frame of block N as frame 0 of block N+1; the returned
/// samples are the animation frame count, not the sum of the block counts.
pub fn decode_clip_keyframes(bytes: &[u8], clip_index: usize) -> Result<DecodedClip, String> {
    let (_, clips) = load(bytes)?;
    let n = clips.len();
    clips.into_iter().nth(clip_index).ok_or_else(|| {
        format!("clip index {clip_index} is out of range ({n} clips)")
    })
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum SampleShape {
    Rotation,
    Vec3,
    Scalar,
}

struct ClipBuild {
    name: String,
    hash: u32,
    duration: f32,
    anims: Vec<AnimBuild>,
}

struct AnimBuild {
    frames: usize,
    tracks: Vec<(u32, u32, u32)>,
    block_offs: Vec<usize>,
}

struct Channel {
    kind: u8,
    track: usize,
    slot: u8,
    xyz: Option<[f32; 3]>,
    samples: Vec<f32>,
}

struct DecodedBlock {
    frames: usize,
    channels: Vec<Channel>,
}

fn load(bytes: &[u8]) -> Result<(ParsedZcd, Vec<DecodedClip>), String> {
    let image = unpack_loose(bytes).map_err(|err| err.detail)?;
    let nibble = version_nibble(&image.header.resource_type).unwrap_or(0);
    if nibble != CLIP_VERSION {
        return Err(format!(
            "resource version nibble is {nibble:#04x}; ClipStore expects 0x41"
        ));
    }
    let clips = walk_clips(&image.system_bytes)?;
    let mut decoded = Vec::with_capacity(clips.len());
    for clip in clips {
        decoded.push(decode_built(&image.system_bytes, clip)?);
    }
    let parsed = ParsedZcd {
        version_nibble: nibble,
        clips: decoded.iter().map(parsed_clip).collect(),
    };
    Ok((parsed, decoded))
}

fn parsed_clip(clip: &DecodedClip) -> ParsedClip {
    ParsedClip {
        name: clip.name.clone(),
        hash: clip.hash,
        duration: clip.duration,
        frame_count: clip.frame_count,
        tracks: clip
            .tracks
            .iter()
            .map(|track| ParsedTrack {
                bone_hash: track.bone_hash,
                bone_name: track.bone_name,
                kind_hash: track.kind_hash,
                format: track.format,
            })
            .collect(),
    }
}

fn walk_clips(sys: &[u8]) -> Result<Vec<ClipBuild>, String> {
    if sys.len() < 0xB0 {
        return Err("clip dictionary is truncated".into());
    }
    let map = need_ptr(sys, 0x08, "pgBasePageMap")?;
    if map.checked_add(0x20).map(|end| end > sys.len()).unwrap_or(true) {
        return Err("pgBasePageMap is outside the system page".into());
    }
    let buckets = u32_at(sys, 0x50)?;
    if buckets == 0 || buckets > 4096 {
        return Err(format!("bucket count {buckets} is out of range"));
    }
    let table = need_ptr(sys, 0x48, "clip buckets")?;
    let mut clips = Vec::new();
    let mut seen = Vec::new();
    for slot in 0..buckets as usize {
        let slot_at = table
            .checked_add(
                slot.checked_mul(8)
                    .ok_or_else(|| "bucket table offset overflows".to_string())?,
            )
            .ok_or_else(|| "bucket table offset overflows".to_string())?;
        let mut node = match opt_ptr(sys, slot_at, "clip bucket")? {
            Some(node) => node,
            None => continue,
        };
        let mut guard = 0u32;
        loop {
            if guard == 4096 {
                return Err("clip bucket chain exceeds 4096 nodes".into());
            }
            guard += 1;
            if node.checked_add(0x18).map(|end| end > sys.len()).unwrap_or(true) {
                return Err(format!("clip node at {node:#x} is truncated"));
            }
            let key = u32_at(sys, node)?;
            let pad = u32_at(sys, node + 4)?;
            let expect = (((u64::from(pad) << 32) | u64::from(key)) % u64::from(buckets)) as u32;
            if expect != slot as u32 {
                return Err(format!(
                    "clip node at {node:#x} is filed in bucket {slot}, formula expects {expect}"
                ));
            }
            let obj = need_ptr(sys, node + 8, "clip")?;
            if !seen.contains(&obj) {
                seen.push(obj);
                clips.push(parse_clip_build(sys, obj)?);
            }
            match opt_ptr(sys, node + 0x10, "clip chain")? {
                Some(next) => node = next,
                None => break,
            }
        }
    }
    Ok(clips)
}

fn parse_clip_build(sys: &[u8], off: usize) -> Result<ClipBuild, String> {
    if off.checked_add(0x90).map(|end| end > sys.len()).unwrap_or(true) {
        return Err(format!("clip at {off:#x} is truncated"));
    }
    let kind = u32_at(sys, off + 0x20)?;
    if kind != 2 {
        return Err(format!("clip at {off:#x} kind {kind} is not 2"));
    }
    let name_off = need_ptr(sys, off + 0x28, "clip name")?;
    let name = clip_leaf(&read_cstr(sys, name_off)?);
    if name.is_empty() {
        return Err("clip name is empty".into());
    }
    need_ptr(sys, off + 0x40, "crTags")?;
    need_ptr(sys, off + 0x48, "crProperties")?;
    let hash = u32_at(sys, off + 0x58)?;
    let duration = f32_at(sys, off + 0x78)?;
    if !duration.is_finite() {
        return Err(format!("clip '{name}' duration is not finite"));
    }
    if duration < 0.0 {
        return Err(format!("clip '{name}' duration is negative"));
    }
    let parts_n = u16_at(sys, off + 0x70)? as usize;
    if parts_n > 64 {
        return Err(format!("clip '{name}' part count {parts_n} is out of range"));
    }
    let mut anims = Vec::new();
    if parts_n > 0 {
        let parts = need_ptr(sys, off + 0x68, "clip parts")?;
        for pi in 0..parts_n {
            let part = parts
                .checked_add(
                    pi.checked_mul(0x18)
                        .ok_or_else(|| "clip part offset overflows".to_string())?,
                )
                .ok_or_else(|| "clip part offset overflows".to_string())?;
            if part.checked_add(0x18).map(|end| end > sys.len()).unwrap_or(true) {
                return Err(format!("clip '{name}' part {pi} is truncated"));
            }
            let layers_n = u16_at(sys, part + 0x08)? as usize;
            if layers_n == 0 {
                continue;
            }
            if layers_n > 64 {
                return Err(format!("clip '{name}' layer count {layers_n} is out of range"));
            }
            let layers = need_ptr(sys, part, "clip layers")?;
            for li in 0..layers_n {
                let layer = layers
                    .checked_add(
                        li.checked_mul(0x38)
                            .ok_or_else(|| "clip layer offset overflows".to_string())?,
                    )
                    .ok_or_else(|| "clip layer offset overflows".to_string())?;
                if layer.checked_add(0x38).map(|end| end > sys.len()).unwrap_or(true) {
                    return Err(format!("clip '{name}' layer {li} is truncated"));
                }
                let anim = need_ptr(sys, layer, "clip animation")?;
                anims.push(parse_anim_build(sys, anim)?);
            }
        }
    }
    Ok(ClipBuild {
        name,
        hash,
        duration,
        anims,
    })
}

fn parse_anim_build(sys: &[u8], off: usize) -> Result<AnimBuild, String> {
    if off.checked_add(0x70).map(|end| end > sys.len()).unwrap_or(true) {
        return Err(format!("animation at {off:#x} is truncated"));
    }
    let frames = u16_at(sys, off + 0x24)? as usize;
    let block_count = u16_at(sys, off + 0x58)? as usize;
    let track_count = u16_at(sys, off + 0x68)? as usize;
    if block_count > MAX_BLOCKS {
        return Err(format!(
            "animation at {off:#x} block count {block_count} is out of range"
        ));
    }
    if track_count > MAX_TRACKS {
        return Err(format!(
            "animation at {off:#x} track count {track_count} is out of range"
        ));
    }
    let mut block_offs = Vec::with_capacity(block_count);
    if block_count > 0 {
        let arr = need_ptr(sys, off + 0x50, "animation block array")?;
        for i in 0..block_count {
            let at = arr
                .checked_add(
                    i.checked_mul(8)
                        .ok_or_else(|| "block pointer offset overflows".to_string())?,
                )
                .ok_or_else(|| "block pointer offset overflows".to_string())?;
            block_offs.push(need_ptr(sys, at, "animation block")?);
        }
    }
    let mut tracks = Vec::with_capacity(track_count);
    if track_count > 0 {
        let rows = need_ptr(sys, off + 0x60, "animation tracks")?;
        for i in 0..track_count {
            let row = rows
                .checked_add(
                    i.checked_mul(12)
                        .ok_or_else(|| "track row offset overflows".to_string())?,
                )
                .ok_or_else(|| "track row offset overflows".to_string())?;
            tracks.push((u32_at(sys, row)?, u32_at(sys, row + 4)?, u32_at(sys, row + 8)?));
        }
    }
    Ok(AnimBuild {
        frames,
        tracks,
        block_offs,
    })
}

fn decode_built(sys: &[u8], clip: ClipBuild) -> Result<DecodedClip, String> {
    if clip.anims.is_empty() {
        return Ok(DecodedClip {
            name: clip.name,
            hash: clip.hash,
            duration: clip.duration,
            frame_count: 0,
            tracks: Vec::new(),
        });
    }
    let frames = clip.anims[0].frames;
    if clip.anims.iter().any(|anim| anim.frames != frames) {
        return Err(format!(
            "clip '{}' animations disagree on frame count",
            clip.name
        ));
    }
    let mut tracks = Vec::new();
    for anim in &clip.anims {
        let mut blocks = Vec::with_capacity(anim.block_offs.len());
        for off in &anim.block_offs {
            blocks.push(decode_block(sys, *off, anim.tracks.len())?);
        }
        let channels = stitch_blocks(&blocks, frames)?;
        for (index, &(bone, kind, format)) in anim.tracks.iter().enumerate() {
            tracks.push(assemble_track(
                index, bone, kind, format, &channels, frames,
            )?);
        }
    }
    let frame_count = u32::try_from(frames).map_err(|_| "frame count does not fit in u32")?;
    Ok(DecodedClip {
        name: clip.name,
        hash: clip.hash,
        duration: clip.duration,
        frame_count,
        tracks,
    })
}

fn decode_block(sys: &[u8], off: usize, track_count: usize) -> Result<DecodedBlock, String> {
    let _hdr = slice_at(sys, off, 0x20, "animation block header")?;
    let data_len = u32_at(sys, off + 4)? as usize;
    let frame_off = u32_at(sys, off + 0x0C)? as usize;
    let version = u16_at(sys, off + 0x14)?;
    let frames = u16_at(sys, off + 0x16)? as usize;
    let frame_len = u16_at(sys, off + 0x18)? as usize;
    let bit_width = u16_at(sys, off + 0x1C)? as usize;
    let kind_count = *sys
        .get(off + 0x1E)
        .ok_or_else(|| format!("animation block at {off:#x} is truncated"))?;
    if version != 2 {
        return Err(format!(
            "animation block at {off:#x} version {version} is not 2"
        ));
    }
    if kind_count != 11 {
        return Err(format!(
            "animation block at {off:#x} kind count {kind_count} is not 11"
        ));
    }
    let data_at = off
        .checked_add(0x20)
        .ok_or_else(|| "animation block data offset overflows".to_string())?;
    let data = slice_at(sys, data_at, data_len, "animation block data")?;
    if frame_off > data_len {
        return Err(format!(
            "animation block at {off:#x} frame offset is past the block data"
        ));
    }
    let frame_bytes = frames
        .checked_mul(frame_len)
        .ok_or_else(|| "frame region overflows".to_string())?;
    let tail = frame_off
        .checked_add(frame_bytes)
        .ok_or_else(|| "frame region overflows".to_string())?;
    let counts_end = tail
        .checked_add(22)
        .ok_or_else(|| "channel counts overflow".to_string())?;
    if counts_end > data_len {
        return Err(format!(
            "animation block at {off:#x} frame region does not fit"
        ));
    }
    let mut counts = [0usize; 11];
    let channel_limit = track_count.saturating_mul(4);
    for (kind, count) in counts.iter_mut().enumerate() {
        *count = u16_at(data, tail + kind * 2)? as usize;
        if *count > channel_limit {
            return Err(format!(
                "animation block at {off:#x} kind {kind} channel count {count} is out of range"
            ));
        }
    }
    let sentinel = ((track_count & 0x3FFF) as u16) << 2;
    let mut pos = counts_end;
    let mut items = Vec::with_capacity(11);
    for (kind, &count) in counts.iter().enumerate() {
        let pad = (4 - (count % 4)) % 4;
        let padded = count
            .checked_add(pad)
            .ok_or_else(|| "channel table overflows".to_string())?;
        let bytes = padded
            .checked_mul(2)
            .ok_or_else(|| "channel table overflows".to_string())?;
        let end = pos
            .checked_add(bytes)
            .ok_or_else(|| "channel table overflows".to_string())?;
        if end > data_len {
            return Err(format!(
                "animation block at {off:#x} kind {kind} items overflow"
            ));
        }
        let mut vals = Vec::with_capacity(count);
        for n in 0..padded {
            let value = u16_at(data, pos + n * 2)?;
            if n < count {
                let track = (value >> 2) as usize;
                if track >= track_count {
                    return Err(format!(
                        "animation block at {off:#x} kind {kind} track index {track} is out of range"
                    ));
                }
                vals.push(value);
            } else if value != sentinel {
                return Err(format!(
                    "animation block at {off:#x} kind {kind} pad {value:#06x} is not track_count<<2 ({sentinel:#06x})"
                ));
            }
        }
        items.push(vals);
        pos = end;
    }
    for kind in [5usize, 6, 9, 10] {
        if counts[kind] > 0 {
            return Err(format!(
                "animation block at {off:#x} channel kind {kind} is not a static, quantized, or raw track"
            ));
        }
    }

    let mut cursor = 0usize;
    let mut bit_cursor = 0usize;
    let mut quant_bits = 0usize;
    let mut frame_bits = 0usize;
    let mut channels = Vec::new();
    for (kind, &count) in counts.iter().enumerate() {
        for n in 0..count {
            let item = items[kind][n];
            let track = (item >> 2) as usize;
            let slot = (item & 3) as u8;
            match kind {
                0 | 1 => {
                    if cursor.checked_add(12).map(|end| end > frame_off).unwrap_or(true) {
                        return Err(format!("kind {kind} parameters overflow the frame offset"));
                    }
                    let xyz = [f32_at(data, cursor)?, f32_at(data, cursor + 4)?, f32_at(data, cursor + 8)?];
                    if xyz.iter().any(|v| !v.is_finite()) {
                        return Err(format!("kind {kind} parameter is not finite"));
                    }
                    cursor += 12;
                    channels.push(Channel {
                        kind: kind as u8,
                        track,
                        slot,
                        xyz: Some(xyz),
                        samples: Vec::new(),
                    });
                }
                2 => {
                    if cursor.checked_add(4).map(|end| end > frame_off).unwrap_or(true) {
                        return Err("kind 2 parameters overflow the frame offset".into());
                    }
                    let value = f32_at(data, cursor)?;
                    if !value.is_finite() {
                        return Err("kind 2 parameter is not finite".into());
                    }
                    cursor += 4;
                    channels.push(Channel {
                        kind: 2,
                        track,
                        slot,
                        xyz: None,
                        samples: vec![value; frames],
                    });
                }
                3 => {
                    let mut samples = Vec::with_capacity(frames);
                    for frame in 0..frames {
                        let bits = bits_at(data, frame_off, frame_len, frame, bit_cursor, 32)?;
                        let value = f32::from_bits(bits);
                        if !value.is_finite() {
                            return Err("raw channel sample is not finite".into());
                        }
                        samples.push(value);
                    }
                    bit_cursor = bit_cursor.saturating_add(32);
                    frame_bits = frame_bits.saturating_add(32);
                    channels.push(Channel {
                        kind: 3,
                        track,
                        slot,
                        xyz: None,
                        samples,
                    });
                }
                4 => {
                    if cursor.checked_add(12).map(|end| end > frame_off).unwrap_or(true) {
                        return Err("kind 4 parameters overflow the frame offset".into());
                    }
                    let nbits = u32_at(data, cursor)? as usize;
                    let quantum = f32_at(data, cursor + 4)?;
                    let offset_v = f32_at(data, cursor + 8)?;
                    cursor += 12;
                    if nbits > 32 {
                        return Err(format!("kind 4 bit width {nbits} is out of range"));
                    }
                    if !quantum.is_finite() || !offset_v.is_finite() {
                        return Err("kind 4 quantum or offset is not finite".into());
                    }
                    let mut samples = Vec::with_capacity(frames);
                    for frame in 0..frames {
                        let raw = if nbits == 0 {
                            0
                        } else {
                            bits_at(data, frame_off, frame_len, frame, bit_cursor, nbits as u32)?
                        };
                        let value = raw as f32 * quantum + offset_v;
                        if !value.is_finite() {
                            return Err("quantized channel sample is not finite".into());
                        }
                        samples.push(value);
                    }
                    bit_cursor = bit_cursor.saturating_add(nbits);
                    quant_bits = quant_bits.saturating_add(nbits);
                    frame_bits = frame_bits.saturating_add(nbits);
                    channels.push(Channel {
                        kind: 4,
                        track,
                        slot,
                        xyz: None,
                        samples,
                    });
                }
                7 | 8 => channels.push(Channel {
                    kind: kind as u8,
                    track,
                    slot,
                    xyz: None,
                    samples: Vec::new(),
                }),
                other => {
                    return Err(format!(
                        "animation block at {off:#x} channel kind {other} is unsupported"
                    ));
                }
            }
        }
    }
    if cursor != frame_off {
        return Err(format!(
            "parameters end at {cursor}, frame offset is {frame_off}"
        ));
    }
    if quant_bits != bit_width {
        return Err(format!(
            "kind-4 bit width {quant_bits} does not match block header {bit_width}"
        ));
    }
    let expect_len = if frame_bits == 0 {
        0
    } else {
        frame_bits
            .checked_add(31)
            .ok_or_else(|| "frame stride overflows".to_string())?
            / 32
            * 4
    };
    if frame_len != expect_len {
        return Err(format!(
            "frame stride {frame_len} does not match packed width {expect_len}"
        ));
    }
    Ok(DecodedBlock { frames, channels })
}

fn bits_at(
    data: &[u8],
    frame_off: usize,
    frame_len: usize,
    frame: usize,
    bit: usize,
    width: u32,
) -> Result<u32, String> {
    if width > 32 {
        return Err("channel bit width is out of range".into());
    }
    let frame_bytes = frame
        .checked_mul(frame_len)
        .ok_or_else(|| "frame offset overflows".to_string())?;
    let base = frame_off
        .checked_add(frame_bytes)
        .ok_or_else(|| "frame offset overflows".to_string())?;
    let mut val = 0u32;
    for i in 0..width {
        let idx = bit
            .checked_add(i as usize)
            .ok_or_else(|| "bit index overflows".to_string())?;
        let byte_index = idx >> 3;
        if byte_index >= frame_len {
            return Err("frame bitstream is shorter than the channel width".into());
        }
        let pos = base
            .checked_add(byte_index)
            .ok_or_else(|| "frame offset overflows".to_string())?;
        let byte = *data
            .get(pos)
            .ok_or("frame bitstream is shorter than the channel width")?;
        if byte & (1u8 << (idx & 7)) != 0 {
            val |= 1u32 << i;
        }
    }
    Ok(val)
}

fn stitch_blocks(blocks: &[DecodedBlock], frame_count: usize) -> Result<Vec<Channel>, String> {
    if blocks.is_empty() {
        if frame_count == 0 {
            return Ok(Vec::new());
        }
        return Err("animation has frames but no sequence blocks".into());
    }
    let mut sum = 0usize;
    for block in blocks {
        sum = sum
            .checked_add(block.frames)
            .ok_or_else(|| "block frame count overflows".to_string())?;
    }
    let expect = frame_count
        .checked_add(blocks.len() - 1)
        .ok_or_else(|| "frame count overflows".to_string())?;
    if sum != expect {
        return Err(format!(
            "block frames {sum} != {frame_count} + {} - 1",
            blocks.len()
        ));
    }
    let mut full = Vec::with_capacity(blocks[0].channels.len());
    for channel in &blocks[0].channels {
        full.push(Channel {
            kind: channel.kind,
            track: channel.track,
            slot: channel.slot,
            xyz: channel.xyz,
            samples: Vec::new(),
        });
    }
    for (bi, block) in blocks.iter().enumerate() {
        if block.channels.len() != full.len() {
            return Err("animation blocks disagree on channel count".into());
        }
        for (dst, src) in full.iter_mut().zip(block.channels.iter()) {
            if dst.kind != src.kind || dst.track != src.track || dst.slot != src.slot {
                return Err("animation blocks disagree on channel layout".into());
            }
            if matches!(src.kind, 0 | 1) {
                let left = dst
                    .xyz
                    .ok_or_else(|| "static channel is missing its value".to_string())?;
                let right = src
                    .xyz
                    .ok_or_else(|| "static channel is missing its value".to_string())?;
                if left.iter().zip(right).any(|(a, b)| (a - b).abs() > 1e-5) {
                    return Err("static channel changes between blocks".into());
                }
                continue;
            }
            if matches!(src.kind, 7 | 8) {
                continue;
            }
            if src.samples.len() != block.frames {
                return Err("channel sample count does not match the block frame count".into());
            }
            let start = if bi == 0 { 0 } else { 1 };
            if start > src.samples.len() {
                return Err("block overlap is missing a frame".into());
            }
            if bi > 0 {
                let prev = dst
                    .samples
                    .last()
                    .copied()
                    .ok_or_else(|| "block overlap is missing a frame".to_string())?;
                let next = src.samples[0];
                if !prev.is_finite() || !next.is_finite() || (prev - next).abs() > 1e-3 {
                    return Err("block boundary frame does not repeat".into());
                }
            }
            dst.samples.extend_from_slice(&src.samples[start..]);
        }
    }
    for channel in &full {
        if matches!(channel.kind, 0 | 1 | 7 | 8) {
            continue;
        }
        if channel.samples.len() != frame_count {
            return Err(format!(
                "stitched channel has {} frames, animation has {frame_count}",
                channel.samples.len()
            ));
        }
    }
    Ok(full)
}

fn sample_shape(kind_hash: u32, format: u32) -> SampleShape {
    match kind_hash {
        KIND_ROTATION => SampleShape::Rotation,
        KIND_TRANSLATION | KIND_SCALE => SampleShape::Vec3,
        KIND_GENERIC => SampleShape::Scalar,
        _ => match format {
            0 => SampleShape::Rotation,
            4 => SampleShape::Scalar,
            _ => SampleShape::Vec3,
        },
    }
}

fn assemble_track(
    index: usize,
    bone_hash: u32,
    kind_hash: u32,
    format: u32,
    channels: &[Channel],
    frames: usize,
) -> Result<DecodedTrack, String> {
    let mine: Vec<&Channel> = channels.iter().filter(|ch| ch.track == index).collect();
    if mine.is_empty() {
        return Err(format!("track {index} has no channels"));
    }
    let shape = sample_shape(kind_hash, format);
    let mut derived = None;
    let mut static_xyz = None;
    let mut series: [Option<&[f32]>; 4] = [None, None, None, None];
    for channel in &mine {
        match channel.kind {
            0 | 1 => {
                let xyz = channel
                    .xyz
                    .ok_or_else(|| format!("track {index} static channel is empty"))?;
                if static_xyz.is_some() {
                    return Err(format!("track {index} has two static vector channels"));
                }
                static_xyz = Some(xyz);
            }
            2 | 3 | 4 => {
                if channel.samples.len() != frames {
                    return Err(format!(
                        "track {index} channel has {} samples, animation has {frames}",
                        channel.samples.len()
                    ));
                }
                let slot = channel.slot as usize;
                if series[slot].is_some() {
                    return Err(format!("track {index} slot {slot} is duplicated"));
                }
                series[slot] = Some(channel.samples.as_slice());
            }
            7 | 8 => {
                if derived.is_some() {
                    return Err(format!("track {index} has two derived quaternion channels"));
                }
                derived = Some(channel.slot as usize);
            }
            other => {
                return Err(format!("track {index} channel kind {other} is unsupported"));
            }
        }
    }
    if shape == SampleShape::Scalar
        && (static_xyz.is_some()
            || series[1].is_some()
            || series[2].is_some()
            || series[3].is_some()
            || derived.is_some())
    {
        return Err(format!("scalar track {index} has extra channels"));
    }
    if shape == SampleShape::Vec3 && (series[3].is_some() || derived.is_some()) {
        return Err(format!("vector track {index} has a quaternion channel"));
    }
    let mut samples = Vec::with_capacity(frames);
    for frame in 0..frames {
        let mut comps = [None; 4];
        if let Some(xyz) = static_xyz {
            comps[0] = Some(xyz[0]);
            comps[1] = Some(xyz[1]);
            comps[2] = Some(xyz[2]);
        }
        for slot in 0..4 {
            if let Some(values) = series[slot] {
                let value = values[frame];
                if !value.is_finite() {
                    return Err(format!("track {index} sample is not finite"));
                }
                if let Some(prev) = comps[slot] {
                    if (prev - value).abs() > 1e-4 {
                        return Err(format!("track {index} slot {slot} has conflicting channels"));
                    }
                }
                comps[slot] = Some(value);
            }
        }
        let sample = match shape {
            SampleShape::Rotation => {
                let derived_slot = derived.or(if comps[3].is_none()
                    && comps[0].is_some()
                    && comps[1].is_some()
                    && comps[2].is_some()
                {
                    Some(3)
                } else {
                    None
                });
                TrackSample::Rotation(finish_quat(index, comps, derived_slot)?)
            }
            SampleShape::Vec3 => TrackSample::Vec3([
                comps[0].ok_or_else(|| format!("track {index} is missing component 0"))?,
                comps[1].ok_or_else(|| format!("track {index} is missing component 1"))?,
                comps[2].ok_or_else(|| format!("track {index} is missing component 2"))?,
            ]),
            SampleShape::Scalar => TrackSample::Scalar(
                comps[0].ok_or_else(|| format!("track {index} is missing its value"))?,
            ),
        };
        samples.push(sample);
    }
    Ok(DecodedTrack {
        bone_hash,
        bone_name: crate::pose::ped_bone_name(bone_hash),
        kind_hash,
        format,
        samples,
    })
}

fn finish_quat(
    index: usize,
    comps: [Option<f32>; 4],
    derived: Option<usize>,
) -> Result<[f32; 4], String> {
    let mut out = [0.0f32; 4];
    if let Some(slot) = derived {
        if slot > 3 {
            return Err(format!("track {index} derived quaternion slot {slot} is out of range"));
        }
        let mut sum = 0.0f64;
        for i in 0..4 {
            if i == slot {
                continue;
            }
            let value = comps[i].ok_or_else(|| format!("track {index} quaternion is missing component {i}"))?;
            if !value.is_finite() {
                return Err(format!("track {index} quaternion component is not finite"));
            }
            out[i] = value;
            sum += f64::from(value) * f64::from(value);
        }
        let rest = 1.0 - sum;
        out[slot] = if rest <= 0.0 { 0.0 } else { rest.sqrt() as f32 };
    } else {
        for i in 0..4 {
            let value = comps[i].ok_or_else(|| format!("track {index} quaternion is missing component {i}"))?;
            if !value.is_finite() {
                return Err(format!("track {index} quaternion component is not finite"));
            }
            out[i] = value;
        }
    }
    Ok(out)
}

fn clip_leaf(raw: &str) -> String {
    raw.strip_prefix("pack:/")
        .and_then(|text| text.strip_suffix(".clip"))
        .unwrap_or(raw)
        .to_string()
}

fn read_cstr(sys: &[u8], at: usize) -> Result<String, String> {
    let tail = sys
        .get(at..)
        .ok_or_else(|| "name pointer is outside the system page".to_string())?;
    let end = tail
        .iter()
        .position(|byte| *byte == 0)
        .ok_or_else(|| "name is not NUL-terminated".to_string())?;
    if end > 256 {
        return Err("name is longer than 256 bytes".into());
    }
    String::from_utf8(tail[..end].to_vec()).map_err(|_| "clip name is not UTF-8".into())
}

fn opt_ptr(sys: &[u8], at: usize, what: &str) -> Result<Option<usize>, String> {
    let pointer = u64_at(sys, at)?;
    if pointer == 0 {
        return Ok(None);
    }
    if pointer < VBASE || pointer - VBASE >= sys.len() as u64 {
        return Err(format!(
            "{what} pointer {pointer:#x} is outside the system page"
        ));
    }
    Ok(Some((pointer - VBASE) as usize))
}

fn need_ptr(sys: &[u8], at: usize, what: &str) -> Result<usize, String> {
    opt_ptr(sys, at, what)?.ok_or_else(|| format!("{what} pointer is null"))
}

fn slice_at<'a>(buf: &'a [u8], at: usize, len: usize, what: &str) -> Result<&'a [u8], String> {
    let end = at
        .checked_add(len)
        .ok_or_else(|| format!("{what} size overflows"))?;
    buf.get(at..end)
        .ok_or_else(|| format!("{what} is truncated"))
}

fn u16_at(buf: &[u8], at: usize) -> Result<u16, String> {
    u16(buf, at).ok_or_else(|| format!("truncated read at {at:#x}"))
}

fn u32_at(buf: &[u8], at: usize) -> Result<u32, String> {
    u32(buf, at).ok_or_else(|| format!("truncated read at {at:#x}"))
}

fn u64_at(buf: &[u8], at: usize) -> Result<u64, String> {
    u64(buf, at).ok_or_else(|| format!("truncated read at {at:#x}"))
}

fn f32_at(buf: &[u8], at: usize) -> Result<f32, String> {
    f32(buf, at).ok_or_else(|| format!("truncated read at {at:#x}"))
}

#[cfg(test)]
mod tests {
    use super::*;
    use vise_rsc8::pack_uncompressed;

    fn put_u16(buf: &mut [u8], at: usize, v: u16) {
        buf[at..at + 2].copy_from_slice(&v.to_le_bytes());
    }
    fn put_u32(buf: &mut [u8], at: usize, v: u32) {
        buf[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }
    fn put_u64(buf: &mut [u8], at: usize, v: u64) {
        buf[at..at + 8].copy_from_slice(&v.to_le_bytes());
    }
    fn put_f32(buf: &mut [u8], at: usize, v: f32) {
        buf[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }

    fn synthetic_zcd() -> Vec<u8> {
        let mut sys = vec![0u8; 0x400];
        let map = 0x100usize;
        let name = 0x120usize;
        let buckets = 0x140usize;
        let node = 0x160usize;
        let clip = 0x180usize;
        let tags = 0x220usize;
        let props = 0x250usize;
        let parts = 0x280usize;
        let layers = 0x2A0usize;
        let anim = 0x2E0usize;
        let tracks = 0x360usize;
        let cstr = b"pack:/wave.clip\0";
        sys[name..name + cstr.len()].copy_from_slice(cstr);
        put_u64(&mut sys, 0x08, VBASE + map as u64);
        put_u64(&mut sys, 0x38, VBASE + name as u64);
        put_u64(&mut sys, 0x48, VBASE + buckets as u64);
        put_u32(&mut sys, 0x50, 1);
        put_u64(&mut sys, buckets, VBASE + node as u64);
        put_u32(&mut sys, node, 0x11);
        put_u32(&mut sys, node + 4, 0x22);
        put_u64(&mut sys, node + 8, VBASE + clip as u64);
        put_u32(&mut sys, clip + 0x20, 2);
        put_u64(&mut sys, clip + 0x28, VBASE + name as u64);
        put_u64(&mut sys, clip + 0x40, VBASE + tags as u64);
        put_u64(&mut sys, clip + 0x48, VBASE + props as u64);
        put_u32(&mut sys, clip + 0x58, 0x11);
        put_u64(&mut sys, clip + 0x68, VBASE + parts as u64);
        put_u16(&mut sys, clip + 0x70, 1);
        put_f32(&mut sys, clip + 0x78, 1.25);
        put_u64(&mut sys, parts, VBASE + layers as u64);
        put_u16(&mut sys, parts + 0x08, 1);
        put_u64(&mut sys, layers, VBASE + anim as u64);
        put_u16(&mut sys, anim + 0x20, 1);
        put_u16(&mut sys, anim + 0x24, 30);
        put_f32(&mut sys, anim + 0x28, 1.25);
        put_u64(&mut sys, anim + 0x60, VBASE + tracks as u64);
        put_u16(&mut sys, anim + 0x68, 2);
        put_u32(&mut sys, tracks, 0xA11);
        put_u32(&mut sys, tracks + 12, 0xB22);
        pack_uncompressed(CLIP_VERSION, &sys, &[])
    }

    #[test]
    fn reads_duration_tracks_and_bones() {
        let inspect = inspect_zcd(&synthetic_zcd(), "custom@wave").unwrap();
        assert_eq!(inspect.version_nibble, 0x41);
        assert_eq!(inspect.support, SupportBadge::View);
        assert_eq!(inspect.clip_count, 1);
        assert_eq!(inspect.summary.duration, 1.25);
        assert_eq!(inspect.summary.frame_count, 30);
        assert_eq!(inspect.summary.bone_count, 2);
        assert!(inspect.summary.additive);
        assert_eq!(inspect.track_count, 2);
        assert_eq!(inspect.bone_ids, vec![0xA11, 0xB22]);
        assert_eq!(inspect.summary.name, "custom@wave");
        assert_eq!(inspect.clips[0].name, "wave");
        assert_eq!(inspect.clips[0].hash, 0x11);
        assert_eq!(inspect.clips[0].frame_count, 30);
        assert_eq!(inspect.clips[0].bone_ids, vec![0xA11, 0xB22]);
    }

    #[test]
    fn mount_when_version_matches_but_body_is_empty() {
        let sys = vec![0u8; 0x20];
        let bytes = pack_uncompressed(CLIP_VERSION, &sys, &[]);
        let inspect = inspect_zcd(&bytes, "empty").unwrap();
        assert_eq!(inspect.support, SupportBadge::Mount);
        assert_eq!(inspect.clip_count, 0);
        assert_eq!(inspect.summary.bone_count, 0);
    }

    #[test]
    fn rejects_the_wrong_version_nibble() {
        let bytes = pack_uncompressed(0x28, &[0u8; 32], &[]);
        let err = inspect_zcd(&bytes, "prop").unwrap_err();
        assert_eq!(err.kind, vise_studio_api::StudioErrorKind::InvalidFormat);
    }
}
