//! `.ztyp` archetype resource summary and donor-row rewrite.
//!
//! The GTA VI meta tag `0DRP` sits at system `+0x10`. Counts are u16 at
//! `+0x48` (structs), `+0x4A` (enums), and `+0x4C` (blocks). A donor row is a
//! copied archetype record with the 64-bit model slots and the joaat name
//! fields rewritten. Other archetypes in the donor file are not touched.

use vise_studio_api::StudioResult;

use crate::{invalid, need};

const TAG: &[u8; 8] = b"0DRP\x7a\x00\x00\x00";

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ZtypSummary {
    pub tag_ok: bool,
    pub struct_count: u16,
    pub enum_count: u16,
    pub block_count: u16,
    /// `Mount` when the 0DRP tag and counts are readable. Row cloning is a
    /// separate, explicit call.
    pub rows_declared: u16,
}

pub fn inspect_ztyp(data: &[u8]) -> StudioResult<ZtypSummary> {
    let payload = if data.len() >= 4 && &data[..4] == b"RSC8" {
        if data.len() < 16 {
            return Err(invalid("truncated RSC8 header"));
        }
        &data[16..]
    } else {
        data
    };
    need(payload, 0x4C, 2)?;
    let tag_ok = payload.len() >= 0x18 && &payload[0x10..0x18] == TAG;
    if !tag_ok {
        return Err(invalid("not a GTA VI meta resource (no 0DRP tag at 0x10)"));
    }
    Ok(ZtypSummary {
        tag_ok,
        struct_count: u16_at(payload, 0x48),
        enum_count: u16_at(payload, 0x4A),
        block_count: u16_at(payload, 0x4C),
        rows_declared: u16_at(payload, 0x4C),
    })
}

fn u16_at(data: &[u8], o: usize) -> u16 {
    u16::from_le_bytes(data[o..o + 2].try_into().unwrap())
}

/// Copy `row` and write `new_hash64` at each model slot and `new_joaat` at
/// each 32-bit name slot. Offsets are relative to the row.
pub fn build_donor_row(
    row: &[u8],
    joaat_offsets: &[usize],
    hash64_offsets: &[usize],
    new_joaat: u32,
    new_hash64: u64,
) -> StudioResult<Vec<u8>> {
    if row.is_empty() {
        return Err(invalid("donor row is empty"));
    }
    if joaat_offsets.is_empty() || hash64_offsets.is_empty() {
        return Err(invalid("donor row needs joaat and hash64 slots"));
    }
    let mut out = row.to_vec();
    for off in joaat_offsets {
        need(&out, *off, 4)?;
        out[*off..*off + 4].copy_from_slice(&new_joaat.to_le_bytes());
    }
    for off in hash64_offsets {
        need(&out, *off, 8)?;
        out[*off..*off + 8].copy_from_slice(&new_hash64.to_le_bytes());
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn header_counts_and_donor_rewrite() {
        let mut sys = vec![0u8; 0x50];
        sys[0x10..0x18].copy_from_slice(TAG);
        sys[0x48..0x4A].copy_from_slice(&3u16.to_le_bytes());
        sys[0x4A..0x4C].copy_from_slice(&1u16.to_le_bytes());
        sys[0x4C..0x4E].copy_from_slice(&4u16.to_le_bytes());
        let summary = inspect_ztyp(&sys).unwrap();
        assert!(summary.tag_ok);
        assert_eq!(summary.struct_count, 3);
        assert_eq!(summary.enum_count, 1);
        assert_eq!(summary.block_count, 4);

        let mut row = vec![0u8; 0x40];
        row[8..16].copy_from_slice(&0x1111u64.to_le_bytes());
        row[0x20..0x28].copy_from_slice(&0x1111u64.to_le_bytes());
        row[0x30..0x34].copy_from_slice(&0xABCDu32.to_le_bytes());
        let built = build_donor_row(&row, &[0x30], &[8, 0x20], 0x60E0_F33F, 0x9EA1_DFD3_CB9B_C52B).unwrap();
        assert_eq!(u32::from_le_bytes(built[0x30..0x34].try_into().unwrap()), 0x60E0_F33F);
        assert_eq!(
            u64::from_le_bytes(built[8..16].try_into().unwrap()),
            0x9EA1_DFD3_CB9B_C52B
        );
        assert_eq!(&row[8..16], &0x1111u64.to_le_bytes());
    }

    #[test]
    fn rejects_empty_truncated_bad_tag_and_donor_overflow() {
        assert!(inspect_ztyp(&[]).is_err());
        assert!(inspect_ztyp(b"RSC8").is_err());
        assert!(inspect_ztyp(&[0u8; 0x20]).is_err());
        let mut tagged = vec![0xFFu8; 0x50];
        tagged[0x10..0x18].copy_from_slice(b"0DRP\x7a\x00\x00\x01");
        assert!(inspect_ztyp(&tagged).is_err());
        let row = vec![0xABu8; 0x20];
        let original = row.clone();
        assert!(build_donor_row(&[], &[0], &[0], 1, 2).is_err());
        assert!(build_donor_row(&row, &[], &[0], 1, 2).is_err());
        assert!(build_donor_row(&row, &[0], &[], 1, 2).is_err());
        assert!(build_donor_row(&row, &[usize::MAX], &[0], 1, 2).is_err());
        assert!(build_donor_row(&row, &[0x1E], &[0], 1, 2).is_err());
        assert_eq!(row, original);
        let built = build_donor_row(&row, &[4], &[8], 0x11, 0x22).unwrap();
        assert_eq!(built[0..4], original[0..4]);
        assert_eq!(built[16..], original[16..]);
        assert_eq!(u32::from_le_bytes(built[4..8].try_into().unwrap()), 0x11);
        assert_eq!(u64::from_le_bytes(built[8..16].try_into().unwrap()), 0x22);
    }
}
