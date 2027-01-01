//! Clean-room metadata worker for VISE Studio.
//!
//! Decodes PSIN and RBF0 into [`MetaNode`] trees, inspects `.zmap` / `.ztyp` /
//! `.zbn` headers, and writes `vise.xml_patch.v1` documents. Collision meshes
//! are not edited.

mod hex;
mod psin;
mod rbf0;
mod vpatch;
mod zbn;
mod zmap;
mod ztyp;

pub use hex::{detect_magic, hex_preview, HexMagic};
pub use psin::{meta_tree_to_xml, psin_to_meta_tree, PsinInfo};
pub use rbf0::{rbf0_to_meta_tree, RbfInfo};
pub use vpatch::{diff_meta_trees, vpatch_to_json, VpatchDocument};
pub use zbn::{inspect_zbn, ZbnHeader};
pub use zmap::{
    inspect_zmap, placements_from_json, placements_to_json, read_entity_table, write_placement_fields,
    ZmapInspect,
};
pub use ztyp::{build_donor_row, inspect_ztyp, ZtypSummary};

pub use vise_studio_api as api;

use api::{StudioError, StudioResult};

pub(crate) fn invalid(detail: impl Into<String>) -> StudioError {
    StudioError::invalid_format(detail)
}

pub(crate) fn bounds(detail: impl Into<String>, offset: u64) -> StudioError {
    StudioError::out_of_bounds(detail).with_offset(offset)
}

pub(crate) fn checked_len(offset: usize, len: usize) -> StudioResult<usize> {
    offset.checked_add(len).ok_or_else(|| {
        bounds(
            format!("offset overflow at {offset} + {len}"),
            offset as u64,
        )
    })
}

pub(crate) fn need(data: &[u8], offset: usize, len: usize) -> StudioResult<()> {
    let end = checked_len(offset, len)?;
    if end > data.len() {
        return Err(bounds(
            format!("need {len} bytes at {offset}, size {}", data.len()),
            offset as u64,
        ));
    }
    Ok(())
}

pub(crate) fn slice_at(data: &[u8], offset: usize, len: usize) -> StudioResult<&[u8]> {
    let end = checked_len(offset, len)?;
    need(data, offset, len)?;
    Ok(&data[offset..end])
}

pub fn stub() -> &'static str {
    "vise-meta"
}

pub fn empty_document() -> serde_json::Value {
    serde_json::json!({})
}
