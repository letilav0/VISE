//! `.zbn` static-bounds header. AABB max is at system `+0x20` and min at
//! `+0x30` (composite type byte at `+0x10`). This inspector does not edit
//! collision: the edit badge stays [`SupportBadge::Gap`].

use vise_studio_api::SupportBadge;
use vise_studio_api::StudioResult;

use crate::{invalid, need};

#[derive(Debug, Clone, PartialEq)]
pub struct ZbnHeader {
    pub magic: String,
    pub version: u32,
    pub version_nibble: u8,
    pub bound_type: u8,
    pub aabb_min: [f32; 3],
    pub aabb_max: [f32; 3],
    /// `Mount` when the file is an RSC8 resource with version nibble `0x2F`.
    pub mount: SupportBadge,
    /// Always `Gap`. Collision children are not rewritten.
    pub collision_edit: SupportBadge,
}

pub fn inspect_zbn(data: &[u8]) -> StudioResult<ZbnHeader> {
    let (magic, version, nibble, payload) = if data.len() >= 4 && &data[..4] == b"RSC8" {
        need(data, 0, 16)?;
        let version = u32::from_le_bytes(data[4..8].try_into().unwrap());
        let sys_flags = u32::from_le_bytes(data[8..12].try_into().unwrap());
        let gfx_flags = u32::from_le_bytes(data[12..16].try_into().unwrap());
        let nibble = (((sys_flags & 0xF) << 4) | (gfx_flags & 0xF)) as u8;
        ("RSC8".to_string(), version, nibble, &data[16..])
    } else {
        ("bounds".to_string(), 0, 0, data)
    };
    need(payload, 0x30, 12)?;
    let bound_type = payload[0x10];
    if !matches!(bound_type, 0x05 | 0x06) {
        return Err(invalid(format!(
            "bounds type {bound_type:#x} is not composite 0x06 or mesh 0x05"
        )));
    }
    let aabb_max = vec3(payload, 0x20);
    let aabb_min = vec3(payload, 0x30);
    let mount = if magic == "RSC8" && nibble == 0x2F {
        SupportBadge::Mount
    } else {
        SupportBadge::Gap
    };
    Ok(ZbnHeader {
        magic,
        version,
        version_nibble: nibble,
        bound_type,
        aabb_min,
        aabb_max,
        mount,
        collision_edit: SupportBadge::Gap,
    })
}

fn vec3(data: &[u8], o: usize) -> [f32; 3] {
    [
        f32::from_le_bytes(data[o..o + 4].try_into().unwrap()),
        f32::from_le_bytes(data[o + 4..o + 8].try_into().unwrap()),
        f32::from_le_bytes(data[o + 8..o + 12].try_into().unwrap()),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rsc8_mounts_but_does_not_edit_collision() {
        let mut payload = vec![0u8; 0x40];
        payload[0x10] = 0x06;
        let max = [-6389.412f32, 4142.983, 26.406];
        let min = [-6438.815f32, 4100.554, 15.685];
        for (i, v) in max.iter().enumerate() {
            payload[0x20 + i * 4..0x24 + i * 4].copy_from_slice(&v.to_le_bytes());
        }
        for (i, v) in min.iter().enumerate() {
            payload[0x30 + i * 4..0x34 + i * 4].copy_from_slice(&v.to_le_bytes());
        }
        let mut file = b"RSC8".to_vec();
        file.extend_from_slice(&0x2Fu32.to_le_bytes());
        // sys nibble 0x2, gfx nibble 0xF -> version 0x2F. Sizes stay 0.
        file.extend_from_slice(&0x2u32.to_le_bytes());
        file.extend_from_slice(&0xFu32.to_le_bytes());
        file.extend_from_slice(&payload);
        let header = inspect_zbn(&file).unwrap();
        assert_eq!(header.magic, "RSC8");
        assert_eq!(header.version_nibble, 0x2F);
        assert_eq!(header.bound_type, 0x06);
        assert_eq!(header.mount, SupportBadge::Mount);
        assert_eq!(header.collision_edit, SupportBadge::Gap);
        assert!((header.aabb_min[2] - 15.685).abs() < 0.001);
        assert!((header.aabb_max[0] + 6389.412).abs() < 0.01);
    }

    #[test]
    fn raw_bounds_are_a_gap() {
        let mut payload = vec![0u8; 0x40];
        payload[0x10] = 0x05;
        let header = inspect_zbn(&payload).unwrap();
        assert_eq!(header.mount, SupportBadge::Gap);
        assert_eq!(header.collision_edit, SupportBadge::Gap);
        assert_eq!(header.bound_type, 0x05);
    }

    #[test]
    fn rejects_empty_truncated_and_non_composite_bytes() {
        assert!(inspect_zbn(&[]).is_err());
        assert!(inspect_zbn(b"RSC8").is_err());
        assert!(inspect_zbn(&[0u8; 15]).is_err());
        let mut short = b"RSC8".to_vec();
        short.extend_from_slice(&0x2Fu32.to_le_bytes());
        assert!(inspect_zbn(&short).is_err());
        let mut garbage = vec![0xFFu8; 0x40];
        garbage[0x10] = 0x04;
        assert!(inspect_zbn(&garbage).is_err());
        garbage[0x10] = 0x06;
        let header = inspect_zbn(&garbage).unwrap();
        assert_eq!(header.bound_type, 0x06);
        assert_eq!(header.collision_edit, SupportBadge::Gap);
        assert!(header.aabb_min.iter().all(|v| v.is_nan()));
    }
}
