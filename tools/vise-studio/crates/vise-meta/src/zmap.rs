//! `.zmap` entity table. `CEntityDef` is 0x90 bytes.
//!
//! Verified fields: flags `u32` at `+0x00`, model hash64 at `+0x20`, position
//! vec3 at `+0x38`, archetype hash32 (`archetypeName`) at `+0x44`, LOD parent
//! `i16` at `+0x5C`. The quaternion (xyzw) occupies the 16 bytes between the
//! model hash and the position (`+0x28`). Scale xyz occupies the 12 bytes
//! immediately after the archetype hash (`+0x48`). Placement edits write only
//! those ranges.

use serde::{Deserialize, Serialize};
use serde_json::Value;
use vise_studio_api::{EntityDefDto, StudioResult, TransformDto};

use crate::{invalid, need, slice_at};

pub const ENTITY_STRIDE: usize = 0x90;
const MAX_ENTITIES: usize = 1_000_000;
const OFF_FLAGS: usize = 0x00;
const OFF_MODEL: usize = 0x20;
const OFF_ROT: usize = 0x28;
const OFF_POS: usize = 0x38;
const OFF_ARCH: usize = 0x44;
const OFF_SCALE: usize = 0x48;
const OFF_LOD: usize = 0x5C;

#[derive(Debug, Clone, PartialEq)]
pub struct ZmapInspect {
    pub magic: String,
    pub version: u32,
    pub entities: Vec<EntityDefDto>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
struct PlacementFile {
    pub kind: String,
    pub entities: Vec<EntityDefDto>,
}

/// Read `count` records of stride `0x90` beginning at `offset`.
pub fn read_entity_table(data: &[u8], offset: usize, count: usize) -> StudioResult<Vec<EntityDefDto>> {
    let bytes = table_bytes(count)?;
    need(data, offset, bytes)?;
    let mut out = Vec::with_capacity(count);
    for i in 0..count {
        let at = record_at(offset, i)?;
        out.push(decode_entity(slice_at(data, at, ENTITY_STRIDE)?, i)?);
    }
    Ok(out)
}

pub fn inspect_zmap(data: &[u8]) -> StudioResult<ZmapInspect> {
    if data.len() >= 4 && &data[..4] == b"RSC8" {
        if data.len() < 16 {
            return Err(invalid("truncated RSC8 header"));
        }
        let version = u32::from_le_bytes(slice_at(data, 4, 4)?.try_into().unwrap());
        let payload = &data[16..];
        let (offset, count) = locate_table(payload)?;
        let entities = read_entity_table(payload, offset, count)?;
        return Ok(ZmapInspect {
            magic: "RSC8".into(),
            version,
            entities,
        });
    }
    let (offset, count) = locate_table(data)?;
    let entities = read_entity_table(data, offset, count)?;
    Ok(ZmapInspect {
        magic: "CEntityDef".into(),
        version: 0,
        entities,
    })
}

/// Write position, rotation, scale, flags, and `archetypeName` into one record.
/// Every other byte in `data` stays as it was. A rejected edit writes nothing.
pub fn write_placement_fields(
    data: &mut [u8],
    offset: usize,
    index: usize,
    entity: &EntityDefDto,
) -> StudioResult<()> {
    let at = record_at(offset, index)?;
    need(data, at, ENTITY_STRIDE)?;
    let archetype = parse_archetype(&entity.archetype)?;
    let translation = finite3(entity.transform.translation, "position")?;
    let rotation = finite4(entity.transform.rotation, "rotation")?;
    let scale = finite3(entity.transform.scale, "scale")?;
    put_u32(data, at + OFF_FLAGS, entity.flags);
    put_f32s(data, at + OFF_ROT, &rotation);
    put_f32s(data, at + OFF_POS, &translation);
    put_u32(data, at + OFF_ARCH, archetype);
    put_f32s(data, at + OFF_SCALE, &scale);
    Ok(())
}

fn table_bytes(count: usize) -> StudioResult<usize> {
    if count == 0 || count >= MAX_ENTITIES {
        return Err(invalid("zmap entity count is out of range"));
    }
    count
        .checked_mul(ENTITY_STRIDE)
        .ok_or_else(|| invalid("zmap entity table overflows"))
}

fn record_at(offset: usize, index: usize) -> StudioResult<usize> {
    let step = index
        .checked_mul(ENTITY_STRIDE)
        .ok_or_else(|| invalid("zmap entity index overflows"))?;
    offset
        .checked_add(step)
        .ok_or_else(|| invalid("zmap entity index overflows"))
}

/// A leading `u32 count`, `u32 offset` directory, or a bare run of 0x90 records.
fn locate_table(data: &[u8]) -> StudioResult<(usize, usize)> {
    if data.len() >= 8 {
        let count = u32::from_le_bytes(slice_at(data, 0, 4)?.try_into().unwrap()) as usize;
        let offset = u32::from_le_bytes(slice_at(data, 4, 4)?.try_into().unwrap()) as usize;
        if (1..MAX_ENTITIES).contains(&count) && offset >= 8 {
            if let Some(bytes) = count.checked_mul(ENTITY_STRIDE) {
                if let Some(end) = offset.checked_add(bytes) {
                    if end <= data.len() {
                        return Ok((offset, count));
                    }
                }
            }
        }
    }
    if data.len() >= ENTITY_STRIDE && data.len() % ENTITY_STRIDE == 0 {
        let count = data.len() / ENTITY_STRIDE;
        if count < MAX_ENTITIES {
            return Ok((0, count));
        }
        return Err(invalid("zmap entity count is out of range"));
    }
    Err(invalid(
        "zmap payload has no CEntityDef directory or 0x90-aligned table",
    ))
}

fn decode_entity(rec: &[u8], index: usize) -> StudioResult<EntityDefDto> {
    need(rec, 0, ENTITY_STRIDE)?;
    let model = u64::from_le_bytes(slice_at(rec, OFF_MODEL, 8)?.try_into().unwrap());
    let arch = u32::from_le_bytes(slice_at(rec, OFF_ARCH, 4)?.try_into().unwrap());
    let flags = u32::from_le_bytes(slice_at(rec, OFF_FLAGS, 4)?.try_into().unwrap());
    let lod = i16::from_le_bytes(slice_at(rec, OFF_LOD, 2)?.try_into().unwrap());
    Ok(EntityDefDto {
        name: format!("0x{model:016X}"),
        archetype: format!("0x{arch:08X}"),
        transform: TransformDto {
            translation: read_f32s::<3>(rec, OFF_POS)?,
            rotation: read_f32s::<4>(rec, OFF_ROT)?,
            scale: read_f32s::<3>(rec, OFF_SCALE)?,
        },
        lod: Some(format!("{lod}")),
        flags,
    }
    .named_index(index))
}

fn read_f32s<const N: usize>(rec: &[u8], offset: usize) -> StudioResult<[f32; N]> {
    let mut out = [0.0; N];
    for (i, slot) in out.iter_mut().enumerate() {
        let at = offset
            .checked_add(i.checked_mul(4).ok_or_else(|| invalid("float offset overflow"))?)
            .ok_or_else(|| invalid("float offset overflow"))?;
        let bytes = slice_at(rec, at, 4)?;
        *slot = f32::from_le_bytes(bytes.try_into().unwrap());
    }
    Ok(out)
}

fn put_u32(data: &mut [u8], offset: usize, value: u32) {
    data[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

fn put_f32s(data: &mut [u8], offset: usize, values: &[f32]) {
    for (i, value) in values.iter().enumerate() {
        let at = offset + i * 4;
        data[at..at + 4].copy_from_slice(&value.to_le_bytes());
    }
}

fn finite3(values: [f32; 3], label: &str) -> StudioResult<[f32; 3]> {
    if values.iter().all(|v| v.is_finite()) {
        Ok(values)
    } else {
        Err(invalid(format!("{label} must be finite")))
    }
}

fn finite4(values: [f32; 4], label: &str) -> StudioResult<[f32; 4]> {
    if values.iter().all(|v| v.is_finite()) {
        Ok(values)
    } else {
        Err(invalid(format!("{label} must be finite")))
    }
}

fn parse_archetype(text: &str) -> StudioResult<u32> {
    let token = text.trim();
    let hex = token
        .strip_prefix("0x")
        .or_else(|| token.strip_prefix("0X"));
    if let Some(hex) = hex {
        if hex.is_empty() || hex.len() > 8 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(invalid(format!("archetypeName {text:?} is not a u32")));
        }
        return u32::from_str_radix(hex, 16).map_err(|_| invalid(format!("archetypeName {text:?} is not a u32")));
    }
    if token.is_empty() || token.len() > 10 || !token.bytes().all(|b| b.is_ascii_digit()) {
        return Err(invalid(format!("archetypeName {text:?} is not a u32")));
    }
    token
        .parse::<u32>()
        .map_err(|_| invalid(format!("archetypeName {text:?} is not a u32")))
}

trait NameFallback {
    fn named_index(self, index: usize) -> Self;
}

impl NameFallback for EntityDefDto {
    fn named_index(mut self, index: usize) -> Self {
        if self.name == "0x0000000000000000" {
            self.name = format!("entity_{index}");
        }
        self
    }
}

pub fn placements_to_json(entities: &[EntityDefDto]) -> StudioResult<String> {
    for entity in entities {
        finite3(entity.transform.translation, "position")?;
        finite4(entity.transform.rotation, "rotation")?;
        finite3(entity.transform.scale, "scale")?;
    }
    let file = PlacementFile {
        kind: "vise.placement.v1".into(),
        entities: entities.to_vec(),
    };
    let mut value = serde_json::to_value(&file).map_err(|e| invalid(e.to_string()))?;
    if let Some(list) = value.get_mut("entities").and_then(Value::as_array_mut) {
        for entity in list {
            if let Some(arch) = entity.get("archetype").cloned() {
                if let Some(obj) = entity.as_object_mut() {
                    obj.insert("archetypeName".into(), arch);
                }
            }
        }
    }
    serde_json::to_string_pretty(&value).map_err(|e| invalid(e.to_string()))
}

pub fn placements_from_json(text: &str) -> StudioResult<Vec<EntityDefDto>> {
    let value: Value = serde_json::from_str(text).map_err(|e| invalid(e.to_string()))?;
    let kind = value.get("kind").and_then(Value::as_str).unwrap_or("");
    if kind != "vise.placement.v1" {
        return Err(invalid(format!("placement kind {kind}")));
    }
    let list = value
        .get("entities")
        .and_then(Value::as_array)
        .ok_or_else(|| invalid("placement entities missing"))?;
    list.iter().map(entity_from_placement).collect()
}

fn entity_from_placement(value: &Value) -> StudioResult<EntityDefDto> {
    let mut value = value.clone();
    let obj = value
        .as_object_mut()
        .ok_or_else(|| invalid("placement entity must be an object"))?;
    let archetype = obj
        .get("archetype")
        .and_then(Value::as_str)
        .map(str::to_owned);
    let archetype_name = obj
        .get("archetypeName")
        .and_then(Value::as_str)
        .map(str::to_owned);
    let chosen = match (archetype, archetype_name) {
        (Some(a), Some(b)) if a != b => {
            return Err(invalid("archetype and archetypeName disagree"));
        }
        (Some(a), _) => a,
        (None, Some(b)) => b,
        (None, None) => return Err(invalid("placement entity missing archetypeName")),
    };
    obj.insert("archetype".into(), Value::String(chosen));
    serde_json::from_value(value).map_err(|e| invalid(e.to_string()))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn one_record() -> Vec<u8> {
        let mut rec = vec![0u8; ENTITY_STRIDE];
        rec[0..4].copy_from_slice(&0x11u32.to_le_bytes());
        rec[OFF_MODEL..OFF_MODEL + 8].copy_from_slice(&0xF7FE_3C8F_0050_D615u64.to_le_bytes());
        let pos = [-6414.08f32, 4121.82, 20.8877];
        for (i, v) in pos.iter().enumerate() {
            rec[OFF_POS + i * 4..OFF_POS + i * 4 + 4].copy_from_slice(&v.to_le_bytes());
        }
        rec[OFF_ARCH..OFF_ARCH + 4].copy_from_slice(&0x615B_233Du32.to_le_bytes());
        rec[OFF_LOD..OFF_LOD + 2].copy_from_slice(&24i16.to_le_bytes());
        rec
    }

    #[test]
    fn reads_directory_and_roundtrips_json() {
        let rec = one_record();
        let mut data = vec![0u8; 8];
        data[0..4].copy_from_slice(&1u32.to_le_bytes());
        data[4..8].copy_from_slice(&8u32.to_le_bytes());
        data.extend_from_slice(&rec);
        let report = inspect_zmap(&data).unwrap();
        assert_eq!(report.entities.len(), 1);
        let e = &report.entities[0];
        assert_eq!(e.name, "0xF7FE3C8F0050D615");
        assert_eq!(e.archetype, "0x615B233D");
        assert_eq!(e.flags, 0x11);
        assert_eq!(e.lod.as_deref(), Some("24"));
        assert!((e.transform.translation[0] + 6414.08).abs() < 0.001);
        let json = placements_to_json(&report.entities).unwrap();
        let back = placements_from_json(&json).unwrap();
        assert_eq!(back[0].name, e.name);
        assert_eq!(back[0].flags, e.flags);
    }

    #[test]
    fn rsc8_wrapper_skips_header() {
        let rec = one_record();
        let mut data = b"RSC8".to_vec();
        data.extend_from_slice(&0x2Fu32.to_le_bytes());
        data.extend_from_slice(&0u32.to_le_bytes());
        data.extend_from_slice(&0u32.to_le_bytes());
        data.extend_from_slice(&1u32.to_le_bytes());
        data.extend_from_slice(&8u32.to_le_bytes());
        data.extend_from_slice(&rec);
        let report = inspect_zmap(&data).unwrap();
        assert_eq!(report.magic, "RSC8");
        assert_eq!(report.version, 0x2F);
        assert_eq!(report.entities[0].archetype, "0x615B233D");
    }

    fn patterned_record() -> Vec<u8> {
        let mut rec = vec![0x5Au8; ENTITY_STRIDE];
        rec[OFF_FLAGS..OFF_FLAGS + 4].copy_from_slice(&0x11u32.to_le_bytes());
        rec[OFF_MODEL..OFF_MODEL + 8].copy_from_slice(&0xF7FE_3C8F_0050_D615u64.to_le_bytes());
        for (i, v) in [0.1f32, 0.2, 0.3, 0.9].iter().enumerate() {
            rec[OFF_ROT + i * 4..OFF_ROT + i * 4 + 4].copy_from_slice(&v.to_le_bytes());
        }
        for (i, v) in [-6414.08f32, 4121.82, 20.8877].iter().enumerate() {
            rec[OFF_POS + i * 4..OFF_POS + i * 4 + 4].copy_from_slice(&v.to_le_bytes());
        }
        rec[OFF_ARCH..OFF_ARCH + 4].copy_from_slice(&0x615B_233Du32.to_le_bytes());
        for (i, v) in [1.0f32, 1.0, 1.0].iter().enumerate() {
            rec[OFF_SCALE + i * 4..OFF_SCALE + i * 4 + 4].copy_from_slice(&v.to_le_bytes());
        }
        rec[OFF_LOD..OFF_LOD + 2].copy_from_slice(&24i16.to_le_bytes());
        rec
    }

    #[test]
    fn placement_edits_roundtrip_without_touching_neighbors() {
        let rec = patterned_record();
        let mut table = vec![0u8; 8];
        table[0..4].copy_from_slice(&2u32.to_le_bytes());
        table[4..8].copy_from_slice(&8u32.to_le_bytes());
        table.extend_from_slice(&rec);
        let mut second = rec.clone();
        second[OFF_FLAGS] = 0x22;
        table.extend_from_slice(&second);
        let tail = table.len();
        table.extend_from_slice(&[0xA5u8; 16]);

        let report = inspect_zmap(&table).unwrap();
        assert_eq!(report.entities.len(), 2);
        assert_eq!(report.entities[0].transform.rotation, [0.1, 0.2, 0.3, 0.9]);
        assert_eq!(report.entities[0].transform.scale, [1.0, 1.0, 1.0]);
        let json = placements_to_json(&report.entities).unwrap();
        let parsed: Value = serde_json::from_str(&json).unwrap();
        assert_eq!(parsed["entities"][0]["archetypeName"], "0x615B233D");
        assert_eq!(parsed["entities"][0]["archetype"], "0x615B233D");
        let mut edited = placements_from_json(&json).unwrap();
        edited[1].transform.translation = [11.0, 22.0, 33.0];
        edited[1].transform.rotation = [0.0, 0.0, 0.5, 1.0];
        edited[1].transform.scale = [2.0, 3.0, 4.0];
        edited[1].flags = 0xABCD;
        edited[1].archetype = "0x11223344".into();

        let before = table.clone();
        write_placement_fields(&mut table, 8, 1, &edited[1]).unwrap();
        assert_eq!(&table[..8 + ENTITY_STRIDE], &before[..8 + ENTITY_STRIDE]);
        assert_eq!(&table[tail..], &before[tail..]);
        let record = &table[8 + ENTITY_STRIDE..8 + 2 * ENTITY_STRIDE];
        let untouched = [
            4..OFF_MODEL,
            OFF_MODEL..OFF_MODEL + 8,
            OFF_SCALE + 12..ENTITY_STRIDE,
        ];
        for range in untouched {
            assert_eq!(&record[range.clone()], &before[8 + ENTITY_STRIDE + range.start..8 + ENTITY_STRIDE + range.end], "{range:?}");
        }
        let back = inspect_zmap(&table).unwrap();
        assert_eq!(back.entities[0], report.entities[0]);
        assert_eq!(back.entities[1].flags, 0xABCD);
        assert_eq!(back.entities[1].archetype, "0x11223344");
        assert_eq!(back.entities[1].transform.translation, [11.0, 22.0, 33.0]);
        assert_eq!(back.entities[1].transform.rotation, [0.0, 0.0, 0.5, 1.0]);
        assert_eq!(back.entities[1].transform.scale, [2.0, 3.0, 4.0]);
        assert_eq!(back.entities[1].lod.as_deref(), Some("24"));
        assert_eq!(back.entities[1].name, report.entities[1].name);
    }

    #[test]
    fn malformed_tables_and_edits_fail_without_writing() {
        assert!(inspect_zmap(&[]).is_err());
        assert!(inspect_zmap(b"RSC8").is_err());
        assert!(inspect_zmap(b"RSC8\x00\x00").is_err());
        let mut huge = 2_000_000u32.to_le_bytes().to_vec();
        huge.extend_from_slice(&8u32.to_le_bytes());
        huge.extend_from_slice(&[0xFFu8; 8]);
        assert!(inspect_zmap(&huge).is_err());
        assert!(read_entity_table(&[], 0, usize::MAX).is_err());
        assert!(read_entity_table(&[0u8; 4], usize::MAX, 1).is_err());
        let mut nan = one_record();
        nan[OFF_POS..OFF_POS + 4].copy_from_slice(&f32::NAN.to_le_bytes());
        let decoded = read_entity_table(&nan, 0, 1).unwrap();
        assert!(placements_to_json(&decoded).is_err());
        let original = nan.clone();
        let mut edit = decoded[0].clone();
        edit.transform.translation = [1.0, 2.0, 3.0];
        edit.transform.rotation = [f32::NAN, 0.0, 0.0, 1.0];
        assert!(write_placement_fields(&mut nan, 0, 0, &edit).is_err());
        assert_eq!(nan, original);
        edit.transform.rotation = [0.0, 0.0, 0.0, 1.0];
        edit.archetype = "0x615B233Dextra".into();
        assert!(write_placement_fields(&mut nan, 0, 0, &edit).is_err());
        assert_eq!(nan, original);
        edit.archetype = "0x11".into();
        assert!(write_placement_fields(&mut nan, 0, 3, &edit).is_err());
        assert_eq!(nan, original);
        assert!(placements_from_json("").is_err());
        assert!(placements_from_json("{\"kind\":\"vise.placement.v2\",\"entities\":[]}").is_err());
        assert!(placements_from_json(
            "{\"kind\":\"vise.placement.v1\",\"entities\":[{\"name\":\"a\",\"archetype\":\"0x1\",\"archetypeName\":\"0x2\",\"transform\":{\"translation\":[0,0,0],\"rotation\":[0,0,0,1],\"scale\":[1,1,1]},\"flags\":0}]}"
        )
        .is_err());
        let alias = placements_from_json(
            "{\"kind\":\"vise.placement.v1\",\"entities\":[{\"name\":\"a\",\"archetypeName\":\"0x00000010\",\"transform\":{\"translation\":[1,2,3],\"rotation\":[0,0,0,1],\"scale\":[1,1,1]},\"flags\":4}]}",
        )
        .unwrap();
        assert_eq!(alias[0].archetype, "0x00000010");
        assert_eq!(alias[0].flags, 4);
    }
}
