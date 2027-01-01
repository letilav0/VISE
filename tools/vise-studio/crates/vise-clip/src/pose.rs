//! Euler degrees to a `vise.anim.pose` rotation the live ped preview can eval.
//!
//! Rotation is intrinsic Z-up: roll about X, pitch about Y, yaw about Z,
//! composed as `Rz(yaw) * Ry(pitch) * Rx(roll)`. `w` is kept non-negative,
//! matching the clip compiler.

use vise_studio_api::{StudioError, StudioResult};

const PED_BONES: &[(u32, &str)] = &[
    (0, "skel_root"),
    (11816, "skel_pelvis"),
    (23553, "skel_spine0"),
    (24816, "skel_spine1"),
    (24817, "skel_spine2"),
    (24818, "skel_spine3"),
    (39317, "skel_neck_1"),
    (31086, "skel_head"),
    (45509, "skel_l_upperarm"),
    (61163, "skel_l_forearm"),
    (18905, "skel_l_hand"),
    (40269, "skel_r_upperarm"),
    (28252, "skel_r_forearm"),
    (57005, "skel_r_hand"),
    (58271, "skel_l_thigh"),
    (63931, "skel_l_calf"),
    (14201, "skel_l_foot"),
    (51826, "skel_r_thigh"),
    (36864, "skel_r_calf"),
    (52301, "skel_r_foot"),
    (64729, "skel_l_clavicle"),
    (10706, "skel_r_clavicle"),
];

pub(crate) fn ped_bone_name(id: u32) -> Option<&'static str> {
    PED_BONES
        .iter()
        .find_map(|&(tag, name)| (tag == id || vise_hash::joaat32(name) == id).then_some(name))
}

pub fn build_fk_pose_luau(bone_id: u32, pitch_deg: f32, yaw_deg: f32, roll_deg: f32) -> String {
    build_fk_pose_luau_checked(bone_id, pitch_deg, yaw_deg, roll_deg).unwrap_or_default()
}

pub fn build_fk_pose_luau_checked(
    bone_id: u32,
    pitch_deg: f32,
    yaw_deg: f32,
    roll_deg: f32,
) -> StudioResult<String> {
    crate::FkAnimKeyframe {
        frame: 0,
        bones: vec![(bone_id, [roll_deg, pitch_deg, yaw_deg], 1.0, 1.0)],
    }
    .to_pose_luau()
}

impl crate::FkAnimKeyframe {
    pub fn to_pose_luau(&self) -> StudioResult<String> {
        // The native batch requires a common weight across all rows.
        let mut groups: Vec<(f32, String)> = Vec::new();
        for &(id, [roll, pitch, yaw], scale, weight) in &self.bones {
            let [x, y, z, w] = quat_from_euler(pitch, yaw, roll)?;
            if !scale.is_finite() || scale <= 0.0 || !(0.0..=1.0).contains(&weight) {
                return Err(StudioError::invalid_argument("invalid FK scale or weight"));
            }
            if [roll, pitch, yaw] == [0.0; 3] && scale == 1.0 {
                continue;
            }
            let bone = ped_bone_name(id)
                .ok_or_else(|| StudioError::invalid_argument("unknown ped bone"))?;
            let row = format!(
                "    {{ bone = \"{bone}\", rot = {{ x = {}, y = {}, z = {}, w = {} }}, scale = {scale}, weight = {weight} }},\n",
                fmt_num(x), fmt_num(y), fmt_num(z), fmt_num(w),
            );
            if let Some((_, rows)) = groups.iter_mut().find(|(w, _)| *w == weight) {
                rows.push_str(&row);
            } else {
                groups.push((weight, row));
            }
        }
        let mut text = String::from(
            "--!strict\nlocal ped = vise.native.call(\"PLAYER::PLAYER_PED_ID\", \"->h\")\n\
             if not vise.native.handle_valid(ped) then return end\n",
        );
        for (_, rows) in groups {
            text.push_str("do\nlocal bones = {\n");
            text.push_str(&rows);
            text.push_str("}\nassert(vise.anim.pose.set_many(ped, bones))\nend\n");
        }
        Ok(text)
    }

    /// Generates a packaged Luau script wrapped in a `vise.on_tick` retry-until-applied
    /// guard so staging into `scripts/` works even when `PLAYER_PED_ID` is not ready at
    /// `require` time.
    pub fn to_staged_pose_luau(&self) -> StudioResult<String> {
        let mut groups: Vec<(f32, String)> = Vec::new();
        for &(id, [roll, pitch, yaw], scale, weight) in &self.bones {
            let [x, y, z, w] = quat_from_euler(pitch, yaw, roll)?;
            if !scale.is_finite() || scale <= 0.0 || !(0.0..=1.0).contains(&weight) {
                return Err(StudioError::invalid_argument("invalid FK scale or weight"));
            }
            if [roll, pitch, yaw] == [0.0; 3] && scale == 1.0 {
                continue;
            }
            let bone = ped_bone_name(id)
                .ok_or_else(|| StudioError::invalid_argument("unknown ped bone"))?;
            let row = format!(
                "            {{ bone = \"{bone}\", rot = {{ x = {}, y = {}, z = {}, w = {} }}, scale = {scale}, weight = {weight} }},\n",
                fmt_num(x), fmt_num(y), fmt_num(z), fmt_num(w),
            );
            if let Some((_, rows)) = groups.iter_mut().find(|(w, _)| *w == weight) {
                rows.push_str(&row);
            } else {
                groups.push((weight, row));
            }
        }
        let mut text = String::from(
            "--!strict\nlocal applied = false\nvise.on_tick(function()\n\
             \x20   if applied then return end\n\
             \x20   local ok_ped, ped = pcall(vise.native.call, \"PLAYER::PLAYER_PED_ID\", \"->h\")\n\
             \x20   if not ok_ped or not vise.native.handle_valid(ped) then return end\n",
        );
        if groups.is_empty() {
            text.push_str("    applied = true\nend)\n");
            return Ok(text);
        }
        text.push_str("    local ok_apply = pcall(function()\n");
        for (_, rows) in groups {
            text.push_str("        local bones = {\n");
            text.push_str(&rows);
            text.push_str("        }\n        assert(vise.anim.pose.set_many(ped, bones))\n");
        }
        text.push_str(
            "    end)\n    if ok_apply then\n        applied = true\n    end\nend)\n",
        );
        Ok(text)
    }
}

fn quat_from_euler(pitch_deg: f32, yaw_deg: f32, roll_deg: f32) -> StudioResult<[f32; 4]> {
    if ![pitch_deg, yaw_deg, roll_deg].iter().all(|v| v.is_finite()) {
        return Err(StudioError::invalid_argument(
            "pitch, yaw, and roll must be finite degrees",
        ));
    }
    let pitch = (pitch_deg as f64).to_radians() * 0.5;
    let yaw = (yaw_deg as f64).to_radians() * 0.5;
    let roll = (roll_deg as f64).to_radians() * 0.5;
    let (sp, cp) = (pitch.sin(), pitch.cos());
    let (sy, cy) = (yaw.sin(), yaw.cos());
    let (sr, cr) = (roll.sin(), roll.cos());
    let mut x = sr * cp * cy - cr * sp * sy;
    let mut y = cr * sp * cy + sr * cp * sy;
    let mut z = cr * cp * sy - sr * sp * cy;
    let mut w = cr * cp * cy + sr * sp * sy;
    if w < 0.0 {
        x = -x;
        y = -y;
        z = -z;
        w = -w;
    }
    Ok([x as f32, y as f32, z as f32, w as f32])
}

fn fmt_num(v: f32) -> String {
    let mut s = format!("{v:.8}");
    if s.contains('.') {
        while s.ends_with('0') {
            s.pop();
        }
        if s.ends_with('.') {
            s.pop();
        }
    }
    if s == "-0" {
        "0".to_string()
    } else {
        s
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn identity_pose_is_a_safe_snippet() {
        let text = build_fk_pose_luau(11816, 0.0, 0.0, 0.0);
        assert!(text.contains("PLAYER::PLAYER_PED_ID"));
        assert!(text.contains("vise.native.handle_valid"));
        assert!(!text.contains("pose.set"));
        let arm = build_fk_pose_luau(40269, -75.0, 0.0, 0.0);
        assert!(arm.contains("bone = \"skel_r_upperarm\""));
        assert!(!arm.contains("40269"));
    }

    #[test]
    fn batches_only_edited_bones_with_matching_weights() {
        let code = crate::FkAnimKeyframe {
            frame: 0,
            bones: vec![
                (0, [0.0; 3], 1.0, 1.0),
                (11816, [0.0; 3], 1.2, 1.0),
                (40269, [0.0, -75.0, 0.0], 1.0, 0.5),
                (28252, [0.0, 0.0, -50.0], 1.0, 0.5),
            ],
        }
        .to_pose_luau()
        .unwrap();
        assert_eq!(code.matches("pose.set_many").count(), 2);
        assert_eq!(code.matches("bone = ").count(), 3);
        assert!(!code.contains("skel_root"));
        assert!(code.contains("skel_pelvis"));
        assert!(code.contains("skel_r_forearm"));
    }

    #[test]
    fn yaw_90_is_a_unit_quaternion() {
        let text = build_fk_pose_luau(0, 0.0, 90.0, 0.0);
        assert!(text.contains("z = "));
        assert!(text.contains("w = "));
        let q = quat_from_euler(0.0, 90.0, 0.0).unwrap();
        let len = (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]).sqrt();
        assert!((len - 1.0).abs() < 1.0e-5);
        assert!(q[3] >= 0.0);
        assert!((q[2] - std::f32::consts::FRAC_1_SQRT_2).abs() < 1.0e-5);
    }

    #[test]
    fn non_finite_angles_are_refused() {
        assert!(build_fk_pose_luau(1, f32::NAN, 0.0, 0.0).is_empty());
        let err = build_fk_pose_luau_checked(1, f32::INFINITY, 0.0, 0.0).unwrap_err();
        assert_eq!(err.kind, vise_studio_api::StudioErrorKind::InvalidArgument);
    }

    #[test]
    fn joaat_and_tag_both_emit_the_runtime_bone_name() {
        let by_tag = build_fk_pose_luau(31086, 0.0, 20.0, 0.0);
        let by_hash = build_fk_pose_luau(vise_hash::joaat32("SKEL_HEAD"), 0.0, 20.0, 0.0);
        assert!(by_tag.contains("PLAYER::PLAYER_PED_ID"));
        assert!(by_tag.contains("\"->h\""));
        assert!(by_tag.contains("vise.anim.pose.set_many"));
        assert!(by_tag.contains("bone = \"skel_head\""));
        assert!(by_hash.contains("bone = \"skel_head\""));
        assert!(!by_tag.contains("31086"));
        assert!(!by_hash.contains("SKEL_HEAD"));
    }

    #[test]
    fn staged_pose_luau_wraps_in_on_tick_retry_guard() {
        let script = crate::FkAnimKeyframe {
            frame: 0,
            bones: vec![(40269, [0.0, -45.0, 0.0], 1.0, 1.0)],
        }
        .to_staged_pose_luau()
        .unwrap();
        assert!(script.contains("local applied = false"));
        assert!(script.contains("vise.on_tick(function()"));
        assert!(script.contains("if applied then return end"));
        assert!(script.contains("PLAYER::PLAYER_PED_ID"));
        assert!(script.contains("vise.native.handle_valid(ped)"));
        assert!(script.contains("vise.anim.pose.set_many(ped, bones)"));
        assert!(script.contains("applied = true"));
    }
}
