//! Visual diff of two [`MetaNode`] trees into `vise.xml_patch.v1` ops.
//!
//! Paths match `xml_patch_engine.hpp`: no leading slash, no quotes around
//! predicate values. `Tag[@attr=val]` is an attribute, `Tag[child=val]` is a
//! child element's trimmed text, `Tag[text()=val]` is the element's own text,
//! and `Tag[index]` is a zero-based index among elements of that tag. `]`
//! inside a value falls back to another identity or an index. The engine has
//! no attribute-delete op: a removed attribute on a child is `remove_node`
//! plus `append_child`, and a removed attribute on the diff root is rejected.

use serde::Serialize;
use serde_json::{json, Value};
use std::collections::BTreeMap;

use vise_studio_api::{MetaNode, StudioResult, VpatchOpDto};

use crate::invalid;
use crate::psin::meta_tree_to_xml;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct VpatchDocument {
    pub mod_name: String,
    pub priority: i64,
    pub target: String,
    pub ops: Vec<VpatchOpDto>,
}

pub fn diff_meta_trees(base: &MetaNode, edited: &MetaNode) -> Vec<VpatchOpDto> {
    let mut ops = Vec::new();
    diff_node("", base, edited, &mut ops);
    ops
}

fn diff_node(path: &str, base: &MetaNode, edited: &MetaNode, ops: &mut Vec<VpatchOpDto>) {
    let path = if path.is_empty() { &base.name } else { path };
    if base.name != edited.name || attributes_removed(base, edited) {
        // v1 cannot delete attributes or append a replacement to the document itself.
        ops.push(VpatchOpDto {
            op: "unsupported_root_replacement".into(),
            path: path.into(),
            payload: None,
        });
        return;
    }

    let old = element_children(base);
    let new = element_children(edited);
    let text_changed = text_of(base) != text_of(edited);
    let mut keep = 0;
    if !text_changed {
        let selectors = selectors_for(&old);
        let counts = identity_counts(&old);
        let mut tag_counts: BTreeMap<&str, usize> = BTreeMap::new();
        for kid in &old {
            *tag_counts.entry(kid.name.as_str()).or_insert(0usize) += 1;
        }
        let mut removals = Vec::new();
        // Only append_child can insert nodes. If a replacement is needed,
        // rebuild the suffix so interleaved siblings retain their order.
        // Pair on a unique predicate so a shared non-unique key cannot
        // rewrite a different sibling (COQUETTE must not match COQUETTE2).
        for (index, a) in old.iter().enumerate() {
            let child_path = format!("{path}/{}", selectors[index]);
            let Some(b) = new.get(keep) else {
                removals.push(child_path);
                continue;
            };
            if a.name != b.name
                || attributes_removed(a, b)
                || !same_node(a, b, &counts, tag_counts[&a.name.as_str()])
            {
                removals.push(child_path);
                continue;
            }
            diff_node(&child_path, a, b, ops);
            keep += 1;
        }
        // The runtime resolves each path afresh. Remove high ordinals first.
        for path in removals.into_iter().rev() {
            ops.push(VpatchOpDto {
                op: "remove_node".into(),
                path,
                payload: None,
            });
        }
    }
    if text_changed {
        // set_text clears all existing children in the runtime.
        ops.push(VpatchOpDto {
            op: "set_text".into(),
            path: path.into(),
            payload: Some(text_of(edited).unwrap_or_default()),
        });
    }
    for child in &new[keep..] {
        ops.push(VpatchOpDto {
            op: "append_child".into(),
            path: path.into(),
            payload: Some(fragment_xml(child)),
        });
    }
    // Change identifying attributes last so descendant selectors still resolve.
    for (key, value) in &edited.attributes {
        if base.attributes.get(key) != Some(value) {
            ops.push(set_attr(path.into(), key, value));
        }
    }
}

fn attributes_removed(base: &MetaNode, edited: &MetaNode) -> bool {
    base.attributes
        .keys()
        .any(|key| !edited.attributes.contains_key(key))
}

fn set_attr(path: String, attr: &str, value: &str) -> VpatchOpDto {
    VpatchOpDto {
        op: "set_attr".into(),
        path,
        payload: Some(json!({ "attr": attr, "value": value }).to_string()),
    }
}

fn text_of(node: &MetaNode) -> Option<String> {
    let parts: Vec<&str> = node
        .children
        .iter()
        .filter(|c| c.name == "#text")
        .filter_map(|c| c.attributes.get("value").map(String::as_str))
        .collect();
    if parts.is_empty() {
        None
    } else {
        Some(parts.concat())
    }
}

fn element_children(node: &MetaNode) -> Vec<&MetaNode> {
    node.children.iter().filter(|c| c.name != "#text").collect()
}

const IDENTITY_KEYS: &[&str] = &[
    "handlingName",
    "archetypeName",
    "name",
    "type",
    "Name",
    "id",
    "key",
];

fn identities_for_node(node: &MetaNode) -> Vec<String> {
    let mut out = Vec::new();
    for key in IDENTITY_KEYS {
        if !selector_key_ok(key) {
            continue;
        }
        if let Some(value) = node.attributes.get(*key) {
            if selector_value_ok(value) {
                out.push(format!("@{key}={value}"));
            }
        }
        for child in node.children.iter().filter(|c| c.name == *key) {
            if let Some(raw) = text_of(child) {
                let value = raw.trim();
                if selector_value_ok(value) {
                    out.push(format!("{key}={value}"));
                }
            }
        }
    }
    if let Some(raw) = text_of(node) {
        let value = raw.trim();
        if selector_value_ok(value) {
            out.push(format!("text()={value}"));
        }
    }
    out
}

fn selector_key_ok(key: &str) -> bool {
    !key.is_empty()
        && !key.contains([']', '[', '/', '='])
        && !key.chars().any(|c| c == '\0')
}

fn selector_value_ok(value: &str) -> bool {
    !value.is_empty() && !value.contains(']') && !value.chars().any(|c| c == '\0')
}

fn identity_counts(kids: &[&MetaNode]) -> BTreeMap<(String, String), usize> {
    let mut identities = BTreeMap::new();
    for kid in kids {
        for id in identities_for_node(kid) {
            *identities.entry((kid.name.clone(), id)).or_insert(0usize) += 1;
        }
    }
    identities
}

fn same_node(
    a: &MetaNode,
    b: &MetaNode,
    counts: &BTreeMap<(String, String), usize>,
    tag_count: usize,
) -> bool {
    if a.name != b.name {
        return false;
    }
    let a_ids = identities_for_node(a);
    let b_ids = identities_for_node(b);
    let structural = |id: &str| !id.starts_with("text()=");
    if let Some(id) = a_ids.iter().filter(|id| structural(id)).find(|id| {
        counts.get(&(a.name.clone(), (*id).clone())) == Some(&1)
    }) {
        return b_ids.iter().any(|other| other == id);
    }
    // Own text disambiguates duplicate tags. A unique tag is the field itself,
    // so a text change stays `set_text` instead of a remove/append pair.
    if tag_count > 1 {
        if let Some(id) = a_ids.iter().find(|id| {
            id.starts_with("text()=") && counts.get(&(a.name.clone(), (*id).clone())) == Some(&1)
        }) {
            return b_ids.iter().any(|other| other == id);
        }
    }
    true
}

fn selectors_for(kids: &[&MetaNode]) -> Vec<String> {
    let mut counts: BTreeMap<String, usize> = BTreeMap::new();
    for kid in kids {
        *counts.entry(kid.name.clone()).or_insert(0usize) += 1;
    }
    let identities = identity_counts(kids);
    let mut seen: BTreeMap<String, usize> = BTreeMap::new();
    kids.iter()
        .map(|kid| {
            let slot = seen.entry(kid.name.clone()).or_insert(0usize);
            let ordinal = *slot;
            *slot += 1;
            match identities_for_node(kid).into_iter().find(|id| {
                if id.starts_with("text()=") && counts[&kid.name] == 1 {
                    return false;
                }
                identities.get(&(kid.name.clone(), id.clone())) == Some(&1)
            }) {
                Some(id) => format!("{}[{id}]", kid.name),
                _ if counts[&kid.name] > 1 => format!("{}[{ordinal}]", kid.name),
                _ => kid.name.clone(),
            }
        })
        .collect()
}

fn check_selector(path: &str) -> StudioResult<()> {
    if path.is_empty() || path.len() > 4096 || path.chars().any(|c| c == '\0') {
        return Err(invalid("empty or oversized selector"));
    }
    let bytes = path.as_bytes();
    let mut index = 0usize;
    let mut depth = 0usize;
    while index < bytes.len() {
        if bytes[index] == b'/' {
            return Err(invalid("empty selector segment"));
        }
        let start = index;
        while index < bytes.len() && bytes[index] != b'/' && bytes[index] != b'[' {
            index += 1;
        }
        let tag_len = index - start;
        if tag_len == 0 || tag_len > 1024 {
            return Err(invalid("invalid selector tag"));
        }
        if index < bytes.len() && bytes[index] == b'[' {
            let body_start = index + 1;
            let Some(rel) = path[body_start..].find(']') else {
                return Err(invalid("unclosed selector predicate"));
            };
            let body = &path[body_start..body_start + rel];
            index = body_start + rel + 1;
            if body.is_empty() {
                return Err(invalid("empty selector predicate"));
            }
            let digits = body.bytes().all(|c| c.is_ascii_digit());
            if digits {
                if body.len() > 1 && body.as_bytes()[0] == b'0' {
                    return Err(invalid("invalid selector index"));
                }
                if body.parse::<u64>().is_err() {
                    return Err(invalid("invalid selector index"));
                }
            } else if body.len() >= 7 && body.starts_with("text()=") {
                // Value is literal through the closing bracket, including ':'.
            } else if body.starts_with('@') {
                match body.find('=') {
                    Some(eq) if eq > 1 => {}
                    _ => return Err(invalid("invalid attribute predicate")),
                }
            } else {
                match body.find('=') {
                    Some(0) | None => return Err(invalid("invalid child predicate")),
                    Some(_) => {}
                }
            }
        }
        depth += 1;
        if index == bytes.len() {
            break;
        }
        if bytes[index] != b'/' {
            return Err(invalid("trailing junk in selector"));
        }
        index += 1;
        if index >= bytes.len() {
            return Err(invalid("trailing slash in selector"));
        }
    }
    if depth == 0 || depth > 128 {
        return Err(invalid("selector depth rejected"));
    }
    Ok(())
}

fn fragment_xml(node: &MetaNode) -> String {
    let xml = meta_tree_to_xml(node);
    xml.lines()
        .skip(1)
        .collect::<Vec<_>>()
        .join("\n")
        .trim()
        .to_string()
}

pub fn vpatch_to_json(doc: &VpatchDocument) -> StudioResult<String> {
    if doc.ops.len() > 4096 || i32::try_from(doc.priority).is_err() || doc.mod_name.len() > 256 {
        return Err(invalid(
            "vpatch exceeds v1 operation, priority or mod name limits",
        ));
    }
    if doc.target.is_empty()
        || doc.mod_name.is_empty()
        || doc.mod_name.contains('\0')
        || doc.target.contains('\0')
    {
        return Err(invalid("vpatch needs mod and target"));
    }
    let ops: Vec<Value> = doc
        .ops
        .iter()
        .map(op_to_json)
        .collect::<StudioResult<_>>()?;
    let body = PatchBody {
        schema: "vise.xml_patch.v1",
        mod_name: &doc.mod_name,
        priority: doc.priority,
        target: &doc.target,
        ops: &ops,
    };
    serde_json::to_string_pretty(&body).map_err(|e| invalid(e.to_string()))
}

fn op_to_json(op: &VpatchOpDto) -> StudioResult<Value> {
    check_selector(&op.path)?;
    if op.path.chars().any(|c| c == '\0') {
        return Err(invalid("empty or oversized vpatch path"));
    }
    match op.op.as_str() {
        "set_attr" => {
            let parsed: Value = serde_json::from_str(op.payload.as_deref().unwrap_or(""))
                .map_err(|_| invalid("set_attr requires an attribute and a value"))?;
            let attr = parsed["attr"]
                .as_str()
                .filter(|s| !s.is_empty() && !s.contains('\0'))
                .ok_or_else(|| invalid("missing attribute name"))?;
            let value = parsed["value"]
                .as_str()
                .filter(|s| !s.contains('\0'))
                .ok_or_else(|| invalid("missing attribute value"))?;
            Ok(json!({ "op": "set_attr", "path": op.path, "attr": attr, "value": value }))
        }
        "set_text" => {
            let value = op.payload.clone().unwrap_or_default();
            if value.contains('\0') {
                return Err(invalid("set_text value contains NUL"));
            }
            Ok(json!({
                "op": "set_text",
                "path": op.path,
                "value": value
            }))
        }
        "append_child" => {
            let xml = op.payload.clone().unwrap_or_default();
            if xml.trim().is_empty() || xml.contains('\0') {
                return Err(invalid("append_child missing xml"));
            }
            Ok(json!({
                "op": "append_child",
                "path": op.path,
                "xml": xml
            }))
        }
        "unsupported_root_replacement" => Err(invalid(
            "vise.xml_patch.v1 cannot rename the root or remove a root attribute",
        )),
        "remove_node" => Ok(json!({ "op": "remove_node", "path": op.path })),
        "scale_attr" | "add_attr" | "bitset_set" | "bitset_clear" | "upsert_item" => {
            let extra: Value = serde_json::from_str(op.payload.as_deref().unwrap_or("{}"))
                .map_err(|_| invalid("invalid vpatch operation payload"))?;
            let Some(extra_map) = extra.as_object() else {
                return Err(invalid("invalid vpatch operation payload"));
            };
            if extra_map.contains_key("op") || extra_map.contains_key("path") {
                return Err(invalid("invalid vpatch operation payload"));
            }
            validate_extra(op.op.as_str(), extra_map)?;
            let mut obj = json!({ "op": op.op, "path": op.path });
            if let Some(map) = obj.as_object_mut() {
                for (k, v) in extra_map {
                    map.insert(k.clone(), v.clone());
                }
            }
            Ok(obj)
        }
        other => Err(invalid(format!("unknown vpatch op {other}"))),
    }
}

fn validate_extra(op: &str, extra: &serde_json::Map<String, Value>) -> StudioResult<()> {
    let attr = extra.get("attr").and_then(Value::as_str);
    match op {
        "scale_attr" | "add_attr" => {
            if attr.map(|s| s.is_empty() || s.contains('\0')).unwrap_or(true) {
                return Err(invalid("numeric op missing attr"));
            }
            let key = if op == "scale_attr" { "factor" } else { "delta" };
            let operand = finite_number(extra, key)?;
            let min = optional_finite(extra, "min")?;
            let max = optional_finite(extra, "max")?;
            if let (Some(min), Some(max)) = (min, max) {
                if min > max {
                    return Err(invalid("min is greater than max"));
                }
            }
            let _ = operand;
            Ok(())
        }
        "bitset_set" | "bitset_clear" => {
            let mask = extra
                .get("mask")
                .and_then(Value::as_str)
                .filter(|s| !s.is_empty() && !s.contains('\0'))
                .ok_or_else(|| invalid("bitset missing mask"))?;
            if attr.is_some_and(|s| s.is_empty() || s.contains('\0')) {
                return Err(invalid("bitset attr is empty"));
            }
            let _ = mask;
            Ok(())
        }
        "upsert_item" => {
            let child = extra
                .get("match_child")
                .and_then(Value::as_str)
                .filter(|s| !s.is_empty() && !s.contains('\0'))
                .ok_or_else(|| invalid("upsert_item missing match"))?;
            let xml = extra
                .get("xml")
                .and_then(Value::as_str)
                .filter(|s| !s.trim().is_empty() && !s.contains('\0'))
                .ok_or_else(|| invalid("upsert_item missing xml"))?;
            let _ = (child, xml);
            Ok(())
        }
        _ => Err(invalid(format!("unknown vpatch op {op}"))),
    }
}

fn finite_number(extra: &serde_json::Map<String, Value>, key: &str) -> StudioResult<f64> {
    extra
        .get(key)
        .and_then(Value::as_f64)
        .filter(|n| n.is_finite())
        .ok_or_else(|| invalid(format!("field {key} must be a finite number")))
}

fn optional_finite(extra: &serde_json::Map<String, Value>, key: &str) -> StudioResult<Option<f64>> {
    match extra.get(key) {
        None => Ok(None),
        Some(_) => finite_number(extra, key).map(Some),
    }
}

#[derive(Serialize)]
struct PatchBody<'a> {
    schema: &'a str,
    #[serde(rename = "mod")]
    mod_name: &'a str,
    priority: i64,
    target: &'a str,
    ops: &'a [Value],
}

#[cfg(test)]
mod tests {
    use super::*;

    fn el(name: &str, attrs: &[(&str, &str)], children: Vec<MetaNode>) -> MetaNode {
        let mut attributes = BTreeMap::new();
        for (k, v) in attrs {
            attributes.insert((*k).to_string(), (*v).to_string());
        }
        MetaNode {
            name: name.into(),
            kind: "element".into(),
            attributes,
            children,
        }
    }

    fn text_el(name: &str, text: &str) -> MetaNode {
        el(
            name,
            &[],
            vec![MetaNode {
                name: "#text".into(),
                kind: "text".into(),
                attributes: BTreeMap::from([("value".into(), text.into())]),
                children: vec![],
            }],
        )
    }

    #[test]
    fn diff_emits_xml_patch_ops() {
        let base = el(
            "CHandlingDataMgr",
            &[],
            vec![el(
                "HandlingData",
                &[],
                vec![el(
                    "Item",
                    &[("handlingName", "COQUETTE")],
                    vec![text_el("fInitialDriveMaxFlatVel", "160")],
                )],
            )],
        );
        let edited = el(
            "CHandlingDataMgr",
            &[],
            vec![el(
                "HandlingData",
                &[],
                vec![el(
                    "Item",
                    &[("handlingName", "COQUETTE")],
                    vec![
                        text_el("fInitialDriveMaxFlatVel", "168"),
                        el("Item", &[("type", "WITNESS")], vec![]),
                    ],
                )],
            )],
        );
        let ops = diff_meta_trees(&base, &edited);
        assert!(ops.iter().any(|op| op.op == "set_text"
            && op
                .path
                .ends_with("Item[@handlingName=COQUETTE]/fInitialDriveMaxFlatVel")
            && op.payload.as_deref() == Some("168")));
        assert!(ops.iter().any(|op| op.op == "append_child"
            && op
                .payload
                .as_deref()
                .is_some_and(|p| p.contains("WITNESS") || p.contains("type"))));
        let doc = VpatchDocument {
            mod_name: "handling-tuner".into(),
            priority: 200,
            target: "common:/data/handling.meta".into(),
            ops,
        };
        let json = vpatch_to_json(&doc).unwrap();
        let parsed: Value = serde_json::from_str(&json).unwrap();
        assert_eq!(parsed["schema"], "vise.xml_patch.v1");
        assert_eq!(parsed["mod"], "handling-tuner");
        assert_eq!(parsed["priority"], 200);
        assert_eq!(parsed["target"], "common:/data/handling.meta");
        let ops = parsed["ops"].as_array().unwrap();
        assert!(ops
            .iter()
            .any(|op| op["op"] == "set_text" && op["value"] == "168"));
        assert!(ops
            .iter()
            .any(|op| op["op"] == "append_child" && op.get("xml").is_some()));
    }

    #[test]
    fn predicates_follow_the_source_of_the_key() {
        let base = el(
            "Root",
            &[],
            vec![
                el("Item", &[("name", "A")], vec![]),
                el("Item", &[], vec![text_el("handlingName", "B")]),
            ],
        );
        let mut edited = base.clone();
        for child in &mut edited.children {
            child.attributes.insert("speed".into(), "12".into());
        }
        let ops = diff_meta_trees(&base, &edited);
        assert_eq!(ops[0].path, "Root/Item[@name=A]");
        assert_eq!(ops[1].path, "Root/Item[handlingName=B]");
        assert_eq!(
            op_to_json(&ops[0]).unwrap(),
            json!({
                "op":"set_attr", "path":"Root/Item[@name=A]", "attr":"speed", "value":"12"
            })
        );
    }

    #[test]
    fn duplicate_identifiers_use_ordinals_and_removal_preserves_order() {
        let item = el("Item", &[("type", "same"), ("x", "1")], vec![]);
        let base = el("Root", &[], vec![item.clone(), item.clone(), item]);
        let mut edited = base.clone();
        edited.children[0].attributes.insert("x".into(), "2".into());
        edited.children[1].attributes.remove("x");
        let ops = diff_meta_trees(&base, &edited);
        assert_eq!(ops[0].path, "Root/Item[0]");
        assert_eq!(ops[1].path, "Root/Item[2]");
        assert_eq!(ops[2].path, "Root/Item[1]");
        assert_eq!(ops[2].op, "remove_node");
        assert_eq!(ops[3].op, "append_child");
        assert!(!op_to_json(&ops[3]).unwrap()["xml"]
            .as_str()
            .unwrap()
            .contains(" x="));
        assert!(op_to_json(&diff_meta_trees(&base.children[1], &edited.children[1])[0]).is_err());
    }

    #[test]
    fn clearing_text_emits_empty_value() {
        let ops = diff_meta_trees(&text_el("Name", "A"), &el("Name", &[], vec![]));
        assert_eq!(op_to_json(&ops[0]).unwrap()["value"], "");
    }

    #[test]
    fn deletion_keeps_the_surviving_named_sibling() {
        let a = el("Item", &[("name", "a")], vec![]);
        let b = el("Item", &[("name", "b")], vec![]);
        let ops = diff_meta_trees(
            &el("Root", &[], vec![a, b.clone()]),
            &el("Root", &[], vec![b]),
        );
        assert_eq!(ops.len(), 1);
        assert_eq!(
            op_to_json(&ops[0]).unwrap(),
            json!({"op":"remove_node","path":"Root/Item[@name=a]"})
        );
    }
}
