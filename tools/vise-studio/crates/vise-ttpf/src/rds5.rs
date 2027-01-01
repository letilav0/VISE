//! RDS5 container + ETPF texture directory.
//!
//! Header (16 bytes, little-endian), then `entry_count` × 8-byte index rows, then
//! padding to a 0x100 boundary where the `ETPF` directory begins. Matches
//! `scripts/stream-texture/ttpf.py`, `plugins/vise-textures` and `core/src/game_backdrop.cpp`.
//!
//! Each index word:
//! * bits 0..25 — file offset in 256-byte units
//! * bits 26..29 — codec nibble (`0` stored, `8` zlib, `1..=7` BCPack)
//! * bits 30..51 — virtual address in 4 KiB pages
//! * bits 52..63 — trailing pad inside the file span
//!
//! The codec exposed on each entry is the menu/reader form `(nibble << 2)`, so
//! bit `0x04` marks a BCPack chunk (`0x04`..=`0x1C`) and zlib is `0x20`.

use crate::swizzle::{self, Layout};
use crate::zlib;
use serde::{Deserialize, Serialize};
use vise_studio_api::{StudioError, StudioResult};

pub const CODEC_STORED: u32 = 0x00;
pub const CODEC_ZLIB: u32 = 0x20;
/// Lowest BCPack codec bit. Any codec with this bit set is BCPack (`0x04`..=`0x1C`).
pub const CODEC_BCPACK_FLAG: u32 = 0x04;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Rds5Chunk {
    pub index: u32,
    /// File offset of the compressed (or stored) bytes.
    pub file_offset: u64,
    pub compressed_size: u64,
    pub pad: u64,
    /// Virtual address of the unpacked bytes.
    pub virtual_offset: u64,
    pub logical_size: u64,
    /// `0x00` stored, `0x20` zlib, `0x04`..=`0x1C` BCPack.
    pub flags: u32,
}

impl Rds5Chunk {
    pub fn is_bcpack(&self) -> bool {
        self.flags & CODEC_BCPACK_FLAG != 0
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct EtpfTexture {
    pub key: u64,
    pub width: u32,
    pub height: u32,
    pub format: u32,
    pub mip_count: u32,
    pub depth: u32,
    pub dimension: u32,
    pub mode: u32,
    /// Virtual offset of the tiled payload (`None` when the descriptor has no page).
    pub data_offset: Option<u64>,
    /// Tiled allocation size in bytes for a known block format, otherwise 0.
    pub data_size: u64,
    pub record: [u8; 16],
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct TtpInspect {
    pub entry_count: u32,
    /// Virtual end of the pool (low 56 bits of the header size word).
    pub logical_end: u64,
    /// High byte of the header size word (bits 56..63).
    pub flags: u32,
    pub etpf_offset: u64,
    pub etpf_version: u32,
    pub record_bytes: u32,
    pub chunks: Vec<Rds5Chunk>,
    pub textures: Vec<EtpfTexture>,
}

fn u32_at(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(b[at..at + 4].try_into().unwrap())
}
fn u64_at(b: &[u8], at: usize) -> u64 {
    u64::from_le_bytes(b[at..at + 8].try_into().unwrap())
}

/// Decode one 16-byte ETPF descriptor the way `ttpf.py` `descriptor_fields` does.
pub fn descriptor_fields(desc: &[u8; 16]) -> (u32, u32, u32, u32, u32, u32, u32, Option<u64>) {
    let a = u32::from_le_bytes(desc[0..4].try_into().unwrap());
    let b = u32::from_le_bytes(desc[4..8].try_into().unwrap());
    let c = u32::from_le_bytes(desc[8..12].try_into().unwrap());
    let width = (a & 0x3FFF) + 1;
    let height = ((a >> 14) & 0x3FFF) + 1;
    let mips = (a >> 28) + (b & 7);
    let format = (b >> 3) & 0x7F;
    let depth = ((b >> 10) & 0x7FF) + 1;
    let dimension = (b >> 21) & 3;
    let mode = b >> 23;
    let pages = c & 0x1FFFFF;
    let base = if pages != 0 && pages != 0x1FFFFF {
        Some(pages as u64 * 4096)
    } else {
        None
    };
    (width, height, mips, format, depth, dimension, mode, base)
}

/// Split a mip count into `(base, extra)`.
///
/// The high nibble of dword 0 is the base count. The low 3 bits of dword 1
/// are extra levels and also `non_tail`: the game will not place an earlier
/// level in the shared tail. Counts that fit in the nibble (`1..=15`, every
/// legal 2D chain up to 16384²) keep `extra` at 0 so the tail starts where
/// the geometry says. Longer counts spill into `extra` (at most 7) so the
/// sum still round-trips instead of wrapping the nibble.
pub fn split_mip_count(mips: u32) -> (u32, u32) {
    let clamped = mips.min(22);
    if clamped <= 15 {
        (clamped, 0)
    } else {
        let extra = (clamped - 15).min(7);
        (clamped - extra, extra)
    }
}

pub fn pack_descriptor(width: u32, height: u32, mips: u32, format: u32, mode: u32, base_pages: u32) -> [u8; 16] {
    let (mip_high, mip_low) = split_mip_count(mips);
    let a = (width.saturating_sub(1) & 0x3FFF)
        | ((height.saturating_sub(1) & 0x3FFF) << 14)
        | ((mip_high & 0xF) << 28);
    let b = (mip_low & 7) | ((format & 0x7F) << 3) | (1u32 << 21) | (mode << 23);
    let c = base_pages & 0x1F_FFFF;
    let mut rec = [0u8; 16];
    rec[0..4].copy_from_slice(&a.to_le_bytes());
    rec[4..8].copy_from_slice(&b.to_le_bytes());
    rec[8..12].copy_from_slice(&c.to_le_bytes());
    rec
}

/// Low 3 bits of an ETPF descriptor: extra levels / `non_tail`.
pub fn descriptor_non_tail(desc: &[u8; 16]) -> u32 {
    u32::from_le_bytes(desc[4..8].try_into().unwrap()) & 7
}

#[test]
fn descriptor_round_trips_mip_counts() {
    for mips in 1..=15 {
        let record = pack_descriptor(16384, 256, mips, 71, 2, 1);
        assert_eq!(descriptor_fields(&record), (16384, 256, mips, 71, 1, 1, 2, Some(4096)));
        let a = u32::from_le_bytes(record[0..4].try_into().unwrap());
        let b = u32::from_le_bytes(record[4..8].try_into().unwrap());
        // 2K/4K chains (11..=13) must not spill into non_tail. non_tail = 7
        // pushes the tail past the real mip-0 boundary.
        assert_eq!(a >> 28, mips, "base nibble");
        assert_eq!(b & 7, 0, "non_tail");
    }
    for mips in 16..=22 {
        let record = pack_descriptor(4, 4, mips, 71, 0, 0);
        assert_eq!(descriptor_fields(&record).2, mips);
    }
    // 23 cannot be represented (15 + 7). The nibble saturates rather than wrapping to a small count.
    assert_eq!(descriptor_fields(&pack_descriptor(4, 4, 23, 71, 0, 0)).2, 22);
}

fn allocation_size(width: u32, height: u32, mips: u32, format: u32, mode: u32, non_tail: u32) -> u64 {
    let Some(element) = swizzle::element_bytes(format) else {
        return 0;
    };
    let block = if swizzle::is_block_format(format) { 4 } else { 1 };
    let tile = swizzle::tile_for_mode(mode);
    match swizzle::layout_with_non_tail(width, height, mips.max(1), element, block, tile, non_tail) {
        Ok(Layout { size, .. }) => size as u64,
        Err(_) => 0,
    }
}

/// Parse an RDS5/ETPF pool image. Does not decompress chunk payloads.
pub fn inspect_ttpf(bytes: &[u8]) -> StudioResult<TtpInspect> {
    if bytes.len() < 16 || &bytes[0..4] != b"RDS5" {
        return Err(StudioError::invalid_format("not an RDS5 texture pool"));
    }
    let entry_count = u32_at(bytes, 4);
    let size_word = u64_at(bytes, 8);
    let logical_end = size_word & 0x00FF_FFFF_FFFF_FFFF;
    let flags = (size_word >> 56) as u32;
    if !(3..=4_000_000).contains(&entry_count) {
        return Err(StudioError::invalid_format(format!("bad RDS5 chunk count {entry_count}")));
    }
    let table_end = 16usize + entry_count as usize * 8;
    if bytes.len() < table_end {
        return Err(StudioError::invalid_format("RDS5 chunk table past the end of the file"));
    }
    let mut rows = Vec::with_capacity(entry_count as usize);
    for i in 0..entry_count as usize {
        rows.push(u64_at(bytes, 16 + i * 8));
    }
    let mut chunks = Vec::with_capacity(entry_count as usize - 1);
    for i in 0..entry_count as usize - 1 {
        let word = rows[i];
        let next = rows[i + 1];
        let file_offset = (word & 0x3FF_FFFF) * 256;
        let file_end = (next & 0x3FF_FFFF) * 256;
        let virtual_offset = ((word >> 30) & 0x3F_FFFF) * 4096;
        let virtual_end = ((next >> 30) & 0x3F_FFFF) * 4096;
        let nibble = ((word >> 26) & 0xF) as u32;
        let flags = nibble << 2;
        let pad = word >> 52;
        if file_end < file_offset || virtual_end < virtual_offset || pad > file_end - file_offset {
            return Err(StudioError::invalid_format(format!("invalid chunk extent at {i}")));
        }
        chunks.push(Rds5Chunk {
            index: i as u32,
            file_offset,
            compressed_size: (file_end - file_offset) - pad,
            pad,
            virtual_offset,
            logical_size: virtual_end - virtual_offset,
            flags,
        });
    }
    let etpf_offset = (16u64 + entry_count as u64 * 8).div_ceil(0x100) * 0x100;
    if bytes.len() < etpf_offset as usize + 16 {
        return Err(StudioError::invalid_format("no ETPF texture index"));
    }
    let eh = &bytes[etpf_offset as usize..etpf_offset as usize + 16];
    if &eh[0..4] != b"ETPF" {
        return Err(StudioError::invalid_format("no ETPF texture index"));
    }
    let etpf_version = u32_at(eh, 4);
    let count = u32_at(eh, 8);
    let record_bytes = u32_at(eh, 12);
    if etpf_version != 634 {
        return Err(StudioError::invalid_format(format!("unsupported ETPF version {etpf_version}")));
    }
    if count == 0 || count > 1_000_000 {
        return Err(StudioError::invalid_format(format!("bad ETPF texture count {count}")));
    }
    let dir = etpf_offset as usize + 16;
    let dir_bytes = count as usize * 24;
    if bytes.len() < dir + dir_bytes {
        return Err(StudioError::invalid_format("truncated ETPF directory"));
    }
    let mut textures: Vec<EtpfTexture> = Vec::with_capacity(count as usize);
    for i in 0..count as usize {
        let mut record = [0u8; 16];
        record.copy_from_slice(&bytes[dir + i * 16..dir + i * 16 + 16]);
        let key = u64_at(bytes, dir + count as usize * 16 + i * 8);
        if i > 0 && key <= textures[i - 1].key {
            return Err(StudioError::invalid_format("ETPF keys are not sorted"));
        }
        let (width, height, mip_count, format, depth, dimension, mode, base) = descriptor_fields(&record);
        let non_tail = descriptor_non_tail(&record);
        let data_size = allocation_size(width, height, mip_count, format, mode, non_tail);
        textures.push(EtpfTexture {
            key,
            width,
            height,
            format,
            mip_count,
            depth,
            dimension,
            mode,
            data_offset: base,
            data_size,
            record,
        });
    }
    Ok(TtpInspect {
        entry_count,
        logical_end,
        flags,
        etpf_offset,
        etpf_version,
        record_bytes,
        chunks,
        textures,
    })
}

/// Decompress one chunk. BCPack (flag bit `0x04`) returns [`StudioErrorKind::UnsupportedCompression`](vise_studio_api::StudioErrorKind::UnsupportedCompression).
pub fn decompress_chunk(file: &[u8], chunk: &Rds5Chunk) -> StudioResult<Vec<u8>> {
    if chunk.is_bcpack() {
        return Err(StudioError::unsupported_compression(format!(
            "BCPack chunk codec 0x{:02X} (no BCPack decoder is enabled)",
            chunk.flags
        ))
        .with_offset(chunk.file_offset));
    }
    let start = chunk.file_offset as usize;
    let end = start + chunk.compressed_size as usize;
    if file.len() < end {
        return Err(StudioError::out_of_bounds("chunk extends past the end of the pool").with_offset(chunk.file_offset));
    }
    let raw = &file[start..end];
    match chunk.flags {
        CODEC_STORED => {
            if raw.len() as u64 != chunk.logical_size {
                return Err(StudioError::invalid_format("stored chunk size does not match its virtual size").with_offset(chunk.file_offset));
            }
            Ok(raw.to_vec())
        }
        CODEC_ZLIB => zlib::inflate_zlib(raw, chunk.logical_size as usize).map_err(|e| e.with_offset(chunk.file_offset)),
        other => Err(StudioError::unsupported_compression(format!("unsupported RDS5 chunk codec 0x{other:02X}")).with_offset(chunk.file_offset)),
    }
}

/// Copy the virtual range `[offset, offset+size)` out of decompressed chunks.
pub fn read_virtual(file: &[u8], inspect: &TtpInspect, offset: u64, size: u64) -> StudioResult<Vec<u8>> {
    if size > 64 << 20 {
        return Err(StudioError::invalid_argument("virtual read is larger than 64 MiB"));
    }
    let mut out = vec![0u8; size as usize];
    let end = offset + size;
    let mut covered = offset;
    for chunk in &inspect.chunks {
        let c_end = chunk.virtual_offset + chunk.logical_size;
        if c_end <= offset {
            continue;
        }
        if chunk.virtual_offset >= end {
            break;
        }
        if chunk.virtual_offset > covered {
            return Err(StudioError::invalid_format("gap in RDS5 virtual coverage").with_offset(chunk.virtual_offset));
        }
        let data = decompress_chunk(file, chunk)?;
        let src_from = covered.max(chunk.virtual_offset) - chunk.virtual_offset;
        let src_to = c_end.min(end) - chunk.virtual_offset;
        let dst_from = (covered.max(chunk.virtual_offset) - offset) as usize;
        let n = (src_to - src_from) as usize;
        out[dst_from..dst_from + n].copy_from_slice(&data[src_from as usize..src_from as usize + n]);
        covered = c_end.min(end);
        if covered == end {
            break;
        }
    }
    if covered != end {
        return Err(StudioError::invalid_format("incomplete RDS5 chunk coverage"));
    }
    Ok(out)
}

/// Build a chunk index word. `codec_flags` uses the `0x00` / `0x20` / `0x04` form.
pub fn pack_chunk_word(file_offset: u64, virtual_offset: u64, codec_flags: u32, pad: u64) -> u64 {
    let off_units = file_offset / 256;
    let va_pages = virtual_offset / 4096;
    let nibble = (codec_flags >> 2) as u64;
    off_units | (nibble << 26) | (va_pages << 30) | (pad << 52)
}
