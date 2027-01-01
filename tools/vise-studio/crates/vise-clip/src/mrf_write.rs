//! Clean-room MoVE v19 `.mrf` binary compiler for add-on animation graphs.
//!
//! Produces a raw MoVE v19 file (not RSC8) compatible with `NetworkDefStore`
//! and `vise-vfs` add-on mounting (`mods/stream/addon/<name>.mrf`), using the
//! verified pointer-table state machine + per-state transition block layout.
//! `vise-vfs` rejects an RSC8 page header on `.mrf`. Container flags stay <= 32,
//! container `+0x28` is 8, and state-machine section offsets match the catalog
//! (`+0x24`, `+0x44`, `+0x54`, clear zero columns). `sizeA` / `sizeB` consume
//! the file with no leftover bytes.

use std::collections::{HashMap, HashSet};

use crate::mrf::{inspect_mrf_details, mrf_node_type_name, MrfInspectDetails};
use vise_hash::joaat32;
use vise_studio_api::{StudioError, StudioResult};

#[derive(Debug, Clone)]
pub struct MrfCompileSignal {
    pub name: String,
    pub kind: String, // "bool" | "float" | "int" | "hash" | "event"
}

#[derive(Debug, Clone)]
pub struct MrfCompileState {
    pub id: String,
    pub clip: String,
}

#[derive(Debug, Clone)]
pub struct MrfCompileGuard {
    pub signal: String,
    pub op: String,
    pub bool_val: Option<bool>,
    pub num_val: Option<f64>,
}

#[derive(Debug, Clone)]
pub struct MrfCompileTransition {
    pub from: String,
    pub to: String,
    pub event: String,
    pub guards: Vec<MrfCompileGuard>,
    pub blend_time: f32,
    pub exit_time: Option<f32>,
}

#[derive(Debug, Clone)]
pub struct MrfCompileSpec {
    pub name: String,
    pub default_state: String,
    pub signals: Vec<MrfCompileSignal>,
    pub states: Vec<MrfCompileState>,
    pub transitions: Vec<MrfCompileTransition>,
}

fn name_or_hex_hash(text: &str) -> u32 {
    let trimmed = text.trim();
    if let Some(hex) = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
    {
        if !hex.is_empty() && hex.len() <= 8 {
            if let Ok(v) = u32::from_str_radix(hex, 16) {
                return v;
            }
        }
    }
    joaat32(trimmed)
}

fn put_u16(buf: &mut Vec<u8>, v: u16) {
    buf.extend_from_slice(&v.to_le_bytes());
}

fn put_u32(buf: &mut Vec<u8>, v: u32) {
    buf.extend_from_slice(&v.to_le_bytes());
}

fn put_i32(buf: &mut Vec<u8>, v: i32) {
    buf.extend_from_slice(&v.to_le_bytes());
}

fn fit_i32(n: usize, what: &str) -> StudioResult<i32> {
    i32::try_from(n).map_err(|_| {
        StudioError::invalid_format(format!("{what} exceeds the signed MoVE field"))
    })
}

fn fit_count(n: usize) -> StudioResult<u32> {
    let n = u32::try_from(n).map_err(|_| {
        StudioError::invalid_format("MoVE count is not plausible")
    })?;
    if n > 1_000_000 {
        return Err(StudioError::invalid_format("MoVE count is not plausible"));
    }
    Ok(n)
}

fn add_size(a: usize, b: usize) -> StudioResult<usize> {
    a.checked_add(b)
        .ok_or_else(|| StudioError::invalid_format("MoVE node stream is too large"))
}

/// Relative pointer stored as i32. The difference is computed in i128 so a
/// huge span returns an error instead of wrapping through `isize` / `i32`.
fn rel_i32(target: usize, at: usize) -> StudioResult<i32> {
    let delta = (target as i128) - (at as i128);
    i32::try_from(delta).map_err(|_| {
        StudioError::invalid_format("MoVE relative offset does not fit i32")
    })
}

fn exact_f32(v: f64) -> StudioResult<f32> {
    if !v.is_finite() {
        return Err(StudioError::invalid_format(
            "guard value must be a finite float",
        ));
    }
    let f = v as f32;
    if !f.is_finite() {
        return Err(StudioError::invalid_format(
            "guard value must fit a finite float",
        ));
    }
    Ok(f)
}

/// Integer / hash payload. Values above `i32::MAX` stay full `u32` bits.
/// A fractional float is rejected instead of being truncated to `i32`.
fn exact_u32_bits(v: f64) -> StudioResult<u32> {
    if !v.is_finite() || v.fract() != 0.0 {
        return Err(StudioError::invalid_format(
            "integer guard must be an exact integer and is not truncated",
        ));
    }
    if (0.0..=u32::MAX as f64).contains(&v) {
        let bits = v as u64;
        if bits > u64::from(u32::MAX) {
            return Err(StudioError::invalid_format(
                "integer guard is outside u32 range",
            ));
        }
        return Ok(bits as u32);
    }
    if (i32::MIN as f64..0.0).contains(&v) {
        let signed = v as i64;
        if !(i32::MIN as i64..=-1).contains(&signed) {
            return Err(StudioError::invalid_format(
                "integer guard is outside i32 range",
            ));
        }
        return Ok(signed as u32);
    }
    Err(StudioError::invalid_format(
        "integer guard is outside u32 range",
    ))
}

fn transition_block_bytes(conds: &[u8]) -> StudioResult<usize> {
    add_size(0x4C, conds.len())
}

fn sum_transition_bytes(outgoing: &[(usize, &MrfCompileTransition, Vec<u8>)]) -> StudioResult<usize> {
    let mut total = 0usize;
    for (_, _, conds) in outgoing {
        total = add_size(total, transition_block_bytes(conds)?)?;
    }
    Ok(total)
}

fn encode_conditions(tr: &MrfCompileTransition, kinds: &HashMap<u32, u8>) -> StudioResult<Vec<u8>> {
    let mut out = Vec::new();
    if !tr.event.trim().is_empty() {
        let h = name_or_hex_hash(&tr.event);
        put_u16(&mut out, 2); // OnRequest
        put_u16(&mut out, 0);
        put_u32(&mut out, h);
    }
    for g in &tr.guards {
        if g.signal.trim().is_empty() {
            continue;
        }
        let h = name_or_hex_hash(&g.signal);
        if let Some(b) = g.bool_val {
            let want_true = if g.op == "!=" || g.op == "~=" { !b } else { b };
            put_u16(&mut out, 3); // OnFlag
            put_u16(&mut out, if want_true { 0 } else { 1 });
            put_u32(&mut out, h);
        } else if let Some(v) = g.num_val {
            match g.op.as_str() {
                ">" | ">=" | "<" | "<=" => {
                    let kind = match g.op.as_str() {
                        ">" => 5u16,
                        ">=" => 6,
                        "<" => 7,
                        _ => 8,
                    };
                    let bits = exact_f32(v)?.to_bits();
                    put_u16(&mut out, kind);
                    put_u16(&mut out, 0);
                    put_u32(&mut out, h);
                    put_u32(&mut out, bits);
                }
                "==" | "!=" | "~=" => {
                    let equal = g.op == "==";
                    match kinds.get(&h) {
                        Some(2 | 4) => {
                            let bits = exact_u32_bits(v)?;
                            put_u16(&mut out, if equal { 9 } else { 10 });
                            put_u16(&mut out, 0);
                            put_u32(&mut out, h);
                            put_u32(&mut out, bits);
                        }
                        _ => {
                            // Identical bounds keep the exact f32. An epsilon band
                            // would not round-trip, and an i32 cast saturates at
                            // i32::MAX for every magnitude above that.
                            let bits = exact_f32(v)?.to_bits();
                            put_u16(&mut out, if equal { 0 } else { 1 });
                            put_u16(&mut out, 0);
                            put_u32(&mut out, h);
                            put_u32(&mut out, bits);
                            put_u32(&mut out, bits);
                        }
                    }
                }
                _ => return Err(StudioError::invalid_format("unsupported guard operator")),
            }
        } else {
            return Err(StudioError::invalid_format(
                "guard needs a boolean or numeric value",
            ));
        }
    }
    if let Some(exit) = tr.exit_time {
        if exit.is_finite() {
            put_u16(&mut out, 12); // LifetimeGreaterThan
            put_u16(&mut out, 0);
            put_u32(&mut out, exit.clamp(0.0, 1.0).to_bits());
        }
    }
    Ok(out)
}

/// Compile a MoVE v19 state machine spec into raw `.mrf` bytes.
pub fn compile_mrf_graph(spec: &MrfCompileSpec) -> StudioResult<Vec<u8>> {
    let graph_name = spec.name.trim();
    if graph_name.is_empty() {
        return Err(StudioError::invalid_format("MoVE graph name is empty"));
    }
    if spec.states.is_empty() {
        return Err(StudioError::invalid_format(
            "MoVE graph needs at least one state",
        ));
    }
    if spec.states.len() > 255 {
        return Err(StudioError::invalid_format(
            "MoVE state machine supports at most 255 states",
        ));
    }
    let mut seen_ids: HashSet<&str> = HashSet::new();
    for state in &spec.states {
        if state.id.is_empty() || !seen_ids.insert(state.id.as_str()) {
            return Err(StudioError::invalid_format(
                "MoVE state id is empty or duplicated",
            ));
        }
    }
    if !seen_ids.contains(spec.default_state.as_str()) {
        return Err(StudioError::invalid_format(
            "MoVE default state is not in the graph",
        ));
    }

    // Order states with default_state first so index 0 is the entry state.
    let mut ordered: Vec<&MrfCompileState> = Vec::with_capacity(spec.states.len());
    if let Some(def) = spec.states.iter().find(|s| s.id == spec.default_state) {
        ordered.push(def);
    }
    for s in &spec.states {
        if !ordered.iter().any(|o| o.id == s.id) {
            ordered.push(s);
        }
    }
    let state_index: HashMap<&str, usize> = ordered
        .iter()
        .enumerate()
        .map(|(i, s)| (s.id.as_str(), i))
        .collect();

    // Collect signal tables: arrA (requests), arrB (bool flags), countC (typed defs).
    let mut arr_a: Vec<u32> = Vec::new();
    let mut arr_b: Vec<u32> = Vec::new();
    let mut defs: Vec<(u32, u8)> = Vec::new();
    let mut seen_a: HashSet<u32> = HashSet::new();
    let mut seen_b: HashSet<u32> = HashSet::new();
    let mut seen_def: HashSet<u32> = HashSet::new();

    for sig in &spec.signals {
        if sig.name.trim().is_empty() {
            continue;
        }
        let h = name_or_hex_hash(&sig.name);
        let raw_kind = match sig.kind.as_str() {
            "bool" | "boolean" => {
                if seen_b.insert(h) {
                    arr_b.push(h);
                }
                0u8
            }
            "float" | "number" => 1u8,
            "int" | "integer" => 2u8,
            "hash" => 4u8,
            "event" | "trigger" | "request" => {
                if seen_a.insert(h) {
                    arr_a.push(h);
                }
                7u8
            }
            _ => 1u8,
        };
        if seen_def.insert(h) {
            defs.push((h, raw_kind));
        }
    }

    let kinds: HashMap<_, _> = defs.iter().copied().collect();
    // Group outgoing transitions per state (expanding wildcard "*" across all other states).
    let mut outgoing: Vec<Vec<(usize, &MrfCompileTransition, Vec<u8>)>> =
        vec![Vec::new(); ordered.len()];
    for tr in &spec.transitions {
        if tr.guards.len() > 256 {
            return Err(StudioError::invalid_format(
                "MoVE transition has too many guards",
            ));
        }
        let Some(&to_idx) = state_index.get(tr.to.as_str()) else {
            return Err(StudioError::invalid_format(format!(
                "transition target '{}' is not a state",
                tr.to
            )));
        };
        let cond_bytes = encode_conditions(tr, &kinds)?;
        // Ensure referenced event / bool signals appear in arrA / arrB.
        if !tr.event.trim().is_empty() {
            let h = name_or_hex_hash(&tr.event);
            if seen_a.insert(h) {
                arr_a.push(h);
            }
            if seen_def.insert(h) {
                defs.push((h, 7));
            }
        }
        for g in &tr.guards {
            if g.signal.trim().is_empty() {
                continue;
            }
            let h = name_or_hex_hash(&g.signal);
            if g.bool_val.is_some() {
                if seen_b.insert(h) {
                    arr_b.push(h);
                }
                if seen_def.insert(h) {
                    defs.push((h, 0));
                }
            }
        }
        if tr.from == "*" {
            // Wildcard means every other state. An explicit from == to edge is
            // a real self-transition and is kept below.
            for from_idx in 0..ordered.len() {
                if from_idx == to_idx {
                    continue;
                }
                if outgoing[from_idx].len() >= 255 {
                    return Err(StudioError::invalid_format(
                        "MoVE state has more than 255 outgoing transitions",
                    ));
                }
                outgoing[from_idx].push((to_idx, tr, cond_bytes.clone()));
            }
        } else {
            let Some(&from_idx) = state_index.get(tr.from.as_str()) else {
                return Err(StudioError::invalid_format(format!(
                    "transition source '{}' is not a state",
                    tr.from
                )));
            };
            if outgoing[from_idx].len() >= 255 {
                return Err(StudioError::invalid_format(
                    "MoVE state has more than 255 outgoing transitions",
                ));
            }
            outgoing[from_idx].push((to_idx, tr, cond_bytes));
        }
    }

    // Compute exact byte offsets inside the node stream:
    // 0x00: Root StateMachine (type 1): 0x58 + child_count * 8 bytes.
    let child_cnt = ordered.len();
    let stride = child_cnt
        .checked_mul(8)
        .ok_or_else(|| StudioError::invalid_format("MoVE node stream is too large"))?;
    let sm_len = add_size(0x58, stride)?;
    let mut state_offsets = Vec::with_capacity(child_cnt);
    let mut cursor = sm_len;
    const RECORD_BYTES: usize = 28;
    const CLIP_LEAF_BYTES: usize = 32;
    let container_size = |trans_bytes: usize| -> StudioResult<usize> {
        add_size(
            0x30,
            if trans_bytes == 0 {
                RECORD_BYTES
            } else {
                trans_bytes
            },
        )
    };

    for (idx, _) in ordered.iter().enumerate() {
        state_offsets.push(cursor);
        let trans_bytes = sum_transition_bytes(&outgoing[idx])?;
        let container_len = container_size(trans_bytes)?;
        cursor = add_size(cursor, add_size(container_len, CLIP_LEAF_BYTES)?)?;
    }

    // Emit node stream with exact relative pointers.
    let mut stream = Vec::with_capacity(cursor);

    // Root StateMachine (type 1)
    put_u16(&mut stream, 1);
    put_u16(&mut stream, 0);
    put_u32(&mut stream, joaat32("StateMachine"));
    put_u32(&mut stream, (sm_len - 8) as u32);
    put_u32(&mut stream, 0); // +0x0C
    put_u32(&mut stream, (child_cnt as u32) << 16); // +0x10
    stream.extend_from_slice(&[0u8; 0x10]); // +0x14..+0x24
    put_u32(&mut stream, (0x34 + child_cnt * 8) as u32); // +0x24
    stream.extend_from_slice(&[0u8; 0x1C]); // +0x28..+0x44
    put_u32(&mut stream, 0x3F80_0000); // +0x44 = 1.0f
    stream.extend_from_slice(&[0u8; 0x0C]); // +0x48..+0x54
    put_u32(&mut stream, (4 + child_cnt * 8) as u32); // +0x54
    for (idx, state) in ordered.iter().enumerate() {
        let shash = name_or_hex_hash(&state.id);
        put_u32(&mut stream, shash);
        let rel_pos = stream.len();
        let rel = rel_i32(state_offsets[idx], rel_pos)?;
        put_i32(&mut stream, rel);
    }
    debug_assert_eq!(stream.len(), sm_len);

    // Each State (type 0x16) + Clip leaf (type 0x0B)
    for (idx, state) in ordered.iter().enumerate() {
        debug_assert_eq!(stream.len(), state_offsets[idx]);
        let shash = name_or_hex_hash(&state.id);
        let clip_name = if state.clip.trim().is_empty() {
            state.id.as_str()
        } else {
            state.clip.as_str()
        };
        let clip_hash = name_or_hex_hash(clip_name);
        let trans_list = &outgoing[idx];
        let trans_bytes = sum_transition_bytes(trans_list)?;
        let container_len = container_size(trans_bytes)?;

        put_u16(&mut stream, 0x16);
        // Catalog rejects flags > 32. This word is not a state index.
        put_u16(&mut stream, 0);
        put_u32(&mut stream, shash);
        put_u32(&mut stream, (container_len - 8) as u32);
        put_u32(&mut stream, 1); // +0x0C flags32
        put_u32(
            &mut stream,
            ((trans_list.len() as u32) << 24) | (1u32 << 16),
        ); // +0x10
        stream.extend_from_slice(&[0u8; 0x10]); // +0x14..+0x24
        put_u32(&mut stream, 0x0C); // +0x24 trans rel
                                    // The catalog requires +0x28 to point at +0x30. With outgoing
                                    // transitions this is the first transition, not a size-prefixed record.
        put_u32(&mut stream, 8);
        put_u32(&mut stream, u32::from(trans_list.is_empty()));

        // Transitions
        for (to_idx, tr, conds) in trans_list {
            let tstart = stream.len();
            let tsize = transition_block_bytes(conds)?;
            let blend = if tr.blend_time.is_finite() {
                tr.blend_time.clamp(0.0, 10.0)
            } else {
                0.25
            };
            let mut block = vec![0u8; 0x4C];
            block[0x00..0x04].copy_from_slice(&0x5541_404Au32.to_le_bytes());
            block[0x0C..0x10].copy_from_slice(
                &joaat32(&format!("{}_{}", state.id, ordered[*to_idx].id)).to_le_bytes(),
            );
            let tsize_u32 = u32::try_from(tsize).map_err(|_| {
                StudioError::invalid_format("MoVE transition is too large")
            })?;
            block[0x10..0x14].copy_from_slice(&tsize_u32.to_le_bytes());
            block[0x14..0x18].copy_from_slice(&0xADD2_3FFFu32.to_le_bytes());
            block[0x1C..0x20].copy_from_slice(&blend.to_bits().to_le_bytes());
            block[0x30..0x34].copy_from_slice(&1u32.to_le_bytes());
            block[0x34..0x38].copy_from_slice(&1u32.to_le_bytes());
            block[0x3C..0x40].copy_from_slice(&1u32.to_le_bytes());
            let tgt_pos = tstart + 0x48;
            let rel = rel_i32(state_offsets[*to_idx], tgt_pos)?;
            block[0x48..0x4C].copy_from_slice(&rel.to_le_bytes());
            stream.extend_from_slice(&block);
            stream.extend_from_slice(conds);
        }

        if trans_list.is_empty() {
            // Modal 28-byte state record
            put_u32(&mut stream, RECORD_BYTES as u32);
            put_u32(&mut stream, 0x0100_0000);
            put_u32(&mut stream, 0);
            put_u32(&mut stream, shash);
            put_u32(&mut stream, 0);
            put_u32(&mut stream, 0);
            put_u32(&mut stream, 0);
        }

        // Clip leaf node (type 0x0B, 32 bytes)
        put_u16(&mut stream, 0x0B);
        put_u16(&mut stream, 0);
        put_u32(&mut stream, clip_hash);
        put_u32(&mut stream, 0x0000_5556);
        put_u32(&mut stream, shash);
        put_u32(&mut stream, 0);
        put_u32(&mut stream, 0x3F80_0000);
        put_u32(&mut stream, 0);
        put_u32(&mut stream, 0);
    }

    // Wrap with 32-byte MoVE v19 header + signal tables.
    // A wrapping cast would make sizeA negative and vise-vfs would reject the file.
    let heap = arr_a
        .len()
        .checked_add(arr_b.len())
        .and_then(|n| n.checked_mul(4))
        .ok_or_else(|| StudioError::invalid_format("MoVE signal table is too large"))?;
    let size_a = fit_i32(add_size(12, add_size(heap, stream.len())?)?, "MoVE sizeA")?;
    let mut out = Vec::with_capacity(
        0x20 + 32 + arr_a.len() * 4 + arr_b.len() * 4 + defs.len() * 5 + stream.len(),
    );
    out.extend_from_slice(b"MoVE");
    put_u32(&mut out, 19);
    put_u32(&mut out, 0);
    put_u32(&mut out, 0);
    put_u32(&mut out, 0);
    put_u32(&mut out, name_or_hex_hash(graph_name));
    put_i32(&mut out, size_a);
    put_i32(&mut out, 0); // sizeB = 0
    let count_a = fit_count(arr_a.len())?;
    let count_b = fit_count(arr_b.len())?;
    let count_c = fit_count(defs.len())?;
    put_u32(&mut out, count_a);
    for h in &arr_a {
        put_u32(&mut out, *h);
    }
    put_u32(&mut out, count_b);
    for h in &arr_b {
        put_u32(&mut out, *h);
    }
    put_u32(&mut out, 0); // field34
    put_u32(&mut out, count_c);
    for (h, kind) in &defs {
        put_u32(&mut out, *h);
        out.push(*kind);
    }
    out.extend_from_slice(&[0u8; 10]); // flag41, flag40, word38, word3c
    out.extend_from_slice(&stream);
    Ok(out)
}

/// One advanced node a flat state-machine recompile cannot represent.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MrfAdvancedNode {
    pub stream_offset: usize,
    pub type_id: u16,
    pub type_name: &'static str,
    pub family: &'static str,
}

/// Whether flattening this network through [`compile_mrf_graph`] would drop nodes.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MrfRecompileReport {
    pub flat_safe: bool,
    pub motion_trees: usize,
    pub blends: usize,
    pub filters: usize,
    pub expressions: usize,
    pub advanced: Vec<MrfAdvancedNode>,
    pub warning: Option<String>,
}

/// One numeric guard threshold to overwrite without changing the condition's width.
#[derive(Debug, Clone)]
pub struct MrfGuardPatch {
    pub guard: usize,
    /// `0` or `1` for an in-range / out-of-range pair. Other guards require `0`.
    pub slot: u8,
    pub value: f64,
}

/// In-place edits for one transition. Byte length of the file stays the same.
#[derive(Debug, Clone)]
pub struct MrfInPlacePatch {
    pub transition: usize,
    pub blend_time: Option<f32>,
    pub guards: Vec<MrfGuardPatch>,
}

fn advanced_family(type_id: u16) -> Option<&'static str> {
    match type_id {
        0x04 => Some("motion_tree"),
        0x06 | 0x07 | 0x0F | 0x10 | 0x11 | 0x12 => Some("blend"),
        0x08 => Some("filter"),
        0x0D => Some("expression"),
        _ => None,
    }
}

fn read_u16(data: &[u8], limit: usize, off: usize) -> Option<u16> {
    let end = off.checked_add(2)?;
    if end > limit || limit > data.len() {
        return None;
    }
    Some(u16::from_le_bytes(data[off..end].try_into().ok()?))
}

fn read_u32(data: &[u8], limit: usize, off: usize) -> Option<u32> {
    let end = off.checked_add(4)?;
    if end > limit || limit > data.len() {
        return None;
    }
    Some(u32::from_le_bytes(data[off..end].try_into().ok()?))
}

fn move_span_fits(off: usize, limit: usize, size: u32) -> Option<u64> {
    if size > u32::MAX - 8 {
        return None;
    }
    let span = 8u64 + u64::from(size);
    if off > limit {
        return None;
    }
    let room = (limit - off) as u64;
    if span > room {
        return None;
    }
    Some(span)
}

fn is_move_statemachine(data: &[u8], limit: usize, off: usize) -> Option<u64> {
    if off > limit || limit - off < 0x60 {
        return None;
    }
    let typ = read_u16(data, limit, off)?;
    let flags = read_u16(data, limit, off + 2)?;
    if typ != 1 || flags > 32 {
        return None;
    }
    let link = read_u32(data, limit, off + 0x10)?;
    let at24 = read_u32(data, limit, off + 0x24)?;
    let at54 = read_u32(data, limit, off + 0x54)?;
    let at44 = read_u32(data, limit, off + 0x44)?;
    let size = read_u32(data, limit, off + 8)?;
    let count = link >> 16;
    if count > 4096 {
        return None;
    }
    let stride = count.checked_mul(8)?;
    if at24 != 0x34u32.checked_add(stride)?
        || at54 != 4u32.checked_add(stride)?
        || at44 != 0x3F80_0000
        || size < 0x58
    {
        return None;
    }
    const ZEROS: [usize; 14] = [
        0x0C, 0x14, 0x18, 0x1C, 0x20, 0x28, 0x2C, 0x30, 0x34, 0x38, 0x3C, 0x40, 0x48, 0x4C,
    ];
    for pos in ZEROS {
        let at = off.checked_add(pos)?;
        if read_u32(data, limit, at)? != 0 {
            return None;
        }
    }
    move_span_fits(off, limit, size)
}

fn is_move_container(data: &[u8], limit: usize, off: usize) -> Option<u64> {
    if off > limit || limit - off < 0x30 {
        return None;
    }
    let typ = read_u16(data, limit, off)?;
    let flags = read_u16(data, limit, off + 2)?;
    if typ != 0x16 || flags > 32 {
        return None;
    }
    if read_u32(data, limit, off + 0x24)? != 0x0C || read_u32(data, limit, off + 0x28)? != 8 {
        return None;
    }
    let size = read_u32(data, limit, off + 8)?;
    if size < 0x28 {
        return None;
    }
    let count = read_u32(data, limit, off + 0x2C)?;
    if count > 100_000 {
        return None;
    }
    let span = move_span_fits(off, limit, size)?;
    let end = off as u64 + span;
    let mut cursor = off as u64 + 0x30;
    for _ in 0..count {
        if cursor > end || end - cursor < 4 {
            return None;
        }
        let rec = read_u32(data, limit, cursor as usize)?;
        if rec < 4 || u64::from(rec) > end - cursor {
            return None;
        }
        cursor += u64::from(rec);
    }
    Some(span)
}

fn is_move_sized(data: &[u8], limit: usize, off: usize) -> Option<u64> {
    if off > limit || limit - off < 12 {
        return None;
    }
    let typ = read_u16(data, limit, off)?;
    let flags = read_u16(data, limit, off + 2)?;
    if typ != 3 || flags > 32 {
        return None;
    }
    let size = read_u32(data, limit, off + 8)?;
    if size < 4 {
        return None;
    }
    move_span_fits(off, limit, size)
}

fn next_move_anchor(data: &[u8], limit: usize, off: usize) -> usize {
    let mut cursor = off as u64 + 4;
    while cursor.saturating_add(12) <= limit as u64 {
        let at = cursor as usize;
        if is_move_statemachine(data, limit, at).is_some()
            || is_move_container(data, limit, at).is_some()
        {
            return at;
        }
        cursor += 4;
    }
    limit
}

fn push_hit(
    hits: &mut Vec<MrfAdvancedNode>,
    stream_offset: usize,
    type_id: u16,
    type_name: &'static str,
    family: &'static str,
) {
    if hits.iter().any(|hit| {
        hit.stream_offset == stream_offset && hit.type_id == type_id && hit.family == family
    }) {
        return;
    }
    hits.push(MrfAdvancedNode {
        stream_offset,
        type_id,
        type_name,
        family,
    });
}

fn note_advanced(hits: &mut Vec<MrfAdvancedNode>, data: &[u8], off: usize) {
    let Some(typ) = read_u16(data, data.len(), off) else {
        return;
    };
    let Some(flags) = read_u16(data, data.len(), off + 2) else {
        return;
    };
    if flags > 32 {
        return;
    }
    let Some(family) = advanced_family(typ) else {
        return;
    };
    push_hit(hits, off, typ, mrf_node_type_name(typ), family);
}

fn container_tail(data: &[u8], off: usize) -> Option<usize> {
    let limit = data.len();
    let span = is_move_container(data, limit, off)?;
    let end = off as u64 + span;
    let count = read_u32(data, limit, off + 0x2C)?;
    let mut cursor = off as u64 + 0x30;
    for _ in 0..count {
        if cursor > end || end - cursor < 4 {
            return None;
        }
        let rec = read_u32(data, limit, cursor as usize)?;
        if rec < 4 || u64::from(rec) > end - cursor {
            return None;
        }
        cursor += u64::from(rec);
    }
    if cursor >= end {
        None
    } else {
        Some(cursor as usize)
    }
}

fn collect_advanced(stream: &[u8]) -> Vec<MrfAdvancedNode> {
    let mut hits = Vec::new();
    let limit = stream.len();
    let mut off = 0usize;
    while off < limit {
        if let Some(span) = is_move_statemachine(stream, limit, off) {
            off = off.saturating_add(span as usize);
            continue;
        }
        if let Some(span) = is_move_container(stream, limit, off) {
            if let Some(tail) = container_tail(stream, off) {
                note_advanced(&mut hits, stream, tail);
            }
            off = off.saturating_add(span as usize);
            continue;
        }
        if let Some(span) = is_move_sized(stream, limit, off) {
            off = off.saturating_add(span as usize);
            continue;
        }
        note_advanced(&mut hits, stream, off);
        let nxt = next_move_anchor(stream, limit, off);
        if nxt <= off {
            break;
        }
        off = nxt;
    }
    hits
}

/// Report MotionTree, blend, filter, and expression nodes before a flat recompile.
pub fn summarize_mrf_recompile(bytes: &[u8], name: &str) -> StudioResult<MrfRecompileReport> {
    let details = inspect_mrf_details(bytes, name)?;
    let stream_end = details
        .node_offset
        .checked_add(details.node_len)
        .ok_or_else(|| StudioError::invalid_format("truncated node stream"))?;
    if stream_end > bytes.len() {
        return Err(StudioError::invalid_format("truncated node stream"));
    }
    let mut advanced = collect_advanced(&bytes[details.node_offset..stream_end]);
    for node in &details.nodes {
        if node.type_name == "MotionTree" {
            push_hit(
                &mut advanced,
                node.offset,
                node.type_id,
                "MotionTree",
                "motion_tree",
            );
        }
    }
    advanced.sort_by_key(|hit| (hit.stream_offset, hit.type_id, hit.family));
    let motion_trees = advanced.iter().filter(|h| h.family == "motion_tree").count();
    let blends = advanced.iter().filter(|h| h.family == "blend").count();
    let filters = advanced.iter().filter(|h| h.family == "filter").count();
    let expressions = advanced.iter().filter(|h| h.family == "expression").count();
    let warning = if advanced.is_empty() {
        None
    } else {
        let mut families = Vec::new();
        for hit in &advanced {
            if !families.contains(&hit.family) {
                families.push(hit.family);
            }
        }
        Some(format!(
            "MoVE network contains {} unsupported advanced node(s) ({}); flat recompilation would drop them",
            advanced.len(),
            families.join(", ")
        ))
    };
    Ok(MrfRecompileReport {
        flat_safe: advanced.is_empty(),
        motion_trees,
        blends,
        filters,
        expressions,
        advanced,
        warning,
    })
}

fn write_u32(bytes: &mut [u8], at: usize, value: u32) -> StudioResult<()> {
    let end = at
        .checked_add(4)
        .ok_or_else(|| StudioError::out_of_bounds("patch offset overflows"))?;
    let slot = bytes.get_mut(at..end).ok_or_else(|| {
        StudioError::out_of_bounds("patch offset is outside the MoVE buffer")
    })?;
    slot.copy_from_slice(&value.to_le_bytes());
    Ok(())
}

fn threshold_word(kind: u16, slot: u8, value: f64) -> StudioResult<(usize, u32)> {
    match kind {
        0 | 1 => {
            if slot > 1 {
                return Err(StudioError::invalid_argument(
                    "range guard slot must be 0 or 1",
                ));
            }
            Ok((usize::from(slot) * 4, exact_f32(value)?.to_bits()))
        }
        5..=8 | 12 => {
            if slot != 0 {
                return Err(StudioError::invalid_argument(
                    "guard has one numeric threshold",
                ));
            }
            Ok((0, exact_f32(value)?.to_bits()))
        }
        9 | 10 => {
            if slot != 0 {
                return Err(StudioError::invalid_argument(
                    "guard has one numeric threshold",
                ));
            }
            Ok((0, exact_u32_bits(value)?))
        }
        _ => Err(StudioError::invalid_argument(
            "guard has no numeric threshold to patch",
        )),
    }
}

fn apply_patches(
    bytes: &mut [u8],
    details: &MrfInspectDetails,
    patches: &[MrfInPlacePatch],
) -> StudioResult<()> {
    for patch in patches {
        let tr = details.transitions.get(patch.transition).ok_or_else(|| {
            StudioError::out_of_bounds(format!(
                "transition index {} is out of range",
                patch.transition
            ))
        })?;
        let block = details
            .node_offset
            .checked_add(tr.block_offset)
            .ok_or_else(|| StudioError::out_of_bounds("transition offset overflows"))?;
        let block_end = block
            .checked_add(tr.block_len)
            .ok_or_else(|| StudioError::out_of_bounds("transition offset overflows"))?;
        if let Some(blend) = patch.blend_time {
            if !blend.is_finite() || !(0.0..=10.0).contains(&blend) {
                return Err(StudioError::invalid_argument(
                    "transition duration must be a finite float in 0..=10",
                ));
            }
            let at = block
                .checked_add(0x1C)
                .ok_or_else(|| StudioError::out_of_bounds("blend offset overflows"))?;
            if at.checked_add(4).map(|end| end > block_end).unwrap_or(true) {
                return Err(StudioError::out_of_bounds(
                    "blend offset is outside the transition",
                ));
            }
            write_u32(bytes, at, blend.to_bits())?;
        }
        for guard in &patch.guards {
            let cond = tr.conditions.get(guard.guard).ok_or_else(|| {
                StudioError::out_of_bounds(format!("guard index {} is out of range", guard.guard))
            })?;
            let (delta, word) = threshold_word(cond.kind_id, guard.slot, guard.value)?;
            let value_at = cond.value_offset.ok_or_else(|| {
                StudioError::invalid_argument("guard has no numeric threshold to patch")
            })?;
            let at = details
                .node_offset
                .checked_add(value_at)
                .and_then(|n| n.checked_add(delta))
                .ok_or_else(|| StudioError::out_of_bounds("guard offset overflows"))?;
            if at < block || at.checked_add(4).map(|end| end > block_end).unwrap_or(true) {
                return Err(StudioError::out_of_bounds(
                    "guard threshold is outside the transition",
                ));
            }
            write_u32(bytes, at, word)?;
        }
    }
    Ok(())
}

/// Overwrite transition durations and guard thresholds. The buffer length does not change.
/// A rejected patch leaves `bytes` untouched.
pub fn patch_mrf_in_place(bytes: &mut [u8], patches: &[MrfInPlacePatch]) -> StudioResult<()> {
    if bytes.is_empty() {
        return Err(StudioError::invalid_format("MoVE header is truncated"));
    }
    let details = inspect_mrf_details(bytes, "patched.mrf")?;
    if patches.is_empty() {
        return Ok(());
    }
    let mut staged = bytes.to_vec();
    apply_patches(&mut staged, &details, patches)?;
    let check = inspect_mrf_details(&staged, "patched.mrf")?;
    if staged.len() != bytes.len() || check.node_len != details.node_len {
        return Err(StudioError::invalid_format(
            "in-place MoVE patch changed the file length",
        ));
    }
    bytes.copy_from_slice(&staged);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::inspect_mrf_details;

    #[test]
    fn compiled_mrf_round_trips_states_signals_blend_and_conditions() {
        let mut spec = MrfCompileSpec {
            name: "custom_wave_net".into(),
            default_state: "Idle".into(),
            signals: vec![
                MrfCompileSignal {
                    name: "Wave".into(),
                    kind: "event".into(),
                },
                MrfCompileSignal {
                    name: "Active".into(),
                    kind: "bool".into(),
                },
                MrfCompileSignal {
                    name: "Speed".into(),
                    kind: "float".into(),
                },
            ],
            states: vec![
                MrfCompileState {
                    id: "Idle".into(),
                    clip: "static_pose".into(),
                },
                MrfCompileState {
                    id: "Wave".into(),
                    clip: "wave_test".into(),
                },
            ],
            transitions: vec![
                MrfCompileTransition {
                    from: "Idle".into(),
                    to: "Wave".into(),
                    event: "Wave".into(),
                    guards: vec![MrfCompileGuard {
                        signal: "Active".into(),
                        op: "==".into(),
                        bool_val: Some(true),
                        num_val: None,
                    }],
                    blend_time: 0.25,
                    exit_time: None,
                },
                MrfCompileTransition {
                    from: "Wave".into(),
                    to: "Idle".into(),
                    event: String::new(),
                    guards: vec![MrfCompileGuard {
                        signal: "Speed".into(),
                        op: "<".into(),
                        bool_val: None,
                        num_val: Some(0.15),
                    }],
                    blend_time: 0.2,
                    exit_time: Some(0.95),
                },
            ],
        };
        for (name, kind, value, op) in [
            ("Speed", "float", 0.375, "=="),
            ("Speed", "float", 0.375, "!="),
            ("Index", "int", 42.0, "=="),
            ("Hash", "hash", 0xFEDC_BA98u32 as f64, "!="),
        ] {
            if name != "Speed" {
                spec.signals.push(MrfCompileSignal {
                    name: name.into(),
                    kind: kind.into(),
                });
            }
            spec.transitions[0].guards.push(MrfCompileGuard {
                signal: name.into(),
                op: op.into(),
                bool_val: None,
                num_val: Some(value),
            });
        }
        let bytes = compile_mrf_graph(&spec).unwrap();
        let det = inspect_mrf_details(&bytes, "custom_wave_net.mrf").unwrap();
        assert_eq!(det.name_hash, joaat32("custom_wave_net"));
        assert_eq!(det.machines.len(), 1);
        assert_eq!(det.machines[0].states.len(), 2);
        assert_eq!(det.machines[0].initial_state, joaat32("Idle"));
        assert_eq!(det.requests, vec![joaat32("Wave")]);
        assert_eq!(det.flags, vec![joaat32("Active")]);
        assert_eq!(det.transitions.len(), 2);
        assert!((det.transitions[0].blend_time - 0.25).abs() < 1e-5);
        let guards = &det.transitions[0].conditions;
        assert_eq!(
            guards.iter().map(|c| c.kind_id).collect::<Vec<_>>(),
            [2, 3, 0, 1, 9, 10]
        );
        let speed_bits = 0.375f32.to_bits();
        assert_eq!(guards[2].float_a.unwrap().to_bits(), speed_bits);
        assert_eq!(guards[2].float_b.unwrap().to_bits(), speed_bits);
        assert_eq!(guards[3].float_a.unwrap().to_bits(), speed_bits);
        assert_eq!(guards[3].float_b.unwrap().to_bits(), speed_bits);
        assert_eq!(guards[4].int_val, Some(42));
        assert_eq!(guards[5].int_val, Some(0xFEDC_BA98u32 as i32));
        assert_eq!(guards[5].int_val.unwrap() as u32, 0xFEDC_BA98);
        assert_eq!(det.transitions[1].conditions.len(), 2);
        assert_eq!(det.transitions[1].conditions[1].kind_id, 12);

        assert!((det.transitions[1].conditions[1].float_a.unwrap() - 0.95).abs() < 1e-5);

        // Exercise the catalog's state machine and container bounds past state 32.
        for i in 2..40 {
            spec.states.push(MrfCompileState {
                id: format!("state_{i}"),
                clip: "idle".into(),
            });
        }
        let data = compile_mrf_graph(&spec).unwrap();
        let root = 0x20 + 16 + 8 + spec.signals.len() * 5 + 10;
        let wide = inspect_mrf_details(&data, "custom_wave_net.mrf").unwrap();
        assert_eq!(wide.node_offset, root);
        assert_eq!(wide.node_offset + wide.node_len, data.len());
        assert!(is_move_statemachine(&data[root..], data.len() - root, 0).is_some());
        assert_ne!(&data[..4], b"RSC8");
        let report = summarize_mrf_recompile(&data, "custom_wave_net.mrf").unwrap();
        assert!(report.flat_safe, "{:?}", report.advanced);
        assert!(report.warning.is_none());
        let word = |at: usize| u32::from_le_bytes(data[at..at + 4].try_into().unwrap()) as usize;
        assert_eq!(word(root + 0x10) >> 16, 40);
        assert_eq!(word(root + 0x24), 0x34 + 40 * 8);
        assert_eq!(word(root + 0x54), 4 + 40 * 8);
        for i in 0..40 {
            let rel = root + 0x5C + 8 * i;
            let at = rel + word(rel);
            assert_eq!(word(at) & 0xffff, 0x16);
            assert_eq!(word(at) >> 16, 0);
            assert_eq!(word(at + 0x24), 12);
            assert_eq!(word(at + 0x28), 8);
            assert!(is_move_container(&data[root..], data.len() - root, at - root).is_some());
            let end = at + 8 + word(at + 8);
            let mut pos = at + 0x30;
            for _ in 0..word(at + 0x2c) {
                assert!(word(pos) >= 4);
                pos += word(pos);
                assert!(pos <= end);
            }
            assert_eq!(word(end) & 0xffff, 0x0b);
        }
    }

    fn envelope(node: &[u8]) -> Vec<u8> {
        let size_a = fit_i32(12 + node.len(), "MoVE sizeA").unwrap();
        let mut out = Vec::new();
        out.extend_from_slice(b"MoVE");
        put_u32(&mut out, 19);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0x1111);
        put_i32(&mut out, size_a);
        put_i32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        out.extend_from_slice(&[0u8; 10]);
        out.extend_from_slice(node);
        out
    }

    fn tagged(type_id: u16, flags: u16) -> Vec<u8> {
        let mut node = vec![0u8; 8];
        node[0..2].copy_from_slice(&type_id.to_le_bytes());
        node[2..4].copy_from_slice(&flags.to_le_bytes());
        envelope(&node)
    }

    fn motion_tree_bytes() -> Vec<u8> {
        let mut buf = vec![0u8; 0x88];
        buf[0..2].copy_from_slice(&0x16u16.to_le_bytes());
        buf[4..8].copy_from_slice(&0xAABBu32.to_le_bytes());
        buf[8..12].copy_from_slice(&0x80u32.to_le_bytes());
        buf[0x24..0x28].copy_from_slice(&0x0Cu32.to_le_bytes());
        buf[0x28..0x2C].copy_from_slice(&8u32.to_le_bytes());
        let sm = 0x30;
        buf[sm..sm + 2].copy_from_slice(&1u16.to_le_bytes());
        buf[sm + 4..sm + 8].copy_from_slice(&0xBBu32.to_le_bytes());
        buf[sm + 8..sm + 12].copy_from_slice(&0x50u32.to_le_bytes());
        buf[sm + 0x44..sm + 0x48].copy_from_slice(&0x3F80_0000u32.to_le_bytes());
        envelope(&buf)
    }

    fn guard(signal: &str, op: &str, value: f64) -> MrfCompileGuard {
        MrfCompileGuard {
            signal: signal.into(),
            op: op.into(),
            bool_val: None,
            num_val: Some(value),
        }
    }

    fn edge(from: &str, to: &str, event: &str, guards: Vec<MrfCompileGuard>, blend: f32, exit: Option<f32>) -> MrfCompileTransition {
        MrfCompileTransition {
            from: from.into(),
            to: to.into(),
            event: event.into(),
            guards,
            blend_time: blend,
            exit_time: exit,
        }
    }

    #[test]
    fn high_bit_hashes_and_exact_float_guards_round_trip() {
        assert_eq!(name_or_hex_hash("0x80000000"), 0x8000_0000);
        assert_eq!(name_or_hex_hash("0XFFFFFFFF"), 0xFFFF_FFFF);
        assert_eq!(name_or_hex_hash("  0xffffffff  "), 0xFFFF_FFFF);
        assert_eq!(name_or_hex_hash("0x8000000"), 0x0800_0000);
        assert_ne!(name_or_hex_hash("0x80000000"), i32::MAX as u32);
        assert_eq!(name_or_hex_hash("0x100000000"), joaat32("0x100000000"));
        assert_eq!(rel_i32(10, 4).unwrap(), 6);
        assert_eq!(rel_i32(4, 10).unwrap(), -6);
        assert!(rel_i32(usize::MAX, 0).is_err());
        assert!(rel_i32(0, usize::MAX).is_err());
        assert!(fit_i32(i32::MAX as usize + 1, "MoVE sizeA").is_err());

        let big = 2147483648.0f64;
        let spec = MrfCompileSpec {
            name: "hash_net".into(),
            default_state: "Idle".into(),
            signals: vec![
                MrfCompileSignal { name: "0x80000000".into(), kind: "hash".into() },
                MrfCompileSignal { name: "0xFFFFFFFF".into(), kind: "int".into() },
                MrfCompileSignal { name: "Speed".into(), kind: "float".into() },
            ],
            states: vec![
                MrfCompileState { id: "Idle".into(), clip: "idle".into() },
                MrfCompileState { id: "Wave".into(), clip: "wave".into() },
            ],
            transitions: vec![edge(
                "Idle",
                "Wave",
                "",
                vec![
                    guard("0x80000000", "==", 0x8000_0000u32 as f64),
                    guard("0xFFFFFFFF", "!=", 0xFFFF_FFFFu32 as f64),
                    guard("Speed", "==", 1.5),
                    guard("Speed", "!=", -1.25),
                    guard("Speed", ">", big),
                    guard("Speed", "<", -1.25),
                ],
                0.2,
                None,
            )],
        };
        let err = {
            let mut bad = spec.clone();
            bad.transitions[0].guards.push(guard("0xFFFFFFFF", "==", 1.5));
            compile_mrf_graph(&bad).unwrap_err()
        };
        assert!(err.detail.contains("integer") || err.detail.contains("truncated"));
        let mut huge = spec.clone();
        huge.transitions[0].guards.push(guard("Speed", "==", 1.0e40));
        assert!(compile_mrf_graph(&huge).unwrap_err().detail.contains("float"));
        let mut op = spec.clone();
        op.transitions[0].guards.push(guard("Speed", "===", 1.0));
        assert!(compile_mrf_graph(&op).unwrap_err().detail.contains("unsupported"));
        let mut eq = spec.clone();
        eq.transitions[0].guards.push(guard("Speed", "Eq", 1.0));
        assert!(compile_mrf_graph(&eq).is_err());

        let bytes = compile_mrf_graph(&spec).unwrap();
        let det = inspect_mrf_details(&bytes, "hash_net.mrf").unwrap();
        assert!(det.signals.iter().any(|(h, k)| *h == 0x8000_0000 && *k == 4));
        assert!(det.signals.iter().any(|(h, k)| *h == 0xFFFF_FFFF && *k == 2));
        let conds = &det.transitions[0].conditions;
        assert_eq!(conds[0].kind_id, 9);
        assert_eq!(conds[0].signal_hash, 0x8000_0000);
        assert_eq!(conds[0].int_val.unwrap() as u32, 0x8000_0000);
        assert_ne!(conds[0].int_val.unwrap(), i32::MAX);
        assert_eq!(conds[1].kind_id, 10);
        assert_eq!(conds[1].int_val.unwrap() as u32, 0xFFFF_FFFF);
        assert_ne!(conds[1].int_val.unwrap(), i32::MAX);
        assert_eq!(conds[2].kind_id, 0);
        assert_eq!(conds[2].float_a.unwrap().to_bits(), 1.5f32.to_bits());
        assert_eq!(conds[2].float_b.unwrap().to_bits(), 1.5f32.to_bits());
        assert_eq!(conds[3].kind_id, 1);
        assert_eq!(conds[3].float_a.unwrap().to_bits(), (-1.25f32).to_bits());
        assert_eq!(conds[3].float_b.unwrap().to_bits(), (-1.25f32).to_bits());
        assert_eq!(conds[4].kind_id, 5);
        assert_eq!(conds[4].float_a.unwrap().to_bits(), (big as f32).to_bits());
        assert_ne!(conds[4].float_a.unwrap().to_bits(), i32::MAX as u32);
        assert_eq!(conds[5].kind_id, 7);
        assert_eq!(conds[5].float_a.unwrap().to_bits(), (-1.25f32).to_bits());
    }

    #[test]
    fn self_transitions_are_kept_and_unknown_endpoints_error() {
        let mut spec = MrfCompileSpec {
            name: "self_net".into(),
            default_state: "Idle".into(),
            signals: vec![],
            states: vec![
                MrfCompileState { id: "Idle".into(), clip: "idle".into() },
                MrfCompileState { id: "Wave".into(), clip: "wave".into() },
            ],
            transitions: vec![edge("Idle", "Idle", "", vec![], 0.3, None)],
        };
        let bytes = compile_mrf_graph(&spec).unwrap();
        let det = inspect_mrf_details(&bytes, "self_net.mrf").unwrap();
        assert_eq!(det.transitions.len(), 1);
        assert_eq!(det.transitions[0].from_offset, det.transitions[0].to_offset);
        assert!((det.transitions[0].blend_time - 0.3).abs() < 1e-5);
        let stream = &bytes[det.node_offset..det.node_offset + det.node_len];
        assert!(is_move_container(stream, stream.len(), det.transitions[0].from_offset).is_some());

        spec.transitions = vec![edge("*", "Idle", "", vec![], 0.1, None)];
        let det = inspect_mrf_details(&compile_mrf_graph(&spec).unwrap(), "wild.mrf").unwrap();
        assert_eq!(det.transitions.len(), 1);
        assert_ne!(det.transitions[0].from_offset, det.transitions[0].to_offset);

        spec.transitions = vec![edge("Idle", "Missing", "", vec![], 0.1, None)];
        let err = compile_mrf_graph(&spec).unwrap_err();
        assert!(err.detail.contains("Missing"));
        spec.transitions = vec![edge("Nope", "Idle", "", vec![], 0.1, None)];
        assert!(compile_mrf_graph(&spec).unwrap_err().detail.contains("Nope"));

        spec.transitions = vec![edge("Idle", "Wave", "", vec![], 0.1, None); 256];
        assert!(compile_mrf_graph(&spec).unwrap_err().detail.contains("255"));

        spec.transitions.clear();
        spec.states.push(MrfCompileState { id: "Idle".into(), clip: "x".into() });
        assert!(compile_mrf_graph(&spec).unwrap_err().detail.contains("duplicated"));
        spec.states.pop();
        spec.states[0].id.clear();
        assert!(compile_mrf_graph(&spec).unwrap_err().detail.contains("empty"));
        spec.states[0].id = "Idle".into();
        spec.default_state = "Gone".into();
        assert!(compile_mrf_graph(&spec).unwrap_err().detail.contains("default"));
        spec.name.clear();
        spec.default_state = "Idle".into();
        assert!(compile_mrf_graph(&spec).is_err());
        spec.name = "self_net".into();
        spec.states.clear();
        assert!(compile_mrf_graph(&spec).is_err());
    }

    #[test]
    fn summarize_flags_advanced_nodes_before_flat_recompile() {
        for (bytes, family) in [
            (tagged(0x04, 0), "motion_tree"),
            (tagged(0x06, 0), "blend"),
            (tagged(0x0F, 0), "blend"),
            (tagged(0x08, 0), "filter"),
            (tagged(0x0D, 0), "expression"),
        ] {
            let report = summarize_mrf_recompile(&bytes, "adv.mrf").unwrap();
            assert!(!report.flat_safe, "{family}");
            assert_eq!(report.advanced[0].family, family);
            assert!(report.warning.as_ref().unwrap().contains(family));
            assert!(report.warning.as_ref().unwrap().contains("flat recompilation"));
        }
        let tree = summarize_mrf_recompile(&motion_tree_bytes(), "tree.mrf").unwrap();
        assert!(!tree.flat_safe);
        assert!(tree.motion_trees >= 1);
        assert!(tree.advanced.iter().any(|n| n.type_name == "MotionTree"));

        let lookalike = summarize_mrf_recompile(&tagged(0x08, 33), "flags.mrf").unwrap();
        assert!(lookalike.flat_safe);
        let swapped = envelope(&[0x00, 0x08, 0x00, 0x00]);
        assert!(summarize_mrf_recompile(&swapped, "endian.mrf").unwrap().flat_safe);
        let garbage = envelope(&[0xFF, 0xFE, 0xFD, 0xFC]);
        assert!(summarize_mrf_recompile(&garbage, "bin").unwrap().flat_safe);
        assert!(summarize_mrf_recompile(&envelope(&[]), "empty-node").unwrap().flat_safe);
        assert!(summarize_mrf_recompile(&[], "nope").is_err());
        assert!(summarize_mrf_recompile(b"RSC8rest-of-file", "rsc").is_err());
        let mut short = tagged(0x04, 0);
        short.truncate(16);
        assert!(summarize_mrf_recompile(&short, "cut").is_err());
    }

    #[test]
    fn patch_mrf_in_place_round_trips_and_rejects_lossy_edits() {
        let spec = MrfCompileSpec {
            name: "patch_net".into(),
            default_state: "Idle".into(),
            signals: vec![
                MrfCompileSignal { name: "Speed".into(), kind: "float".into() },
                MrfCompileSignal { name: "Index".into(), kind: "int".into() },
                MrfCompileSignal { name: "0x80000000".into(), kind: "hash".into() },
                MrfCompileSignal { name: "Go".into(), kind: "event".into() },
            ],
            states: vec![
                MrfCompileState { id: "Idle".into(), clip: "idle".into() },
                MrfCompileState { id: "Wave".into(), clip: "wave".into() },
            ],
            transitions: vec![
                edge(
                    "Idle",
                    "Wave",
                    "Go",
                    vec![
                        guard("Speed", "==", 0.375),
                        guard("Index", "==", 7.0),
                        guard("0x80000000", "==", 0x8000_0000u32 as f64),
                    ],
                    0.25,
                    None,
                ),
                edge("Wave", "Idle", "", vec![guard("Speed", ">", 1.0)], 0.4, Some(0.5)),
            ],
        };
        let bytes = compile_mrf_graph(&spec).unwrap();
        let before = inspect_mrf_details(&bytes, "patch_net.mrf").unwrap();
        assert_eq!(
            before.transitions[0].conditions.iter().map(|c| c.kind_id).collect::<Vec<_>>(),
            vec![2, 0, 9, 9]
        );
        assert_eq!(
            before.transitions[1].conditions.iter().map(|c| c.kind_id).collect::<Vec<_>>(),
            vec![5, 12]
        );

        let reject = |bytes: &[u8], patches: Vec<MrfInPlacePatch>| {
            let mut owned = bytes.to_vec();
            let err = patch_mrf_in_place(&mut owned, &patches).unwrap_err();
            assert_eq!(owned, bytes, "{}", err.detail);
            err
        };
        let g = |transition, guard, slot, value| MrfInPlacePatch {
            transition,
            blend_time: None,
            guards: vec![MrfGuardPatch { guard, slot, value }],
        };
        assert!(reject(&bytes, vec![g(0, 0, 0, 1.0)]).detail.contains("threshold"));
        assert!(reject(&bytes, vec![g(0, 2, 0, 1.5)]).detail.contains("integer") || reject(&bytes, vec![g(0, 2, 0, 1.5)]).detail.contains("truncated"));
        assert!(reject(&bytes, vec![g(0, 1, 2, 0.5)]).detail.contains("slot"));
        assert!(reject(&bytes, vec![g(1, 0, 1, 2.0)]).detail.contains("one numeric"));
        assert!(reject(&bytes, vec![g(0, 9, 0, 1.0)]).detail.contains("out of range"));
        assert!(reject(&bytes, vec![MrfInPlacePatch { transition: 4, blend_time: Some(0.5), guards: vec![] }]).detail.contains("out of range"));
        for blend in [f32::NAN, f32::INFINITY, -0.1, 10.5] {
            let err = reject(&bytes, vec![MrfInPlacePatch { transition: 0, blend_time: Some(blend), guards: vec![] }]);
            assert!(err.detail.contains("duration"), "{}", err.detail);
        }
        assert!(reject(&[], vec![]).detail.contains("truncated") || reject(&[], vec![]).detail.contains("header"));
        let mut chopped = bytes.clone();
        chopped.truncate(20);
        assert!(patch_mrf_in_place(&mut chopped, &[]).is_err());
        assert_eq!(chopped.len(), 20);
        let mut corrupt = bytes.clone();
        corrupt[..4].copy_from_slice(b"RSC8");
        let snapshot = corrupt.clone();
        assert!(patch_mrf_in_place(&mut corrupt, &[g(0, 1, 0, 0.5)]).is_err());
        assert_eq!(corrupt, snapshot);

        let mut patched = bytes.clone();
        let len = patched.len();
        patch_mrf_in_place(&mut patched, &[]).unwrap();
        assert_eq!(patched, bytes);
        patch_mrf_in_place(
            &mut patched,
            &[
                MrfInPlacePatch {
                    transition: 0,
                    blend_time: Some(0.75),
                    guards: vec![
                        MrfGuardPatch { guard: 1, slot: 0, value: 0.25 },
                        MrfGuardPatch { guard: 1, slot: 1, value: 0.5 },
                        MrfGuardPatch { guard: 2, slot: 0, value: 99.0 },
                        MrfGuardPatch { guard: 3, slot: 0, value: 0xFFFF_FFFFu32 as f64 },
                    ],
                },
                MrfInPlacePatch {
                    transition: 1,
                    blend_time: None,
                    guards: vec![
                        MrfGuardPatch { guard: 0, slot: 0, value: 2147483648.0 },
                        MrfGuardPatch { guard: 1, slot: 0, value: 0.2 },
                    ],
                },
            ],
        )
        .unwrap();
        assert_eq!(patched.len(), len);
        let after = inspect_mrf_details(&patched, "patch_net.mrf").unwrap();
        assert!((after.transitions[0].blend_time - 0.75).abs() < 1e-6);
        assert!((after.transitions[1].blend_time - 0.4).abs() < 1e-6);
        let c0 = &after.transitions[0].conditions;
        assert_eq!(c0[1].kind_id, 0);
        assert_eq!(c0[1].float_a.unwrap().to_bits(), 0.25f32.to_bits());
        assert_eq!(c0[1].float_b.unwrap().to_bits(), 0.5f32.to_bits());
        assert_eq!(c0[2].kind_id, 9);
        assert_eq!(c0[2].int_val, Some(99));
        assert_eq!(c0[3].kind_id, 9);
        assert_eq!(c0[3].int_val.unwrap() as u32, 0xFFFF_FFFF);
        assert_ne!(c0[3].int_val.unwrap(), i32::MAX);
        let c1 = &after.transitions[1].conditions;
        assert_eq!(c1[0].kind_id, 5);
        assert_eq!(c1[0].float_a.unwrap().to_bits(), 2147483648.0f32.to_bits());
        assert_ne!(c1[0].float_a.unwrap().to_bits(), i32::MAX as u32);
        assert_eq!(c1[1].kind_id, 12);
        assert!((c1[1].float_a.unwrap() - 0.2).abs() < 1e-6);
        let stream = &patched[after.node_offset..after.node_offset + after.node_len];
        assert!(is_move_statemachine(stream, stream.len(), 0).is_some());
        assert!(summarize_mrf_recompile(&patched, "patch_net.mrf").unwrap().flat_safe);
    }
}
