//! Gfx10 4 KiB / 64 KiB micro-tile swizzle.
//!
//! Patterns and mip placement follow `scripts/stream-texture/ttpf.py` and the
//! mip0 detile in `core/src/game_backdrop.cpp` / `plugins/vise-menu/src/ttpf.cpp`
//! (Mesa addrlib element patterns). `detile_blocks` / `tile_blocks` cover one
//! mip-0 image of block texels (BC blocks are 4×4 texels, element 8 or 16).

use vise_studio_api::{StudioError, StudioResult};

/// 4 KiB patterns indexed by `element.ilog2()` (bytes per micro element).
const PATTERNS_4K: [&[i8]; 5] = [
    &[1, 2, 3, 4, -1, -2, -3, -4, -5, 5, -6, 6],
    &[0, 1, 2, 3, -1, -2, -3, 4, -4, 5, -5, 6],
    &[0, 0, 1, 2, -1, -2, -3, 3, -4, 4, -5, 5],
    &[0, 0, 0, 1, -1, -2, 2, 3, -3, 4, -4, 5],
    &[0, 0, 0, 0, -1, -2, 1, 2, -3, 3, -4, 4],
];

/// 64 KiB patterns indexed by `element.ilog2()`.
const PATTERNS_64K: [&[i8]; 5] = [
    &[1, 2, 3, -2, -1, -3, 4, -4, -5, 5, -6, 6, -7, 7, -8, 8],
    &[0, 1, 2, 3, -1, -2, -3, 4, -4, 5, -5, 6, -6, 7, -7, 8],
    &[0, 0, 1, 2, -1, -2, 3, -3, -4, 4, -5, 5, -6, 6, -7, 7],
    &[0, 0, 0, 1, -1, 2, 3, -2, -3, 4, -4, 5, -5, 6, -6, 7],
    &[0, 0, 0, 0, 1, -1, 2, -2, -3, 3, -4, 4, -5, 5, -6, 6],
];

const TAIL_GRID: [(u32, u32); 5] = [(16, 16), (16, 8), (8, 8), (8, 4), (4, 4)];

#[derive(Clone, Debug)]
pub struct Level {
    pub across: u32,
    pub down: u32,
    pub stored_across: u32,
    pub tile_x: u32,
    pub tile_y: u32,
    pub offset: usize,
    pub region: usize,
    pub tail: bool,
}

#[derive(Clone, Debug)]
pub struct Layout {
    pub tile: u32,
    pub element: usize,
    pub tile_across: u32,
    pub tile_down: u32,
    pub levels: Vec<Level>,
    pub tail: usize,
    pub size: usize,
}

fn part(pattern: &[i8], v: u32, from_x: bool) -> usize {
    let mut acc = 0usize;
    for (bit, &shift) in pattern.iter().enumerate() {
        if from_x && shift > 0 {
            acc |= (((v >> (shift as u32 - 1)) & 1) as usize) << bit;
        } else if !from_x && shift < 0 {
            acc |= (((v >> (-shift as u32 - 1)) & 1) as usize) << bit;
        }
    }
    acc
}

fn pattern(tile: u32, element: usize) -> &'static [i8] {
    let idx = element.trailing_zeros() as usize;
    if tile == 4096 {
        PATTERNS_4K[idx]
    } else {
        PATTERNS_64K[idx]
    }
}

/// Mip chain placement for one 2D texture. `width` / `height` are in texels.
/// Block-compressed formats pass `block` = 4; uncompressed pass 1.
///
/// `non_tail` is 0, so a single small mip may live in the shared tail.
/// That matches GTA's layout builder: skipping the tail reads unrelated bytes.
pub fn layout(width: u32, height: u32, mips: u32, element: usize, block: u32, tile: u32) -> StudioResult<Layout> {
    layout_with_non_tail(width, height, mips, element, block, tile, 0)
}

/// Same as [`layout`], but the tail cannot start before level `non_tail`.
pub fn layout_with_non_tail(
    width: u32,
    height: u32,
    mips: u32,
    element: usize,
    block: u32,
    tile: u32,
    non_tail: u32,
) -> StudioResult<Layout> {
    if tile != 4096 && tile != 65536 {
        return Err(StudioError::invalid_argument(format!("unsupported tile size {tile}")));
    }
    if !element.is_power_of_two() || element == 0 || element > 16 {
        return Err(StudioError::invalid_argument("element size must be 1, 2, 4, 8 or 16"));
    }
    if mips == 0 || mips > 16 {
        return Err(StudioError::invalid_argument("mip count must be 1..=16"));
    }
    if non_tail > mips {
        return Err(StudioError::invalid_argument("non-tail mip count exceeds the chain"));
    }
    if width == 0 || height == 0 || width > 16384 || height > 16384 || block == 0 {
        return Err(StudioError::invalid_argument("texture dimensions must be 1..=16384"));
    }
    let log = element.trailing_zeros();
    let across = width.div_ceil(block);
    let down = height.div_ceil(block);
    let (half_bits, max_tail) = if tile == 4096 { (6u32, 8u32) } else { (8u32, 12u32) };
    let tile_across = 1u32 << (half_bits - log / 2);
    let tile_down = 1u32 << (half_bits - (log + 1) / 2);
    let size_of = |level: u32| -> (u32, u32) {
        (
            ((across + (1 << level) - 1) >> level).max(1),
            ((down + (1 << level) - 1) >> level).max(1),
        )
    };
    let mut levels = Vec::new();
    let mut tail = mips as usize;
    for i in 0..mips {
        let (w, h) = size_of(i);
        let ww = w.max(1);
        let hh = h.max(1);
        // A 1-mip texture can sit entirely in the tail (non_tail == 0).
        // Levels below `non_tail` stay full tiles so mip 0 is not read out of the tail.
        if i >= non_tail && ww <= tile_across / 2 && hh <= tile_down && mips - i <= max_tail {
            tail = i as usize;
            break;
        }
        let stored_across = ww.div_ceil(tile_across) * tile_across;
        let stored_down = hh.div_ceil(tile_down) * tile_down;
        let region = stored_across as usize * stored_down as usize * element;
        levels.push(Level {
            across: ww,
            down: hh,
            stored_across,
            tile_x: 0,
            tile_y: 0,
            offset: 0,
            region,
            tail: false,
        });
    }
    let mut offset = if tail < mips as usize { tile as usize } else { 0 };
    for level in levels.iter_mut().rev() {
        level.offset = offset;
        offset += level.region;
    }
    let grid = TAIL_GRID[log as usize];
    for i in tail..mips as usize {
        let entry = max_tail as usize - 1 - (i - tail);
        let place = if entry > 6 { 16usize << entry } else { entry << 8 };
        let mut x = 0u32;
        let mut y = 0u32;
        for bit in 0..6 {
            x |= (((place >> (9 + 2 * bit)) & 1) as u32) << bit;
            y |= (((place >> (8 + 2 * bit)) & 1) as u32) << bit;
        }
        let (w, h) = size_of(i as u32);
        levels.push(Level {
            across: w.max(1),
            down: h.max(1),
            stored_across: tile_across,
            tile_x: x * grid.0,
            tile_y: y * grid.1,
            offset: 0,
            region: tile as usize,
            tail: true,
        });
    }
    Ok(Layout {
        tile,
        element,
        tile_across,
        tile_down,
        levels,
        tail,
        size: offset,
    })
}

fn tile_level(layout: &Layout, level_index: usize, data: &[u8], out: &mut [u8], tail_buf: &mut Option<Vec<u8>>) -> StudioResult<()> {
    let level = &layout.levels[level_index];
    let element = layout.element;
    let expect = level.across as usize * level.down as usize * element;
    if data.len() != expect {
        return Err(StudioError::invalid_argument(format!(
            "level {level_index}: expected {expect} bytes, got {}",
            data.len()
        )));
    }
    let pat = pattern(layout.tile, element);
    let tiles_across = level.stored_across / layout.tile_across;
    let xparts: Vec<usize> = (0..level.across).map(|x| part(pat, x + level.tile_x, true)).collect();
    let mut src = 0usize;
    if level.tail {
        let buf = tail_buf.as_mut().ok_or_else(|| StudioError::invalid_argument("missing tail tile"))?;
        for y in 0..level.down {
            let ypart = part(pat, y + level.tile_y, false);
            for x in 0..level.across {
                let at = xparts[x as usize] | ypart;
                let end = at.checked_add(element).ok_or_else(|| StudioError::out_of_bounds("tail swizzle overflow"))?;
                if end > buf.len() || src + element > data.len() {
                    return Err(StudioError::out_of_bounds("tail swizzle writes past the tile"));
                }
                buf[at..end].copy_from_slice(&data[src..src + element]);
                src += element;
            }
        }
        return Ok(());
    }
    for y in 0..level.down {
        let row = (y / layout.tile_down) * tiles_across;
        let ypart = part(pat, y, false);
        for x in 0..level.across {
            let tile_index = row + x / layout.tile_across;
            let at = level.offset + tile_index as usize * layout.tile as usize + (xparts[x as usize] | ypart);
            let end = at.checked_add(element).ok_or_else(|| StudioError::out_of_bounds("mip swizzle overflow"))?;
            if end > out.len() || src + element > data.len() {
                return Err(StudioError::out_of_bounds("tiled mip writes past the allocation"));
            }
            out[at..end].copy_from_slice(&data[src..src + element]);
            src += element;
        }
    }
    Ok(())
}

/// Tile every mip (largest first, linear element rows) into one allocation.
pub fn tile_chain(layout: &Layout, levels: &[Vec<u8>]) -> StudioResult<Vec<u8>> {
    if levels.len() != layout.levels.len() {
        return Err(StudioError::invalid_argument(format!(
            "expected {} mip levels, got {}",
            layout.levels.len(),
            levels.len()
        )));
    }
    let mut out = vec![0u8; layout.size];
    let mut tail_buf = if layout.tail < layout.levels.len() {
        Some(vec![0u8; layout.tile as usize])
    } else {
        None
    };
    for (i, data) in levels.iter().enumerate() {
        tile_level(layout, i, data, &mut out, &mut tail_buf)?;
    }
    if let Some(buf) = tail_buf {
        let n = layout.tile as usize;
        out[..n].copy_from_slice(&buf);
    }
    Ok(out)
}

/// Detile one level of a chain. Level 0 is mip 0, whether it owns a tile or a tail slot.
pub fn detile_mip(layout: &Layout, level_index: usize, tiled: &[u8]) -> StudioResult<Vec<u8>> {
    if level_index >= layout.levels.len() {
        return Err(StudioError::out_of_bounds("mip index past the chain"));
    }
    detile_level(layout, level_index, tiled)
}

fn detile_level(layout: &Layout, level_index: usize, tiled: &[u8]) -> StudioResult<Vec<u8>> {
    let level = &layout.levels[level_index];
    let element = layout.element;
    let mut linear = vec![0u8; level.across as usize * level.down as usize * element];
    let pat = pattern(layout.tile, element);
    let tiles_across = level.stored_across / layout.tile_across;
    let xparts: Vec<usize> = (0..level.across).map(|x| part(pat, x + level.tile_x, true)).collect();
    let mut dst = 0usize;
    let src_base: &[u8] = if level.tail { &tiled[..layout.tile as usize] } else { tiled };
    let base_off = if level.tail { 0 } else { level.offset };
    for y in 0..level.down {
        let ypart = part(pat, y + level.tile_y, false);
        let row = if level.tail { 0 } else { (y / layout.tile_down) * tiles_across };
        for x in 0..level.across {
            let at = if level.tail {
                xparts[x as usize] | ypart
            } else {
                base_off + (row + x / layout.tile_across) as usize * layout.tile as usize + (xparts[x as usize] | ypart)
            };
            if at + element > src_base.len() && !level.tail {
                return Err(StudioError::out_of_bounds("tiled allocation is shorter than the mip"));
            }
            let from = if level.tail { src_base } else { tiled };
            if at + element > from.len() {
                return Err(StudioError::out_of_bounds("tiled allocation is shorter than the mip"));
            }
            linear[dst..dst + element].copy_from_slice(&from[at..at + element]);
            dst += element;
        }
    }
    Ok(linear)
}

/// Detile mip 0 of a Gfx10 allocation. `width` and `height` are texels.
/// `element` is the micro-block size (8 for BC1/BC4, 16 for BC3/BC5/BC7).
/// `block` is 4 for BCn and 1 for uncompressed.
pub fn detile_blocks(tiled: &[u8], width: u32, height: u32, element: usize, block: u32, tile: u32) -> StudioResult<Vec<u8>> {
    let lay = layout(width, height, 1, element, block, tile)?;
    if tiled.len() < lay.size {
        return Err(StudioError::out_of_bounds(format!(
            "tiled buffer is {} bytes, mip chain needs {}",
            tiled.len(),
            lay.size
        )));
    }
    detile_level(&lay, 0, tiled)
}

/// Tile a linear mip-0 element grid into a Gfx10 allocation (no smaller mips).
pub fn tile_blocks(linear: &[u8], width: u32, height: u32, element: usize, block: u32, tile: u32) -> StudioResult<Vec<u8>> {
    let lay = layout(width, height, 1, element, block, tile)?;
    tile_chain(&lay, &[linear.to_vec()])
}

/// Bytes of one BCn block for a DXGI format used by VISE pools. `None` if unknown.
pub fn element_bytes(format: u32) -> Option<usize> {
    Some(match format {
        71 | 72 | 80 | 81 => 8,
        77 | 78 | 83 | 84 | 95 | 96 | 98 | 99 => 16,
        _ => return None,
    })
}

pub fn is_block_format(format: u32) -> bool {
    (70..85).contains(&format) || matches!(format, 95 | 96 | 98 | 99)
}

/// GTA tile size for a descriptor mode (`dword1 >> 23`).
///
/// The 4-bit tile mode is `(mode >> 1) & 0xF`. Nibble 0 is 64 KiB (descriptor
/// mode 0). Nibble 1 is 4 KiB, stored as descriptor mode 2 because bit 0 of
/// `mode` is not the tile-size bit. Any other non-zero nibble is also 4 KiB.
pub fn tile_for_mode(mode: u32) -> u32 {
    if ((mode >> 1) & 0xF) == 0 { 65536 } else { 4096 }
}
