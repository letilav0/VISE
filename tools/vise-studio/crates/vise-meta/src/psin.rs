//! PSIN (LSCH) chunk walker and schema/field tree.
//!
//! Chunk sizes and the CHKS trailer are big-endian. Schema, struct, and
//! member records inside LSCH / LRSC / PSIN are little-endian, matching the
//! 1.0.2.1 local layout (`PSIN LSCH LENM LSNS LGID LRSC CHKS`).

use std::collections::BTreeMap;

use vise_studio_api::{MetaNode, StudioResult};

use crate::{invalid, need};

const CHKS_SEED: u32 = 0x3FAC_7125;
const MARKER_HASH: u32 = 0x1000;
const LOCAL: &[&str] = &["PSIN", "LSCH", "LENM", "LSNS", "LGID", "LRSC", "CHKS"];

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PsinInfo {
    pub layout: String,
    pub platform: u32,
    pub checksum: u32,
    pub length: usize,
}

#[derive(Clone)]
struct Section {
    tag: String,
    offset: usize,
    length: usize,
}

#[derive(Clone)]
struct Member {
    hash: u32,
    offset: u32,
    type_id: u8,
}

struct StructDef {
    hash: u32,
    size: u32,
    members: Vec<Member>,
}

struct Row {
    hash: u32,
    instance: Vec<u8>,
}

pub fn psin_to_meta_tree(data: &[u8]) -> StudioResult<(MetaNode, PsinInfo)> {
    let sections = walk_chunks(data)?;
    let info = verify_chks(data, &sections)?;
    if info.layout != "LSCH" {
        return Err(invalid(format!("unsupported PSIN layout {}", info.layout)));
    }
    let secs = section_index(&sections);
    let (struct_n, enum_n, schema_n) = lrsc_counts(data, secs["LRSC"])?;
    if enum_n != 0 {
        // Enums are accepted as present; values are not required to build the field tree.
        let _ = enum_n;
    }
    let structs = parse_lsch(data, secs["LSCH"], struct_n)?;
    let rows = parse_rows(data, secs["PSIN"], schema_n)?;
    let mut by_hash: BTreeMap<u32, &StructDef> = BTreeMap::new();
    for st in &structs {
        by_hash.insert(st.hash, st);
    }

    let mut root = node("PSIN", "psin");
    root.attributes
        .insert("layout".into(), info.layout.clone());
    root.attributes
        .insert("platform".into(), format!("0x{0:08X}", info.platform));

    for row in &rows {
        let mut st_node = node(&hash_name(row.hash), "struct");
        st_node
            .attributes
            .insert("viHash".into(), format!("0x{0:08X}", row.hash));
        st_node.attributes.insert(
            "size".into(),
            by_hash
                .get(&row.hash)
                .map(|def| def.size.to_string())
                .unwrap_or_else(|| row.instance.len().to_string()),
        );
        if let Some(def) = by_hash.get(&row.hash) {
            let mut members = def.members.clone();
            members.sort_by_key(|m| (m.offset, m.hash));
            for member in members {
                st_node.children.push(field_node(&member, &row.instance)?);
            }
        }
        root.children.push(st_node);
    }
    Ok((root, info))
}

fn field_node(member: &Member, inst: &[u8]) -> StudioResult<MetaNode> {
    let (kind, width) = read_as(member.type_id);
    let mut field = node(&hash_name(member.hash), "field");
    field
        .attributes
        .insert("viHash".into(), format!("0x{0:08X}", member.hash));
    field.attributes.insert("viType".into(), kind.to_string());
    field
        .attributes
        .insert("offset".into(), member.offset.to_string());
    let text = read_value(kind, inst, member.offset as usize, width);
    let mut text_node = node("#text", "text");
    text_node.attributes.insert(
        "value".into(),
        text.unwrap_or_else(|| hex_slice(inst, member.offset as usize, width)),
    );
    field.children.push(text_node);
    Ok(field)
}

fn read_as(runtime: u8) -> (&'static str, usize) {
    match runtime {
        0x01 => ("bool", 1),
        0x15 | 0x0C | 0x0D => ("u32", 4),
        0x14 => ("i32", 4),
        0x21 | 0x22 | 0x23 => ("f32", 4),
        0x49 | 0x4A => ("hash", 4),
        0x76 | 0x77 => ("u64", 8),
        0x32 | 0x36 => ("vec3", 12),
        _ => ("raw", 0),
    }
}

fn read_value(kind: &str, inst: &[u8], offset: usize, width: usize) -> Option<String> {
    let end = offset.checked_add(width)?;
    if width == 0 || end > inst.len() {
        return None;
    }
    let s = &inst[offset..];
    Some(match kind {
        "bool" => if s[0] == 0 { "false" } else { "true" }.into(),
        "u32" => u32(s, 0).to_string(),
        "i32" => i32(s, 0).to_string(),
        "hash" => format!("0x{:08X}", u32(s, 0)),
        "f32" => format_f32(f32(s, 0)),
        "u64" => format!("0x{:X}", u64(s, 0)),
        "vec3" => {
            if s.len() < 12 {
                return None;
            }
            let v = [f32(s, 0), f32(s, 4), f32(s, 8)];
            format!("{} {} {}", format_f32(v[0]), format_f32(v[1]), format_f32(v[2]))
        }
        _ => return None,
    })
}

fn hex_slice(inst: &[u8], offset: usize, width: usize) -> String {
    if offset >= inst.len() {
        return String::new();
    }
    let end = offset.saturating_add(width.max(1)).min(inst.len());
    inst[offset..end].iter().map(|b| format!("{b:02x}")).collect()
}

fn hash_name(hash: u32) -> String {
    format!("_0x{hash:08X}")
}

pub fn meta_tree_to_xml(node: &MetaNode) -> String {
    let mut lines = vec!["<?xml version=\"1.0\" encoding=\"utf-8\"?>".to_string()];
    write_xml(&mut lines, node, 0);
    lines.push(String::new());
    lines.join("\n")
}

fn write_xml(lines: &mut Vec<String>, node: &MetaNode, depth: usize) {
    if node.name == "#text" {
        return;
    }
    let pad = "  ".repeat(depth);
    let attrs = node
        .attributes
        .iter()
        .map(|(k, v)| format!(" {k}=\"{}\"", xml_escape(v)))
        .collect::<String>();
    let text: String = node
        .children
        .iter()
        .filter(|c| c.name == "#text")
        .filter_map(|c| c.attributes.get("value"))
        .cloned()
        .collect();
    let elements: Vec<&MetaNode> = node.children.iter().filter(|c| c.name != "#text").collect();
    if elements.is_empty() && text.is_empty() {
        lines.push(format!("{pad}<{}{attrs}/>", xml_name(&node.name)));
        return;
    }
    if elements.is_empty() {
        lines.push(format!(
            "{pad}<{}{attrs}>{}</{}>",
            xml_name(&node.name),
            xml_escape(&text),
            xml_name(&node.name)
        ));
        return;
    }
    lines.push(format!("{pad}<{}{attrs}>", xml_name(&node.name)));
    if !text.is_empty() {
        lines.push(format!("{pad}  {}", xml_escape(&text)));
    }
    for child in elements {
        write_xml(lines, child, depth + 1);
    }
    lines.push(format!("{pad}</{}>", xml_name(&node.name)));
}

fn xml_name(name: &str) -> String {
    if name.is_empty() {
        return "_".into();
    }
    name.chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || matches!(c, '_' | '.' | '-' | ':') {
                c
            } else {
                '_'
            }
        })
        .collect()
}

fn xml_escape(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for c in text.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            _ => out.push(c),
        }
    }
    out
}

fn node(name: &str, kind: &str) -> MetaNode {
    MetaNode {
        name: name.to_string(),
        kind: kind.to_string(),
        attributes: BTreeMap::new(),
        children: Vec::new(),
    }
}

fn walk_chunks(data: &[u8]) -> StudioResult<Vec<Section>> {
    if data.len() < 8 || &data[..4] != b"PSIN" {
        return Err(invalid("missing PSIN magic"));
    }
    let mut pos = 0usize;
    let mut sections = Vec::new();
    while pos + 8 <= data.len() {
        let tag_bytes = &data[pos..pos + 4];
        if !tag_bytes.iter().all(|b| b.is_ascii_alphabetic()) {
            return Err(invalid(format!("bad chunk tag at {pos}")));
        }
        let tag = std::str::from_utf8(tag_bytes)
            .map_err(|_| invalid(format!("bad chunk tag at {pos}")))?
            .to_string();
        let length = be_u32(data, pos + 4) as usize;
        let next = pos.checked_add(length).ok_or_else(|| {
            crate::bounds(format!("chunk {tag} length overflow at {pos}"), pos as u64)
        })?;
        if length < 8 || next > data.len() {
            return Err(crate::bounds(
                format!("chunk {tag} length {length} at {pos}"),
                pos as u64,
            ));
        }
        sections.push(Section {
            tag,
            offset: pos,
            length,
        });
        let is_chks = sections.last().is_some_and(|s| s.tag == "CHKS");
        pos = next;
        if is_chks {
            break;
        }
        if sections.len() > 16 {
            return Err(invalid("too many PSIN chunks"));
        }
    }
    if sections.last().map(|s| s.tag.as_str()) != Some("CHKS") || sections.last().unwrap().length != 20
    {
        return Err(invalid("PSIN blob does not end on a 20-byte CHKS chunk"));
    }
    if pos != data.len() {
        return Err(invalid("bytes follow CHKS"));
    }
    let names: Vec<&str> = sections.iter().map(|s| s.tag.as_str()).collect();
    if names.len() != LOCAL.len() || names.iter().zip(LOCAL).any(|(a, b)| a != b) {
        return Err(invalid(format!(
            "PSIN chunk order {names:?} is not local LSCH"
        )));
    }
    Ok(sections)
}

fn verify_chks(data: &[u8], sections: &[Section]) -> StudioResult<PsinInfo> {
    let trailer = sections.last().unwrap().offset;
    need(data, trailer + 16, 4)?;
    let stored_len = be_u32(data, trailer + 8) as usize;
    if stored_len != data.len() {
        return Err(invalid(format!(
            "CHKS length {stored_len} does not match {}",
            data.len()
        )));
    }
    let stored = be_u32(data, trailer + 12);
    let computed = chks_hash(data, trailer);
    if computed != stored {
        return Err(invalid(format!(
            "CHKS mismatch stored {stored:#010x} computed {computed:#010x}"
        )));
    }
    let platform = be_u32(data, trailer + 16);
    let layout = if sections.get(1).map(|s| s.tag.as_str()) == Some("LSCH") {
        "LSCH"
    } else {
        "PMAP"
    };
    Ok(PsinInfo {
        layout: layout.into(),
        platform,
        checksum: stored,
        length: data.len(),
    })
}

fn chks_hash(data: &[u8], trailer: usize) -> u32 {
    let mut h = CHKS_SEED;
    for (i, byte) in data.iter().copied().enumerate() {
        let add = if trailer + 8 <= i && i < trailer + 16 {
            0i32
        } else if byte < 128 {
            byte as i32
        } else {
            byte as i32 - 256
        };
        h = h.wrapping_add(add as u32);
        h = h.wrapping_add(h << 10);
        h ^= h >> 6;
    }
    h = h.wrapping_add(h << 3);
    h ^= h >> 11;
    h = h.wrapping_add(h << 15);
    h
}

fn section_index(sections: &[Section]) -> BTreeMap<&str, (usize, usize)> {
    let mut out = BTreeMap::new();
    for s in sections {
        out.entry(s.tag.as_str()).or_insert((s.offset, s.length));
    }
    out
}

fn lrsc_counts(data: &[u8], sec: (usize, usize)) -> StudioResult<(u16, u16, u16)> {
    let base = sec.0 + 8;
    need(data, base + 0x3C, 2)?;
    Ok((
        u16(data, base + 0x38),
        u16(data, base + 0x3A),
        u16(data, base + 0x3C),
    ))
}

fn parse_lsch(data: &[u8], sec: (usize, usize), struct_count: u16) -> StudioResult<Vec<StructDef>> {
    let (off, length) = sec;
    let chunk_end = off
        .checked_add(length)
        .ok_or_else(|| invalid("LSCH extent overflow"))?;
    let mut cursor = off
        .checked_add(8)
        .ok_or_else(|| invalid("LSCH header overflow"))?;
    let mut defs = Vec::with_capacity(struct_count as usize);
    for _ in 0..struct_count {
        if cursor.checked_add(0x20).map(|end| end > chunk_end).unwrap_or(true) {
            return Err(invalid("LSCH struct directory exceeds chunk"));
        }
        need(data, cursor, 0x20)?;
        let hash = u32(data, cursor);
        let size = u32(data, cursor + 0x18);
        let members_n = u16(data, cursor + 0x1E);
        defs.push((hash, size, members_n));
        cursor += 0x20;
    }
    let mut out = Vec::with_capacity(defs.len());
    for (hash, size, members_n) in defs {
        let mut members = Vec::new();
        for _ in 0..members_n {
            if cursor.checked_add(0x10).map(|end| end > chunk_end).unwrap_or(true) {
                return Err(invalid("LSCH member directory exceeds chunk"));
            }
            need(data, cursor, 0x10)?;
            let h = u32(data, cursor);
            if h >= MARKER_HASH {
                members.push(Member {
                    hash: h,
                    offset: u32(data, cursor + 4),
                    type_id: data[cursor + 8],
                });
            }
            cursor += 0x10;
        }
        out.push(StructDef { hash, size, members });
    }
    Ok(out)
}

fn parse_rows(data: &[u8], sec: (usize, usize), count: u16) -> StudioResult<Vec<Row>> {
    let (off, length) = sec;
    let payload = off
        .checked_add(8)
        .ok_or_else(|| invalid("PSIN header overflow"))?;
    let end = off
        .checked_add(length)
        .ok_or_else(|| invalid("PSIN extent overflow"))?;
    need(data, payload, 0)?;
    let count = count as usize;
    let dir = count
        .checked_mul(0x10)
        .ok_or_else(|| invalid("PSIN schema directory overflow"))?;
    let mut cursor = payload
        .checked_add(align16(dir)?)
        .ok_or_else(|| invalid("PSIN schema cursor overflow"))?;
    let mut rows = Vec::with_capacity(count);
    for i in 0..count {
        let step = i
            .checked_mul(0x10)
            .ok_or_else(|| invalid("PSIN schema row overflow"))?;
        let rec = payload
            .checked_add(step)
            .ok_or_else(|| invalid("PSIN schema row overflow"))?;
        if rec.checked_add(0x10).map(|row_end| row_end > end).unwrap_or(true) {
            return Err(invalid("PSIN schema row exceeds chunk"));
        }
        need(data, rec, 0x10)?;
        let hash = u32(data, rec);
        let size = u32(data, rec + 4) as usize;
        let inst_end = cursor.checked_add(size).ok_or_else(|| {
            crate::bounds(
                format!("schema instance {size} bytes at {cursor}"),
                cursor as u64,
            )
        })?;
        if inst_end > end || inst_end > data.len() {
            return Err(crate::bounds(
                format!("schema instance {size} bytes at {cursor}"),
                cursor as u64,
            ));
        }
        rows.push(Row {
            hash,
            instance: data[cursor..inst_end].to_vec(),
        });
        cursor = cursor
            .checked_add(align16(size)?)
            .ok_or_else(|| invalid("PSIN schema cursor overflow"))?;
    }
    Ok(rows)
}

fn align16(n: usize) -> StudioResult<usize> {
    n.checked_add(0x0F)
        .map(|bumped| bumped & !0x0F)
        .ok_or_else(|| invalid("alignment overflow"))
}

fn u16(data: &[u8], o: usize) -> u16 {
    u16::from_le_bytes(data[o..o + 2].try_into().unwrap())
}
fn u32(data: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(data[o..o + 4].try_into().unwrap())
}
fn i32(data: &[u8], o: usize) -> i32 {
    i32::from_le_bytes(data[o..o + 4].try_into().unwrap())
}
fn u64(data: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(data[o..o + 8].try_into().unwrap())
}
fn f32(data: &[u8], o: usize) -> f32 {
    f32::from_le_bytes(data[o..o + 4].try_into().unwrap())
}
fn be_u32(data: &[u8], o: usize) -> u32 {
    u32::from_be_bytes(data[o..o + 4].try_into().unwrap())
}

/// Shortest round-trip decimal. Non-finite values stay visible (`NaN`, `Inf`,
/// `-Inf`) so a later numeric op cannot treat them as zero. The old
/// `v * 1e6` scale overflowed to `inf` for large finite magnitudes.
pub(crate) fn format_f32(v: f32) -> String {
    if v.is_nan() {
        return "NaN".into();
    }
    if v.is_infinite() {
        return if v.is_sign_negative() {
            "-Inf".into()
        } else {
            "Inf".into()
        };
    }
    let text = format!("{v}");
    if text == "-0" || text == "-0.0" {
        "0".into()
    } else {
        text
    }
}

/// Stamp a valid CHKS trailer onto a buffer whose last chunk is a 20-byte CHKS
/// with length and checksum still zero.
#[cfg(test)]
fn seal_chks(buf: &mut [u8]) {
    assert!(buf.len() >= 20);
    let trailer = buf.len() - 20;
    assert_eq!(&buf[trailer..trailer + 4], b"CHKS");
    let len = (buf.len() as u32).to_be_bytes();
    buf[trailer + 8..trailer + 12].copy_from_slice(&len);
    buf[trailer + 12..trailer + 16].copy_from_slice(&0u32.to_be_bytes());
    let sum = chks_hash(buf, trailer).to_be_bytes();
    buf[trailer + 12..trailer + 16].copy_from_slice(&sum);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn chunk(tag: &[u8; 4], payload: &[u8]) -> Vec<u8> {
        let len = (8 + payload.len()) as u32;
        let mut out = Vec::new();
        out.extend_from_slice(tag);
        out.extend_from_slice(&len.to_be_bytes());
        out.extend_from_slice(payload);
        out
    }

    fn synthetic_psin() -> Vec<u8> {
        let mut schema = vec![0u8; 0x10];
        schema[0..4].copy_from_slice(&0x1111_1111u32.to_le_bytes());
        schema[4..8].copy_from_slice(&8u32.to_le_bytes());
        schema.extend_from_slice(&42u32.to_le_bytes());
        schema.extend_from_slice(&0u32.to_le_bytes());

        let mut lsch = vec![0u8; 0x20];
        lsch[0..4].copy_from_slice(&0x1111_1111u32.to_le_bytes());
        lsch[0x18..0x1C].copy_from_slice(&8u32.to_le_bytes());
        lsch[0x1E..0x20].copy_from_slice(&1u16.to_le_bytes());
        let mut member = vec![0u8; 0x10];
        member[0..4].copy_from_slice(&0x2222_2222u32.to_le_bytes());
        member[8] = 0x15;
        lsch.extend_from_slice(&member);

        let mut lrsc = vec![0u8; 0x40];
        lrsc[0x38..0x3A].copy_from_slice(&1u16.to_le_bytes());
        lrsc[0x3C..0x3E].copy_from_slice(&1u16.to_le_bytes());

        let mut buf = Vec::new();
        buf.extend(chunk(b"PSIN", &schema));
        buf.extend(chunk(b"LSCH", &lsch));
        buf.extend(chunk(b"LENM", &[]));
        buf.extend(chunk(b"LSNS", &[]));
        buf.extend(chunk(b"LGID", &[]));
        buf.extend(chunk(b"LRSC", &lrsc));
        let mut chks = vec![0u8; 12];
        chks[8..12].copy_from_slice(&0x0000_00AAu32.to_be_bytes());
        buf.extend(chunk(b"CHKS", &chks));
        seal_chks(&mut buf);
        buf
    }

    #[test]
    fn decodes_struct_field_and_xml() {
        let blob = synthetic_psin();
        let (tree, info) = psin_to_meta_tree(&blob).unwrap();
        assert_eq!(info.layout, "LSCH");
        assert_eq!(info.platform, 0xAA);
        assert_eq!(tree.name, "PSIN");
        assert_eq!(tree.children.len(), 1);
        let field = &tree.children[0].children[0];
        assert_eq!(field.name, "_0x22222222");
        assert_eq!(field.attributes.get("viType").map(String::as_str), Some("u32"));
        let text = field.children[0].attributes.get("value").unwrap();
        assert_eq!(text, "42");
        let xml = meta_tree_to_xml(&tree);
        assert!(xml.contains("<?xml version=\"1.0\" encoding=\"utf-8\"?>"));
        assert!(xml.contains("<PSIN "));
        assert!(xml.contains(">42</"));
        assert!(xml.contains("viType=\"u32\""));
    }

    #[test]
    fn rejects_bad_checksum() {
        let mut blob = synthetic_psin();
        blob[10] ^= 0xFF;
        assert!(psin_to_meta_tree(&blob).is_err());
    }

    #[test]
    fn rejects_empty_truncated_huge_and_non_utf8() {
        assert!(psin_to_meta_tree(&[]).is_err());
        assert!(psin_to_meta_tree(b"PSIN").is_err());
        assert!(psin_to_meta_tree(b"PSI").is_err());
        let mut huge = b"PSIN".to_vec();
        huge.extend_from_slice(&u32::MAX.to_be_bytes());
        assert!(psin_to_meta_tree(&huge).is_err());
        let mut bad_tag = b"PSIN".to_vec();
        bad_tag.extend_from_slice(&16u32.to_be_bytes());
        bad_tag.extend_from_slice(&[0u8; 8]);
        bad_tag.extend_from_slice(&[0xFF, 0xFE, 0xFD, 0xFC, 0, 0, 0, 8]);
        assert!(psin_to_meta_tree(&bad_tag).is_err());

        let mut blob = synthetic_psin();
        let lrsc = blob.windows(4).position(|w| w == b"LRSC").unwrap();
        blob[lrsc + 8 + 0x38..lrsc + 8 + 0x3A].copy_from_slice(&50u16.to_le_bytes());
        seal_chks(&mut blob);
        assert!(psin_to_meta_tree(&blob).is_err());
    }

    #[test]
    fn floats_keep_magnitude_and_do_not_panic_on_a_short_slice() {
        assert_eq!(format_f32(f32::NAN), "NaN");
        assert_eq!(format_f32(f32::INFINITY), "Inf");
        assert_eq!(format_f32(f32::NEG_INFINITY), "-Inf");
        assert_eq!(format_f32(-0.0), "0");
        let big = 3.4028234e33_f32;
        let text = format_f32(big);
        assert_ne!(text.to_ascii_lowercase(), "inf");
        assert_eq!(text.parse::<f32>().unwrap(), big);
        let mut inst = [0u8; 12];
        inst[0..4].copy_from_slice(&1.5f32.to_le_bytes());
        inst[4..8].copy_from_slice(&2.25f32.to_le_bytes());
        inst[8..12].copy_from_slice(&(-3.0f32).to_le_bytes());
        assert_eq!(read_value("vec3", &inst, 0, 12).as_deref(), Some("1.5 2.25 -3"));
        assert!(read_value("u32", &inst, 100, 4).is_none());
        assert!(read_value("vec3", &inst, usize::MAX - 4, 12).is_none());
        assert_eq!(hex_slice(&inst, usize::MAX - 2, 8), "");
        assert_eq!(format_f32(20.0), "20");
    }
}
