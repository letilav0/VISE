//! DGTX v2 (`.dgtex`) files read by `plugins/vise-textures`.
//!
//! 512-byte header plus the tiled BC payload. `record` is the 16-byte ETPF template.
//! The page address inside that record is cleared on write, matching `dgtex.py`.

use crate::bc;
use crate::rds5;
use crate::swizzle;
use serde::{Deserialize, Serialize};
use vise_studio_api::{ImageRgba, StudioError, StudioResult};

pub const HEAD_BYTES: usize = 512;
pub const VERSION: u32 = 2;
pub const ACTION_REPLACE: u32 = 1;
pub const ACTION_ADD: u32 = 2;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct DgtexFile {
    pub action: u32,
    pub align: u32,
    pub key: u64,
    pub record: [u8; 16],
    pub pieces: Vec<u32>,
    pub pool_rel: String,
    pub data: Vec<u8>,
}

/// Convert a discovered pool path to the relative ASCII path used by the plugin.
pub fn normalize_pool_rel(pool_path: &str, game_dir: Option<&std::path::Path>) -> StudioResult<String> {
    let path = pool_path.replace('/', "\\");
    let lower = path.to_ascii_lowercase();
    let root = game_dir.and_then(|dir| dir.to_str()).map(|dir| {
        let dir = dir.replace('/', "\\").to_ascii_lowercase();
        let dir = dir.strip_prefix(r"\\?\").unwrap_or(&dir);
        format!("{}\\", dir.trim_end_matches('\\'))
    });
    // Canonical Windows paths may include a verbatim prefix.
    let path = path.strip_prefix(r"\\?\").unwrap_or(&path);
    let lower = lower.strip_prefix(r"\\?\").unwrap_or(&lower);
    let relative = if let Some(prefix) = root.filter(|root| lower.starts_with(root)) {
        &path[prefix.len()..]
    } else if let Some(at) = lower.find("\\data\\ttdb\\").or_else(|| lower.find("\\pack\\")) {
        &path[at + 1..]
    } else {
        &path
    };
    if path.split('\\').any(|part| part == "..") || !valid_pool_rel(relative) {
        return Err(StudioError::invalid_argument("bad pool path for .dgtex"));
    }
    Ok(relative.to_owned())
}

pub fn valid_pool_rel(rel: &str) -> bool {
    if rel.is_empty() || rel.len() > 300 || !rel.is_ascii() {
        return false;
    }
    let b = rel.as_bytes();
    if b[0] == b'\\' || b[0] == b'/' || b[b.len() - 1] == b'\\' || b[b.len() - 1] == b'/' {
        return false;
    }
    let mut start = 0usize;
    for i in 0..=rel.len() {
        if i == rel.len() || b[i] == b'\\' || b[i] == b'/' {
            let part = &rel[start..i];
            if part.is_empty() || part == ".." {
                return false;
            }
            start = i + 1;
            continue;
        }
        let c = b[i];
        if c < 0x20 || c >= 0x7F || c == b':' {
            return false;
        }
    }
    true
}

fn u16_at(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes(b[at..at + 2].try_into().unwrap())
}
fn u32_at(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(b[at..at + 4].try_into().unwrap())
}
fn u64_at(b: &[u8], at: usize) -> u64 {
    u64::from_le_bytes(b[at..at + 8].try_into().unwrap())
}

pub fn read_dgtex(bytes: &[u8]) -> StudioResult<DgtexFile> {
    if bytes.len() < HEAD_BYTES || &bytes[0..4] != b"DGTX" {
        return Err(StudioError::invalid_format("not a .dgtex file"));
    }
    let version = u32_at(bytes, 4);
    if version != VERSION {
        return Err(StudioError::invalid_format(format!(
            "unsupported .dgtex version {version}"
        )));
    }
    let action = u32_at(bytes, 8);
    if action != ACTION_REPLACE && action != ACTION_ADD {
        return Err(StudioError::invalid_format(format!("unknown texture action {action}")));
    }
    let align = u32_at(bytes, 12);
    if align != 4096 && align != 65536 {
        return Err(StudioError::invalid_format(format!("bad texture alignment {align}")));
    }
    let key = u64_at(bytes, 16);
    let mut record = [0u8; 16];
    record.copy_from_slice(&bytes[24..40]);
    let size = u32_at(bytes, 40) as usize;
    let piece_count = u32_at(bytes, 44);
    let pool_len = u16_at(bytes, 176) as usize;
    if piece_count == 0 || piece_count > 32 || pool_len == 0 || pool_len > 300 {
        return Err(StudioError::invalid_format("damaged header"));
    }
    if 48 + piece_count as usize * 4 > 176 || 178 + pool_len > HEAD_BYTES {
        return Err(StudioError::invalid_format("damaged header"));
    }
    let mut pieces = Vec::with_capacity(piece_count as usize);
    let mut sum = 0usize;
    for i in 0..piece_count as usize {
        let piece = u32_at(bytes, 48 + i * 4);
        if piece == 0 || piece % 4096 != 0 {
            return Err(StudioError::invalid_format("a data piece is not a whole number of 4 KiB pages"));
        }
        sum = sum.checked_add(piece as usize).ok_or_else(|| StudioError::invalid_format("damaged .dgtex data"))?;
        pieces.push(piece);
    }
    let pool_bytes = &bytes[178..178 + pool_len];
    let pool_rel = std::str::from_utf8(pool_bytes)
        .map_err(|_| StudioError::invalid_format("pool path is not ASCII"))?
        .to_string();
    if !valid_pool_rel(&pool_rel) {
        return Err(StudioError::invalid_format(format!("bad pool path '{pool_rel}'")));
    }
    if bytes.len() != HEAD_BYTES + size || sum != size {
        return Err(StudioError::invalid_format("damaged .dgtex data"));
    }
    Ok(DgtexFile {
        action,
        align,
        key,
        record,
        pieces,
        pool_rel,
        data: bytes[HEAD_BYTES..].to_vec(),
    })
}

pub fn write_dgtex(file: &DgtexFile) -> StudioResult<Vec<u8>> {
    if file.action != ACTION_REPLACE && file.action != ACTION_ADD {
        return Err(StudioError::invalid_argument("unknown texture action"));
    }
    if file.align != 4096 && file.align != 65536 {
        return Err(StudioError::invalid_argument("alignment must be 4096 or 65536"));
    }
    if file.record.len() != 16 || file.data.len() % 4096 != 0 || !(1..=32).contains(&file.pieces.len()) {
        return Err(StudioError::invalid_argument("bad .dgtex inputs"));
    }
    let sum: u64 = file.pieces.iter().map(|p| *p as u64).sum();
    if sum != file.data.len() as u64 || file.pieces.iter().any(|p| *p == 0 || p % 4096 != 0) {
        return Err(StudioError::invalid_argument("pieces must be 4 KiB multiples summing to the texture data"));
    }
    let rel = file.pool_rel.replace('/', "\\");
    if !valid_pool_rel(&rel) {
        return Err(StudioError::invalid_argument("bad pool path for .dgtex"));
    }
    let mut rec = file.record;
    let address = u32::from_le_bytes(rec[8..12].try_into().unwrap()) & !0x1F_FFFF;
    rec[8..12].copy_from_slice(&address.to_le_bytes());
    let data_len = u32::try_from(file.data.len()).map_err(|_| StudioError::invalid_argument("texture data exceeds 4 GiB"))?;
    let mut head = vec![0u8; HEAD_BYTES];
    head[0..4].copy_from_slice(b"DGTX");
    head[4..8].copy_from_slice(&VERSION.to_le_bytes());
    head[8..12].copy_from_slice(&file.action.to_le_bytes());
    head[12..16].copy_from_slice(&file.align.to_le_bytes());
    head[16..24].copy_from_slice(&file.key.to_le_bytes());
    head[24..40].copy_from_slice(&rec);
    head[40..44].copy_from_slice(&data_len.to_le_bytes());
    head[44..48].copy_from_slice(&(file.pieces.len() as u32).to_le_bytes());
    for (i, piece) in file.pieces.iter().enumerate() {
        head[48 + i * 4..52 + i * 4].copy_from_slice(&piece.to_le_bytes());
    }
    let rel_b = rel.as_bytes();
    head[176..178].copy_from_slice(&(rel_b.len() as u16).to_le_bytes());
    head[178..178 + rel_b.len()].copy_from_slice(rel_b);
    head.extend_from_slice(&file.data);
    Ok(head)
}

/// Detile mip 0 and decode it to straight RGBA8.
pub fn decode_dgtex_to_rgba(bytes: &[u8]) -> StudioResult<ImageRgba> {
    let file = read_dgtex(bytes)?;
    let (width, height, mips, format, _depth, _dim, mode, _) = rds5::descriptor_fields(&file.record);
    let element = swizzle::element_bytes(format).ok_or_else(|| {
        StudioError::invalid_argument(format!("unsupported texture format {format}"))
    })?;
    if !matches!(
        format,
        bc::BC1_UNORM
            | bc::BC1_UNORM_SRGB
            | bc::BC3_UNORM
            | bc::BC3_UNORM_SRGB
            | bc::BC4_UNORM
            | bc::BC4_SNORM
            | bc::BC5_UNORM
            | bc::BC5_SNORM
            | bc::BC7_UNORM
            | bc::BC7_UNORM_SRGB
    ) {
        return Err(StudioError::invalid_argument(format!("no RGBA decoder for format {format}")));
    }
    let tile = swizzle::tile_for_mode(mode);
    if file.align != tile {
        return Err(StudioError::invalid_format(format!(
            "dgtex align {} does not match descriptor tile mode {tile}",
            file.align
        )));
    }
    let chain = mips.max(1);
    let non_tail = rds5::descriptor_non_tail(&file.record);
    // Use the same chain the encoder wrote. Re-laying mip 0 as a 1-mip image
    // pulls a small base level out of the tail (or a large one into it).
    let layout = swizzle::layout_with_non_tail(width, height, chain, element, 4, tile, non_tail)?;
    if file.data.len() < layout.size {
        return Err(StudioError::out_of_bounds("truncated texture mip chain"));
    }
    let linear = swizzle::detile_mip(&layout, 0, &file.data)?;
    let mut image = bc::decode_bc_to_rgba(format, width, height, &linear, &file.pool_rel)?;
    image.mip_count = mips.max(1);
    Ok(image)
}

/// Encode an RGBA8 image as a single-mip tiled `.dgtex` (64 KiB tiles when `mode` selects them).
pub fn rgba_to_dgtex(
    rgba: &[u8],
    width: u32,
    height: u32,
    format: u32,
    action: u32,
    key: u64,
    pool_rel: &str,
    mode: u32,
) -> StudioResult<Vec<u8>> {
    rgba_to_dgtex_with_mips(rgba, width, height, format, action, key, pool_rel, mode, 1)
}

/// Encode successive box-filtered levels from the uncompressed source.
pub fn rgba_to_dgtex_with_mips(
    rgba: &[u8],
    width: u32,
    height: u32,
    format: u32,
    action: u32,
    key: u64,
    pool_rel: &str,
    mode: u32,
    mips: u32,
) -> StudioResult<Vec<u8>> {
    if width.max(height) > 16384 || mode > 511 || mips > width.max(height).checked_ilog2().unwrap_or(0) + 1 {
        return Err(StudioError::invalid_argument("invalid texture dimensions, mode or mip count"));
    }
    let pool_rel = normalize_pool_rel(pool_rel, None)?;
    let element = swizzle::element_bytes(format).ok_or_else(|| StudioError::invalid_argument("unsupported texture format"))?;
    let tile = swizzle::tile_for_mode(mode);
    let layout = swizzle::layout(width, height, mips, element, 4, tile)?;
    if layout.size > 32 << 20 {
        return Err(StudioError::invalid_argument("texture needs more than 32 pieces"));
    }
    let mut levels = vec![bc::encode_rgba(format, rgba, width, height)?];
    let mut pixels = std::borrow::Cow::Borrowed(rgba);
    let (mut w, mut h) = (width, height);
    for level in &layout.levels[1..] {
        let (nw, nh) = ((w / 2).max(1), (h / 2).max(1));
        let mut next = Vec::with_capacity((nw * nh * 4) as usize);
        for y in 0..nh {
            for x in 0..nw {
                let mut sum = [0u32; 4];
                let mut count = 0;
                for sy in y * h / nh..(y + 1) * h / nh {
                    for sx in x * w / nw..(x + 1) * w / nw {
                        let at = ((sy * w + sx) * 4) as usize;
                        for c in 0..4 {
                            sum[c] += pixels[at + c] as u32;
                        }
                        count += 1;
                    }
                }
                next.extend(sum.map(|v| ((v + count / 2) / count) as u8));
            }
        }
        pixels = std::borrow::Cow::Owned(next);
        (w, h) = (nw, nh);
        let mut blocks = bc::encode_rgba(format, &pixels, w, h)?;
        // Layout rounds the base block grid up before halving for odd sizes.
        let stride = level.across as usize * element;
        if w.div_ceil(4) < level.across {
            let mut padded = Vec::new();
            for row in blocks.chunks_exact(w.div_ceil(4) as usize * element) {
                padded.extend_from_slice(row);
                padded.extend_from_slice(&row[row.len() - element..]);
            }
            blocks = padded;
        }
        if h.div_ceil(4) < level.down {
            blocks.extend_from_within(blocks.len() - stride..);
        }
        levels.push(blocks);
    }
    let tiled = swizzle::tile_chain(&layout, &levels)?;
    if tiled.len() % 4096 != 0 {
        return Err(StudioError::invalid_argument("tiled payload is not a multiple of 4 KiB"));
    }
    let mut pieces = Vec::new();
    let mut left = tiled.len();
    while left > 0 {
        let take = left.min(1 << 20);
        let take = take - take % 4096;
        let take = if take == 0 { left } else { take.min(left) };
        pieces.push(take as u32);
        left -= take;
    }
    if pieces.len() > 32 {
        return Err(StudioError::invalid_argument("texture needs more than 32 pieces"));
    }
    let record = rds5::pack_descriptor(width, height, mips, format, mode, 0);
    write_dgtex(&DgtexFile {
        action,
        align: tile,
        key,
        record,
        pieces,
        pool_rel,
        data: tiled,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn normalize_windows_pools_and_reject_invalid_paths() {
        let rel = r"data\ttdb\ui\ttdb_ui.ttpf";
        assert_eq!(normalize_pool_rel(r"F:\gta6\build\data\ttdb\ui\ttdb_ui.ttpf", None).unwrap(), rel);
        assert_eq!(normalize_pool_rel("data/ttdb/ui/ttdb_ui.ttpf", None).unwrap(), rel);
        assert_eq!(normalize_pool_rel("F:/gta6/custom/a.ttpf", Some(std::path::Path::new(r"f:\GTA6"))).unwrap(), r"custom\a.ttpf");
        assert_eq!(normalize_pool_rel("C:/game/pack/a.ttpf", None).unwrap(), r"pack\a.ttpf");
        for path in ["../pack/a.ttpf", "pack/../a.ttpf", "pack/a:bad", "F:/unknown/a.ttpf", ""] {
            assert!(normalize_pool_rel(path, None).is_err());
        }
    }

    #[test]
    fn packed_mips_preserve_base_and_filter_the_tail() {
        for (size, mode) in [(256u32, 0), (128, 2), (16, 0)] {
            let rgba: Vec<u8> = (0..size * size)
                .flat_map(|i| {
                    let value = if (i % size + i / size) % 2 == 0 { 0 } else { 255 };
                    [value, value, value, 255]
                })
                .collect();
            let mips = size.ilog2() + 1;
            let bytes = rgba_to_dgtex_with_mips(
                &rgba, size, size, bc::BC1_UNORM, ACTION_REPLACE, 42, "pack/a.ttpf", mode, mips,
            ).unwrap();
            let image = decode_dgtex_to_rgba(&bytes).unwrap();
            assert_eq!(image.mip_count, mips);
            assert_eq!(image.rgba, rgba);

            let file = read_dgtex(&bytes).unwrap();
            let layout = swizzle::layout(size, size, mips, 8, 4, file.align).unwrap();
            let tile = swizzle::detile_blocks(
                &file.data, layout.tile_across, layout.tile_down, 8, 1, file.align,
            ).unwrap();
            let last = layout.levels.last().unwrap();
            let at = ((last.tile_y * layout.tile_across + last.tile_x) * 8) as usize;
            let pixel = bc::decode_bc1_block(tile[at..at + 8].try_into().unwrap())[0];
            assert!(pixel[..3].iter().all(|&v| (123..=133).contains(&v)));
        }
    }
}
