//! RBF0 binary XML. Classic records and the v1 wide-scalar header (`FB FF`,
//! version 1, flags 0) both land in a [`MetaNode`] tree.

use std::collections::BTreeMap;

use vise_studio_api::{MetaNode, StudioResult};

use crate::invalid;

const MAX_BYTES: usize = 16 * 1024 * 1024;
const MAX_NAME: usize = 4096;
const MAX_TEXT: usize = 8 * 1024 * 1024;
const TYPE_STRUCT: u8 = 0x00;
const TYPE_INT: u8 = 0x10;
const TYPE_BOOL_TRUE: u8 = 0x20;
const TYPE_BOOL_FALSE: u8 = 0x30;
const TYPE_FLOAT: u8 = 0x40;
const TYPE_VEC3: u8 = 0x50;
const TYPE_STRING: u8 = 0x60;
const OP_BYTES: u8 = 0xFD;
const OP_CLOSE: u8 = 0xFF;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RbfInfo {
    pub layout: String,
    pub version: u16,
    pub descriptors: usize,
}

struct Reader<'a> {
    data: &'a [u8],
    pos: usize,
}

impl<'a> Reader<'a> {
    fn need(&self, count: usize) -> StudioResult<()> {
        let end = self.pos.checked_add(count).ok_or_else(|| {
            crate::bounds(
                format!("offset overflow at {}", self.pos),
                self.pos as u64,
            )
        })?;
        if end > self.data.len() {
            return Err(crate::bounds(
                format!("need {count} bytes at {}", self.pos),
                self.pos as u64,
            ));
        }
        Ok(())
    }
    fn u8(&mut self) -> StudioResult<u8> {
        self.need(1)?;
        let v = self.data[self.pos];
        self.pos += 1;
        Ok(v)
    }
    fn u16(&mut self) -> StudioResult<u16> {
        self.need(2)?;
        let v = u16::from_le_bytes(self.data[self.pos..self.pos + 2].try_into().unwrap());
        self.pos += 2;
        Ok(v)
    }
    fn raw(&mut self, n: usize) -> StudioResult<&'a [u8]> {
        self.need(n)?;
        let v = &self.data[self.pos..self.pos + n];
        self.pos += n;
        Ok(v)
    }
}

struct Built {
    node: MetaNode,
    pending: u16,
}

pub fn rbf0_to_meta_tree(data: &[u8]) -> StudioResult<(MetaNode, RbfInfo)> {
    if data.len() > MAX_BYTES {
        return Err(invalid(format!("RBF0 is {} bytes", data.len())));
    }
    let mut r = Reader { data, pos: 0 };
    if r.raw(4)? != b"RBF0" {
        return Err(invalid("missing RBF0 magic"));
    }
    let mut wide = false;
    let mut layout = "classic".to_string();
    let mut version = 0u16;
    let mut descriptors: Vec<(String, u8)> = Vec::new();
    let mut root: Option<Built> = None;

    if r.data.len().saturating_sub(r.pos) >= 2 && &r.data[r.pos..r.pos + 2] == b"\xfb\xff" {
        r.raw(2)?;
        version = r.u16()?;
        let flags = r.u16()?;
        if version != 1 || flags != 0 {
            return Err(invalid(format!(
                "unsupported v1 header version={version} flags={flags:#x}"
            )));
        }
        wide = true;
        layout = "v1".into();
        let name = read_name(&mut r)?;
        let built = open_struct(&mut r, &name)?;
        descriptors.push((name, TYPE_STRUCT));
        root = Some(built);
    }

    let mut stack: Vec<Built> = Vec::new();
    let mut current = root;

    while r.pos < r.data.len() {
        if let Some(cur) = current.as_ref() {
            if stack.is_empty() && cur.pending == 0 {
                let tail = &r.data[r.pos..];
                if !tail.is_empty() && tail.iter().all(|b| *b == OP_CLOSE) {
                    if tail.len() > 16 {
                        return Err(invalid(format!("FF tail is {} bytes", tail.len())));
                    }
                    r.pos = r.data.len();
                    break;
                }
            }
        }
        let index = r.u8()?;
        if index == OP_CLOSE {
            if r.u8()? != OP_CLOSE {
                return Err(invalid("broken close"));
            }
            let cur = current.as_ref().ok_or_else(|| invalid("close before root"))?;
            if cur.pending != 0 {
                return Err(invalid("close with pending attributes"));
            }
            if stack.is_empty() {
                let tail = &r.data[r.pos..];
                if !tail.is_empty() && tail.iter().any(|b| *b != OP_CLOSE) {
                    return Err(invalid("trailing bytes after root"));
                }
                if tail.len() > 16 {
                    return Err(invalid("FF tail too long"));
                }
                r.pos = r.data.len();
                break;
            }
            let finished = current.take().unwrap();
            let mut parent = stack.pop().unwrap();
            add_child(&mut parent, finished.node)?;
            current = Some(parent);
            continue;
        }
        if index == OP_BYTES {
            if r.u8()? != OP_CLOSE {
                return Err(invalid("broken bytes opcode"));
            }
            r.need(4)?;
            let length = i32::from_le_bytes(r.data[r.pos..r.pos + 4].try_into().unwrap());
            r.pos += 4;
            if length < 0 || length as usize > MAX_TEXT {
                return Err(invalid(format!("bytes length {length}")));
            }
            let raw = r.raw(length as usize)?;
            let text = decode_bytes(raw)?;
            let cur = current.as_mut().ok_or_else(|| invalid("bytes before root"))?;
            add_text(cur, text)?;
            continue;
        }
        let data_type = r.u8()?;
        let name = if index as usize == descriptors.len() {
            let name = read_name(&mut r)?;
            descriptors.push((name.clone(), data_type));
            name
        } else if (index as usize) < descriptors.len() {
            descriptors[index as usize].0.clone()
        } else {
            return Err(invalid(format!(
                "descriptor {index} of {}",
                descriptors.len()
            )));
        };
        if data_type == TYPE_STRUCT {
            let node = open_struct(&mut r, &name)?;
            if current.is_none() {
                current = Some(node);
            } else {
                let parent = current.take().unwrap();
                stack.push(parent);
                current = Some(node);
            }
            continue;
        }
        let value = match data_type {
            TYPE_BOOL_TRUE => "true".to_string(),
            TYPE_BOOL_FALSE => "false".to_string(),
            TYPE_INT => read_int(&mut r, wide)?,
            TYPE_FLOAT => read_float(&mut r, wide)?,
            TYPE_VEC3 => read_vec3(&mut r, wide)?,
            TYPE_STRING => {
                let n = r.u16()? as usize;
                if n > MAX_TEXT {
                    return Err(invalid("string too long"));
                }
                decode_text(r.raw(n)?)?
            }
            other => return Err(invalid(format!("unsupported type {other:#x}"))),
        };
        let cur = current.as_mut().ok_or_else(|| invalid("value before root"))?;
        add_value(cur, &name, value)?;
    }

    if r.pos != r.data.len() || !stack.is_empty() {
        return Err(invalid("incomplete RBF0 document"));
    }
    let root = current.ok_or_else(|| invalid("RBF0 has no root"))?;
    if root.pending != 0 {
        return Err(invalid("root still has pending attributes"));
    }
    Ok((
        root.node,
        RbfInfo {
            layout,
            version,
            descriptors: descriptors.len(),
        },
    ))
}

fn open_struct(r: &mut Reader<'_>, name: &str) -> StudioResult<Built> {
    let x1 = r.u16()?;
    let x2 = r.u16()?;
    let pending = r.u16()?;
    if x1 != 0 || x2 != 0 {
        return Err(invalid(format!("struct flags on {name}")));
    }
    Ok(Built {
        node: MetaNode {
            name: name.to_string(),
            kind: "element".into(),
            attributes: BTreeMap::new(),
            children: Vec::new(),
        },
        pending,
    })
}

fn read_name(r: &mut Reader<'_>) -> StudioResult<String> {
    let n = r.u16()? as usize;
    if n > MAX_NAME {
        return Err(invalid(format!("name length {n}")));
    }
    decode_text(r.raw(n)?)
}

fn decode_text(raw: &[u8]) -> StudioResult<String> {
    if raw.contains(&0) {
        return Err(invalid("NUL in text"));
    }
    String::from_utf8(raw.to_vec()).map_err(|_| invalid("text is not utf-8"))
}

fn decode_bytes(raw: &[u8]) -> StudioResult<String> {
    let body = if raw.last() == Some(&0) { &raw[..raw.len() - 1] } else { raw };
    if body.iter().all(|b| matches!(b, 9 | 10 | 13 | 32..=126)) {
        Ok(String::from_utf8_lossy(body).into_owned())
    } else {
        Ok(format!("hex:{}", raw.iter().map(|b| format!("{b:02x}")).collect::<String>()))
    }
}

fn read_int(r: &mut Reader<'_>, wide: bool) -> StudioResult<String> {
    if wide {
        let raw = r.raw(8)?;
        let lo = u32::from_le_bytes(raw[0..4].try_into().unwrap());
        let hi = u32::from_le_bytes(raw[4..8].try_into().unwrap());
        if hi == 0 {
            return Ok(lo.to_string());
        }
        if hi == 0xFFFF_FFFF {
            let v = i64::from_le_bytes(raw.try_into().unwrap());
            return Ok(v.to_string());
        }
        return Err(invalid(format!("int high dword {hi:#x}")));
    }
    let raw = r.raw(4)?;
    Ok(u32::from_le_bytes(raw.try_into().unwrap()).to_string())
}

fn read_float(r: &mut Reader<'_>, wide: bool) -> StudioResult<String> {
    if wide {
        let raw = r.raw(8)?;
        let tag = u32::from_le_bytes(raw[0..4].try_into().unwrap());
        let value = f32::from_le_bytes(raw[4..8].try_into().unwrap());
        let text = crate::psin::format_f32(value);
        if tag == 0 {
            return Ok(text);
        }
        return Ok(format!("{tag:08X}:{text}"));
    }
    let raw = r.raw(4)?;
    Ok(crate::psin::format_f32(f32::from_le_bytes(raw.try_into().unwrap())))
}

fn read_vec3(r: &mut Reader<'_>, wide: bool) -> StudioResult<String> {
    let count = if wide { 6 } else { 3 };
    let raw = r.raw(4 * count)?;
    let mut vals = Vec::new();
    for i in 0..count {
        let o = i * 4;
        vals.push(f32::from_le_bytes(raw[o..o + 4].try_into().unwrap()));
    }
    let coords = if wide {
        vals.iter().step_by(2).copied().collect::<Vec<_>>()
    } else {
        vals
    };
    Ok(coords
        .iter()
        .map(|v| crate::psin::format_f32(*v))
        .collect::<Vec<_>>()
        .join(" "))
}

fn add_child(parent: &mut Built, child: MetaNode) -> StudioResult<()> {
    if parent.pending > 0 {
        parent.pending -= 1;
    }
    parent.node.children.push(child);
    Ok(())
}

fn add_text(parent: &mut Built, text: String) -> StudioResult<()> {
    if parent.pending > 0 {
        return Err(invalid("text while attributes are pending"));
    }
    parent.node.children.push(text_node(text));
    Ok(())
}

fn add_value(parent: &mut Built, name: &str, value: String) -> StudioResult<()> {
    if parent.pending > 0 {
        parent.pending -= 1;
        parent.node.attributes.insert(name.to_string(), value);
        return Ok(());
    }
    let child = MetaNode {
        name: name.to_string(),
        kind: "element".into(),
        attributes: BTreeMap::new(),
        children: vec![text_node(value)],
    };
    parent.node.children.push(child);
    Ok(())
}

fn text_node(value: String) -> MetaNode {
    let mut attributes = BTreeMap::new();
    attributes.insert("value".into(), value);
    MetaNode {
        name: "#text".into(),
        kind: "text".into(),
        attributes,
        children: Vec::new(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::psin::meta_tree_to_xml;

    #[test]
    fn classic_root_with_attribute_and_child() {
        // Root "A" pending=1, attr value int 7 named "n", child "B", close, close.
        let mut buf = b"RBF0".to_vec();
        buf.extend_from_slice(&[
            0x00, 0x00, // index 0, struct
            0x01, 0x00, b'A', // name
            0x00, 0x00, 0x00, 0x00, 0x01, 0x00, // flags, pending 1
            0x01, 0x10, // new descriptor, int
            0x01, 0x00, b'n',
            0x07, 0x00, 0x00, 0x00, // 7
            0x02, 0x00, // struct B
            0x01, 0x00, b'B',
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0xFF, 0xFF, // close B
            0xFF, 0xFF, // close A
        ]);
        let (tree, info) = rbf0_to_meta_tree(&buf).unwrap();
        assert_eq!(info.layout, "classic");
        assert_eq!(tree.name, "A");
        assert_eq!(tree.attributes.get("n").map(String::as_str), Some("7"));
        assert_eq!(tree.children[0].name, "B");
        let xml = meta_tree_to_xml(&tree);
        assert!(xml.contains("<A n=\"7\">"));
        assert!(xml.contains("<B/>") || xml.contains("<B></B>") || xml.contains("<B"));
    }

    #[test]
    fn v1_wide_int() {
        let mut buf = b"RBF0\xfb\xff".to_vec();
        buf.extend_from_slice(&1u16.to_le_bytes());
        buf.extend_from_slice(&0u16.to_le_bytes());
        buf.extend_from_slice(&1u16.to_le_bytes());
        buf.extend_from_slice(b"R");
        buf.extend_from_slice(&0u16.to_le_bytes());
        buf.extend_from_slice(&0u16.to_le_bytes());
        buf.extend_from_slice(&1u16.to_le_bytes()); // pending 1
        buf.push(0x01);
        buf.push(TYPE_INT);
        buf.extend_from_slice(&1u16.to_le_bytes());
        buf.extend_from_slice(b"k");
        buf.extend_from_slice(&9u32.to_le_bytes());
        buf.extend_from_slice(&0u32.to_le_bytes());
        buf.extend_from_slice(&[0xFF, 0xFF]);
        let (tree, info) = rbf0_to_meta_tree(&buf).unwrap();
        assert_eq!(info.layout, "v1");
        assert_eq!(info.version, 1);
        assert_eq!(tree.attributes.get("k").unwrap(), "9");
    }

    #[test]
    fn rejects_empty_truncated_utf8_and_huge_lengths() {
        assert!(rbf0_to_meta_tree(&[]).is_err());
        assert!(rbf0_to_meta_tree(b"RBF").is_err());
        assert!(rbf0_to_meta_tree(b"RBF0").is_err());
        assert!(rbf0_to_meta_tree(b"XXXX").is_err());
        let mut bad_name = b"RBF0".to_vec();
        bad_name.extend_from_slice(&[0x00, 0x00, 0x01, 0x00, 0xFF]);
        assert!(rbf0_to_meta_tree(&bad_name).is_err());
        let mut huge = b"RBF0".to_vec();
        huge.extend_from_slice(&[
            0x00, 0x00, 0x01, 0x00, b'A', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFD, 0xFF,
        ]);
        huge.extend_from_slice(&i32::MAX.to_le_bytes());
        assert!(rbf0_to_meta_tree(&huge).is_err());
        let mut neg = b"RBF0".to_vec();
        neg.extend_from_slice(&[
            0x00, 0x00, 0x01, 0x00, b'A', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFD, 0xFF,
        ]);
        neg.extend_from_slice(&(-1i32).to_le_bytes());
        assert!(rbf0_to_meta_tree(&neg).is_err());
        let mut wide = b"RBF0\xfb\xff".to_vec();
        wide.extend_from_slice(&1u16.to_le_bytes());
        assert!(rbf0_to_meta_tree(&wide).is_err());
    }

    #[test]
    fn vec3_uses_finite_decimals() {
        let mut buf = b"RBF0".to_vec();
        buf.extend_from_slice(&[
            0x00, 0x00, 0x01, 0x00, b'A', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, TYPE_VEC3,
            0x01, 0x00, b'v',
        ]);
        for v in [1.5f32, 2.25, -3.0] {
            buf.extend_from_slice(&v.to_le_bytes());
        }
        buf.extend_from_slice(&[0xFF, 0xFF]);
        let (tree, _) = rbf0_to_meta_tree(&buf).unwrap();
        let text = tree.children[0].children[0]
            .attributes
            .get("value")
            .map(String::as_str);
        assert_eq!(text, Some("1.5 2.25 -3"));
    }
}
