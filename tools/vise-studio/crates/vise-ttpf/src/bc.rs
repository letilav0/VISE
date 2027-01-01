//! Clean-room MIT BCn block codecs (D3D11 BC spec).
//! Decoders: BC1, BC3, BC5 (Z reconstructed), BC7 modes 0–7.
//! Encoders: fast endpoint+index fits good enough for Studio PNG → `.dgtex`.

use vise_studio_api::{ImageRgba, StudioError, StudioResult};

pub const BC1_UNORM: u32 = 71;
pub const BC1_UNORM_SRGB: u32 = 72;
pub const BC3_UNORM: u32 = 77;
pub const BC3_UNORM_SRGB: u32 = 78;
pub const BC4_UNORM: u32 = 80;
pub const BC4_SNORM: u32 = 81;
pub const BC5_UNORM: u32 = 83;
pub const BC5_SNORM: u32 = 84;
pub const BC7_UNORM: u32 = 98;
pub const BC7_UNORM_SRGB: u32 = 99;

const W2: [u8; 4] = [0, 21, 43, 64];
const W3: [u8; 8] = [0, 9, 18, 27, 37, 46, 55, 64];
const W4: [u8; 16] = [0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64];

const SUBSETS: [u8; 8] = [3, 2, 3, 2, 1, 1, 1, 2];
const CHANNEL_BITS: [[u8; 4]; 8] = [
    [4, 4, 4, 0],
    [6, 6, 6, 0],
    [5, 5, 5, 0],
    [7, 7, 7, 0],
    [5, 5, 5, 6],
    [7, 7, 7, 8],
    [7, 7, 7, 7],
    [5, 5, 5, 5],
];
const INDEX_BITS: [[u8; 2]; 8] = [
    [3, 0],
    [3, 0],
    [2, 0],
    [2, 0],
    [3, 2],
    [2, 2],
    [4, 0],
    [2, 0],
];
const PARTITION_BITS: [u8; 8] = [4, 6, 6, 6, 0, 0, 0, 6];
const ANCHOR_2: [u8; 64] = [
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2, 15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6, 6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15,
];
const ANCHOR_3A: [u8; 64] = [
    3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8, 15, 3, 3, 6, 10, 5, 8, 8, 6, 8, 5, 15, 15, 8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15, 3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8, 13, 15, 12, 3, 3,
];
const ANCHOR_3B: [u8; 64] = [
    15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8, 15, 8, 15, 3, 15, 8, 15, 8, 3, 15, 6, 10, 15, 15, 10, 8, 15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8, 15, 3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3, 15, 15, 8,
];
/// Two-subset partitions, 2 bits per pixel, pixel 0 in the low bits.
const PARTITION_2: [u32; 64] = [
    0x50505050, 0x40404040, 0x54545454, 0x54505040, 0x50404000, 0x55545450, 0x55545040, 0x54504000, 0x50400000, 0x55555450, 0x55544000, 0x54400000, 0x55555440, 0x55550000, 0x55555500, 0x55000000, 0x55150100, 0x00004054, 0x15010000, 0x00405054, 0x00004050, 0x15050100, 0x05010000, 0x40505054, 0x00404050, 0x05010100, 0x14141414, 0x05141450, 0x01155440, 0x00555500, 0x15014054, 0x05414150, 0x44444444, 0x55005500, 0x11441144, 0x05055050, 0x05500550, 0x11114444, 0x41144114, 0x44111144, 0x15055054, 0x01055040, 0x05041050, 0x05455150, 0x14414114, 0x50050550, 0x41411414, 0x00141400, 0x00041504, 0x00105410, 0x10541000, 0x04150400, 0x50410514, 0x41051450, 0x05415014, 0x14054150, 0x41050514, 0x41505014, 0x40011554, 0x54150140, 0x50505500, 0x00555050, 0x15151010, 0x54540404,
];
const PARTITION_3: [u32; 64] = [
    0xAA685050, 0x6A5A5040, 0x5A5A4200, 0x5450A0A8, 0xA5A50000, 0xA0A05050, 0x5555A0A0, 0x5A5A5050, 0xAA550000, 0xAA555500, 0xAAAA5500, 0x90909090, 0x94949494, 0xA4A4A4A4, 0xA9A59450, 0x2A0A4250, 0xA5945040, 0x0A425054, 0xA5A5A500, 0x55A0A0A0, 0xA8A85454, 0x6A6A4040, 0xA4A45000, 0x1A1A0500, 0x0050A4A4, 0xAAA59090, 0x14696914, 0x69691400, 0xA08585A0, 0xAA821414, 0x50A4A450, 0x6A5A0200, 0xA9A58000, 0x5090A0A8, 0xA8A09050, 0x24242424, 0x00AA5500, 0x24924924, 0x24499224, 0x50A50A50, 0x500AA550, 0xAAAA4444, 0x66660000, 0xA5A0A5A0, 0x50A050A0, 0x69286928, 0x44AAAA44, 0x66666600, 0xAA444444, 0x54A854A8, 0x95809580, 0x96969600, 0xA85454A8, 0x80959580, 0xAA141414, 0x96960000, 0xAAAA1414, 0xA05050A0, 0xA0A5A5A0, 0x96000000, 0x40804080, 0xA9A8A9A8, 0xAAAAAA44, 0x2A4A5254,
];

fn lerp(a: u32, b: u32, w: u32) -> u8 {
    ((a * (64 - w) + b * w + 32) >> 6) as u8
}

fn expand5(v: u32) -> u32 {
    (v << 3) | (v >> 2)
}
fn expand6(v: u32) -> u32 {
    (v << 2) | (v >> 4)
}
fn rep(top: u32, bits: u32) -> u8 {
    if bits >= 8 {
        top as u8
    } else {
        (top | (top >> bits)) as u8
    }
}

fn rgb565(c: u16) -> [u32; 3] {
    let r = ((c >> 11) & 31) as u32;
    let g = ((c >> 5) & 63) as u32;
    let b = (c & 31) as u32;
    [expand5(r), expand6(g), expand5(b)]
}

fn to565(r: u8, g: u8, b: u8) -> u16 {
    let r5 = (r as u32 * 31 + 127) / 255;
    let g6 = (g as u32 * 63 + 127) / 255;
    let b5 = (b as u32 * 31 + 127) / 255;
    ((r5 << 11) | (g6 << 5) | b5) as u16
}

/// One BC1 block → 16 RGBA pixels, raster order.
pub fn decode_bc1_block(b: &[u8; 8]) -> [[u8; 4]; 16] {
    let c0 = u16::from_le_bytes([b[0], b[1]]);
    let c1 = u16::from_le_bytes([b[2], b[3]]);
    let idx = u32::from_le_bytes([b[4], b[5], b[6], b[7]]);
    let a = rgb565(c0);
    let bb = rgb565(c1);
    let four = c0 > c1;
    let mut p2 = [0u32; 3];
    let mut p3 = [0u32; 3];
    for k in 0..3 {
        if four {
            p2[k] = (2 * a[k] + bb[k] + 1) / 3;
            p3[k] = (a[k] + 2 * bb[k] + 1) / 3;
        } else {
            p2[k] = (a[k] + bb[k]) / 2;
            p3[k] = 0;
        }
    }
    let pal = [
        [a[0] as u8, a[1] as u8, a[2] as u8, 255],
        [bb[0] as u8, bb[1] as u8, bb[2] as u8, 255],
        [p2[0] as u8, p2[1] as u8, p2[2] as u8, 255],
        if four {
            [p3[0] as u8, p3[1] as u8, p3[2] as u8, 255]
        } else {
            [0, 0, 0, 0]
        },
    ];
    let mut px = [[0u8; 4]; 16];
    for p in 0..16 {
        px[p] = pal[((idx >> (2 * p)) & 3) as usize];
    }
    px
}

fn bc4_palette(e0: u8, e1: u8, signed: bool) -> [i32; 8] {
    let s = |v: u8| -> i32 {
        if signed {
            let n = v as i8;
            if n == -128 { -127 } else { n as i32 }
        } else {
            v as i32
        }
    };
    let a = s(e0);
    let b = s(e1);
    let mut p = [0i32; 8];
    p[0] = a;
    p[1] = b;
    if !signed && e0 > e1 || signed && a > b {
        for i in 1..7 {
            p[i + 1] = ((7 - i as i32) * a + i as i32 * b) / 7;
        }
    } else {
        for i in 1..5 {
            p[i + 1] = ((5 - i as i32) * a + i as i32 * b) / 5;
        }
        p[6] = if signed { -127 } else { 0 };
        p[7] = if signed { 127 } else { 255 };
    }
    p
}

fn decode_bc4_block(b: &[u8; 8], signed: bool) -> [i32; 16] {
    let pal = bc4_palette(b[0], b[1], signed);
    let mut bits = 0u64;
    for i in 0..6 {
        bits |= (b[2 + i] as u64) << (8 * i);
    }
    let mut out = [0i32; 16];
    for p in 0..16 {
        out[p] = pal[((bits >> (3 * p)) & 7) as usize];
    }
    out
}

fn unorm_from_snorm(v: i32) -> u8 {
    let n = v.clamp(-127, 127);
    ((n as f32 / 127.0) * 0.5 + 0.5).mul_add(255.0, 0.5).clamp(0.0, 255.0) as u8
}

/// BC4: single channel expanded to grayscale RGBA with opaque alpha.
pub fn decode_bc4_rgba_block(b: &[u8; 8], signed: bool) -> [[u8; 4]; 16] {
    let vals = decode_bc4_block(b, signed);
    let mut px = [[0u8; 4]; 16];
    for i in 0..16 {
        let v = if signed {
            unorm_from_snorm(vals[i])
        } else {
            vals[i].clamp(0, 255) as u8
        };
        px[i] = [v, v, v, 255];
    }
    px
}

/// BC5: R and G are the two channels. B is reconstructed Z of a unit normal. A is 255.
pub fn decode_bc5_block(b: &[u8; 16], signed: bool) -> [[u8; 4]; 16] {
    let mut rblk = [0u8; 8];
    let mut gblk = [0u8; 8];
    rblk.copy_from_slice(&b[..8]);
    gblk.copy_from_slice(&b[8..]);
    let r = decode_bc4_block(&rblk, signed);
    let g = decode_bc4_block(&gblk, signed);
    let mut px = [[0u8; 4]; 16];
    for i in 0..16 {
        let (x, y, ru, gu) = if signed {
            let x = r[i].clamp(-127, 127) as f32 / 127.0;
            let y = g[i].clamp(-127, 127) as f32 / 127.0;
            (x, y, unorm_from_snorm(r[i]), unorm_from_snorm(g[i]))
        } else {
            let x = r[i] as f32 / 255.0 * 2.0 - 1.0;
            let y = g[i] as f32 / 255.0 * 2.0 - 1.0;
            (x, y, r[i].clamp(0, 255) as u8, g[i].clamp(0, 255) as u8)
        };
        let z = (1.0 - x * x - y * y).max(0.0).sqrt();
        let bu = (z * 0.5 + 0.5).mul_add(255.0, 0.5).clamp(0.0, 255.0) as u8;
        px[i] = [ru, gu, bu, 255];
    }
    px
}

fn decode_bc3_alpha(b: &[u8; 8]) -> [u8; 16] {
    decode_bc4_block(b, false).map(|v| v as u8)
}

pub fn decode_bc3_block(b: &[u8; 16]) -> [[u8; 4]; 16] {
    let mut alpha = [0u8; 8];
    let mut color = [0u8; 8];
    alpha.copy_from_slice(&b[..8]);
    color.copy_from_slice(&b[8..]);
    let a = decode_bc3_alpha(&alpha);
    let rgb = decode_bc1_block(&color);
    let mut px = rgb;
    for i in 0..16 {
        px[i][3] = a[i];
    }
    px
}

struct BitsIn {
    lo: u64,
    hi: u64,
    at: u32,
}

impl BitsIn {
    fn new(block: &[u8; 16]) -> Self {
        let lo = u64::from_le_bytes(block[0..8].try_into().unwrap());
        let hi = u64::from_le_bytes(block[8..16].try_into().unwrap());
        Self { lo, hi, at: 0 }
    }
    fn take(&mut self, n: u32) -> u32 {
        if n == 0 || self.at >= 128 {
            self.at += n;
            return 0;
        }
        let v = if self.at >= 64 {
            self.hi >> (self.at - 64)
        } else if self.at == 0 {
            self.lo
        } else {
            (self.lo >> self.at) | (self.hi << (64 - self.at))
        };
        let mask = if n == 32 { u32::MAX } else { (1u32 << n) - 1 };
        let x = (v as u32) & mask;
        self.at += n;
        x
    }
}

struct BitsOut {
    lo: u64,
    hi: u64,
    at: u32,
}

impl BitsOut {
    fn put(&mut self, value: u32, n: u32) {
        if n > 0 && self.at < 128 {
            let m = (value as u64) & ((1u64 << n) - 1);
            if self.at < 64 {
                self.lo |= m << self.at;
                if self.at > 0 && self.at + n > 64 {
                    self.hi |= m >> (64 - self.at);
                }
            } else {
                self.hi |= m << (self.at - 64);
            }
        }
        self.at += n;
    }
    fn finish(self) -> [u8; 16] {
        let mut o = [0u8; 16];
        o[..8].copy_from_slice(&self.lo.to_le_bytes());
        o[8..].copy_from_slice(&self.hi.to_le_bytes());
        o
    }
}

struct Ctl {
    mode: u8,
    partition: u8,
    rotation: u8,
    index_selection: u8,
}

impl Ctl {
    fn subsets(&self) -> usize {
        SUBSETS[self.mode as usize] as usize
    }
    fn has_pbits(&self) -> bool {
        matches!(self.mode, 0 | 1 | 3 | 6 | 7)
    }
    fn precision(&self) -> [u8; 4] {
        let mut p = CHANNEL_BITS[self.mode as usize];
        if self.rotation != 0 {
            p.swap(3, (self.rotation - 1) as usize);
        } else if self.has_pbits() {
            p[0] += 1;
        }
        p
    }
    fn anchors(&self) -> u16 {
        let part = (self.partition & 63) as usize;
        match self.subsets() {
            2 => 1 | (1 << ANCHOR_2[part]),
            3 => 1 | (1 << ANCHOR_3A[part]) | (1 << ANCHOR_3B[part]),
            _ => 1,
        }
    }
}

fn channel_order(rotation: u8) -> [usize; 4] {
    let mut o = [0, 1, 2, 3];
    if rotation != 0 {
        o.swap(3, (rotation - 1) as usize);
    }
    o
}

/// Decode one BC7 block. A reserved (mode byte 0) block is transparent black.
pub fn decode_bc7_block(block: &[u8; 16]) -> [[u8; 4]; 16] {
    if block[0] == 0 {
        return [[0; 4]; 16];
    }
    let mut mode = 0u8;
    while (block[0] >> mode) & 1 == 0 {
        mode += 1;
    }
    if mode > 7 {
        return [[0; 4]; 16];
    }
    let mut r = BitsIn::new(block);
    r.at = mode as u32 + 1;
    let c = Ctl {
        mode,
        partition: r.take(PARTITION_BITS[mode as usize] as u32) as u8,
        rotation: if mode == 4 || mode == 5 { r.take(2) as u8 } else { 0 },
        index_selection: if mode == 4 { r.take(1) as u8 } else { 0 },
    };
    let subsets = c.subsets();
    let prec = c.precision();
    let order = channel_order(c.rotation);
    let mut raw = [[0u32; 8]; 3];
    for oi in 0..4 {
        let ch = order[oi];
        let p = prec[ch] as u32;
        if p == 0 {
            continue;
        }
        let drop = if ch == 0 && c.has_pbits() { 1 } else { 0 };
        for e in 0..(2 * subsets) {
            raw[e / 2][2 * ch + e % 2] = r.take(p - drop) << drop;
        }
    }
    if mode == 1 {
        for row in 0..subsets {
            let bit = r.take(1);
            raw[row][0] |= bit;
            raw[row][1] |= bit;
        }
    } else if c.has_pbits() {
        for e in 0..(2 * subsets) {
            raw[e / 2][e % 2] |= r.take(1);
        }
    }
    let mut ep = [[0u8; 8]; 3];
    for row in 0..subsets {
        for col in 0..8 {
            let p = prec[col / 2];
            if p != 0 {
                ep[row][col] = (raw[row][col] << (8 - p)) as u8;
            }
        }
    }
    let anchors = c.anchors();
    let mut ix = [[0u8; 16]; 2];
    let take_set = |s: usize, r: &mut BitsIn, ix: &mut [[u8; 16]; 2]| {
        let b = INDEX_BITS[mode as usize][s];
        for p in 0..16 {
            let fewer = (anchors >> p) & 1;
            ix[s][p] = (r.take(b as u32 - fewer as u32) << (4 - b)) as u8;
        }
    };
    if mode == 4 {
        take_set(1, &mut r, &mut ix);
        take_set(0, &mut r, &mut ix);
    } else if mode == 5 {
        take_set(0, &mut r, &mut ix);
        take_set(1, &mut r, &mut ix);
    } else {
        take_set(0, &mut r, &mut ix);
    }

    let ep8 = |row: usize, ch: usize, k: usize| -> u8 {
        let rawv = ep[row][2 * ch + k] as u32;
        if !c.has_pbits() {
            let p = prec[ch] as u32;
            return if p == 0 { 255 } else { rep(rawv, p) };
        }
        if ch == 0 {
            return rep(rawv, prec[0] as u32);
        }
        let base = prec[ch] as u32;
        if base == 0 {
            return 255;
        }
        let pbit = (ep[row][k] as u32 >> (8 - prec[0])) & 1;
        let v = rawv >> (8 - base);
        let full = ((v << 1) | pbit) << (8 - base - 1);
        rep(full & 0xFF, base + 1)
    };
    let part = (c.partition & 63) as usize;
    let (color_set, alpha_set) = if mode == 4 {
        if c.index_selection == 1 { (0usize, 1usize) } else { (1, 0) }
    } else {
        (0, 1)
    };
    let scalar = [3usize, 0, 1, 2][(c.rotation & 3) as usize];
    let bits = INDEX_BITS[mode as usize];
    let mut px = [[0u8; 4]; 16];
    for p in 0..16 {
        let subset = if subsets == 3 {
            ((PARTITION_3[part] >> (2 * p)) & 3) as usize
        } else if subsets == 2 {
            ((PARTITION_2[part] >> (2 * p)) & 3) as usize
        } else {
            0
        };
        for ch in 0..4 {
            let (set, b) = if bits[1] != 0 {
                let set = if ch == scalar { alpha_set } else { color_set };
                (set, bits[set])
            } else {
                (0, bits[0])
            };
            let wt = if b == 2 { &W2[..] } else if b == 3 { &W3[..] } else { &W4[..] };
            let ixv = (ix[set][p] >> (4 - b)) & ((1 << b) - 1);
            let w = wt[ixv as usize] as u32;
            let e0 = ep8(subset, ch, 0) as u32;
            let e1 = ep8(subset, ch, 1) as u32;
            px[p][ch] = lerp(e0, e1, w);
        }
    }
    px
}

fn blocks_xy(width: u32, height: u32) -> StudioResult<(u32, u32)> {
    if width == 0 || height == 0 || width > 16384 || height > 16384 {
        return Err(StudioError::invalid_argument("BC image dimensions must be 1..=16384"));
    }
    Ok((width.div_ceil(4), height.div_ceil(4)))
}

fn sample(rgba: &[u8], width: u32, height: u32, x: u32, y: u32) -> [u8; 4] {
    let x = x.min(width - 1);
    let y = y.min(height - 1);
    let i = ((y * width + x) * 4) as usize;
    [rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]]
}

fn check_rgba(rgba: &[u8], width: u32, height: u32) -> StudioResult<()> {
    let need = (width as usize) * (height as usize) * 4;
    if rgba.len() != need {
        return Err(StudioError::invalid_argument(format!("rgba is {} bytes, expected {need}", rgba.len())));
    }
    Ok(())
}

fn dist3(a: [u8; 4], b: [u8; 3]) -> u32 {
    let dr = a[0] as i32 - b[0] as i32;
    let dg = a[1] as i32 - b[1] as i32;
    let db = a[2] as i32 - b[2] as i32;
    (dr * dr + dg * dg + db * db) as u32
}

fn farthest_pair(px: &[[u8; 4]; 16], channels: usize, skip: impl Fn(&[u8; 4]) -> bool) -> ([u8; 4], [u8; 4]) {
    let mut best_d = -1i32;
    let mut a = px[0];
    let mut b = px[0];
    for i in 0..16 {
        if skip(&px[i]) {
            continue;
        }
        for j in i..16 {
            if skip(&px[j]) {
                continue;
            }
            let mut d = 0i32;
            for c in 0..channels {
                let diff = px[i][c] as i32 - px[j][c] as i32;
                d += diff * diff;
            }
            if d > best_d {
                best_d = d;
                a = px[i];
                b = px[j];
            }
        }
    }
    (a, b)
}

#[test]
fn uniform_bc1_keeps_punch_through() {
    for color in [0, 128, 255] {
        let mut pixels = [[color, color, color, 255]; 16];
        pixels[7][3] = 0;
        let decoded = decode_bc1_block(&encode_bc1_block(&pixels, true));
        for (actual, expected) in decoded.iter().zip(pixels) {
            assert_eq!(actual[3], expected[3]);
        }
    }
}

pub fn encode_bc1_block(px: &[[u8; 4]; 16], punch_alpha: bool) -> [u8; 8] {
    let any_trans = punch_alpha && px.iter().any(|p| p[3] < 128);
    let (hi, lo) = farthest_pair(px, 3, |p| punch_alpha && p[3] < 128);
    let mut c0 = to565(hi[0], hi[1], hi[2]);
    let mut c1 = to565(lo[0], lo[1], lo[2]);
    if !any_trans {
        if c0 == c1 {
            if c0 < 0xFFFF {
                c0 += 1;
            } else {
                c1 -= 1;
            }
        }
        if c0 < c1 {
            std::mem::swap(&mut c0, &mut c1);
        }
    } else if c0 > c1 {
        std::mem::swap(&mut c0, &mut c1);
    }
    let mut block = [0u8; 8];
    block[0..2].copy_from_slice(&c0.to_le_bytes());
    block[2..4].copy_from_slice(&c1.to_le_bytes());
    // Rebuild palette explicitly so index 0..3 match the decoder.
    let a = rgb565(c0);
    let bb = rgb565(c1);
    let four = c0 > c1;
    let colors: [[u8; 3]; 4] = {
        let mix = |n0: u32, n1: u32, ch: usize| {
            if four {
                ((n0 * a[ch] + n1 * bb[ch] + 1) / 3) as u8
            } else if n0 == 1 && n1 == 1 {
                ((a[ch] + bb[ch]) / 2) as u8
            } else {
                0
            }
        };
        [
            [a[0] as u8, a[1] as u8, a[2] as u8],
            [bb[0] as u8, bb[1] as u8, bb[2] as u8],
            [mix(2, 1, 0), mix(2, 1, 1), mix(2, 1, 2)],
            if four {
                [mix(1, 2, 0), mix(1, 2, 1), mix(1, 2, 2)]
            } else {
                [0, 0, 0]
            },
        ]
    };
    let mut idx = 0u32;
    for p in 0..16 {
        if punch_alpha && px[p][3] < 128 && !four {
            idx |= 3 << (2 * p);
            continue;
        }
        let mut best = 0u32;
        let mut best_d = u32::MAX;
        let limit = if four { 4 } else { 3 };
        for i in 0..limit {
            let d = dist3(px[p], colors[i]);
            if d < best_d {
                best_d = d;
                best = i as u32;
            }
        }
        idx |= best << (2 * p);
    }
    block[4..8].copy_from_slice(&idx.to_le_bytes());
    block
}

fn encode_bc4_block(vals: [u8; 16], signed: bool) -> [u8; 8] {
    // For SNORM the stored byte is the signed interpretation, not biased-128.
    let sample = if signed {
        |v: u8| -> i32 {
            let n = v as i8;
            if n == -128 { -127 } else { n as i32 }
        }
    } else {
        |v: u8| -> i32 { v as i32 }
    };
    let mut lo = sample(vals[0]);
    let mut hi = lo;
    for &v in &vals {
        let s = sample(v);
        lo = lo.min(s);
        hi = hi.max(s);
    }
    let store = |v: i32| -> u8 {
        if signed {
            v.clamp(-127, 127) as i8 as u8
        } else {
            v.clamp(0, 255) as u8
        }
    };
    let (e0, e1) = if signed {
        // Prefer the 8-value palette: a > b in signed space.
        if hi == lo {
            (store(hi), store(if hi > -127 { hi - 1 } else { hi + 1 }))
        } else {
            (store(hi), store(lo))
        }
    } else if hi == lo {
        (hi as u8, if hi > 0 { (hi - 1) as u8 } else { 1 })
    } else {
        (hi as u8, lo as u8)
    };
    let pal = bc4_palette(e0, e1, signed);
    let mut bits = 0u64;
    for p in 0..16 {
        let target = sample(vals[p]);
        let mut best = 0usize;
        let mut best_d = i32::MAX;
        for i in 0..8 {
            let d = (pal[i] - target).abs();
            if d < best_d {
                best_d = d;
                best = i;
            }
        }
        bits |= (best as u64) << (3 * p);
    }
    let mut out = [0u8; 8];
    out[0] = e0;
    out[1] = e1;
    for i in 0..6 {
        out[2 + i] = ((bits >> (8 * i)) & 0xFF) as u8;
    }
    out
}

pub fn encode_bc3_block(px: &[[u8; 4]; 16]) -> [u8; 16] {
    let alpha_src = std::array::from_fn(|i| px[i][3]);
    let a = encode_bc4_block(alpha_src, false);
    let c = encode_bc1_block(px, false);
    let mut o = [0u8; 16];
    o[..8].copy_from_slice(&a);
    o[8..].copy_from_slice(&c);
    o
}

pub fn encode_bc5_block(px: &[[u8; 4]; 16], signed: bool) -> [u8; 16] {
    let rsrc = std::array::from_fn(|i| {
        if signed {
            // RGBA unorm normal → snorm byte
            let n = (px[i][0] as i32 - 128).clamp(-127, 127);
            n as i8 as u8
        } else {
            px[i][0]
        }
    });
    let gsrc = std::array::from_fn(|i| {
        if signed {
            let n = (px[i][1] as i32 - 128).clamp(-127, 127);
            n as i8 as u8
        } else {
            px[i][1]
        }
    });
    let r = encode_bc4_block(rsrc, signed);
    let g = encode_bc4_block(gsrc, signed);
    let mut o = [0u8; 16];
    o[..8].copy_from_slice(&r);
    o[8..].copy_from_slice(&g);
    o
}

fn q7(v: u8) -> (u32, u32) {
    // 7-bit endpoint + shared p-bit, searched against the expanded 8-bit value.
    let mut best_q = 0u32;
    let mut best_p = 0u32;
    let mut best_d = i32::MAX;
    let base = (v as u32) >> 1;
    for q in base.saturating_sub(1)..=(base + 1).min(127) {
        for p in 0..2 {
            let full = (q << 1) | p;
            let d = full as i32 - v as i32;
            if d.abs() < best_d {
                best_d = d.abs();
                best_q = q;
                best_p = p;
            }
        }
    }
    (best_q, best_p)
}

/// Fast BC7 mode 6 (one subset, 7-bit endpoints, 4-bit indices).
pub fn encode_bc7_block(px: &[[u8; 4]; 16]) -> [u8; 16] {
    let (e_lo, e_hi) = farthest_pair(px, 4, |_| false);
    let mut e0q = [0u32; 4];
    let mut e1q = [0u32; 4];
    // One p-bit per endpoint, chosen from red and applied to every channel.
    let (q0, p0) = q7(e_lo[0]);
    let (q1, p1) = q7(e_hi[0]);
    e0q[0] = q0;
    e1q[0] = q1;
    for c in 1..4 {
        e0q[c] = q7(e_lo[c]).0;
        e1q[c] = q7(e_hi[c]).0;
    }
    // If the two endpoints collapsed, nudge the high one so indices stay meaningful.
    if e0q == e1q && p0 == p1 && e1q[0] < 127 {
        e1q[0] += 1;
    }
    let expand = |q: u32, pbit: u32| ((q << 1) | pbit) as u8;
    let c0 = [
        expand(e0q[0], p0),
        expand(e0q[1], p0),
        expand(e0q[2], p0),
        expand(e0q[3], p0),
    ];
    let c1 = [
        expand(e1q[0], p1),
        expand(e1q[1], p1),
        expand(e1q[2], p1),
        expand(e1q[3], p1),
    ];
    let mut indices = [0u8; 16];
    for i in 0..16 {
        let mut best = 0u32;
        let mut best_d = i32::MAX;
        for step in 0..16 {
            let w = W4[step] as i32;
            let mut d = 0i32;
            for c in 0..4 {
                let v = ((c0[c] as i32) * (64 - w) + (c1[c] as i32) * w + 32) >> 6;
                let diff = v - px[i][c] as i32;
                d += diff * diff;
            }
            if d < best_d {
                best_d = d;
                best = step as u32;
            }
        }
        indices[i] = best as u8;
    }
    // Anchor pixel 0 stores 3 bits (index must be 0..=7). Swap endpoints if needed.
    if indices[0] >= 8 {
        indices = std::array::from_fn(|i| 15 - indices[i]);
        // swap endpoint order in the bit writer by swapping the arrays we emit
        return pack_mode6(&c1, &c0, &indices);
    }
    pack_mode6(&c0, &c1, &indices)
}

fn pack_mode6(e0: &[u8; 4], e1: &[u8; 4], indices: &[u8; 16]) -> [u8; 16] {
    // Mode 6: 7 mode bits (0b1000000), no partition.
    // Endpoints are stored as 7 bits per channel; the p-bit is the low bit of the 8-bit color.
    let mut w = BitsOut { lo: 0, hi: 0, at: 0 };
    w.put(1 << 6, 7);
    let ends = [e0, e1];
    for ch in 0..4 {
        for e in 0..2 {
            w.put((ends[e][ch] as u32) >> 1, 7);
        }
    }
    for e in 0..2 {
        w.put(ends[e][0] as u32 & 1, 1);
    }
    for p in 0..16 {
        let bits = if p == 0 { 3 } else { 4 };
        w.put(indices[p] as u32, bits);
    }
    w.finish()
}

fn gather(rgba: &[u8], width: u32, height: u32, bx: u32, by: u32) -> [[u8; 4]; 16] {
    let mut px = [[0u8; 4]; 16];
    for py in 0..4 {
        for px_i in 0..4 {
            px[(py * 4 + px_i) as usize] = sample(rgba, width, height, bx * 4 + px_i, by * 4 + py);
        }
    }
    px
}

fn encode_image<const N: usize>(rgba: &[u8], width: u32, height: u32, enc: impl Fn(&[[u8; 4]; 16]) -> [u8; N]) -> StudioResult<Vec<u8>> {
    check_rgba(rgba, width, height)?;
    let (bx, by) = blocks_xy(width, height)?;
    let mut out = Vec::with_capacity((bx * by) as usize * N);
    for y in 0..by {
        for x in 0..bx {
            let block = enc(&gather(rgba, width, height, x, y));
            out.extend_from_slice(&block);
        }
    }
    Ok(out)
}

pub fn encode_bc1(rgba: &[u8], width: u32, height: u32) -> StudioResult<Vec<u8>> {
    encode_image(rgba, width, height, |px| encode_bc1_block(px, true))
}
pub fn encode_bc3(rgba: &[u8], width: u32, height: u32) -> StudioResult<Vec<u8>> {
    encode_image(rgba, width, height, encode_bc3_block)
}
pub fn encode_bc4(rgba: &[u8], width: u32, height: u32, signed: bool) -> StudioResult<Vec<u8>> {
    encode_image(rgba, width, height, |px| {
        let src = std::array::from_fn(|i| {
            if signed {
                let n = (px[i][0] as i32 - 128).clamp(-127, 127);
                n as i8 as u8
            } else {
                px[i][0]
            }
        });
        encode_bc4_block(src, signed)
    })
}
pub fn encode_bc5(rgba: &[u8], width: u32, height: u32, signed: bool) -> StudioResult<Vec<u8>> {
    encode_image(rgba, width, height, |px| encode_bc5_block(px, signed))
}
pub fn encode_bc7(rgba: &[u8], width: u32, height: u32) -> StudioResult<Vec<u8>> {
    encode_image(rgba, width, height, encode_bc7_block)
}

pub fn decode_blocks(format: u32, width: u32, height: u32, blocks: &[u8]) -> StudioResult<Vec<u8>> {
    let (bx, by) = blocks_xy(width, height)?;
    let elem = match format {
        BC1_UNORM | BC1_UNORM_SRGB | BC4_UNORM | BC4_SNORM => 8,
        BC3_UNORM | BC3_UNORM_SRGB | BC5_UNORM | BC5_SNORM | BC7_UNORM | BC7_UNORM_SRGB => 16,
        _ => return Err(StudioError::invalid_argument(format!("unsupported BC format {format}"))),
    };
    let need = (bx * by) as usize * elem;
    if blocks.len() < need {
        return Err(StudioError::out_of_bounds(format!("BC payload is {} bytes, need {need}", blocks.len())));
    }
    let mut rgba = vec![0u8; (width as usize) * (height as usize) * 4];
    for by_i in 0..by {
        for bx_i in 0..bx {
            let at = ((by_i * bx + bx_i) as usize) * elem;
            let pix: [[u8; 4]; 16] = match format {
                BC1_UNORM | BC1_UNORM_SRGB => {
                    let mut b = [0u8; 8];
                    b.copy_from_slice(&blocks[at..at + 8]);
                    decode_bc1_block(&b)
                }
                BC3_UNORM | BC3_UNORM_SRGB => {
                    let mut b = [0u8; 16];
                    b.copy_from_slice(&blocks[at..at + 16]);
                    decode_bc3_block(&b)
                }
                BC4_UNORM => {
                    let mut b = [0u8; 8];
                    b.copy_from_slice(&blocks[at..at + 8]);
                    decode_bc4_rgba_block(&b, false)
                }
                BC4_SNORM => {
                    let mut b = [0u8; 8];
                    b.copy_from_slice(&blocks[at..at + 8]);
                    decode_bc4_rgba_block(&b, true)
                }
                BC5_UNORM => {
                    let mut b = [0u8; 16];
                    b.copy_from_slice(&blocks[at..at + 16]);
                    decode_bc5_block(&b, false)
                }
                BC5_SNORM => {
                    let mut b = [0u8; 16];
                    b.copy_from_slice(&blocks[at..at + 16]);
                    decode_bc5_block(&b, true)
                }
                _ => {
                    let mut b = [0u8; 16];
                    b.copy_from_slice(&blocks[at..at + 16]);
                    decode_bc7_block(&b)
                }
            };
            for py in 0..4 {
                let y = by_i * 4 + py;
                if y >= height {
                    break;
                }
                for px in 0..4 {
                    let x = bx_i * 4 + px;
                    if x >= width {
                        break;
                    }
                    let dst = ((y * width + x) * 4) as usize;
                    rgba[dst..dst + 4].copy_from_slice(&pix[(py * 4 + px) as usize]);
                }
            }
        }
    }
    Ok(rgba)
}

pub fn decode_bc_to_rgba(format: u32, width: u32, height: u32, blocks: &[u8], name: &str) -> StudioResult<ImageRgba> {
    let rgba = decode_blocks(format, width, height, blocks)?;
    Ok(ImageRgba {
        name: name.to_string(),
        width,
        height,
        mip: 0,
        mip_count: 1,
        codec: "rgba8".to_string(),
        fallback: String::new(),
        rgba,
    })
}

pub fn encode_rgba(format: u32, rgba: &[u8], width: u32, height: u32) -> StudioResult<Vec<u8>> {
    match format {
        BC1_UNORM | BC1_UNORM_SRGB => encode_bc1(rgba, width, height),
        BC3_UNORM | BC3_UNORM_SRGB => encode_bc3(rgba, width, height),
        BC4_UNORM => encode_bc4(rgba, width, height, false),
        BC4_SNORM => encode_bc4(rgba, width, height, true),
        BC5_UNORM => encode_bc5(rgba, width, height, false),
        BC5_SNORM => encode_bc5(rgba, width, height, true),
        BC7_UNORM | BC7_UNORM_SRGB => encode_bc7(rgba, width, height),
        _ => Err(StudioError::invalid_argument(format!("unsupported BC format {format}"))),
    }
}
