//! File-backed RDS5/ETPF pool. Open reads the header, chunk table and texture
//! index only. Payload bytes are seeked when a texture is decoded.

use crate::bcpack::bc1::{QuadTable, Window};
use crate::bcpack::format::Mode;
use crate::bcpack::pixels::{blocks_to_rgba, mode_from_dxgi};
use crate::bcpack::texture::TextureDecoder;
use crate::bcpack::ttpf::{self, Store, Texture};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

#[derive(Debug, thiserror::Error)]
pub enum TtpfError {
    #[error("{0}")]
    Message(String),
    #[error(transparent)]
    Io(#[from] std::io::Error),
}

#[derive(Debug, Clone)]
pub struct TtpfPoolInfo {
    pub path: String,
    pub file_size: u64,
    pub magic: String,
    pub version: u32,
    pub platform: char,
    pub chunk_count: usize,
    pub texture_count: usize,
    pub etpf_offset: u64,
}

#[derive(Debug, Clone)]
pub struct TtpfTextureEntry {
    pub index: usize,
    pub key: u64,
    pub key_hex: String,
    pub width: u32,
    pub height: u32,
    pub mip_count: u8,
    pub dxgi_format: u32,
    pub format_name: String,
    pub virtual_offset: u64,
    pub byte_size: u64,
}

#[derive(Debug, Clone)]
pub struct DecodedRgba {
    pub width: u32,
    pub height: u32,
    pub mip_level: u8,
    pub format_name: String,
    pub rgba: Vec<u8>,
}

pub struct TtpfPool {
    path: PathBuf,
    file_size: u64,
    version: u32,
    platform: char,
    store: Store,
    textures: Vec<Texture>,
}

fn tables() -> &'static (Window, QuadTable) {
    static TABLES: OnceLock<(Window, QuadTable)> = OnceLock::new();
    TABLES.get_or_init(|| (Window::default_table(), QuadTable::default_table()))
}

fn dxgi_name(format: u32) -> String {
    let name = match format {
        70 => "BC1_TYPELESS",
        71 => "BC1_UNORM",
        72 => "BC1_UNORM_SRGB",
        73 => "BC2_TYPELESS",
        74 => "BC2_UNORM",
        75 => "BC2_UNORM_SRGB",
        76 => "BC3_TYPELESS",
        77 => "BC3_UNORM",
        78 => "BC3_UNORM_SRGB",
        79 => "BC4_TYPELESS",
        80 => "BC4_UNORM",
        81 => "BC4_SNORM",
        82 => "BC5_TYPELESS",
        83 => "BC5_UNORM",
        84 => "BC5_SNORM",
        94 => "BC6H_TYPELESS",
        95 => "BC6H_UF16",
        96 => "BC6H_SF16",
        97 => "BC7_TYPELESS",
        98 => "BC7_UNORM",
        99 => "BC7_UNORM_SRGB",
        _ => return format!("DXGI_{format}"),
    };
    name.to_string()
}

fn err(msg: impl Into<String>) -> TtpfError {
    TtpfError::Message(msg.into())
}

impl TtpfPool {
    /// Open a `.ttpf` pool. Reads the RDS5 header, chunk table and ETPF index.
    pub fn open(path: &Path) -> Result<Self, TtpfError> {
        let file_size = std::fs::metadata(path)?.len();
        let store = Store::open(path)?;
        let textures = store.textures()?;
        let (version, platform) = {
            use std::io::{Read, Seek, SeekFrom};
            let mut head = std::fs::File::open(path)?;
            let mut buf = [0u8; 4];
            head.seek(SeekFrom::Start(store.etpf_off + 4))?;
            head.read_exact(&mut buf)?;
            let version = u32::from_le_bytes(buf);
            head.seek(SeekFrom::Start(15))?;
            head.read_exact(&mut buf[..1])?;
            let platform = if buf[0].is_ascii_graphic() { buf[0] as char } else { 'x' };
            (version, platform)
        };
        Ok(Self {
            path: path.to_path_buf(),
            file_size,
            version,
            platform,
            store,
            textures,
        })
    }

    pub fn info(&self) -> TtpfPoolInfo {
        TtpfPoolInfo {
            path: self.path.display().to_string(),
            file_size: self.file_size,
            magic: "RDS5".into(),
            version: self.version,
            platform: self.platform,
            chunk_count: self.store.chunks.len(),
            texture_count: self.textures.len(),
            etpf_offset: self.store.etpf_off,
        }
    }

    /// Unique sorted DXGI format labels present in this pool (no mip-chain calculation).
    pub fn format_names(&self) -> Vec<String> {
        let mut seen = std::collections::BTreeSet::new();
        for tex in &self.textures {
            seen.insert(dxgi_name(tex.dxgi));
        }
        seen.into_iter().collect()
    }

    pub fn list_entries(
        &self,
        offset: usize,
        limit: usize,
        query: Option<&str>,
        format_filter: Option<&str>,
    ) -> (usize, Vec<TtpfTextureEntry>) {
        let q = query.unwrap_or("").trim().to_ascii_lowercase();
        let fmt = format_filter.unwrap_or("").trim().to_ascii_lowercase();
        let mut matched = Vec::new();
        for (index, tex) in self.textures.iter().enumerate() {
            let name = dxgi_name(tex.dxgi);
            if !fmt.is_empty() && !name.to_ascii_lowercase().contains(&fmt) {
                continue;
            }
            let key_hex = format!("{index_key:016X}", index_key = tex.hash);
            if !q.is_empty()
                && !key_hex.to_ascii_lowercase().contains(&q)
                && !tex.hash.to_string().contains(&q)
                && !name.to_ascii_lowercase().contains(&q)
            {
                continue;
            }
            matched.push(self.entry(index, tex, name, key_hex));
        }
        let total = matched.len();
        let page = if offset >= matched.len() {
            Vec::new()
        } else {
            matched.into_iter().skip(offset).take(limit).collect()
        };
        (total, page)
    }

    fn entry(&self, index: usize, tex: &Texture, format_name: String, key_hex: String) -> TtpfTextureEntry {
        TtpfTextureEntry {
            index,
            key: tex.hash,
            key_hex,
            width: tex.width,
            height: tex.height,
            mip_count: tex.mips.min(255) as u8,
            dxgi_format: tex.dxgi,
            format_name,
            virtual_offset: tex.vstart,
            byte_size: allocation_bytes(tex),
        }
    }

    pub fn find_by_key(&self, key: u64) -> Option<usize> {
        self.textures
            .binary_search_by_key(&key, |t| t.hash)
            .ok()
            .or_else(|| self.textures.iter().position(|t| t.hash == key))
    }

    /// Codec byte of the chunk that holds the start of this texture (`0x00`, `0x20`, `0x04`..).
    pub fn storage_codec(&self, index: usize) -> Result<u8, TtpfError> {
        let tex = self.textures.get(index).ok_or_else(|| err("texture index out of range"))?;
        let spans = self.store.locate(tex.vstart, tex.vstart.saturating_add(1).min(self.store.vsize.max(tex.vstart + 1)))?;
        let (ci, _, _) = spans.first().copied().ok_or_else(|| err("texture has no chunk"))?;
        Ok(self.store.chunks[ci].codec)
    }

    pub fn decode_rgba(
        &self,
        index: usize,
        mip_level: Option<u8>,
        max_dim: Option<u32>,
    ) -> Result<DecodedRgba, TtpfError> {
        let tex = self.textures.get(index).ok_or_else(|| err("texture index out of range"))?;
        let (mode, signed) = mode_from_dxgi(tex.dxgi).ok_or_else(|| err(format!("unsupported DXGI format {}", tex.dxgi)))?;
        let cube = tex.is_cube();
        let tile_mode = if cube { 1 } else { tex.tile_mode };
        let (levels, _) = ttp_chain(mode, tile_mode, tex).ok_or_else(|| err("unsupported mip layout"))?;
        let mip = pick_mip(&levels, mip_level, max_dim);
        let (window, quads) = tables();
        let mut decoder = TextureDecoder::new(&self.store, window, quads);
        let level = decoder
            .subresource(tex, mip as u32, 0)
            .map_err(|e| err(e.to_string()))?;
        let mut rgba = blocks_to_rgba(mode, signed, &level.blocks, level.bw, level.bh, level.width as usize, level.height as usize)
            .map_err(|e| err(e.to_string()))?;
        let (mut width, mut height) = (level.width, level.height);
        if let Some(max_dim) = max_dim {
            if mip_level.is_none() {
                let fitted = downsample(&rgba, width, height, max_dim);
                rgba = fitted.0;
                width = fitted.1;
                height = fitted.2;
            }
        }
        Ok(DecodedRgba {
            width,
            height,
            mip_level: mip as u8,
            format_name: dxgi_name(tex.dxgi),
            rgba,
        })
    }
}

fn ttp_chain(mode: Mode, tile_mode: u32, tex: &Texture) -> Option<(Vec<ttpf::Place>, u64)> {
    ttpf::mip_chain_with_non_tail(mode, tile_mode, tex.width, tex.height, tex.mips, tex.non_tail)
}

fn allocation_bytes(tex: &Texture) -> u64 {
    let Some((mode, _)) = mode_from_dxgi(tex.dxgi) else {
        return 0;
    };
    let cube = tex.is_cube();
    let tile_mode = if cube { 1 } else { tex.tile_mode };
    let Some((_, stride)) = ttp_chain(mode, tile_mode, tex) else {
        return 0;
    };
    stride.saturating_mul(tex.array_size as u64)
}

fn pick_mip(levels: &[ttpf::Place], mip_level: Option<u8>, max_dim: Option<u32>) -> usize {
    if levels.is_empty() {
        return 0;
    }
    if let Some(m) = mip_level {
        return (m as usize).min(levels.len() - 1);
    }
    let Some(max_dim) = max_dim else {
        return 0;
    };
    let mut best = None;
    for (i, place) in levels.iter().enumerate() {
        if place.w >= max_dim && place.h >= max_dim {
            best = Some(i);
        }
    }
    if let Some(i) = best {
        return i;
    }
    let mut nearest = 0usize;
    let mut score = u32::MAX;
    for (i, place) in levels.iter().enumerate() {
        let d = place.w.abs_diff(max_dim) + place.h.abs_diff(max_dim);
        if d < score {
            score = d;
            nearest = i;
        }
    }
    nearest
}

fn downsample(rgba: &[u8], width: u32, height: u32, max_dim: u32) -> (Vec<u8>, u32, u32) {
    let long = width.max(height).max(1);
    if long <= max_dim || width == 0 || height == 0 {
        return (rgba.to_vec(), width, height);
    }
    let nw = ((width as u64 * max_dim as u64) / long as u64).max(1) as u32;
    let nh = ((height as u64 * max_dim as u64) / long as u64).max(1) as u32;
    let mut out = vec![0u8; (nw * nh * 4) as usize];
    for y in 0..nh {
        let y0 = (y as u64 * height as u64) / nh as u64;
        let y1 = (((y as u64 + 1) * height as u64) / nh as u64).max(y0 + 1).min(height as u64);
        for x in 0..nw {
            let x0 = (x as u64 * width as u64) / nw as u64;
            let x1 = (((x as u64 + 1) * width as u64) / nw as u64).max(x0 + 1).min(width as u64);
            let mut acc = [0u64; 4];
            let mut n = 0u64;
            for yy in y0..y1 {
                for xx in x0..x1 {
                    let i = ((yy * width as u64 + xx) * 4) as usize;
                    for c in 0..4 {
                        acc[c] += rgba[i + c] as u64;
                    }
                    n += 1;
                }
            }
            let o = ((y * nw + x) * 4) as usize;
            for c in 0..4 {
                out[o + c] = (acc[c] / n.max(1)) as u8;
            }
        }
    }
    (out, nw, nh)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Instant;

    fn variance_ok(rgba: &[u8]) -> bool {
        if rgba.len() < 16 || rgba.iter().all(|&b| b == 0) {
            return false;
        }
        let mut min = [255u8; 3];
        let mut max = [0u8; 3];
        for px in rgba.chunks_exact(4) {
            for c in 0..3 {
                min[c] = min[c].min(px[c]);
                max[c] = max[c].max(px[c]);
            }
        }
        (0..3).any(|c| max[c] > min[c].saturating_add(4))
    }

    fn sample(pool: &TtpfPool, index: usize, max_dim: Option<u32>) {
        let started = Instant::now();
        let image = pool.decode_rgba(index, None, max_dim).unwrap();
        let ms = started.elapsed().as_secs_f64() * 1000.0;
        let codec = pool.storage_codec(index).unwrap_or(0);
        eprintln!(
            "  [{index}] {} {}x{} mip {} fmt {} codec 0x{codec:02X} bytes {} in {ms:.2} ms",
            pool.textures[index].hash,
            image.width,
            image.height,
            image.mip_level,
            image.format_name,
            image.rgba.len()
        );
        assert_eq!(image.rgba.len(), image.width as usize * image.height as usize * 4);
        assert!(variance_ok(&image.rgba), "blank image at {index}");
    }

    #[test]
    fn real_ui_and_props_pools() {
        let ui = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK\data\ttdb\ui\ttdb_ui.ttpf");
        let props = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK\data\ttdb\props\ttdb_props_2_3.ttpf");
        if !ui.exists() || !props.exists() {
            eprintln!("skip real ttdb pools");
            return;
        }
        let opened = Instant::now();
        let ui_pool = TtpfPool::open(ui).unwrap();
        let ui_ms = opened.elapsed().as_secs_f64() * 1000.0;
        let info = ui_pool.info();
        eprintln!("ui open {ui_ms:.2} ms textures {} chunks {}", info.texture_count, info.chunk_count);
        assert!(ui_ms < 50.0, "open took {ui_ms:.2} ms");
        assert_eq!(info.texture_count, 10013);
        assert_eq!(info.magic, "RDS5");
        let (total, page) = ui_pool.list_entries(0, 8, None, None);
        assert_eq!(total, 10013);
        assert_eq!(page.len(), 8);
        let key = 0x7186C9C8F9D86E69;
        let idx = ui_pool.find_by_key(key).expect("ui key");
        sample(&ui_pool, idx, Some(128));
        for index in [0usize, 1, 50, 500, info.texture_count - 1] {
            sample(&ui_pool, index, Some(128));
        }

        let opened = Instant::now();
        let props_pool = TtpfPool::open(props).unwrap();
        let props_ms = opened.elapsed().as_secs_f64() * 1000.0;
        let info = props_pool.info();
        eprintln!("props open {props_ms:.2} ms textures {}", info.texture_count);
        assert!(props_ms < 50.0, "props open {props_ms:.2} ms");
        assert_eq!(info.texture_count, 10796);
        let mut hist = std::collections::BTreeMap::<u8, usize>::new();
        for c in &props_pool.store.chunks {
            *hist.entry(c.codec).or_default() += 1;
        }
        eprintln!("props codecs {hist:?}");
        let mut picked = Vec::new();
        for want in [0x04u8, 0x18, 0x1C] {
            let chunk = props_pool.store.chunks.iter().find(|c| c.codec == want).unwrap_or_else(|| panic!("no chunk {want:#x}"));
            let end = chunk.vstart + chunk.vlen;
            let i = props_pool
                .textures
                .iter()
                .position(|t| t.vstart < end && t.vstart + allocation_bytes(t).max(1) > chunk.vstart)
                .unwrap_or_else(|| panic!("no texture on chunk {want:#x}"));
            let codec = props_pool.storage_codec(i).unwrap();
            eprintln!("  codec {want:#x} texture {i} dxgi {} storage {codec:#x}", props_pool.textures[i].dxgi);
            picked.push(i);
        }
        // This pool stores BC5 inside zlib chunks (no 0x14 BCPack rows). Still decode one.
        let bc5 = props_pool.textures.iter().position(|t| t.dxgi == 83 || t.dxgi == 84).expect("BC5 texture");
        picked.push(bc5);
        let full = props_pool
            .textures
            .iter()
            .position(|t| t.width <= 128 && t.height <= 128)
            .unwrap_or(0);
        picked.push(full);
        for index in picked {
            let full_res = index == full;
            sample(&props_pool, index, if full_res { None } else { Some(128) });
        }
    }
}
