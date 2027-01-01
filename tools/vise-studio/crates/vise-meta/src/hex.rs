//! Bounded hex+ASCII preview and container magic sniffing.

/// Magics the studio hex view names. `RPF9` is reported as `9FPR` when the
/// file stores the ASCII tag `9FPR` (the on-disk RPF9 marker used by VISE).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HexMagic {
    Psin,
    Rbf0,
    Rsc8,
    /// ASCII `9FPR` or `RPF9`.
    NineFpr,
    Rds5,
    Move,
}

impl HexMagic {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Psin => "PSIN",
            Self::Rbf0 => "RBF0",
            Self::Rsc8 => "RSC8",
            Self::NineFpr => "9FPR",
            Self::Rds5 => "RDS5",
            Self::Move => "MOVE",
        }
    }
}

const PREVIEW_CAP: usize = 256;

/// Format up to 256 bytes as 16-byte rows of offset, hex, and ASCII.
pub fn hex_preview(data: &[u8]) -> String {
    let shown = data.len().min(PREVIEW_CAP);
    let mut out = String::new();
    let mut offset = 0usize;
    while offset < shown {
        let end = (offset + 16).min(shown);
        let row = &data[offset..end];
        out.push_str(&format!("{offset:08X}  "));
        for i in 0..16 {
            if i == 8 {
                out.push(' ');
            }
            if i < row.len() {
                out.push_str(&format!("{:02X} ", row[i]));
            } else {
                out.push_str("   ");
            }
        }
        out.push(' ');
        out.push('|');
        for byte in row {
            let ch = if (0x20..0x7F).contains(byte) {
                *byte as char
            } else {
                '.'
            };
            out.push(ch);
        }
        out.push('|');
        out.push('\n');
        offset = end;
    }
    if data.len() > PREVIEW_CAP {
        out.push_str(&format!(
            "... {} bytes not shown (preview capped at {PREVIEW_CAP})\n",
            data.len() - PREVIEW_CAP
        ));
    }
    out
}

/// Identify a container from the first bytes. Unknown buffers return `None`.
pub fn detect_magic(data: &[u8]) -> Option<HexMagic> {
    if data.starts_with(b"PSIN") {
        return Some(HexMagic::Psin);
    }
    if data.starts_with(b"RBF0") {
        return Some(HexMagic::Rbf0);
    }
    if data.len() >= 4 && data[..4] == [0x52, 0x53, 0x43, 0x38] {
        return Some(HexMagic::Rsc8);
    }
    if data.starts_with(b"9FPR") || data.starts_with(b"RPF9") {
        return Some(HexMagic::NineFpr);
    }
    if data.starts_with(b"RDS5") {
        return Some(HexMagic::Rds5);
    }
    if data.starts_with(b"MOVE") {
        return Some(HexMagic::Move);
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preview_is_capped_and_ascii() {
        let mut buf = vec![0u8; 300];
        buf[0] = b'A';
        buf[1] = 0x01;
        let text = hex_preview(&buf);
        assert!(text.starts_with("00000000  41 01"));
        assert!(text.contains("|A.|") || text.contains("|A."));
        assert!(text.contains("44 bytes not shown"));
        assert!(text.lines().filter(|l| l.starts_with("00000")).count() <= 16);
    }

    #[test]
    fn detects_listed_magics() {
        assert_eq!(detect_magic(b"PSIN....").unwrap().as_str(), "PSIN");
        assert_eq!(detect_magic(b"RBF0").unwrap().as_str(), "RBF0");
        assert_eq!(detect_magic(b"RSC8rest").unwrap().as_str(), "RSC8");
        assert_eq!(detect_magic(b"9FPRxxxx").unwrap().as_str(), "9FPR");
        assert_eq!(detect_magic(b"RPF9xxxx").unwrap().as_str(), "9FPR");
        assert_eq!(detect_magic(b"RDS5").unwrap().as_str(), "RDS5");
        assert_eq!(detect_magic(b"MOVE").unwrap().as_str(), "MOVE");
        assert!(detect_magic(b"NOPE").is_none());
        assert!(detect_magic(&[]).is_none());
        assert!(detect_magic(&[0xFF, 0xFE, 0xFD]).is_none());
        assert!(detect_magic(b"PSI").is_none());
    }

    #[test]
    fn empty_and_non_utf8_do_not_panic() {
        assert_eq!(hex_preview(&[]), "");
        let text = hex_preview(&[0xFF, 0x00, 0x7F, b'Z']);
        assert!(text.contains("FF 00 7F 5A"));
        assert!(text.contains('|'));
        assert!(!text.contains('\u{FF}'));
    }
}
