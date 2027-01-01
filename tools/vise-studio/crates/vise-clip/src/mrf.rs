//! Raw MoVE v19 `.mrf` reader. RSC8 wrappers are rejected.
//!
//! Decodes the full MoVE v19 network layout: 32-byte header, request (`arrA`),
//! flag (`arrB`), and typed signal (`countC`) tables, followed by the node
//! stream (`StateMachine` type 1, `InlineStateMachine` type 3, `State`/`MotionTree`
//! type 0x16, leaf motion nodes such as `Clip` 0x0B / `Subnetwork` 0x0C / `Identity`
//! 0x17, and per-node transition blocks with relative target offsets, blend durations,
//! and typed conditions).

use std::collections::{HashMap, HashSet};
use vise_studio_api::{MrfEdge, MrfGraph, MrfNode, StudioError, StudioResult};

const MAGIC: &[u8; 4] = b"MoVE";
const VERSION: u32 = 19;

/// Inspect a raw MoVE v19 network into state nodes, signal nodes, and edges.
pub fn inspect_mrf(bytes: &[u8], name: &str) -> StudioResult<MrfGraph> {
    Ok(inspect_mrf_details(bytes, name)?.graph)
}

/// Additional binary facts for editors without changing the frozen graph DTO.
pub struct MrfInspectDetails {
    pub graph: MrfGraph,
    pub name_hash: u32,
    pub node_count: usize,
    pub signals: Vec<(u32, u8)>,
    pub requests: Vec<u32>,
    pub flags: Vec<u32>,
    pub machines: Vec<MrfMachineInspect>,
    pub nodes: Vec<MrfNodeInspect>,
    pub transitions: Vec<MrfTransitionInspect>,
    /// File offset where the node stream begins (after the signal tables).
    pub node_offset: usize,
    /// Byte length of the node stream. The `sizeB` tail follows it.
    pub node_len: usize,
}

pub struct MrfMachineInspect {
    pub offset: usize,
    pub name_hash: u32,
    pub type_id: u16,
    pub initial_state: u32,
    pub initial_offset: Option<usize>,
    pub states: Vec<u32>,
    pub state_offsets: Vec<usize>,
    pub transition_words: Vec<u32>,
}

#[derive(Debug, Clone)]
pub struct MrfNodeInspect {
    pub offset: usize,
    pub type_id: u16,
    pub type_name: &'static str,
    pub flags: u16,
    pub name_hash: u32,
    pub parent_offset: Option<usize>,
    pub child_offsets: Vec<usize>,
    pub leaf_type_id: Option<u16>,
    pub leaf_type_name: Option<&'static str>,
    pub leaf_name_hash: Option<u32>,
    pub record_hashes: Vec<u32>,
}

#[derive(Debug, Clone)]
pub struct MrfTransitionInspect {
    pub from_offset: usize,
    pub to_offset: usize,
    pub blend_time: f32,
    pub conditions: Vec<MrfConditionInspect>,
    /// Node-stream offset of this transition block.
    pub block_offset: usize,
    /// On-disk length of the transition block, including its conditions.
    pub block_len: usize,
}

#[derive(Debug, Clone)]
pub struct MrfConditionInspect {
    pub kind_id: u16,
    pub flags: u16,
    pub signal_hash: u32,
    pub float_a: Option<f32>,
    pub float_b: Option<f32>,
    pub int_val: Option<i32>,
    /// Node-stream offset of the first threshold word, when this condition has one.
    /// Kind 0/1 store a second float at `value_offset + 4`.
    pub value_offset: Option<usize>,
}

pub fn mrf_node_type_name(type_id: u16) -> &'static str {
    match type_id {
        0x01 => "StateMachine",
        0x02 => "Tail",
        0x03 => "InlineStateMachine",
        0x04 => "MotionTree",
        0x05 => "Pose",
        0x06 => "Blend2",
        0x07 => "Add2",
        0x08 => "Filter",
        0x09 => "Mirror",
        0x0A => "Frame",
        0x0B => "Clip",
        0x0C => "Subnetwork",
        0x0D => "Expression",
        0x0E => "Extrapolate",
        0x0F => "BlendN",
        0x10 => "AddN",
        0x11 => "Merge2",
        0x12 => "MergeN",
        0x13 => "Capture",
        0x14 => "JointLimit",
        0x15 => "Reference",
        0x16 => "State",
        0x17 => "Identity",
        0x18 => "Invalid",
        0x19 => "Proxy",
        0x1A => "Operator",
        0x1B => "Parameter",
        0x1C => "Output",
        0x1D => "Input",
        0x27 => "FacialClip",
        _ => "Node",
    }
}

pub fn inspect_mrf_details(bytes: &[u8], name: &str) -> StudioResult<MrfInspectDetails> {
    if bytes.len() >= 4 && &bytes[..4] == b"RSC8" {
        return Err(StudioError::invalid_format(
            "file is RSC8; MoVE networks are raw",
        ));
    }
    if bytes.len() < 0x20 {
        return Err(StudioError::invalid_format("MoVE header is truncated"));
    }
    if &bytes[..4] != MAGIC {
        return Err(StudioError::invalid_format("MoVE magic mismatch"));
    }
    let version = u32(bytes, 4).ok_or_else(|| StudioError::invalid_format("truncated version"))?;
    if version != VERSION {
        return Err(StudioError::invalid_format(format!(
            "version {version} is not {VERSION}"
        )));
    }
    let size_a = i32(bytes, 0x18).ok_or_else(|| StudioError::invalid_format("truncated sizeA"))?;
    let size_b = i32(bytes, 0x1C).ok_or_else(|| StudioError::invalid_format("truncated sizeB"))?;
    let mut o = 0x20usize;
    let count_a = take_u32(bytes, &mut o, "countA")?;
    if count_a > 1_000_000 {
        return Err(StudioError::invalid_format(format!(
            "countA {count_a} is not plausible"
        )));
    }
    let mut requests = Vec::with_capacity(count_a as usize);
    for _ in 0..count_a {
        requests.push(take_u32(bytes, &mut o, "arrA")?);
    }
    let count_b = take_u32(bytes, &mut o, "countB")?;
    if count_b > 1_000_000 {
        return Err(StudioError::invalid_format(format!(
            "countB {count_b} is not plausible"
        )));
    }
    let mut flags = Vec::with_capacity(count_b as usize);
    for _ in 0..count_b {
        flags.push(take_u32(bytes, &mut o, "arrB")?);
    }
    let _field34 = take_u32(bytes, &mut o, "field34")?;
    let count_c = take_u32(bytes, &mut o, "countC")?;
    if count_c > 1_000_000 {
        return Err(StudioError::invalid_format(format!(
            "countC {count_c} is not plausible"
        )));
    }
    let mut signals = Vec::with_capacity(count_c as usize);
    let mut raw_signals = Vec::with_capacity(count_c as usize);
    for _ in 0..count_c {
        let hash = take_u32(bytes, &mut o, "signal hash")?;
        let kind = take_u8(bytes, &mut o, "signal type")?;
        signals.push((hash, signal_kind(kind)));
        raw_signals.push((hash, kind));
    }
    skip(bytes, &mut o, 1 + 1 + 4 + 4, "flags")?;
    let heap = (count_a as usize + count_b as usize) * 4;
    if size_a < 0 || size_b < 0 {
        return Err(StudioError::invalid_format("sizeA / sizeB are negative"));
    }
    let node_bytes = size_a as usize;
    let tables = 12 + heap;
    if node_bytes < tables {
        return Err(StudioError::invalid_format(
            "sizeA does not cover the count tables",
        ));
    }
    let node_len = node_bytes - tables;
    let tail = size_b as usize;
    let end = o
        .checked_add(node_len)
        .and_then(|n| n.checked_add(tail))
        .ok_or_else(|| StudioError::invalid_format("truncated node stream"))?;
    if end > bytes.len() {
        return Err(StudioError::invalid_format("truncated node stream"));
    }
    if end != bytes.len() {
        return Err(StudioError::invalid_format(
            "leftover bytes after the network",
        ));
    }
    let stream = &bytes[o..o + node_len];
    let parsed_stream = parse_mrf_stream(stream);
    let node_count = parsed_stream.nodes.len();
    let graph = build_mrf_graph(
        name,
        &signals,
        &requests,
        &flags,
        &parsed_stream.nodes,
        &parsed_stream.machines,
        &parsed_stream.transitions,
    );
    Ok(MrfInspectDetails {
        graph,
        name_hash: u32(bytes, 0x14).unwrap_or(0),
        node_count,
        signals: raw_signals,
        requests,
        flags,
        machines: parsed_stream.machines,
        nodes: parsed_stream.nodes,
        transitions: parsed_stream.transitions,
        node_offset: o,
        node_len,
    })
}

struct ParsedStream {
    nodes: Vec<MrfNodeInspect>,
    machines: Vec<MrfMachineInspect>,
    transitions: Vec<MrfTransitionInspect>,
}

fn parse_mrf_stream(buf: &[u8]) -> ParsedStream {
    let mut node_map: HashMap<usize, MrfNodeInspect> = HashMap::new();
    let mut parent_map: HashMap<usize, usize> = HashMap::new();
    let mut transitions: Vec<MrfTransitionInspect> = Vec::new();
    let mut raw_machines: Vec<MrfMachineInspect> = Vec::new();
    let mut visited: HashSet<usize> = HashSet::new();
    let mut queue: Vec<usize> = Vec::new();

    if buf.len() >= 12 && is_structured_node(buf, 0) {
        queue.push(0);
    }

    // BFS over real MoVE v19 pointer tables and immediate child blocks.
    while let Some(off) = queue.pop() {
        if off + 12 > buf.len() || !visited.insert(off) {
            continue;
        }
        let typ = u16(buf, off).unwrap_or(0);
        let flags = u16(buf, off + 2).unwrap_or(0);
        let name_hash = u32(buf, off + 4).unwrap_or(0);
        if matches!(typ, 1 | 3) && off + 0x58 <= buf.len() {
            let size = u32(buf, off + 8).unwrap_or(0) as usize;
            let end = off.saturating_add(8).saturating_add(size);
            if size < 0x50 || end > buf.len() {
                continue;
            }
            let link = u32(buf, off + 0x10).unwrap_or(0);
            let child_cnt = ((link >> 16) & 0xFF) as usize;
            let trans_cnt = ((link >> 24) & 0xFF) as usize;
            // Type 3 (InlineStateMachine) can carry an extra 8-byte (flags, rel_off)
            // slot at +0x58 before the child table at +0x60.
            let table_hint = u32(buf, off + 0x54).unwrap_or(0) as usize;
            let child_table = if typ == 3 && child_cnt > 0 && table_hint == 12 + child_cnt * 8 {
                let extra_pos = off + 0x5C;
                if extra_pos + 4 <= end {
                    let rel = i32(buf, extra_pos).unwrap_or(0);
                    let target = extra_pos as isize + rel as isize;
                    if target >= 0 && (target as usize) + 12 <= buf.len() {
                        let t = target as usize;
                        if is_structured_node(buf, t) {
                            queue.push(t);
                        }
                    }
                }
                off + 0x60
            } else {
                off + 0x58
            };

            let mut child_offsets = Vec::new();
            let mut child_hashes = Vec::new();
            let mut pointer_table_valid = false;
            if child_cnt > 0 && child_table + child_cnt * 8 <= end {
                let mut tmp_offsets = Vec::with_capacity(child_cnt);
                let mut tmp_hashes = Vec::with_capacity(child_cnt);
                let mut all_valid = true;
                for ci in 0..child_cnt {
                    let h = u32(buf, child_table + ci * 8).unwrap_or(0);
                    let pos = child_table + ci * 8 + 4;
                    let rel = i32(buf, pos).unwrap_or(0);
                    let target = pos as isize + rel as isize;
                    if target >= 0 && (target as usize) + 12 <= buf.len() {
                        let t = target as usize;
                        if is_structured_node(buf, t) {
                            tmp_offsets.push(t);
                            tmp_hashes.push(h);
                            continue;
                        }
                    }
                    all_valid = false;
                    break;
                }
                if all_valid {
                    pointer_table_valid = true;
                    child_offsets = tmp_offsets;
                    child_hashes = tmp_hashes;
                }
            }

            if pointer_table_valid {
                for &c in &child_offsets {
                    parent_map.entry(c).or_insert(off);
                    queue.push(c);
                }
                let tstart = child_table + child_cnt * 8;
                let parsed_trans = parse_transitions(buf, off, tstart, end, trans_cnt);
                for tr in &parsed_trans {
                    queue.push(tr.to_offset);
                }
                transitions.extend(parsed_trans);
                let initial_offset = child_offsets.first().copied();
                let initial_state = child_hashes.first().copied().unwrap_or(0);
                raw_machines.push(MrfMachineInspect {
                    offset: off,
                    name_hash,
                    type_id: typ,
                    initial_state,
                    initial_offset,
                    states: child_hashes,
                    state_offsets: child_offsets.clone(),
                    transition_words: if end > off + 0x60 {
                        words_of(&buf[off + 0x60..end])
                    } else {
                        Vec::new()
                    },
                });
            } else {
                // Legacy / synthetic smoke layout where initial hash is at +0x58
                // and state containers follow sequentially after `end`.
                let initial = u32(buf, off + 0x58).unwrap_or(0);
                let words = if end > off + 0x60 {
                    words_of(&buf[off + 0x60..end])
                } else {
                    Vec::new()
                };
                let mut cursor = end;
                for _ in 0..child_cnt {
                    if !is_container_header(buf, cursor) {
                        break;
                    }
                    let csize = u32(buf, cursor + 8).unwrap_or(0) as usize;
                    let cend = cursor.saturating_add(8).saturating_add(csize);
                    if cend > buf.len() {
                        break;
                    }
                    let chash = u32(buf, cursor + 4).unwrap_or(0);
                    child_offsets.push(cursor);
                    child_hashes.push(chash);
                    parent_map.entry(cursor).or_insert(off);
                    queue.push(cursor);
                    cursor = cend;
                }
                let initial_state = if child_hashes.contains(&initial) {
                    initial
                } else {
                    child_hashes.first().copied().unwrap_or(0)
                };
                let initial_offset = child_hashes
                    .iter()
                    .position(|h| *h == initial_state)
                    .and_then(|idx| child_offsets.get(idx).copied());
                raw_machines.push(MrfMachineInspect {
                    offset: off,
                    name_hash,
                    type_id: typ,
                    initial_state,
                    initial_offset,
                    states: child_hashes,
                    state_offsets: child_offsets.clone(),
                    transition_words: words,
                });
            }

            node_map.insert(
                off,
                MrfNodeInspect {
                    offset: off,
                    type_id: typ,
                    type_name: mrf_node_type_name(typ),
                    flags,
                    name_hash,
                    parent_offset: None,
                    child_offsets,
                    leaf_type_id: None,
                    leaf_type_name: None,
                    leaf_name_hash: None,
                    record_hashes: Vec::new(),
                },
            );
        } else if typ == 0x16 && off + 0x30 <= buf.len() {
            let size = u32(buf, off + 8).unwrap_or(0) as usize;
            let end = off.saturating_add(8).saturating_add(size);
            if size < 0x28 || end > buf.len() {
                continue;
            }
            let link = u32(buf, off + 0x10).unwrap_or(0);
            let child_cnt = ((link >> 16) & 0xFF) as usize;
            let trans_cnt = ((link >> 24) & 0xFF) as usize;
            let parsed_trans = parse_transitions(buf, off, off + 0x30, end, trans_cnt);
            for tr in &parsed_trans {
                queue.push(tr.to_offset);
            }
            transitions.extend(parsed_trans);

            // Parse container records starting at `(off + 0x28) + rec_rel`.
            let rec_rel = u32(buf, off + 0x28).unwrap_or(0) as usize;
            let rec_count = u32(buf, off + 0x2C).unwrap_or(0) as usize;
            let mut record_hashes = Vec::new();
            let mut child_offsets = Vec::new();
            let rec_start = off.saturating_add(0x28).saturating_add(rec_rel);
            if rec_count <= 4096 && rec_start >= off + 0x30 && rec_start <= end {
                let mut cur = rec_start;
                for _ in 0..rec_count {
                    if cur + 4 > end {
                        break;
                    }
                    let rsize = u32(buf, cur).unwrap_or(0) as usize;
                    if rsize < 4 || cur + rsize > end {
                        break;
                    }
                    if rsize >= 16 {
                        let rhash = u32(buf, cur + 0x0C).unwrap_or(0);
                        if rhash != 0 && !record_hashes.contains(&rhash) {
                            record_hashes.push(rhash);
                        }
                    }
                    cur += rsize;
                }
                // MotionTree containers (e.g. vehicle.mrf, object.mrf) embed nested
                // StateMachine / InlineStateMachine / State nodes right after records
                // inside `cur..end`.
                if cur + 12 <= end && is_structured_node(buf, cur) {
                    child_offsets.push(cur);
                    parent_map.entry(cur).or_insert(off);
                    queue.push(cur);
                } else if cur + 12 < end {
                    let mut scan = cur + 4;
                    while scan + 12 <= end {
                        if is_structured_node(buf, scan) {
                            let styp = u16(buf, scan).unwrap_or(0);
                            if matches!(styp, 1 | 3) {
                                child_offsets.push(scan);
                                parent_map.entry(scan).or_insert(off);
                                queue.push(scan);
                                break;
                            }
                        }
                        scan += 4;
                    }
                }
            }

            let mut leaf_type_id = None;
            let mut leaf_type_name = None;
            let mut leaf_name_hash = None;
            if child_cnt > 0 && end + 8 <= buf.len() {
                let next_typ = u16(buf, end).unwrap_or(0);
                let next_hash = u32(buf, end + 4).unwrap_or(0);
                if is_structured_node(buf, end) {
                    if !child_offsets.contains(&end) {
                        child_offsets.push(end);
                        parent_map.entry(end).or_insert(off);
                        queue.push(end);
                    }
                } else if next_typ > 0 && next_typ < 0x40 {
                    leaf_type_id = Some(next_typ);
                    leaf_type_name = Some(mrf_node_type_name(next_typ));
                    leaf_name_hash = Some(next_hash);
                }
            }

            node_map.insert(
                off,
                MrfNodeInspect {
                    offset: off,
                    type_id: typ,
                    type_name: if off == 0 && !child_offsets.is_empty() {
                        "MotionTree"
                    } else {
                        "State"
                    },
                    flags,
                    name_hash,
                    parent_offset: None,
                    child_offsets,
                    leaf_type_id,
                    leaf_type_name,
                    leaf_name_hash,
                    record_hashes,
                },
            );
        }
    }

    // Attach resolved parent offsets and sort deterministically by stream offset.
    for (off, parent) in parent_map {
        if let Some(node) = node_map.get_mut(&off) {
            node.parent_offset = Some(parent);
        }
    }
    let mut nodes: Vec<MrfNodeInspect> = node_map.into_values().collect();
    nodes.sort_by_key(|n| n.offset);
    raw_machines.sort_by_key(|m| m.offset);
    transitions.sort_by_key(|t| (t.from_offset, t.to_offset));
    transitions.dedup_by(|a, b| {
        a.from_offset == b.from_offset
            && a.to_offset == b.to_offset
            && a.conditions.len() == b.conditions.len()
            && a.conditions
                .iter()
                .zip(b.conditions.iter())
                .all(|(x, y)| x.kind_id == y.kind_id && x.signal_hash == y.signal_hash && x.flags == y.flags)
    });

    ParsedStream {
        nodes,
        machines: raw_machines,
        transitions,
    }
}

fn parse_transitions(
    buf: &[u8],
    from_offset: usize,
    start: usize,
    end: usize,
    count: usize,
) -> Vec<MrfTransitionInspect> {
    let mut out = Vec::new();
    let mut tcur = start;
    for _ in 0..count {
        if tcur + 0x4C > end {
            break;
        }
        let tsize = u32(buf, tcur + 0x10).unwrap_or(0) as usize;
        if tsize < 0x4C || tcur + tsize > end {
            break;
        }
        let blend_raw = u32(buf, tcur + 0x1C).unwrap_or(0);
        let blend_f = f32::from_bits(blend_raw);
        let blend_time = if blend_f.is_finite() && (0.0..=10.0).contains(&blend_f) {
            blend_f
        } else {
            0.25
        };
        let tgt_pos = tcur + 0x48;
        let tgt_rel = i32(buf, tgt_pos).unwrap_or(0);
        let tgt_isize = tgt_pos as isize + tgt_rel as isize;
        if tgt_isize >= 0 {
            let tgt = tgt_isize as usize;
            if tgt + 12 <= buf.len() && is_structured_node(buf, tgt) {
                let conditions = parse_conditions(buf, tcur + 0x4C, tcur + tsize);
                out.push(MrfTransitionInspect {
                    from_offset,
                    to_offset: tgt,
                    blend_time,
                    conditions,
                    block_offset: tcur,
                    block_len: tsize,
                });
            }
        }
        tcur += tsize;
    }
    out
}

fn parse_conditions(buf: &[u8], start: usize, end: usize) -> Vec<MrfConditionInspect> {
    let mut out = Vec::new();
    let mut cur = start;
    while cur + 8 <= end {
        let kind_id = u16(buf, cur).unwrap_or(0xFFFF);
        let flags = u16(buf, cur + 2).unwrap_or(0);
        match kind_id {
            // InRange / OutOfRange: kind(2), flags(2), signal(4), low(4), high(4)
            0 | 1 => {
                if cur + 16 > end {
                    break;
                }
                let sig = u32(buf, cur + 4).unwrap_or(0);
                let a = f32::from_bits(u32(buf, cur + 8).unwrap_or(0));
                let b = f32::from_bits(u32(buf, cur + 12).unwrap_or(0));
                out.push(MrfConditionInspect {
                    kind_id,
                    flags,
                    signal_hash: sig,
                    float_a: a.is_finite().then_some(a),
                    float_b: b.is_finite().then_some(b),
                    int_val: None,
                    value_offset: Some(cur + 8),
                });
                cur += 16;
            }
            // OnRequest(2), OnFlag(3), AtEvent(4), Bool/ClipEvent(14)
            2 | 3 | 4 | 14 => {
                let sig = u32(buf, cur + 4).unwrap_or(0);
                out.push(MrfConditionInspect {
                    kind_id,
                    flags,
                    signal_hash: sig,
                    float_a: None,
                    float_b: None,
                    int_val: None,
                    value_offset: None,
                });
                cur += 8;
            }
            // Float comparisons: >, >=, <, <=
            5..=8 => {
                if cur + 12 > end {
                    break;
                }
                let sig = u32(buf, cur + 4).unwrap_or(0);
                let val = f32::from_bits(u32(buf, cur + 8).unwrap_or(0));
                out.push(MrfConditionInspect {
                    kind_id,
                    flags,
                    signal_hash: sig,
                    float_a: val.is_finite().then_some(val),
                    float_b: None,
                    int_val: None,
                    value_offset: Some(cur + 8),
                });
                cur += 12;
            }
            // Int comparisons: ==, !=
            9 | 10 => {
                if cur + 12 > end {
                    break;
                }
                let sig = u32(buf, cur + 4).unwrap_or(0);
                let val = i32(buf, cur + 8).unwrap_or(0);
                out.push(MrfConditionInspect {
                    kind_id,
                    flags,
                    signal_hash: sig,
                    float_a: None,
                    float_b: None,
                    int_val: Some(val),
                    value_offset: Some(cur + 8),
                });
                cur += 12;
            }
            // LifetimeGreaterThan (normalized exit time)
            12 => {
                let val = f32::from_bits(u32(buf, cur + 4).unwrap_or(0));
                out.push(MrfConditionInspect {
                    kind_id,
                    flags,
                    signal_hash: 0,
                    float_a: val.is_finite().then_some(val),
                    float_b: None,
                    int_val: None,
                    value_offset: Some(cur + 4),
                });
                cur += 8;
            }
            _ => break,
        }
    }
    out
}

fn is_structured_node(buf: &[u8], off: usize) -> bool {
    if off + 12 > buf.len() {
        return false;
    }
    let typ = u16(buf, off).unwrap_or(0);
    let size = u32(buf, off + 8).unwrap_or(0) as usize;
    let end = off.saturating_add(8).saturating_add(size);
    if end > buf.len() {
        return false;
    }
    match typ {
        1 | 3 => size >= 0x50 && u32(buf, off + 0x44) == Some(0x3F80_0000),
        0x16 => size >= 0x28 && u32(buf, off + 0x24) == Some(0x0C),
        _ => false,
    }
}

fn is_container_header(buf: &[u8], off: usize) -> bool {
    if off + 0x30 > buf.len() || u16(buf, off) != Some(0x16) {
        return false;
    }
    let size = u32(buf, off + 8).unwrap_or(0) as usize;
    size >= 0x28 && off + 8 + size <= buf.len() && u32(buf, off + 0x24) == Some(0x0C)
}

fn build_mrf_graph(
    name: &str,
    signals: &[(u32, &'static str)],
    requests: &[u32],
    flags: &[u32],
    nodes: &[MrfNodeInspect],
    machines: &[MrfMachineInspect],
    transitions: &[MrfTransitionInspect],
) -> MrfGraph {
    let mut out_nodes = Vec::new();
    let mut seen_signals = HashSet::new();
    for (hash, kind) in signals {
        if seen_signals.insert(*hash) {
            let id = hex_id(*hash);
            out_nodes.push(MrfNode {
                id: id.clone(),
                kind: (*kind).to_string(),
                label: id,
            });
        }
    }
    for &hash in requests {
        if seen_signals.insert(hash) {
            let id = hex_id(hash);
            out_nodes.push(MrfNode {
                id: id.clone(),
                kind: "request".to_string(),
                label: id,
            });
        }
    }
    for &hash in flags {
        if seen_signals.insert(hash) {
            let id = hex_id(hash);
            out_nodes.push(MrfNode {
                id: id.clone(),
                kind: "bool".to_string(),
                label: id,
            });
        }
    }

    let mut offset_to_id: HashMap<usize, String> = HashMap::new();
    for node in nodes {
        let id = if matches!(node.type_id, 1 | 3) {
            format!("sm_{}", hex_id(node.name_hash))
        } else {
            hex_id(node.name_hash)
        };
        offset_to_id.insert(node.offset, id.clone());
        out_nodes.push(MrfNode {
            id,
            kind: if matches!(node.type_id, 1 | 3) {
                "statemachine".to_string()
            } else {
                "state".to_string()
            },
            label: hex_id(node.name_hash),
        });
    }

    let mut edges = Vec::new();
    for tr in transitions {
        if let (Some(from), Some(to)) = (
            offset_to_id.get(&tr.from_offset),
            offset_to_id.get(&tr.to_offset),
        ) {
            let label = tr
                .conditions
                .iter()
                .find(|c| c.signal_hash != 0)
                .map(|c| hex_id(c.signal_hash));
            edges.push(MrfEdge {
                from: from.clone(),
                to: to.clone(),
                label,
            });
        }
    }

    // Legacy synthetic smoke fallback when no pointer transitions exist.
    if edges.is_empty() {
        let signal_set: HashSet<u32> = signals
            .iter()
            .map(|(h, _)| *h)
            .chain(requests.iter().copied())
            .chain(flags.iter().copied())
            .collect();
        for sm in machines {
            for word in &sm.transition_words {
                if *word == sm.initial_state || !sm.states.contains(word) {
                    continue;
                }
                let trigger = sm
                    .transition_words
                    .iter()
                    .find(|w| signal_set.contains(w))
                    .copied();
                edges.push(MrfEdge {
                    from: hex_id(sm.initial_state),
                    to: hex_id(*word),
                    label: trigger.map(hex_id),
                });
            }
        }
    }
    edges.dedup_by(|a, b| a.from == b.from && a.to == b.to && a.label == b.label);

    MrfGraph {
        name: name.to_string(),
        nodes: out_nodes,
        edges,
    }
}

fn words_of(bytes: &[u8]) -> Vec<u32> {
    bytes
        .chunks_exact(4)
        .map(|c| u32::from_le_bytes(c.try_into().unwrap()))
        .collect()
}

fn signal_kind(type_id: u8) -> &'static str {
    match type_id {
        0 => "bool",
        1 => "float",
        2 => "int",
        4 => "hash",
        7 => "request",
        _ => "signal",
    }
}

fn hex_id(value: u32) -> String {
    format!("{value:08x}")
}

fn take_u32(buf: &[u8], o: &mut usize, what: &str) -> StudioResult<u32> {
    let v = u32(buf, *o).ok_or_else(|| StudioError::invalid_format(format!("truncated {what}")))?;
    *o += 4;
    Ok(v)
}

fn take_u8(buf: &[u8], o: &mut usize, what: &str) -> StudioResult<u8> {
    let v = *buf
        .get(*o)
        .ok_or_else(|| StudioError::invalid_format(format!("truncated {what}")))?;
    *o += 1;
    Ok(v)
}

fn skip(buf: &[u8], o: &mut usize, n: usize, what: &str) -> StudioResult<()> {
    if o.saturating_add(n) > buf.len() {
        return Err(StudioError::invalid_format(format!("truncated {what}")));
    }
    *o += n;
    Ok(())
}

fn u16(buf: &[u8], at: usize) -> Option<u16> {
    Some(u16::from_le_bytes(buf.get(at..at + 2)?.try_into().ok()?))
}

fn u32(buf: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_le_bytes(buf.get(at..at + 4)?.try_into().ok()?))
}

fn i32(buf: &[u8], at: usize) -> Option<i32> {
    Some(i32::from_le_bytes(buf.get(at..at + 4)?.try_into().ok()?))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put_u16(buf: &mut Vec<u8>, v: u16) {
        buf.extend_from_slice(&v.to_le_bytes());
    }
    fn put_u32(buf: &mut Vec<u8>, v: u32) {
        buf.extend_from_slice(&v.to_le_bytes());
    }

    fn container(name: u32) -> Vec<u8> {
        let mut body = Vec::new();
        put_u32(&mut body, 0);
        put_u32(&mut body, 0);
        put_u32(&mut body, 0);
        put_u32(&mut body, 0);
        put_u32(&mut body, 0);
        put_u32(&mut body, 0);
        put_u32(&mut body, 0x0C);
        put_u32(&mut body, 8);
        put_u32(&mut body, 0);
        let size = (4 + body.len()) as u32;
        let mut out = Vec::new();
        put_u16(&mut out, 0x16);
        put_u16(&mut out, 0);
        put_u32(&mut out, name);
        put_u32(&mut out, size);
        out.extend_from_slice(&body);
        out
    }

    fn statemachine(name: u32, initial: u32, child_count: u32, extra: &[u32]) -> Vec<u8> {
        let mut payload = Vec::new();
        put_u32(&mut payload, 0);
        put_u32(&mut payload, 0);
        put_u32(&mut payload, child_count << 16);
        payload.extend_from_slice(&[0u8; 16]);
        put_u32(&mut payload, 0x34 + child_count * 8);
        payload.extend_from_slice(&[0u8; 28]);
        put_u32(&mut payload, 0x3F80_0000);
        payload.extend_from_slice(&[0u8; 8]);
        put_u32(&mut payload, 0);
        put_u32(&mut payload, 4 + child_count * 8);
        put_u32(&mut payload, initial);
        put_u32(&mut payload, 0);
        for word in extra {
            put_u32(&mut payload, *word);
        }
        let size = payload.len() as u32;
        payload[..4].copy_from_slice(&size.to_le_bytes());
        let mut out = Vec::new();
        put_u16(&mut out, 1);
        put_u16(&mut out, 0);
        put_u32(&mut out, name);
        out.extend_from_slice(&payload);
        out
    }

    fn synthetic() -> Vec<u8> {
        let request = 0x1111_1111u32;
        let idle = 0x2222_2222u32;
        let wave = 0x3333_3333u32;
        let nodes = {
            let mut n = statemachine(0xABCD, idle, 2, &[wave, 0x8C, request]);
            n.extend(container(idle));
            n.extend(container(wave));
            n
        };
        let size_a = 12 + 4 + nodes.len() as i32;
        let mut out = Vec::new();
        out.extend_from_slice(b"MoVE");
        put_u32(&mut out, 19);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0x5151);
        out.extend_from_slice(&size_a.to_le_bytes());
        put_u32(&mut out, 0);
        put_u32(&mut out, 1);
        put_u32(&mut out, request);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 1);
        put_u32(&mut out, request);
        out.push(7);
        out.push(0);
        out.push(0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        out.extend_from_slice(&nodes);
        out
    }

    #[test]
    fn extracts_signal_states_and_edge() {
        let graph = inspect_mrf(&synthetic(), "vise_anim_smoke").unwrap();
        assert_eq!(graph.name, "vise_anim_smoke");
        assert!(graph
            .nodes
            .iter()
            .any(|n| n.kind == "request" && n.id == "11111111"));
        assert!(graph
            .nodes
            .iter()
            .any(|n| n.kind == "state" && n.id == "22222222"));
        assert!(graph
            .nodes
            .iter()
            .any(|n| n.kind == "state" && n.id == "33333333"));
        assert!(graph.nodes.iter().any(|n| n.kind == "statemachine"));
        assert_eq!(graph.edges.len(), 1);
        assert_eq!(graph.edges[0].from, "22222222");
        assert_eq!(graph.edges[0].to, "33333333");
        assert_eq!(graph.edges[0].label.as_deref(), Some("11111111"));
        let details = inspect_mrf_details(&synthetic(), "vise_anim_smoke").unwrap();
        assert_eq!(details.name_hash, 0x5151);
        assert_eq!(details.node_count, 3);
        assert_eq!(details.signals, vec![(0x1111_1111, 7)]);
        assert_eq!(details.requests, vec![0x1111_1111]);
        assert_eq!(details.machines.len(), 1);
        assert_eq!(details.machines[0].initial_state, 0x2222_2222);
        assert_eq!(details.machines[0].states, vec![0x2222_2222, 0x3333_3333]);
        assert_eq!(
            details.machines[0].transition_words,
            vec![0x3333_3333, 0x8C, 0x1111_1111]
        );
    }

    #[test]
    fn decodes_pointer_table_state_machine_with_blend_and_flag_condition() {
        // Build a real MoVE v19 pointer-table graph:
        // 0x00: StateMachine (type 1) with 2 child states at 0x68 and 0xF8
        // 0x68: State A (type 0x16) with 1 transition (0.25s, OnFlag 0xF4F08729) -> 0xF8
        // 0xF8: State B (type 0x16) with 0 transitions
        let flag = 0xF4F0_8729u32;
        let state_a = 0xB180_82D7u32;
        let state_b = 0x4C63_3D07u32;
        let mut stream = Vec::new();
        // StateMachine header: 0x58 + 2*8 = 0x68 bytes total -> size = 0x60
        put_u16(&mut stream, 1);
        put_u16(&mut stream, 0);
        put_u32(&mut stream, 0x4C63_38CC);
        put_u32(&mut stream, 0x60);
        put_u32(&mut stream, 0);
        put_u32(&mut stream, 2 << 16); // 2 children, 0 transitions
        stream.extend_from_slice(&[0u8; 0x30]);
        put_u32(&mut stream, 0x3F80_0000); // +0x44
        stream.extend_from_slice(&[0u8; 0x0C]);
        put_u32(&mut stream, 4 + 2 * 8); // +0x54
        // Child 0: pos 0x5C, target 0x68 -> rel = 0x0C
        put_u32(&mut stream, state_a);
        put_u32(&mut stream, 0x0C);
        // Child 1: pos 0x64, target 0xEC -> rel = 0x88
        put_u32(&mut stream, state_b);
        put_u32(&mut stream, 0x88);
        assert_eq!(stream.len(), 0x68);

        // State A at 0x68: 0x30 header + 0x54 transition = 0x84 bytes -> ends at 0xEC, size = 0x7C
        put_u16(&mut stream, 0x16);
        put_u16(&mut stream, 0);
        put_u32(&mut stream, state_a);
        put_u32(&mut stream, 0x7C);
        put_u32(&mut stream, 1);
        put_u32(&mut stream, (1 << 24) | (0 << 16)); // 1 transition
        stream.extend_from_slice(&[0u8; 0x10]);
        put_u32(&mut stream, 0x0C); // +0x24
        put_u32(&mut stream, 0x5C); // +0x28
        put_u32(&mut stream, 0); // +0x2C
        // Transition at 0x98, size 0x54:
        let tstart = stream.len();
        stream.resize(tstart + 0x54, 0);
        stream[tstart + 0x10..tstart + 0x14].copy_from_slice(&0x54u32.to_le_bytes());
        stream[tstart + 0x1C..tstart + 0x20].copy_from_slice(&0.25f32.to_bits().to_le_bytes());
        // tgt_pos = tstart + 0x48 = 0xE0, target = 0xEC -> rel = +0x0C
        stream[tstart + 0x48..tstart + 0x4C].copy_from_slice(&0x0Ci32.to_le_bytes());
        // condition: type 3 (OnFlag), flags 1 (false), signal = flag
        stream[tstart + 0x4C..tstart + 0x4E].copy_from_slice(&3u16.to_le_bytes());
        stream[tstart + 0x4E..tstart + 0x50].copy_from_slice(&1u16.to_le_bytes());
        stream[tstart + 0x50..tstart + 0x54].copy_from_slice(&flag.to_le_bytes());
        assert_eq!(stream.len(), 0xEC);

        // State B at 0xEC
        stream.extend(container(state_b));

        let size_a = 12 + 4 + stream.len() as i32;
        let mut file = Vec::new();
        file.extend_from_slice(b"MoVE");
        put_u32(&mut file, 19);
        put_u32(&mut file, 0);
        put_u32(&mut file, 0);
        put_u32(&mut file, 0);
        put_u32(&mut file, 0xCAFE);
        file.extend_from_slice(&size_a.to_le_bytes());
        put_u32(&mut file, 0);
        put_u32(&mut file, 0); // countA
        put_u32(&mut file, 1); // countB
        put_u32(&mut file, flag);
        put_u32(&mut file, 0); // field34
        put_u32(&mut file, 0); // countC
        file.extend_from_slice(&[0u8; 10]);
        file.extend_from_slice(&stream);

        let details = inspect_mrf_details(&file, "pointer_smoke.mrf").unwrap();
        assert_eq!(details.flags, vec![flag]);
        assert_eq!(details.machines.len(), 1);
        assert_eq!(details.nodes.len(), 3);
        assert_eq!(details.transitions.len(), 1);
        assert_eq!(details.transitions[0].from_offset, 0x68);
        assert_eq!(details.transitions[0].to_offset, 0xEC);
        assert!((details.transitions[0].blend_time - 0.25).abs() < 1e-5);
        assert_eq!(details.transitions[0].conditions.len(), 1);
        assert_eq!(details.transitions[0].conditions[0].kind_id, 3);
        assert_eq!(details.transitions[0].conditions[0].flags, 1);
        assert_eq!(details.transitions[0].conditions[0].signal_hash, flag);
        assert!(details.transitions[0].block_len >= 0x4C);
        assert!(details.transitions[0].conditions[0].value_offset.is_none());
        assert!(details.node_offset + details.node_len <= file.len());
    }

    fn envelope(node: &[u8], size_a: i32, size_b: i32) -> Vec<u8> {
        let mut out = Vec::new();
        out.extend_from_slice(b"MoVE");
        put_u32(&mut out, 19);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0x1111);
        put_u32(&mut out, size_a as u32);
        put_u32(&mut out, size_b as u32);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        put_u32(&mut out, 0);
        out.extend_from_slice(&[0u8; 10]);
        out.extend_from_slice(node);
        out
    }

    #[test]
    fn rejects_rsc8_and_bad_magic() {
        let err = inspect_mrf(b"RSC8\0\0\0\0", "x").unwrap_err();
        assert!(err.detail.contains("RSC8"));
        let err = inspect_mrf(&[0u8; 32], "x").unwrap_err();
        assert_eq!(err.kind, vise_studio_api::StudioErrorKind::InvalidFormat);
    }

    #[test]
    fn rejects_truncated_corrupt_and_inconsistent_envelopes() {
        let err = inspect_mrf(b"", "empty").unwrap_err();
        assert!(err.detail.contains("truncated") || err.detail.contains("magic"));
        let err = inspect_mrf(&[0xFFu8; 31], "short").unwrap_err();
        assert_eq!(err.kind, vise_studio_api::StudioErrorKind::InvalidFormat);

        let mut bad_ver = envelope(&[], 12, 0);
        bad_ver[4..8].copy_from_slice(&18u32.to_le_bytes());
        let err = inspect_mrf(&bad_ver, "ver").unwrap_err();
        assert!(err.detail.contains("version"));

        let mut huge_count = vec![0u8; 0x24];
        huge_count[..4].copy_from_slice(b"MoVE");
        huge_count[4..8].copy_from_slice(&19u32.to_le_bytes());
        huge_count[0x20..0x24].copy_from_slice(&u32::MAX.to_le_bytes());
        let err = inspect_mrf(&huge_count, "count").unwrap_err();
        assert!(err.detail.contains("not plausible"));

        let mut truncated_arr = envelope(&[], 12, 0);
        truncated_arr[0x20..0x24].copy_from_slice(&5u32.to_le_bytes());
        let err = inspect_mrf(&truncated_arr, "arr").unwrap_err();
        assert!(err.detail.contains("truncated"));

        let mut negative = envelope(&[], 12, 0);
        negative[0x18..0x1C].copy_from_slice(&(-1i32).to_le_bytes());
        let err = inspect_mrf(&negative, "size").unwrap_err();
        assert!(err.detail.contains("sizeA") || err.detail.contains("negative"));

        let mut negative_b = envelope(&[], 12, 0);
        negative_b[0x1C..0x20].copy_from_slice(&(-4i32).to_le_bytes());
        let err = inspect_mrf(&negative_b, "sizeb").unwrap_err();
        assert!(err.detail.contains("size"));

        let mut leftover = envelope(&[], 12, 0);
        leftover.push(0xFF);
        let err = inspect_mrf(&leftover, "tail").unwrap_err();
        assert!(err.detail.contains("leftover"));

        let short_node = envelope(&[], 12 + 64, 0);
        let err = inspect_mrf(&short_node, "node").unwrap_err();
        assert!(err.detail.contains("truncated"));

        let mut sig = envelope(&[], 12, 0);
        sig[0x2C..0x30].copy_from_slice(&1u32.to_le_bytes());
        let err = inspect_mrf(&sig, "sig").unwrap_err();
        assert!(err.detail.contains("truncated"));

        // Non-UTF-8 payload bytes are opaque. A consistent envelope must not panic.
        let garbage = envelope(&[0xFF, 0xFE, 0xFD, 0xFC], 16, 0);
        let details = inspect_mrf_details(&garbage, "bin\u{0}ary").unwrap();
        assert_eq!(details.node_len, 4);
        assert!(details.transitions.is_empty());

        let mut overflow = envelope(&[], 12, 0);
        overflow[0x18..0x1C].copy_from_slice(&i32::MAX.to_le_bytes());
        let err = inspect_mrf(&overflow, "huge").unwrap_err();
        assert_eq!(err.kind, vise_studio_api::StudioErrorKind::InvalidFormat);
    }
}
