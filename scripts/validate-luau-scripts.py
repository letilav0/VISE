#!/usr/bin/env python3
"""Static validator for VISE GTA VI 1.0.2.1 Luau mod scripts.

Pure Python 3 stdlib tool that scans `.luau` files or directories (default:
`scripts/`) and checks:
  1. 64-bit native hashes (`0x[0-9A-Fa-f]{16}`) against
     `profiles/natives.1.0.2.1.json` (unknown/hallucinated hashes -> error).
  2. Canonical `NAMESPACE::NAME` native references against
     `profiles/natives.1.0.2.1.json` (unknown names -> error + suggestion).
  3. Cross-checks referenced natives against `docs/ragetools-pr-patches.json`
     for NOOP/const stubs, crash hazards (e.g. multi-cell / AVX2 >32B struct
     returns or by-val struct params), u64 width mismatches, and the dead
     write-only `PLAYER::SET_PLAYER_MODEL` (`0x895CEAF912BFC7FF`) queue.
  4. GTA VI 1.0.2.1 radian-vs-degree pitfalls on `CAMERA::GET_GAMEPLAY_CAM_ROT`
     and `ENTITY::GET_ENTITY_HEADING` (e.g. `* math.pi / 180` or `math.rad()`).

Usage:
  python scripts/validate-luau-scripts.py [paths...] [--json] [--strict] [--check]
"""

from __future__ import annotations

import argparse
import dataclasses
import difflib
import json
import pathlib
import re
import sys
from typing import Iterable, Optional


REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_NATIVES_PATH = REPO_ROOT / "profiles" / "natives.1.0.2.1.json"
DEFAULT_PATCHES_PATH = REPO_ROOT / "docs" / "ragetools-pr-patches.json"

SET_PLAYER_MODEL_HASH = "0X895CEAF912BFC7FF"
CHANGE_PLAYER_PED_HASH = "0XF4F8302A9720DDC6"
SET_PED_ARMOUR_HASH = "0X344739AAF8F29535"
NEW_LOAD_SCENE_STOP_HASH = "0X0027EED4D15D9B32"
SET_NEW_WAYPOINT_AT_COORD_HASH = "0X43D5F41AED047FF0"
SET_CAM_COORD_HASH = "0X611B6219061182BE"
SET_CAM_ROT_HASH = "0XF52878E69C20597E"
IS_VEHICLE_EXTRA_TURNED_ON_HASH = "0XDAE82BAE3137EEBD"
SET_VEHICLE_FORWARD_SPEED_HASH = "0X60ED09180606D50B"
SET_VEHICLE_ON_GROUND_PROPERLY_HASH = "0XFE1F80AD8D9CCCDA"
SET_VEHICLE_OUT_OF_CONTROL_HASH = "0X6F3C6EA75E7D4D13"
APPLY_INVENTORY_UPDATES_HASH = "0X1CBAF3CD83359F0E"
SET_AMMO_IN_CLIP_HASH = "0X29A34B68232D56CB"
SET_TOTAL_PED_DAMAGE_MODIFIER_HASH = "0XF14EF1058EFF53D6"
SET_RAIN_HASH = "0XD97CF029E6C203FA"
SET_WIND_DIRECTION_HASH = "0XA0A82DD5D52BBF6E"
CLEAR_WIND_DIRECTION_HASH = "0XA117AF47CF2C2E11"
SET_CLOCK_TIME_HASH = "0X04D21127C5AD3A60"
SET_CURR_WEATHER_STATE_HASH = "0X5E2192A205C1C357"
SET_WEATHER_TYPE_HASH = "0X01F6A4A5A6E8B0E5"
OVERRIDE_OCEAN_BEAUFORT_SCALE_HASH = "0X077EC09603F21411"
GET_WATER_HEIGHT_HASH = "0XD77EC09603574DC0"
GET_WATER_HEIGHT_NO_WAVES_HASH = "0X5D9D3FC0230C96F5"
SET_PED_CONFIG_FLAG_HASH = "0X40BE3B9CE6EC01B3"
GET_PED_CONFIG_FLAG_HASH = "0X376D4AEC811ACEE7"
GET_PLAYER_GROUP_HASH = "0XCF9B81F4F8A39054"
ADD_RELATIONSHIP_GROUP_HASH = "0XD6A6DBC9C781CF9A"
SET_AMBIENT_VEHICLE_RANGE_MULTIPLIER_THIS_FRAME_HASH = "0XFA3FF61B2CBDA50C"
CLEAR_AREA_HASH = "0X15882A4EC477D569"
SET_PED_AS_GROUP_LEADER_HASH = "0XAB9A0431D587E69F"
GET_ENTITY_HEADING_HASH = "0X91D0AAF83DCF226A"
GET_GAMEPLAY_CAM_ROT_HASH = "0XA7D6A859FDAD2D4A"

# Legacy GTA V natives proven REMOVED from GTA VI 1.0.2.1 (game_scarlett_master.exe),
# with exact binary-verified 1.0.2.1 replacement hints.
# Tuple: (canonical_legacy_name, legacy_hash_upper, replacement_hint).
REMOVED_LEGACY_NATIVES: tuple[tuple[str, str, str], ...] = (
    (
        "PED::CREATE_PED",
        "0XD49F9B0955C367DE",
        "PED::_CREATE_PED_OUTFIT (0xC3A8018F37C83A00, 64-bit MM3-64 modelHash, heading in RADIANS, +0x30 pad=0) "
        "or PED::_CREATE_PED_WITH_FLAGS (0x0565F19B487129C6, 32-bit archetypeHash)",
    ),
    (
        "PED::CREATE_RANDOM_PED",
        "0XB4AC7D0CF06BFE8F",
        "PED::_CREATE_PED_POPULATION_SET (0x2871A7B6560A108E) "
        "or PED::_CREATE_PED_OUTFIT (0xC3A8018F37C83A00)",
    ),
    (
        "PED::CLONE_PED",
        "0XEF29A16337FACADB",
        "PED::_CLONE_PED_ASYNC (0x8028290CFD9E5C58) or PED::_CLONE_PED_ALT_ASYNC (0xF6BF758C39719D5A)",
    ),
    (
        "PED::GET_PED_TYPE",
        "0XFF059E1E4C01E63C",
        "STREAMING::IS_MODEL_A_PED (0x292E82253C0F6216)",
    ),
    (
        "PED::SET_PED_NEVER_LEAVES_GROUP",
        "0X3DBFC55D5C9BB447",
        "PED::SET_PED_CONFIG_FLAG(ped, 222 /* PCF_NeverLeavesGroup */, enabled)",
    ),
    (
        "PED::SET_PED_RESET_FLAG",
        "0XC1E8A365BF3B29F2",
        "PED::SET_PED_CONFIG_FLAG (0x40BE3B9CE6EC01B3, ePedScriptConfigFlags 0..1115) "
        "or PED::_SET_PED_GAMEPLAY_FLAG (0x1EA21DD31BB8EA95)",
    ),
    (
        "PED::GET_PED_RESET_FLAG",
        "0XAF9E59B1B1FBF2A0",
        "PED::GET_PED_CONFIG_FLAG (0x376D4AEC811ACEE7, ePedScriptConfigFlags 0..1115) "
        "or PED::_GET_PED_FLAG (0x25561F473062A7F5)",
    ),
    (
        "PED::SET_PED_SUFFERS_CRITICAL_HITS",
        "0XEBD76F2359F190AC",
        "PED::SET_PED_CONFIG_FLAG(ped, 209 /* PCF_NoCriticalHits */, not enable)",
    ),
    (
        "PED::SET_PED_TO_RAGDOLL",
        "0XAE99FB955581844A",
        "PED::_REQUEST_RAGDOLL_FOR_PED (0x54B629567F80CD9A)",
    ),
    (
        "TASK::TASK_PLAY_ANIM",
        "0XEA47FE3719165B94",
        "TASK::PLAY_ENTITY_SCRIPTED_ANIM (0xB818030E885E113A)",
    ),
    (
        "TASK::TASK_PLAY_ANIM_ADVANCED",
        "0X83CDB10EA29B370B",
        "TASK::PLAY_ENTITY_SCRIPTED_ANIM (0xB818030E885E113A, ScriptedAnimParams +0x58 pos / +0x68 rot)",
    ),
)
REMOVED_LEGACY_BY_NAME: dict[str, tuple[str, str]] = {
    name: (h_key, hint) for name, h_key, hint in REMOVED_LEGACY_NATIVES
}
REMOVED_LEGACY_BY_HASH: dict[str, tuple[str, str]] = {
    h_key: (name, hint) for name, h_key, hint in REMOVED_LEGACY_NATIVES
}

# Verified 1.0.2.1 animation & clip-set natives that switched from GTA V `const char*`
# string args (`s`/`str`/`string`) to 32-bit `u32` JOAAT32 hashes (passing a string
# pointer truncates the pointer to 32 bits and silently fails!).
# Maps HASH -> (canonical_name, hash_arg_indices, example_luau_sig).
ANIM_JOAAT32_HASH_NATIVES: dict[str, tuple[str, tuple[int, ...], str]] = {
    "0XCDE06B4B579D5D52": ("STREAMING::REQUEST_ANIM_DICT", (0,), "u32->"),
    "0XFF64BF35D8009017": ("STREAMING::HAS_ANIM_DICT_LOADED", (0,), "u32->b"),
    "0XAC5CC2B9B89CEBAF": ("STREAMING::REMOVE_ANIM_DICT", (0,), "u32->"),
    "0XF280EAF2AC80BB34": ("STREAMING::DOES_ANIM_DICT_EXIST", (0,), "u32->b"),
    "0X857DFED91089EE4A": ("STREAMING::REQUEST_CLIP_SET", (0,), "u32->"),
    "0X25E33C4DE0DC2949": ("STREAMING::HAS_CLIP_SET_LOADED", (0,), "u32->b"),
    "0X1183290F7E805E4E": ("STREAMING::REMOVE_CLIP_SET", (0,), "u32->"),
    "0X2BF15FF56800C95E": ("TASK::STOP_ANIM_TASK", (1, 2), "h,u32,u32,f32->"),
    "0X593B6EB7211B62A3": ("ENTITY::IS_ENTITY_PLAYING_ANIM", (1, 2), "h,u32,u32,i32->b"),
    "0X61D7758C9D8ADFC7": ("ENTITY::GET_ENTITY_ANIM_CURRENT_TIME", (1, 2), "h,u32,u32->f32"),
    "0X79216EA6879A6E26": ("ENTITY::STOP_ENTITY_ANIM", (1, 2), "h,u32,u32,f32->"),
}

# Complete set of 2 binary-verified stubbed no-op weather MISC:: natives in GTA VI 1.0.2.1.
STUBBED_NOOP_WEATHER_NATIVES: dict[str, tuple[str, str]] = {
    "0X393BEE86D6E94CF2": (
        "MISC::_EXCLUDE_WEATHER_TYPE",
        "MISC::SET_WEATHER_TYPE (0x01F6A4A5A6E8B0E5) / MISC::_SET_WEATHER_TYPE_FROZEN",
    ),
    "0X06E9466BDBC31217": (
        "MISC::_RESET_WEATHER_OVERRIDES",
        "MISC::CLEAR_OVERRIDE_WEATHER (0x9001C33C7F5C670E) and MISC::CLEAR_WEATHER_TYPE_PERSIST (0xECE1B51627A201A3)",
    ),
}

# Complete set of 5 binary-verified stubbed no-op VEHICLE:: natives in GTA VI 1.0.2.1.
# Maps HASH -> (canonical_name, replacement_hint).
STUBBED_NOOP_VEHICLE_NATIVES: dict[str, tuple[str, str]] = {
    "0X047290F0CA65715E": (
        "VEHICLE::SET_VEHICLE_DOORS_LOCKED_FOR_PLAYER",
        "VEHICLE::_SET_VEHICLE_DOORS_LOCKED_FOR_PED (0x88EA2F09E464074E)",
    ),
    "0X56B70723DC7E6882": (
        "VEHICLE::SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS",
        "VEHICLE::SET_VEHICLE_DOORS_LOCKED (0xF8A2AA2669087595)",
    ),
    "0X2A6CF278FD7300BD": (
        "VEHICLE::DETACH_VEHICLE_FROM_ANY_TOW_TRUCK",
        "VEHICLE::DETACH_VEHICLE_FROM_TOW_TRUCK",
    ),
    "0X178990082BD779FC": (
        "VEHICLE::SET_DISABLE_RANDOM_TRAINS_THIS_FRAME",
        "VEHICLE::SET_RANDOM_TRAINS",
    ),
    "0X0F6BB7512E461A16": (
        "VEHICLE::_GET_IS_VEHICLE_STUCK",
        "VEHICLE::IS_VEHICLE_STUCK_TIMER_UP / VEHICLE::IS_VEHICLE_STUCK_ON_ROOF",
    ),
}

# GTA VI 1.0.2.1 PLAYER:: wanted/law natives that changed from GTA V's 32-bit
# Player index to a 16-byte Ped handle (`h`) in arg0.
PED_HANDLE_WANTED_NATIVES: dict[str, str] = {
    "0X88C97E5E37D82C5F": "PLAYER::SET_PLAYER_WANTED_LEVEL",
    "0XF6740262543ACD06": "PLAYER::GET_PLAYER_WANTED_LEVEL",
    "0X6D738559B1B46693": "PLAYER::CLEAR_PLAYER_WANTED_LEVEL",
    "0X3CDC5451252F7504": "PLAYER::SET_POLICE_IGNORE_PLAYER",
    "0X76DA47ADCB9CF589": "PLAYER::SET_EVERYONE_IGNORE_PLAYER",
    "0XDBCDB3C91E3F52B3": "PLAYER::IS_PLAYER_WANTED_LEVEL_GREATER",
    "0X7174F351F9D2EB0E": "PLAYER::RESET_WANTED_LEVEL_DIFFICULTY",
}

# Verified 1.0.2.1 natives whose script arg cell count changed from GTA V.
# Maps HASH -> (expected_arg_cells, canonical_name, example_luau_sig).
EXACT_CELL_COUNT_NATIVES: dict[str, tuple[int, str, str]] = {
    "0X834CDF67555CB075": (4, "TASK::CLEAR_PED_TASKS_IMMEDIATELY", "h,b,b->"),
    "0XE9500D321E10C3ED": (3, "TASK::CLEAR_PED_TASKS", "h,b->"),
    "0X27306B56B7FA2D4E": (3, "ENTITY::GET_ENTITY_VELOCITY", "h,i32->v3"),
    "0X742054EA53D89812": (7, "ENTITY::SET_ENTITY_HEALTH", "h,i32,h,b,b->"),
    "0X92E8F3C3EA28A89F": (2, "ENTITY::GET_ENTITY_MAX_HEALTH", "h->i32"),
    SET_CAM_COORD_HASH: (4, "CAMERA::SET_CAM_COORD", "i32,v3,b->"),
    SET_CAM_ROT_HASH: (5, "CAMERA::SET_CAM_ROT", "i32,v3,i32,b->"),
    SET_VEHICLE_FORWARD_SPEED_HASH: (4, "VEHICLE::SET_VEHICLE_FORWARD_SPEED", "h,f32,b->"),
    SET_VEHICLE_ON_GROUND_PROPERLY_HASH: (5, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY", "h,b,i32,b->b"),
    SET_VEHICLE_OUT_OF_CONTROL_HASH: (6, "VEHICLE::SET_VEHICLE_OUT_OF_CONTROL", "h,b,b,h->"),
    SET_CLOCK_TIME_HASH: (4, "CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->"),
    SET_CURR_WEATHER_STATE_HASH: (4, "MISC::SET_CURR_WEATHER_STATE", "u32,u32,f32,b->"),
    SET_WEATHER_TYPE_HASH: (7, "MISC::SET_WEATHER_TYPE", "u32,b,b,b,f32,b,b->"),
    OVERRIDE_OCEAN_BEAUFORT_SCALE_HASH: (2, "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE", "i32,b->"),
    GET_WATER_HEIGHT_HASH: (3, "WATER::GET_WATER_HEIGHT", "v3,u64->b"),
    GET_WATER_HEIGHT_NO_WAVES_HASH: (3, "WATER::GET_WATER_HEIGHT_NO_WAVES", "v3,u64->b"),
    SET_PED_CONFIG_FLAG_HASH: (4, "PED::SET_PED_CONFIG_FLAG", "h,i32,b->"),
    GET_PED_CONFIG_FLAG_HASH: (3, "PED::GET_PED_CONFIG_FLAG", "h,i32->b"),
    CLEAR_AREA_HASH: (4, "MISC::CLEAR_AREA", "v3,f32,u64->"),
    SET_PED_AS_GROUP_LEADER_HASH: (5, "PED::SET_PED_AS_GROUP_LEADER", "h,h,b->"),
}

# Verified 1.0.2.1 setters that gained a mandatory trailing BOOL cell.
TRAILING_BOOL_NATIVES: dict[str, tuple[str, str]] = {
    SET_CAM_COORD_HASH: ("CAMERA::SET_CAM_COORD", "i32,v3,b->"),
    SET_CAM_ROT_HASH: ("CAMERA::SET_CAM_ROT", "i32,v3,i32,b->"),
    SET_VEHICLE_FORWARD_SPEED_HASH: ("VEHICLE::SET_VEHICLE_FORWARD_SPEED", "h,f32,b->"),
    SET_CLOCK_TIME_HASH: ("CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->"),
    SET_CURR_WEATHER_STATE_HASH: ("MISC::SET_CURR_WEATHER_STATE", "u32,u32,f32,b->"),
    OVERRIDE_OCEAN_BEAUFORT_SCALE_HASH: ("WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE", "i32,b->"),
    SET_PED_AS_GROUP_LEADER_HASH: ("PED::SET_PED_AS_GROUP_LEADER", "h,h,b->"),
}

RADIAN_NATIVES: dict[str, str] = {
    GET_GAMEPLAY_CAM_ROT_HASH: "CAMERA::GET_GAMEPLAY_CAM_ROT",
    GET_ENTITY_HEADING_HASH: "ENTITY::GET_ENTITY_HEADING",
}

# Known non-native 64-bit constants (e.g. MurmurHash3_x64_128 mixing constants).
KNOWN_NON_NATIVE_HEX64: set[str] = {
    "0X87C37B91114253D5",
    "0X4CF5AD432745937F",
    "0XFF51AFD7ED558CCD",
    "0XC4CEB9FE1A85EC53",
}

# Context keywords on a variable/table declaration indicating 64-bit model/asset hashes
# rather than native handler hashes.
MODEL_HASH_CONTEXT_RE = re.compile(
    r"(?:MODEL_HASH|KNOWN_MODEL|VEHICLE_HASH|PED_HASH|OBJECT_HASH|PROP_HASH|IPL_HASH|ASSET_HASH)",
    re.IGNORECASE,
)

HEX64_RE = re.compile(r"\b0[xX][0-9A-Fa-f]{16}\b")
CANONICAL_NAME_RE = re.compile(r'(["\'])([A-Z][A-Z0-9_]*::[A-Z0-9_]+)\1')

# Matches direct or pcall-wrapped vise.native.call / vise.native.resolve invocations.
NATIVE_CALL_RE = re.compile(
    r"(?:pcall\s*\(\s*vise\.native\.(?P<pfn>call|resolve)\s*,|vise\.native\.(?P<fn>call|resolve)\s*\()\s*"
    r'(?P<target>(?:"[^"]*"|\'[^\']*\'|0[xX][0-9A-Fa-f]{16}|[A-Za-z_][A-Za-z0-9_.]*))'
    r'(?:\s*,\s*(?P<sig>(?:"[^"]*"|\'[^\']*\')))?',
    re.MULTILINE,
)

# Maximum .luau source size accepted by the VISE Luau script watcher.
MAX_WATCHER_SOURCE_BYTES = 65536

# Exact slot types accepted by parse_slot_type() in plugins/luau/src/plugin.cpp:390-442.
# Maps token -> (native_slot_cells, lua_value_count).
RUNTIME_SLOT_TYPES: dict[str, tuple[int, int]] = {
    "i32": (1, 1),
    "u32": (1, 1),
    "b": (1, 1),
    "bool": (1, 1),
    "f32": (1, 1),
    "i64": (1, 1),
    "u64": (1, 1),
    "h": (2, 1),
    "handle": (2, 1),
    "v3": (2, 3),
    "vec3": (2, 3),
}

# Exact named key table from plugins/luau/src/input_keys.cpp (kNamedKeys + kExtraPunctuation).
INPUT_NAMED_KEYS: frozenset[str] = frozenset({
    # Mouse
    "LMB", "MOUSE1", "RMB", "MOUSE2", "MMB", "MOUSE3",
    "XBUTTON1", "MOUSE4", "XBUTTON2", "MOUSE5",
    # Editing & Navigation
    "BACKSPACE", "BACK", "TAB", "ENTER", "RETURN",
    "SHIFT", "CTRL", "CONTROL", "ALT", "MENU", "PAUSE",
    "CAPSLOCK", "CAPS", "ESC", "ESCAPE", "SPACE", "SPACEBAR",
    "PAGEUP", "PGUP", "PAGEDOWN", "PGDN", "END", "HOME",
    "LEFT", "UP", "RIGHT", "DOWN", "INSERT", "INS", "DELETE", "DEL",
    # Numpad
    "NUMPAD0", "NUMPAD1", "NUMPAD2", "NUMPAD3", "NUMPAD4",
    "NUMPAD5", "NUMPAD6", "NUMPAD7", "NUMPAD8", "NUMPAD9",
    "NUM0", "NUM1", "NUM2", "NUM3", "NUM4",
    "NUM5", "NUM6", "NUM7", "NUM8", "NUM9",
    "MULTIPLY", "ADD", "SUBTRACT", "DECIMAL", "DIVIDE",
    # Left/Right Modifiers
    "LSHIFT", "RSHIFT", "LCTRL", "LCONTROL", "RCTRL", "RCONTROL",
    "LALT", "LMENU", "RALT", "RMENU",
    # Punctuation + kExtraPunctuation
    "SEMICOLON", "EQUALS", "PLUS", "COMMA", "MINUS", "PERIOD",
    "SLASH", "GRAVE", "TILDE", "LBRACKET", "BACKSLASH", "RBRACKET", "APOSTROPHE",
})
INPUT_SINGLE_CHAR_SYMBOLS: frozenset[str] = frozenset("-=[];',./\\`")

INTERFACE_CALL_RE = re.compile(
    r"(?:pcall\s*\(\s*vise\.native\.interface_call\s*,|vise\.native\.interface_call\s*\()",
    re.MULTILINE,
)
UI_CALLBACK_RE = re.compile(
    r"\bvise\.ui\.(?P<fn>on_menu|on_hud)\s*\(",
    re.MULTILINE,
)
NATIVE_CALL_OR_IFACE_RE = re.compile(
    r"\bvise\.native\.(?P<fn>call|interface_call)\b"
)
GLOBAL_PRINT_CALL_RE = re.compile(r"(?<![A-Za-z0-9_.:])print\s*\(")
INPUT_KEY_CALL_RE = re.compile(
    r"(?:pcall\s*\(\s*vise\.input\.(?P<pfn>is_down|just_pressed)\s*,|vise\.input\.(?P<fn>is_down|just_pressed)\s*\()",
    re.MULTILINE,
)

# Degree-to-radian conversion idioms that indicate a radians-as-degrees mistake.
DEG_TO_RAD_EXPR_RE = re.compile(
    r"(?:"
    r"\*\s*\(?\s*math\.pi\s*/\s*180(?:\.0*)?\s*\)?"
    r"|/\s*180(?:\.0*)?\s*\*\s*math\.pi"
    r"|math\.pi\s*/\s*180(?:\.0*)?\s*\*"
    r"|\*\s*(?:DEG_TO_RAD|deg_to_rad|kDegToRad|0\.01745\d*)\b"
    r")"
)

LOCAL_ASSIGN_RE = re.compile(
    r"^\s*(?:local\s+)?(?P<lhs>[A-Za-z_][A-Za-z0-9_]*(?:\s*,\s*[A-Za-z_][A-Za-z0-9_]*)*)\s*="
)


@dataclasses.dataclass(frozen=True)
class Diagnostic:
    file: str
    line: int
    column: int
    severity: str  # "error" | "warning"
    rule: str
    message: str
    native: Optional[str] = None
    hash: Optional[str] = None

    def to_dict(self) -> dict[str, object]:
        out: dict[str, object] = {
            "file": self.file,
            "line": self.line,
            "column": self.column,
            "severity": self.severity,
            "rule": self.rule,
            "message": self.message,
        }
        if self.native is not None:
            out["native"] = self.native
        if self.hash is not None:
            out["hash"] = self.hash
        return out


@dataclasses.dataclass
class Catalog:
    build: str
    by_hash: dict[str, dict[str, str]]
    by_name: dict[str, dict[str, str]]
    namespaces: set[str]
    names_by_ns: dict[str, list[str]]
    patches_by_hash: dict[str, dict[str, object]]


def normalize_hex64(raw: str) -> str:
    return "0x" + raw[2:].upper()


def load_catalog(natives_path: pathlib.Path, patches_path: Optional[pathlib.Path]) -> Catalog:
    if not natives_path.is_file():
        raise FileNotFoundError(f"Native profile not found: {natives_path}")

    raw_natives = json.loads(natives_path.read_text(encoding="utf-8"))
    build = str(raw_natives.get("build", "unknown"))
    by_hash: dict[str, dict[str, str]] = {}
    by_name: dict[str, dict[str, str]] = {}
    namespaces: set[str] = set()
    names_by_ns: dict[str, list[str]] = {}

    for entry in raw_natives.get("natives", []):
        h_raw = str(entry.get("hash", "")).strip()
        name = str(entry.get("name", "")).strip()
        if not h_raw or not name:
            continue
        h_key = h_raw.upper()
        norm_entry = {
            "hash": normalize_hex64(h_raw),
            "name": name,
            "rva": str(entry.get("rva", "")),
        }
        by_hash[h_key] = norm_entry
        by_name[name] = norm_entry
        if "::" in name:
            ns = name.split("::", 1)[0]
            namespaces.add(ns)
            names_by_ns.setdefault(ns, []).append(name)

    patches_by_hash: dict[str, dict[str, object]] = {}
    if patches_path is not None and patches_path.is_file():
        raw_patches = json.loads(patches_path.read_text(encoding="utf-8"))
        for patch in raw_patches.get("patches", []):
            h_raw = str(patch.get("hash", "")).strip()
            if h_raw:
                patches_by_hash[h_raw.upper()] = patch

    return Catalog(
        build=build,
        by_hash=by_hash,
        by_name=by_name,
        namespaces=namespaces,
        names_by_ns=names_by_ns,
        patches_by_hash=patches_by_hash,
    )


def strip_luau_comments(source: str) -> tuple[str, dict[int, set[str]]]:
    """Strip Luau single-line and block comments while preserving line/column positions.

    Also records per-line inline validator directives (`-- vise-validate: ignore`
    or `-- vise-validate: model-hash`).
    """
    n = len(source)
    out: list[str] = []
    directives: dict[int, set[str]] = {}
    i = 0
    line = 1

    while i < n:
        ch = source[i]

        # String literals: preserve verbatim so "--" inside strings is never stripped.
        if ch in ('"', "'", "`"):
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = source[i]
                out.append(c)
                if c == "\n":
                    line += 1
                if c == "\\" and i + 1 < n:
                    i += 1
                    nxt = source[i]
                    out.append(nxt)
                    if nxt == "\n":
                        line += 1
                    i += 1
                    continue
                i += 1
                if c == quote:
                    break
            continue

        # Long bracket string literal [[ ... ]] or [=[ ... ]=]
        if ch == "[" and i + 1 < n and source[i + 1] in ("[", "="):
            j = i + 1
            while j < n and source[j] == "=":
                j += 1
            if j < n and source[j] == "[":
                eq_count = j - (i + 1)
                close_seq = "]" + ("=" * eq_count) + "]"
                end_idx = source.find(close_seq, j + 1)
                if end_idx == -1:
                    chunk = source[i:]
                    out.append(chunk)
                    line += chunk.count("\n")
                    i = n
                else:
                    chunk = source[i : end_idx + len(close_seq)]
                    out.append(chunk)
                    line += chunk.count("\n")
                    i = end_idx + len(close_seq)
                continue

        # Comments: --[[ ... ]] or -- ...
        if ch == "-" and i + 1 < n and source[i + 1] == "-":
            comment_start = i
            j = i + 2
            is_block = False
            if j < n and source[j] == "[":
                k = j + 1
                while k < n and source[k] == "=":
                    k += 1
                if k < n and source[k] == "[":
                    is_block = True
                    eq_count = k - (j + 1)
                    close_seq = "]" + ("=" * eq_count) + "]"
                    end_idx = source.find(close_seq, k + 1)
                    if end_idx == -1:
                        comment_text = source[comment_start:]
                        i = n
                    else:
                        comment_text = source[comment_start : end_idx + len(close_seq)]
                        i = end_idx + len(close_seq)
                    for c in comment_text:
                        if c == "\n":
                            out.append("\n")
                            line += 1
                        else:
                            out.append(" ")
            if not is_block:
                nl = source.find("\n", i)
                if nl == -1:
                    comment_text = source[comment_start:]
                    i = n
                else:
                    comment_text = source[comment_start:nl]
                    i = nl
                m_dir = re.search(r"vise-validate\s*:\s*([a-zA-Z0-9_,-]+)", comment_text)
                if m_dir:
                    tokens = {t.strip().lower() for t in m_dir.group(1).split(",") if t.strip()}
                    directives.setdefault(line, set()).update(tokens)
                out.append(" " * len(comment_text))
            continue

        out.append(ch)
        if ch == "\n":
            line += 1
        i += 1

    return "".join(out), directives


def offset_to_line_col(text: str, offset: int) -> tuple[int, int]:
    line = text.count("\n", 0, offset) + 1
    last_nl = text.rfind("\n", 0, offset)
    col = offset + 1 if last_nl == -1 else offset - last_nl
    return line, col


def find_model_hash_table_lines(code_lines: list[str]) -> set[int]:
    """Return 1-based line numbers inside table literals clearly holding model/asset hashes."""
    model_lines: set[int] = set()
    depth = 0
    in_model_table = False
    for idx, line in enumerate(code_lines, start=1):
        if not in_model_table:
            if MODEL_HASH_CONTEXT_RE.search(line):
                model_lines.add(idx)
                opens = line.count("{")
                closes = line.count("}")
                if opens > closes:
                    in_model_table = True
                    depth = opens - closes
        else:
            model_lines.add(idx)
            depth += line.count("{") - line.count("}")
            if depth <= 0:
                in_model_table = False
                depth = 0
    return model_lines


def mask_luau_strings(code: str) -> str:
    """Replace Luau string literal contents with spaces while preserving offsets and newlines."""
    n = len(code)
    out: list[str] = []
    i = 0
    while i < n:
        ch = code[i]
        if ch in ('"', "'", "`"):
            q = ch
            out.append(ch)
            i += 1
            while i < n:
                c = code[i]
                if c == "\\" and i + 1 < n:
                    nxt = code[i + 1]
                    out.append(" ")
                    out.append("\n" if nxt == "\n" else " ")
                    i += 2
                    continue
                i += 1
                if c == q:
                    out.append(q)
                    break
                out.append("\n" if c == "\n" else " ")
            continue
        if ch == "[" and i + 1 < n and code[i + 1] in ("[", "="):
            j = i + 1
            while j < n and code[j] == "=":
                j += 1
            if j < n and code[j] == "[":
                eq_count = j - (i + 1)
                close_seq = "]" + ("=" * eq_count) + "]"
                end_idx = code.find(close_seq, j + 1)
                chunk_end = n if end_idx == -1 else end_idx + len(close_seq)
                for c in code[i:chunk_end]:
                    out.append("\n" if c == "\n" else " ")
                i = chunk_end
                continue
        out.append(ch)
        i += 1
    return "".join(out)


def _find_matching_paren(code: str, open_paren: int) -> int:
    """Return the index of the ')' matching code[open_paren] == '(', or -1."""
    depth = 0
    i = open_paren
    n = len(code)
    while i < n:
        c = code[i]
        if c in ('"', "'", "`"):
            q = c
            i += 1
            while i < n:
                if code[i] == "\\" and i + 1 < n:
                    i += 2
                    continue
                if code[i] == q:
                    i += 1
                    break
                i += 1
            continue
        if c == "[" and i + 1 < n and code[i + 1] in ("[", "="):
            j = i + 1
            while j < n and code[j] == "=":
                j += 1
            if j < n and code[j] == "[":
                close_seq = "]" + ("=" * (j - (i + 1))) + "]"
                end_idx = code.find(close_seq, j + 1)
                if end_idx == -1:
                    return -1
                i = end_idx + len(close_seq)
                continue
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def _split_top_level_args(payload: str) -> list[str]:
    """Split a comma-separated Luau argument list at top-level nesting depth."""
    payload = payload.strip()
    if not payload:
        return []
    args: list[str] = []
    buf: list[str] = []
    depth_paren = 0
    depth_brace = 0
    depth_brack = 0
    i = 0
    n = len(payload)
    while i < n:
        c = payload[i]
        if c in ('"', "'", "`"):
            q = c
            buf.append(c)
            i += 1
            while i < n:
                ch = payload[i]
                buf.append(ch)
                if ch == "\\" and i + 1 < n:
                    i += 1
                    buf.append(payload[i])
                    i += 1
                    continue
                i += 1
                if ch == q:
                    break
            continue
        if c == "(":
            depth_paren += 1
        elif c == ")":
            depth_paren = max(0, depth_paren - 1)
        elif c == "{":
            depth_brace += 1
        elif c == "}":
            depth_brace = max(0, depth_brace - 1)
        elif c == "[":
            depth_brack += 1
        elif c == "]":
            depth_brack = max(0, depth_brack - 1)
        elif c == "," and depth_paren == 0 and depth_brace == 0 and depth_brack == 0:
            args.append("".join(buf).strip())
            buf = []
            i += 1
            continue
        buf.append(c)
        i += 1
    tail = "".join(buf).strip()
    if tail:
        args.append(tail)
    return args


def _unquote_luau_string(expr: str) -> Optional[str]:
    """Return unescaped string value if expr is a quoted Luau string literal, else None."""
    s = expr.strip()
    if len(s) < 2 or s[0] not in ('"', "'") or s[-1] != s[0]:
        return None
    q = s[0]
    inner = s[1:-1]
    out: list[str] = []
    i = 0
    n = len(inner)
    while i < n:
        c = inner[i]
        if c == "\\" and i + 1 < n:
            nxt = inner[i + 1]
            escapes = {"n": "\n", "r": "\r", "t": "\t", "\\": "\\", '"': '"', "'": "'"}
            out.append(escapes.get(nxt, nxt))
            i += 2
            continue
        if c == q:
            return None
        out.append(c)
        i += 1
    return "".join(out)


def is_valid_input_key(name: str) -> bool:
    """Match resolve_virtual_key() in plugins/luau/src/input_keys.cpp exactly."""
    if not name or len(name) > 16 or not name.isascii():
        return False
    upper = name.upper()
    if len(upper) == 1:
        ch = upper[0]
        return ("A" <= ch <= "Z") or ("0" <= ch <= "9") or (ch in INPUT_SINGLE_CHAR_SYMBOLS)
    if upper[0] == "F" and len(upper) in (2, 3) and upper[1:].isdigit():
        if 1 <= int(upper[1:]) <= 24:
            return True
    return upper in INPUT_NAMED_KEYS


def _extract_call_args(code: str, m: re.Match[str]) -> Optional[list[str]]:
    """Extract top-level runtime argument expressions after target/sig in vise.native.call(...)."""
    fn = m.group("fn") or m.group("pfn")
    if fn != "call":
        return None
    open_paren = code.find("(", m.start())
    if open_paren == -1:
        return None
    end_paren = _find_matching_paren(code, open_paren)
    if end_paren == -1:
        return None
    payload_start = m.end("sig") if m.group("sig") else m.end("target")
    if payload_start >= end_paren:
        return []
    payload = code[payload_start:end_paren].strip()
    if payload.startswith(","):
        payload = payload[1:].strip()
    return _split_top_level_args(payload)


_FLOAT_LITERAL_RE = re.compile(r"^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$")
_EMBEDDED_NUM_RE = re.compile(
    r"(?<![A-Za-z0-9_.])(?<!0[xX])(\d+(?:\.\d+)?|\.\d+)(?![A-Za-z0-9_])"
)


def _expr_exceeds_one(expr: str) -> Optional[float]:
    """Return a float > 1.0 if a Luau argument expression sets a multiplier > 1.0."""
    cleaned = expr.strip()
    while cleaned.startswith("(") and cleaned.endswith(")"):
        inner = cleaned[1:-1].strip()
        if inner.count("(") == inner.count(")"):
            cleaned = inner
        else:
            break
    if _FLOAT_LITERAL_RE.fullmatch(cleaned):
        val = float(cleaned)
        return val if val > 1.0 else None
    # Strip hex literals before scanning embedded numeric literals (e.g. `if ohk then 100.0 else 1.0`).
    no_hex = re.sub(r"\b0[xX][0-9A-Fa-f]+\b", " ", cleaned)
    best: Optional[float] = None
    for m in _EMBEDDED_NUM_RE.finditer(no_hex):
        val = float(m.group(1))
        if val > 1.0 and (best is None or val > best):
            best = val
    return best


def find_native_call_arg_hex_spans(code: str) -> list[tuple[int, int]]:
    """Return character spans of non-target arguments inside vise.native.call(...).

    In `vise.native.call(target, sig, arg1, arg2, ...)`, arg1+ may be 64-bit
    model hashes (`"0x4892BE1F9E76DE37"` passed to a `u64` slot), which must not
    be misclassified as native handler hashes.
    """
    spans: list[tuple[int, int]] = []
    for m in NATIVE_CALL_RE.finditer(code):
        fn = m.group("fn") or m.group("pfn")
        if fn != "call":
            continue
        open_paren = code.find("(", m.start())
        if open_paren == -1:
            continue
        end_paren = _find_matching_paren(code, open_paren)
        if end_paren == -1:
            continue
        # Everything after the signature argument (or after target) inside the call is arg payload.
        payload_start = m.end("sig") if m.group("sig") else m.end("target")
        if payload_start < end_paren:
            spans.append((payload_start, end_paren))
    return spans


def span_contains(spans: list[tuple[int, int]], pos: int) -> bool:
    for lo, hi in spans:
        if lo <= pos < hi:
            return True
    return False


def _short_note(note: str, limit: int = 180) -> str:
    compact = " ".join(note.split())
    if len(compact) <= limit:
        return compact
    return compact[: limit - 3].rstrip() + "..."


def _parse_luau_sig_args(luau_sig: str) -> Optional[list[str]]:
    if "->" not in luau_sig:
        return None
    arg_part = luau_sig.split("->", 1)[0].strip()
    if not arg_part:
        return []
    return [t.strip().lower() for t in arg_part.split(",") if t.strip()]


def _luau_sig_arg_cells(luau_sig: str) -> Optional[int]:
    args = _parse_luau_sig_args(luau_sig)
    if args is None:
        return None
    cells = 0
    for tok in args:
        slot_info = RUNTIME_SLOT_TYPES.get(tok)
        if slot_info is None:
            return None
        cells += slot_info[0]
    return cells


def check_runtime_signature_and_arity(
    *,
    file_label: str,
    line: int,
    col: int,
    call_kind: str,
    luau_sig: str,
    call_args: Optional[list[str]],
    diagnostics: list[Diagnostic],
    native_name: Optional[str] = None,
    norm_hash: Optional[str] = None,
) -> None:
    """Validate Luau native signature tokens and Lua argument count against plugin.cpp ABI."""
    if "->" not in luau_sig:
        diagnostics.append(
            Diagnostic(
                file=file_label,
                line=line,
                column=col,
                severity="error",
                rule="malformed-native-signature",
                native=native_name,
                hash=norm_hash,
                message=(
                    f"{call_kind} signature `{luau_sig}` is missing `->` "
                    "(expected `<args>-><returns>`, e.g. `h,i32->b` or `->`)."
                ),
            )
        )
        return

    args_part, rets_part = luau_sig.split("->", 1)
    expected_lua_args = 0
    sig_valid = True
    has_vec3_arg = False

    for side_name, side_raw in (("argument", args_part), ("return", rets_part)):
        trimmed = side_raw.strip(" \t")
        if not trimmed:
            continue
        for raw_tok in trimmed.split(","):
            tok = raw_tok.strip(" \t")
            if not tok:
                sig_valid = False
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=line,
                        column=col,
                        severity="error",
                        rule="malformed-native-signature",
                        native=native_name,
                        hash=norm_hash,
                        message=(
                            f"{call_kind} signature `{luau_sig}` contains an empty {side_name} "
                            "type token."
                        ),
                    )
                )
                continue
            slot_info = RUNTIME_SLOT_TYPES.get(tok)
            if slot_info is None:
                sig_valid = False
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=line,
                        column=col,
                        severity="error",
                        rule="unsupported-signature-token",
                        native=native_name,
                        hash=norm_hash,
                        message=(
                            f"{call_kind} signature `{luau_sig}` uses unsupported {side_name} "
                            f"token `{tok}` (runtime parse_slot_type accepts only: "
                            "i32, u32, b/bool, f32, i64, u64, h/handle, v3/vec3)."
                        ),
                    )
                )
                continue
            if side_name == "argument":
                expected_lua_args += slot_info[1]
                if tok in ("v3", "vec3"):
                    has_vec3_arg = True

    if not sig_valid or call_args is None:
        return
    if any(arg.strip() == "..." for arg in call_args):
        return
    actual_lua_args = len(call_args)
    if actual_lua_args != expected_lua_args:
        vec3_note = " (`v3`/`vec3` consumes 3 Lua args)" if has_vec3_arg else ""
        diagnostics.append(
            Diagnostic(
                file=file_label,
                line=line,
                column=col,
                severity="error",
                rule="native-call-arity-mismatch",
                native=native_name,
                hash=norm_hash,
                message=(
                    f"{call_kind} with signature `{luau_sig}` expects {expected_lua_args} Lua "
                    f"argument(s){vec3_note}, but got {actual_lua_args}."
                ),
            )
        )


def _check_u64_sig_mismatch(luau_sig: str, verified_sig: str) -> bool:
    """Return True if a Luau signature passes 32-bit int/u32 where verified_x64_sig expects u64."""
    if "->" not in luau_sig or "->" not in verified_sig:
        return False
    luau_args = [t.strip().lower() for t in luau_sig.split("->", 1)[0].split(",") if t.strip()]
    ver_args = [t.strip().lower() for t in verified_sig.split("->", 1)[0].split(",") if t.strip()]
    for l_tok, v_tok in zip(luau_args, ver_args):
        if v_tok == "u64" and l_tok in ("u32", "i32"):
            return True
    return False


def emit_patch_diagnostics(
    *,
    file_label: str,
    line: int,
    col: int,
    hash_key: str,
    native_name: str,
    luau_sig: Optional[str],
    catalog: Catalog,
    seen_warnings: set[tuple[int, str, str]],
    diagnostics: list[Diagnostic],
    call_args: Optional[list[str]] = None,
) -> None:
    norm_hash = normalize_hex64(hash_key)

    # 1. Explicit GTA VI 1.0.2.1 dead ring buffer warning for SET_PLAYER_MODEL.
    if hash_key == SET_PLAYER_MODEL_HASH:
        key = (line, "dead-native-set-player-model", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="dead-native-set-player-model",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) writes to a dead write-only queue "
                        "(dead ring buffer) in GTA VI 1.0.2.1 and does not swap the player model at runtime."
                    ),
                )
            )
        return

    # 2. Explicit GTA VI 1.0.2.1 warning for PLAYER::CHANGE_PLAYER_PED (event 0x24A only).
    if hash_key == CHANGE_PLAYER_PED_HASH:
        key = (line, "dead-native-change-player-ped", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="dead-native-change-player-ped",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) only dispatches script event 0x24A and does not "
                        "swap the player ped in GTA VI 1.0.2.1; use PLAYER::_CHANGE_PLAYER_TO_PED "
                        "(0x0AB768C90340657C) instead."
                    ),
                )
            )
        return

    # 3. Explicit GTA VI 1.0.2.1 warning for misnamed PED::SET_PED_ARMOUR (CPedECS_C3E timer).
    if hash_key == SET_PED_ARMOUR_HASH:
        key = (line, "misnamed-native-set-ped-armour", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="misnamed-native-set-ped-armour",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) is a repurposed CPedECS_C3E timer native in "
                        "GTA VI 1.0.2.1 (NOT body armour); use 6-zone armour natives "
                        "PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART (0xD4074D363491668F), "
                        "PED::_SET_PED_ARMOUR_ZONE_HEALTH (0xC3357AF4A6E5DEC9), or "
                        "PED::_GET_PED_TOTAL_ARMOUR (0x6FC6758E4241EB7C)."
                    ),
                )
            )
        return

    # 3b. Explicit GTA VI 1.0.2.1 warning for misnamed STREAMING::NEW_LOAD_SCENE_STOP.
    if hash_key == NEW_LOAD_SCENE_STOP_HASH:
        key = (line, "misnamed-native-new-load-scene-stop", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="misnamed-native-new-load-scene-stop",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) is misnamed upstream in GTA VI 1.0.2.1 "
                        "(only zeroes a timer counter and does NOT stop the load scene); "
                        "use STREAMING::LOAD_SCENE_STOP (0x63C1863CA574FEE6) instead."
                    ),
                )
            )
        return

    # 3b2. Explicit GTA VI 1.0.2.1 warning for misnamed VEHICLE::IS_VEHICLE_EXTRA_TURNED_ON.
    if hash_key == IS_VEHICLE_EXTRA_TURNED_ON_HASH:
        key = (line, "misnamed-native-is-vehicle-extra-turned-on", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="misnamed-native-is-vehicle-extra-turned-on",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) is misnamed in GTA VI 1.0.2.1: it resolves "
                        "CVehicleECS_C0F and queries a CVehicleDoor flag bit (bit 17 / 0x20000), "
                        "NOT vehicle extras (use CVehicleModComponent shop items instead)."
                    ),
                )
            )
        return

    # 3b3. Built-in warnings for all 5 binary-verified stubbed no-op VEHICLE:: natives in 1.0.2.1.
    if hash_key in STUBBED_NOOP_VEHICLE_NATIVES:
        veh_name, replacement = STUBBED_NOOP_VEHICLE_NATIVES[hash_key]
        key = (line, "noop-stub", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="noop-stub",
                    native=veh_name,
                    hash=norm_hash,
                    message=(
                        f"{veh_name} ({norm_hash}) is a stubbed no-op in GTA VI 1.0.2.1 "
                        f"(lock/unlock immediate return); use {replacement} instead."
                    ),
                )
            )
        return

    # 3b4. Built-in warning for stubbed no-op INVENTORY::_APPLY_INVENTORY_UPDATES (0x03E82AB0).
    if hash_key == APPLY_INVENTORY_UPDATES_HASH:
        key = (line, "noop-stub", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="noop-stub",
                    native="INVENTORY::_APPLY_INVENTORY_UPDATES",
                    hash=norm_hash,
                    message=(
                        f"INVENTORY::_APPLY_INVENTORY_UPDATES ({norm_hash} @ 0x03E82AB0) is a "
                        "stubbed no-op in GTA VI 1.0.2.1 (empty lock/unlock with no implementation "
                        "call); inventory updates execute asynchronously without calling this native."
                    ),
                )
            )
        return

    # 3b4b. Built-in warning for orphaned write-only MISC::SET_RAIN (0xD97CF029E6C203FA).
    if hash_key == SET_RAIN_HASH:
        key = (line, "dead-native-set-rain", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="dead-native-set-rain",
                    native="MISC::SET_RAIN",
                    hash=norm_hash,
                    message=(
                        f"MISC::SET_RAIN ({norm_hash}) writes to an orphaned write-only global "
                        "(0x14AB46404, 0 readers in .text) in GTA VI 1.0.2.1; rain is driven by "
                        "volumetric cloud/weather state — use MISC::SET_WEATHER_TYPE / "
                        "MISC::SET_CURR_WEATHER_STATE or MISC::_SET_PUDDLE_LEVEL_OVERRIDE instead."
                    ),
                )
            )
        return

    # 3b4c. Built-in warning for misnamed MISC::SET_WIND_DIRECTION / _CLEAR_WIND_DIRECTION.
    if hash_key in (SET_WIND_DIRECTION_HASH, CLEAR_WIND_DIRECTION_HASH):
        key = (line, "misnamed-native-set-wind-direction", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="misnamed-native-set-wind-direction",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) is MISNAMED upstream in GTA VI 1.0.2.1: "
                        "it does NOT touch wind direction — it sets/clears the surface wetness "
                        "override global (0x14AB46410, read by CWeather::UpdateWetness @ 0x00D74BF0). "
                        "Use MISC::SET_WIND_SPEED (minimum floor) for wind or document wetness intent."
                    ),
                )
            )
        return

    # 3b4d. Built-in warnings for complete no-op stub weather MISC:: natives in 1.0.2.1.
    if hash_key in STUBBED_NOOP_WEATHER_NATIVES:
        w_name, replacement = STUBBED_NOOP_WEATHER_NATIVES[hash_key]
        key = (line, "noop-stub", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="noop-stub",
                    native=w_name,
                    hash=norm_hash,
                    message=(
                        f"{w_name} ({norm_hash}) is a complete no-op stub in GTA VI 1.0.2.1 "
                        f"(locks/unlocks 0x14AAD44E0 with zero side effects); use {replacement} instead."
                    ),
                )
            )
        return

    # 3b4d2. TRAP: PLAYER::GET_PLAYER_GROUP returns an i32 interaction group, NOT a 16B CPedGroup!
    if hash_key == GET_PLAYER_GROUP_HASH:
        key = (line, "trap-native-get-player-group", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="trap-native-get-player-group",
                    native="PLAYER::GET_PLAYER_GROUP",
                    hash=norm_hash,
                    message=(
                        f"PLAYER::GET_PLAYER_GROUP ({norm_hash}) is a TRAP in GTA VI 1.0.2.1: "
                        "it returns a 32-bit `i32` interaction-option group, NOT a 16-byte `CPedGroup` "
                        "handle! Use PED::GET_PED_GROUP_INDEX (0x4B18598A0E9D1ECC, `h->h`) instead."
                    ),
                )
            )
        return

    # 3b4d3. MISNAMED: VEHICLE::SET_AMBIENT_VEHICLE_RANGE_MULTIPLIER_THIS_FRAME writes persistent cap!
    if hash_key == SET_AMBIENT_VEHICLE_RANGE_MULTIPLIER_THIS_FRAME_HASH:
        key = (line, "misnamed-native-set-ambient-vehicle-range", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="misnamed-native-set-ambient-vehicle-range",
                    native="VEHICLE::SET_AMBIENT_VEHICLE_RANGE_MULTIPLIER_THIS_FRAME",
                    hash=norm_hash,
                    message=(
                        f"VEHICLE::SET_AMBIENT_VEHICLE_RANGE_MULTIPLIER_THIS_FRAME ({norm_hash}) is "
                        "MISNAMED upstream in GTA VI 1.0.2.1: it writes the PERSISTENT random-vehicle "
                        "density cap global (0x0A4A7D1C, NOT range and NOT per-frame)! Use "
                        "VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP (0x5500241FDEFFE663) to control "
                        "both persistent vehicle density caps cleanly."
                    ),
                )
            )
        return

    # 3b4d4. CRITICAL ABI BREAK: PED::ADD_RELATIONSHIP_GROUP takes u32 JOAAT32 hash, NOT string!
    if luau_sig is not None and hash_key == ADD_RELATIONSHIP_GROUP_HASH:
        luau_args = _parse_luau_sig_args(luau_sig)
        if luau_args is not None and len(luau_args) >= 1 and luau_args[0] in ("s", "str", "string"):
            key = (line, "rel-group-hash-string-abi", hash_key)
            if key not in seen_warnings:
                seen_warnings.add(key)
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=line,
                        column=col,
                        severity="warning",
                        rule="rel-group-hash-string-abi",
                        native="PED::ADD_RELATIONSHIP_GROUP",
                        hash=norm_hash,
                        message=(
                            f"PED::ADD_RELATIONSHIP_GROUP ({norm_hash}) takes a 32-bit `u32` JOAAT32 "
                            "hash (`u32,u64->b` via `vise.joaat(...)`) as arg0 in GTA VI 1.0.2.1 — "
                            "NOT a string (`s`/`str`), which truncates the pointer to 32 bits! "
                            f"Script signature `{luau_sig}` passes `{luau_args[0]}`."
                        ),
                    )
                )

    # 3b4e. CRITICAL ABI BREAK: STREAMING::*ANIM_DICT*/*CLIP_SET* & anim task natives take u32 JOAAT32 hashes, NOT strings!
    if luau_sig is not None and hash_key in ANIM_JOAAT32_HASH_NATIVES:
        anim_name, hash_arg_indices, example_sig = ANIM_JOAAT32_HASH_NATIVES[hash_key]
        luau_args = _parse_luau_sig_args(luau_sig)
        if luau_args is not None:
            for arg_idx in hash_arg_indices:
                if arg_idx < len(luau_args) and luau_args[arg_idx] in ("s", "str", "string"):
                    bad_tok = luau_args[arg_idx]
                    key = (line, "anim-hash-string-abi", hash_key)
                    if key not in seen_warnings:
                        seen_warnings.add(key)
                        diagnostics.append(
                            Diagnostic(
                                file=file_label,
                                line=line,
                                column=col,
                                severity="warning",
                                rule="anim-hash-string-abi",
                                native=anim_name,
                                hash=norm_hash,
                                message=(
                                    f"{anim_name} ({norm_hash}) takes a 32-bit `u32` JOAAT32 hash "
                                    f"(e.g. `{example_sig}` via `vise.joaat(...)`) in GTA VI 1.0.2.1 "
                                    "— NOT a string (`s`/`str`), which truncates the pointer to 32 bits "
                                    f"and silently fails! Script signature `{luau_sig}` passes `{bad_tok}`."
                                ),
                            )
                        )
                    break

    # 3b5. CRITICAL ABI BREAK: WEAPON::SET_AMMO_IN_CLIP takes Guid* (u64) as arg2, NOT u32/i32!
    if luau_sig is not None and hash_key == SET_AMMO_IN_CLIP_HASH:
        luau_args = _parse_luau_sig_args(luau_sig)
        if luau_args is not None and len(luau_args) >= 2 and luau_args[1] != "u64":
            key = (line, "set-ammo-in-clip-guid-ptr-abi", hash_key)
            if key not in seen_warnings:
                seen_warnings.add(key)
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=line,
                        column=col,
                        severity="warning",
                        rule="set-ammo-in-clip-guid-ptr-abi",
                        native="WEAPON::SET_AMMO_IN_CLIP",
                        hash=norm_hash,
                        message=(
                            f"WEAPON::SET_AMMO_IN_CLIP ({norm_hash}) takes a 64-bit Guid* pointer "
                            "as arg2 in GTA VI 1.0.2.1 (NOT a u32/i32 weaponHash — passing a 32-bit "
                            f"hash dereferences it as a pointer and crashes!), but script signature "
                            f"`{luau_sig}` passes `{luau_args[1]}`. Use "
                            "WEAPON::_REFILL_AMMO_IN_CURRENT_PED_WEAPON (0x543FAA0BF5D54848) or "
                            "pass a Guid* (`u64`)."
                        ),
                    )
                )

    # 3b6. CRITICAL DIRECTION TRAP: PED::_SET_TOTAL_PED_DAMAGE_MODIFIER scales INCOMING damage!
    if hash_key == SET_TOTAL_PED_DAMAGE_MODIFIER_HASH and call_args is not None and len(call_args) >= 2:
        bad_mult = _expr_exceeds_one(call_args[-1])
        if bad_mult is not None:
            key = (line, "damage-modifier-direction-trap", hash_key)
            if key not in seen_warnings:
                seen_warnings.add(key)
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=line,
                        column=col,
                        severity="warning",
                        rule="damage-modifier-direction-trap",
                        native="PED::_SET_TOTAL_PED_DAMAGE_MODIFIER",
                        hash=norm_hash,
                        message=(
                            f"PED::_SET_TOTAL_PED_DAMAGE_MODIFIER ({norm_hash}) scales INCOMING "
                            "damage taken by the ped (CPedDamageModifier+0x20), NOT outgoing damage "
                            f"— passing {bad_mult:g} (> 1.0) on the player causes instant self-death! "
                            "For outgoing damage / One-Hit Kill, loop damage types 0..18 with "
                            "PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE (0x382010F8E2E729CB)."
                        ),
                    )
                )

    # 3c. CRITICAL ABI TRAP: HUD::_SET_NEW_WAYPOINT_AT_COORD takes 3 UNPACKED f32 cells + i32 (NEVER v3!).
    if luau_sig is not None and hash_key == SET_NEW_WAYPOINT_AT_COORD_HASH:
        luau_args = _parse_luau_sig_args(luau_sig)
        if luau_args is not None:
            uses_packed_vec3 = any(tok in ("v3", "vec3") for tok in luau_args)
            valid_unpacked = (
                len(luau_args) == 4
                and luau_args[:3] == ["f32", "f32", "f32"]
                and luau_args[3] in ("i32", "u32")
            )
            if uses_packed_vec3 or not valid_unpacked:
                key = (line, "unpacked-waypoint-coord-abi", hash_key)
                if key not in seen_warnings:
                    seen_warnings.add(key)
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=line,
                            column=col,
                            severity="warning",
                            rule="unpacked-waypoint-coord-abi",
                            native="HUD::_SET_NEW_WAYPOINT_AT_COORD",
                            hash=norm_hash,
                            message=(
                                f"HUD::_SET_NEW_WAYPOINT_AT_COORD ({norm_hash}) takes 3 UNPACKED "
                                "f32 cells + i32 (`f32,f32,f32,i32->`) in GTA VI 1.0.2.1 — NEVER "
                                f"packed `v3`! Script signature `{luau_sig}` is invalid."
                            ),
                        )
                    )

    # 4. GTA VI 1.0.2.1 PLAYER:: wanted natives require a 16-byte Ped handle (`h`), NOT i32/u32.
    if luau_sig is not None and hash_key in PED_HANDLE_WANTED_NATIVES:
        luau_args = _parse_luau_sig_args(luau_sig)
        if luau_args is not None:
            first_arg = luau_args[0] if luau_args else "<none>"
            if first_arg not in ("h", "handle"):
                key = (line, "wanted-ped-handle-abi", hash_key)
                if key not in seen_warnings:
                    seen_warnings.add(key)
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=line,
                            column=col,
                            severity="warning",
                            rule="wanted-ped-handle-abi",
                            native=native_name,
                            hash=norm_hash,
                            message=(
                                f"{native_name} ({norm_hash}) takes a 16-byte Ped handle (`h`) as arg0 "
                                f"in GTA VI 1.0.2.1 (NOT a 32-bit Player index), but script signature "
                                f"`{luau_sig}` passes `{first_arg}`."
                            ),
                        )
                    )

    # 5. Verified 1.0.2.1 exact arg cell count checks (TASK/ENTITY/CAMERA ABI shifts from GTA V).
    if luau_sig is not None and hash_key in EXACT_CELL_COUNT_NATIVES:
        expected_cells, canonical, example_sig = EXACT_CELL_COUNT_NATIVES[hash_key]
        actual_cells = _luau_sig_arg_cells(luau_sig)
        if actual_cells is not None and actual_cells != expected_cells:
            key = (line, "abi-cell-count-mismatch", hash_key)
            if key not in seen_warnings:
                seen_warnings.add(key)
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=line,
                        column=col,
                        severity="warning",
                        rule="abi-cell-count-mismatch",
                        native=canonical,
                        hash=norm_hash,
                        message=(
                            f"{canonical} ({norm_hash}) expects {expected_cells} script arg cells "
                            f"in GTA VI 1.0.2.1 (e.g. `{example_sig}`), but script signature "
                            f"`{luau_sig}` encodes {actual_cells} cell(s)."
                        ),
                    )
                )
        elif hash_key in TRAILING_BOOL_NATIVES:
            luau_args = _parse_luau_sig_args(luau_sig)
            if luau_args is not None and (not luau_args or luau_args[-1] not in ("b", "bool")):
                tr_name, tr_sig = TRAILING_BOOL_NATIVES[hash_key]
                key = (line, "abi-cell-count-mismatch", hash_key)
                if key not in seen_warnings:
                    seen_warnings.add(key)
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=line,
                            column=col,
                            severity="warning",
                            rule="abi-cell-count-mismatch",
                            native=tr_name,
                            hash=norm_hash,
                            message=(
                                f"{tr_name} ({norm_hash}) requires a trailing BOOL cell "
                                f"(`{tr_sig}`) in GTA VI 1.0.2.1, but script signature `{luau_sig}` "
                                f"ends with `{luau_args[-1] if luau_args else '<none>'}`."
                            ),
                        )
                    )
        elif hash_key == SET_VEHICLE_ON_GROUND_PROPERLY_HASH:
            luau_args = _parse_luau_sig_args(luau_sig)
            valid_ground = (
                luau_args is not None
                and len(luau_args) == 4
                and luau_args[0] in ("h", "handle")
                and luau_args[1] in ("b", "bool")
                and luau_args[2] in ("i32", "u32")
                and luau_args[3] in ("b", "bool")
            )
            if luau_args is not None and not valid_ground:
                key = (line, "abi-cell-count-mismatch", hash_key)
                if key not in seen_warnings:
                    seen_warnings.add(key)
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=line,
                            column=col,
                            severity="warning",
                            rule="abi-cell-count-mismatch",
                            native="VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY",
                            hash=norm_hash,
                            message=(
                                f"VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY ({norm_hash}) takes "
                                "`h,b,i32,b->b` in GTA VI 1.0.2.1 (replaced GTA V's float p1), "
                                f"but script signature `{luau_sig}` does not match."
                            ),
                        )
                    )

    patch = catalog.patches_by_hash.get(hash_key)
    if not patch:
        return

    severity = str(patch.get("severity", ""))
    categories = [str(c) for c in (patch.get("categories") or [])]
    verified_sig = str(patch.get("verified_x64_sig", ""))
    note = _short_note(str(patch.get("note", "")))

    if "noop_or_const_stub" in categories:
        key = (line, "noop-stub", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="noop-stub",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) is a NOOP or constant-return stub in "
                        f"GTA VI 1.0.2.1: {note}"
                    ),
                )
            )

    is_crash_hazard = (
        severity == "critical_crash_hazard"
        or "avx2_byval_struct_param" in categories
        or "multi_cell_struct_return" in categories
    )
    if is_crash_hazard:
        key = (line, "crash-hazard", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            cat_str = ", ".join(categories) if categories else severity
            sig_hint = f" (verified x64 sig: `{verified_sig}`)" if verified_sig else ""
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="crash-hazard",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) is flagged as a crash hazard "
                        f"[{cat_str}]{sig_hint}: {note}"
                    ),
                )
            )

    if (
        luau_sig is not None
        and "u64_width_mismatch" in categories
        and verified_sig
        and _check_u64_sig_mismatch(luau_sig, verified_sig)
    ):
        key = (line, "u64-width-mismatch", hash_key)
        if key not in seen_warnings:
            seen_warnings.add(key)
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="warning",
                    rule="u64-width-mismatch",
                    native=native_name,
                    hash=norm_hash,
                    message=(
                        f"{native_name} ({norm_hash}) uses a 64-bit `u64` parameter in 1.0.2.1 "
                        f"(verified sig `{verified_sig}`), but script signature `{luau_sig}` "
                        "passes a 32-bit slot."
                    ),
                )
            )


def check_radian_pitfalls(
    file_label: str,
    code_lines: list[str],
    directives: dict[int, set[str]],
    diagnostics: list[Diagnostic],
) -> None:
    """Detect degree->radian conversions erroneously applied to radian-returning 1.0.2.1 natives."""
    # Track active radian variables: var_name -> (native_name, native_hash, decl_line, decl_indent)
    active_rad_vars: dict[str, tuple[str, str, int, int]] = {}
    reported_lines: set[tuple[int, str]] = set()

    for idx, line in enumerate(code_lines, start=1):
        line_dirs = directives.get(idx, set())
        if "ignore" in line_dirs:
            continue

        stripped = line.lstrip()
        indent = len(line) - len(stripped)

        # Reset tracked local variables when a new function starts or block closes above decl indent.
        if re.match(r"^(?:local\s+)?function\b", stripped):
            active_rad_vars.clear()
        elif stripped.startswith("end"):
            active_rad_vars = {
                var: info for var, info in active_rad_vars.items() if info[3] < indent
            }

        # Check if this line calls GET_GAMEPLAY_CAM_ROT or GET_ENTITY_HEADING (by name or hash).
        matched_rad_hash: Optional[str] = None
        if "GET_GAMEPLAY_CAM_ROT" in line or GET_GAMEPLAY_CAM_ROT_HASH in line.upper():
            matched_rad_hash = GET_GAMEPLAY_CAM_ROT_HASH
        elif "GET_ENTITY_HEADING" in line or GET_ENTITY_HEADING_HASH in line.upper():
            matched_rad_hash = GET_ENTITY_HEADING_HASH

        if matched_rad_hash is not None:
            native_name = RADIAN_NATIVES[matched_rad_hash]
            norm_hash = normalize_hex64(matched_rad_hash)

            # Inline conversion on the same line (e.g. `math.rad(vise.native.call(...))` or `* math.pi / 180`).
            if DEG_TO_RAD_EXPR_RE.search(line) or re.search(r"\bmath\.rad\s*\(", line):
                key = (idx, "radians-treated-as-degrees")
                if key not in reported_lines:
                    reported_lines.add(key)
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=idx,
                            column=indent + 1,
                            severity="warning",
                            rule="radians-treated-as-degrees",
                            native=native_name,
                            hash=norm_hash,
                            message=(
                                f"{native_name} already returns RADIANS in GTA VI 1.0.2.1; "
                                "do not apply `* math.pi / 180` or `math.rad(...)` to its result."
                            ),
                        )
                    )

            # Record assigned local variable names for follow-up checks in this block.
            m_lhs = LOCAL_ASSIGN_RE.match(line)
            if m_lhs:
                raw_vars = [v.strip() for v in m_lhs.group("lhs").split(",")]
                is_pcall = "pcall" in line
                angle_vars = raw_vars[1:] if is_pcall and len(raw_vars) >= 2 else raw_vars
                for v in angle_vars:
                    if v and not v.startswith("_"):
                        active_rad_vars[v] = (native_name, norm_hash, idx, indent)
            continue

        if not active_rad_vars:
            continue

        # Expire tracked variables after 40 lines to avoid cross-section noise.
        active_rad_vars = {
            var: info for var, info in active_rad_vars.items() if idx - info[2] <= 40
        }

        for var, (native_name, norm_hash, _decl_line, _decl_indent) in list(active_rad_vars.items()):
            var_pat = rf"\b{re.escape(var)}\b"
            if not re.search(var_pat, line):
                continue

            # Check `math.rad(var)` or `var * math.pi / 180` / `math.pi / 180 * var`
            uses_math_rad = re.search(rf"\bmath\.rad\s*\(\s*{re.escape(var)}\b", line) is not None
            uses_pi_conv = DEG_TO_RAD_EXPR_RE.search(line) is not None
            if uses_math_rad or uses_pi_conv:
                key = (idx, "radians-treated-as-degrees")
                if key not in reported_lines:
                    reported_lines.add(key)
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=idx,
                            column=indent + 1,
                            severity="warning",
                            rule="radians-treated-as-degrees",
                            native=native_name,
                            hash=norm_hash,
                            message=(
                                f"Suspicious degree->radian conversion on `{var}` from "
                                f"{native_name}: GTA VI 1.0.2.1 already returns RADIANS "
                                "(use the value directly, or `math.deg(...)` for degrees)."
                            ),
                        )
                    )
                continue

            # Check direct clamping of radian camera/heading values to degree ranges like -89..89 or -90..90.
            if (
                re.search(
                    rf"\bclamp\s*\(\s*{re.escape(var)}\s*,\s*-\s*(?:8[0-9]|90)(?:\.0*)?\s*,",
                    line,
                )
                and "math.deg" not in line
            ):
                key = (idx, "radians-clamped-as-degrees")
                if key not in reported_lines:
                    reported_lines.add(key)
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=idx,
                            column=indent + 1,
                            severity="warning",
                            rule="radians-clamped-as-degrees",
                            native=native_name,
                            hash=norm_hash,
                            message=(
                                f"`{var}` from {native_name} is in RADIANS in GTA VI 1.0.2.1, "
                                "but is being clamped with degree bounds (-89..89). Convert with "
                                "`math.deg(...)` first or clamp in radians (-1.52..1.52)."
                            ),
                        )
                    )

            # If reassigned after math.deg(var), stop tracking it as radians.
            if re.search(rf"^\s*(?:local\s+)?{re.escape(var)}\s*=.*math\.deg\s*\(", line):
                active_rad_vars.pop(var, None)


def check_interface_calls(
    file_label: str,
    code: str,
    masked_code: str,
    directives: dict[int, set[str]],
    diagnostics: list[Diagnostic],
) -> None:
    """Validate signature tokens and Lua arity on vise.native.interface_call invocations."""
    for m in INTERFACE_CALL_RE.finditer(masked_code):
        open_paren = code.find("(", m.start())
        if open_paren == -1:
            continue
        end_paren = _find_matching_paren(code, open_paren)
        if end_paren == -1:
            continue
        line, col = offset_to_line_col(code, m.start())
        if "ignore" in directives.get(line, set()):
            continue
        payload = code[m.end() : end_paren].strip()
        args = _split_top_level_args(payload)
        if len(args) < 3:
            continue
        sig_str = _unquote_luau_string(args[2])
        if sig_str is None:
            continue
        check_runtime_signature_and_arity(
            file_label=file_label,
            line=line,
            col=col,
            call_kind="vise.native.interface_call",
            luau_sig=sig_str,
            call_args=args[3:],
            diagnostics=diagnostics,
        )


def check_native_in_ui_callbacks(
    file_label: str,
    code: str,
    masked_code: str,
    directives: dict[int, set[str]],
    diagnostics: list[Diagnostic],
) -> None:
    """Flag vise.native.call / vise.native.interface_call inside vise.ui.on_menu / on_hud."""
    reported: set[tuple[int, int]] = set()
    named_ui_funcs: dict[str, str] = {}

    for m in UI_CALLBACK_RE.finditer(masked_code):
        cb_name = f"vise.ui.{m.group('fn')}"
        open_paren = code.find("(", m.start())
        if open_paren == -1:
            continue
        end_paren = _find_matching_paren(code, open_paren)
        if end_paren == -1:
            continue
        inner_masked = masked_code[open_paren + 1 : end_paren]
        for nm in NATIVE_CALL_OR_IFACE_RE.finditer(inner_masked):
            abs_pos = open_paren + 1 + nm.start()
            line, col = offset_to_line_col(code, abs_pos)
            if "ignore" in directives.get(line, set()) or (line, col) in reported:
                continue
            reported.add((line, col))
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="error",
                    rule="native-in-ui-callback",
                    message=(
                        f"`vise.native.{nm.group('fn')}` cannot be called inside `{cb_name}` "
                        "(UI render callbacks run off the script tick context and return "
                        "VISE_ERR_UNAVAILABLE); queue a flag and invoke natives in `vise.on_tick`."
                    ),
                )
            )
        inner_ident = inner_masked.strip()
        if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", inner_ident):
            named_ui_funcs[inner_ident] = cb_name

    if not named_ui_funcs:
        return

    masked_lines = masked_code.splitlines()
    for fn_name, cb_name in named_ui_funcs.items():
        fn_re = re.compile(rf"^(\s*)(?:local\s+)?function\s+{re.escape(fn_name)}\s*\(")
        in_fn = False
        fn_indent = 0
        for idx, mline in enumerate(masked_lines, start=1):
            if not in_fn:
                mf = fn_re.match(mline)
                if mf:
                    in_fn = True
                    fn_indent = len(mf.group(1))
                continue
            stripped = mline.lstrip()
            indent = len(mline) - len(stripped)
            for nm in NATIVE_CALL_OR_IFACE_RE.finditer(mline):
                col = nm.start() + 1
                if "ignore" in directives.get(idx, set()) or (idx, col) in reported:
                    continue
                reported.add((idx, col))
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=idx,
                        column=col,
                        severity="error",
                        rule="native-in-ui-callback",
                        message=(
                            f"`vise.native.{nm.group('fn')}` cannot be called inside `{fn_name}` "
                            f"registered with `{cb_name}` (UI render callbacks run off the script "
                            "tick context); queue a flag and invoke natives in `vise.on_tick`."
                        ),
                    )
                )
            if stripped.startswith("end") and indent <= fn_indent:
                in_fn = False


def check_removed_global_print(
    file_label: str,
    code: str,
    masked_code: str,
    directives: dict[int, set[str]],
    diagnostics: list[Diagnostic],
) -> None:
    """Flag calls to removed global `print(` in VISE Luau scripts."""
    for m in GLOBAL_PRINT_CALL_RE.finditer(masked_code):
        prefix = masked_code[max(0, m.start() - 16) : m.start()]
        if re.search(r"\bfunction\s+$", prefix):
            continue
        line, col = offset_to_line_col(code, m.start())
        if "ignore" in directives.get(line, set()):
            continue
        diagnostics.append(
            Diagnostic(
                file=file_label,
                line=line,
                column=col,
                severity="error",
                rule="removed-global-print",
                message=(
                    "Global `print(...)` is removed in the VISE Luau runtime; "
                    "use `vise.log(...)` instead."
                ),
            )
        )


def check_input_keys(
    file_label: str,
    code: str,
    masked_code: str,
    directives: dict[int, set[str]],
    diagnostics: list[Diagnostic],
) -> None:
    """Validate string-literal key names in vise.input.is_down / just_pressed."""
    valid_names_sorted = sorted(INPUT_NAMED_KEYS)
    for m in INPUT_KEY_CALL_RE.finditer(masked_code):
        fn = m.group("fn") or m.group("pfn")
        open_paren = code.find("(", m.start())
        if open_paren == -1:
            continue
        end_paren = _find_matching_paren(code, open_paren)
        if end_paren == -1:
            continue
        line, col = offset_to_line_col(code, m.start())
        if "ignore" in directives.get(line, set()):
            continue
        payload = code[m.end() : end_paren].strip()
        args = _split_top_level_args(payload)
        if not args:
            continue
        key_val = _unquote_luau_string(args[0])
        if key_val is None:
            continue
        if not is_valid_input_key(key_val):
            close = difflib.get_close_matches(key_val.upper(), valid_names_sorted, n=2, cutoff=0.6)
            hint = f" Did you mean {', '.join(close)}?" if close else ""
            diagnostics.append(
                Diagnostic(
                    file=file_label,
                    line=line,
                    column=col,
                    severity="error",
                    rule="invalid-input-key",
                    message=(
                        f"Unknown input key `{key_val}` in `vise.input.{fn}(...)` "
                        f"(not accepted by resolve_virtual_key in input_keys.cpp).{hint}"
                    ),
                )
            )


def _make_removed_legacy_diagnostic(
    *,
    file_label: str,
    line: int,
    col: int,
    legacy_name: str,
    legacy_hash: str,
    replacement: str,
) -> Diagnostic:
    norm_hash = normalize_hex64(legacy_hash)
    return Diagnostic(
        file=file_label,
        line=line,
        column=col,
        severity="error",
        rule="removed-legacy-native",
        native=legacy_name,
        hash=norm_hash,
        message=(
            f"{legacy_name} ({norm_hash}) was REMOVED in GTA VI 1.0.2.1; "
            f"use {replacement} instead."
        ),
    )


def validate_source(
    source: str,
    file_label: str,
    catalog: Catalog,
    *,
    source_bytes: Optional[int] = None,
) -> tuple[list[Diagnostic], int, int]:
    """Validate Luau source text and return (diagnostics, hashes_checked, names_checked)."""
    code, directives = strip_luau_comments(source)
    masked_code = mask_luau_strings(code)
    code_lines = code.splitlines()
    model_table_lines = find_model_hash_table_lines(code_lines)
    call_arg_spans = find_native_call_arg_hex_spans(code)

    diagnostics: list[Diagnostic] = []
    seen_warnings: set[tuple[int, str, str]] = set()
    checked_call_targets: set[tuple[int, int]] = set()
    hashes_checked = 0
    names_checked = 0

    byte_len = source_bytes if source_bytes is not None else len(source.encode("utf-8"))
    if byte_len > MAX_WATCHER_SOURCE_BYTES:
        diagnostics.append(
            Diagnostic(
                file=file_label,
                line=1,
                column=1,
                severity="error",
                rule="source-over-watcher-limit",
                message=(
                    f"Source file is {byte_len} bytes, exceeding the "
                    f"{MAX_WATCHER_SOURCE_BYTES}-byte Luau watcher limit."
                ),
            )
        )

    # Pass 1: Direct vise.native.call / vise.native.resolve invocations (gives signature context).
    for m in NATIVE_CALL_RE.finditer(code):
        target_raw = m.group("target")
        target_start = m.start("target")
        line, col = offset_to_line_col(code, target_start)
        line_dirs = directives.get(line, set())
        if "ignore" in line_dirs:
            continue

        fn = m.group("fn") or m.group("pfn")
        sig_raw = m.group("sig")
        luau_sig = sig_raw[1:-1] if sig_raw and len(sig_raw) >= 2 else None
        call_args = _extract_call_args(code, m)

        if fn == "call" and luau_sig is not None:
            sig_line, sig_col = offset_to_line_col(code, m.start("sig"))
            check_runtime_signature_and_arity(
                file_label=file_label,
                line=sig_line,
                col=sig_col,
                call_kind="vise.native.call",
                luau_sig=luau_sig,
                call_args=call_args,
                diagnostics=diagnostics,
            )

        unquoted = (
            target_raw[1:-1]
            if len(target_raw) >= 2 and target_raw[0] in ('"', "'") and target_raw[-1] == target_raw[0]
            else target_raw
        )

        if HEX64_RE.fullmatch(unquoted):
            hashes_checked += 1
            checked_call_targets.add((m.start("target"), m.end("target")))
            h_key = unquoted.upper()
            entry = catalog.by_hash.get(h_key)
            if entry is None:
                removed = REMOVED_LEGACY_BY_HASH.get(h_key)
                if removed is not None:
                    legacy_name, replacement = removed
                    diagnostics.append(
                        _make_removed_legacy_diagnostic(
                            file_label=file_label,
                            line=line,
                            col=col,
                            legacy_name=legacy_name,
                            legacy_hash=h_key,
                            replacement=replacement,
                        )
                    )
                else:
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=line,
                            column=col,
                            severity="error",
                            rule="unknown-native-hash",
                            hash=normalize_hex64(h_key),
                            message=(
                                f"Unknown 64-bit native hash {normalize_hex64(h_key)} is not present "
                                f"in profiles/natives.{catalog.build}.json."
                            ),
                        )
                    )
            else:
                emit_patch_diagnostics(
                    file_label=file_label,
                    line=line,
                    col=col,
                    hash_key=h_key,
                    native_name=entry["name"],
                    luau_sig=luau_sig,
                    catalog=catalog,
                    seen_warnings=seen_warnings,
                    diagnostics=diagnostics,
                    call_args=call_args,
                )
        elif "::" in unquoted and target_raw[0] in ('"', "'"):
            names_checked += 1
            checked_call_targets.add((m.start("target"), m.end("target")))
            entry = catalog.by_name.get(unquoted)
            if entry is None:
                removed = REMOVED_LEGACY_BY_NAME.get(unquoted)
                if removed is not None:
                    legacy_hash, replacement = removed
                    diagnostics.append(
                        _make_removed_legacy_diagnostic(
                            file_label=file_label,
                            line=line,
                            col=col,
                            legacy_name=unquoted,
                            legacy_hash=legacy_hash,
                            replacement=replacement,
                        )
                    )
                else:
                    ns = unquoted.split("::", 1)[0]
                    candidates = catalog.names_by_ns.get(ns, [])
                    close = difflib.get_close_matches(unquoted, candidates, n=2, cutoff=0.65)
                    hint = f" Did you mean {', '.join(close)}?" if close else ""
                    diagnostics.append(
                        Diagnostic(
                            file=file_label,
                            line=line,
                            column=col,
                            severity="error",
                            rule="unknown-native-name",
                            native=unquoted,
                            message=(
                                f"Unknown native '{unquoted}' is not present in "
                                f"profiles/natives.{catalog.build}.json.{hint}"
                            ),
                        )
                    )
            else:
                emit_patch_diagnostics(
                    file_label=file_label,
                    line=line,
                    col=col,
                    hash_key=entry["hash"].upper(),
                    native_name=entry["name"],
                    luau_sig=luau_sig,
                    catalog=catalog,
                    seen_warnings=seen_warnings,
                    diagnostics=diagnostics,
                    call_args=call_args,
                )

    # Pass 2: Any remaining 64-bit hex literals in code (e.g. `local H = "0x..."` or `0x...`).
    for m in HEX64_RE.finditer(code):
        start, end = m.start(), m.end()
        if any(lo <= start and end <= hi for lo, hi in checked_call_targets):
            continue
        if span_contains(call_arg_spans, start):
            continue

        line, col = offset_to_line_col(code, start)
        line_dirs = directives.get(line, set())
        if "ignore" in line_dirs or "model-hash" in line_dirs:
            continue

        h_key = m.group(0).upper()
        if h_key in KNOWN_NON_NATIVE_HEX64:
            continue
        if line in model_table_lines:
            continue

        hashes_checked += 1
        entry = catalog.by_hash.get(h_key)
        if entry is None:
            removed = REMOVED_LEGACY_BY_HASH.get(h_key)
            if removed is not None:
                legacy_name, replacement = removed
                diagnostics.append(
                    _make_removed_legacy_diagnostic(
                        file_label=file_label,
                        line=line,
                        col=col,
                        legacy_name=legacy_name,
                        legacy_hash=h_key,
                        replacement=replacement,
                    )
                )
            else:
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=line,
                        column=col,
                        severity="error",
                        rule="unknown-native-hash",
                        hash=normalize_hex64(h_key),
                        message=(
                            f"Unknown 64-bit native hash {normalize_hex64(h_key)} is not present "
                            f"in profiles/natives.{catalog.build}.json "
                            "(add `-- vise-validate: model-hash` if this is a 64-bit model hash)."
                        ),
                    )
                )
        else:
            emit_patch_diagnostics(
                file_label=file_label,
                line=line,
                col=col,
                hash_key=h_key,
                native_name=entry["name"],
                luau_sig=None,
                catalog=catalog,
                seen_warnings=seen_warnings,
                diagnostics=diagnostics,
            )

    # Pass 3: Any remaining quoted canonical `NAMESPACE::NAME` strings belonging to known namespaces.
    for m in CANONICAL_NAME_RE.finditer(code):
        start, end = m.start(), m.end()
        if any(lo <= start and end <= hi for lo, hi in checked_call_targets):
            continue
        name = m.group(2)
        ns = name.split("::", 1)[0]
        if ns not in catalog.namespaces:
            continue

        line, col = offset_to_line_col(code, start)
        line_dirs = directives.get(line, set())
        if "ignore" in line_dirs:
            continue

        names_checked += 1
        entry = catalog.by_name.get(name)
        if entry is None:
            removed = REMOVED_LEGACY_BY_NAME.get(name)
            if removed is not None:
                legacy_hash, replacement = removed
                diagnostics.append(
                    _make_removed_legacy_diagnostic(
                        file_label=file_label,
                        line=line,
                        col=col,
                        legacy_name=name,
                        legacy_hash=legacy_hash,
                        replacement=replacement,
                    )
                )
            else:
                candidates = catalog.names_by_ns.get(ns, [])
                close = difflib.get_close_matches(name, candidates, n=2, cutoff=0.65)
                hint = f" Did you mean {', '.join(close)}?" if close else ""
                diagnostics.append(
                    Diagnostic(
                        file=file_label,
                        line=line,
                        column=col,
                        severity="error",
                        rule="unknown-native-name",
                        native=name,
                        message=(
                            f"Unknown native '{name}' is not present in "
                            f"profiles/natives.{catalog.build}.json.{hint}"
                        ),
                    )
                )
        else:
            emit_patch_diagnostics(
                file_label=file_label,
                line=line,
                col=col,
                hash_key=entry["hash"].upper(),
                native_name=entry["name"],
                luau_sig=None,
                catalog=catalog,
                seen_warnings=seen_warnings,
                diagnostics=diagnostics,
            )

    # Pass 4: Radian-vs-degree pitfall analysis.
    check_radian_pitfalls(file_label, code_lines, directives, diagnostics)

    # Pass 5: Runtime signature & arity checks on vise.native.interface_call.
    check_interface_calls(file_label, code, masked_code, directives, diagnostics)

    # Pass 6: UI-thread safety (no vise.native.call / interface_call in on_menu / on_hud).
    check_native_in_ui_callbacks(file_label, code, masked_code, directives, diagnostics)

    # Pass 7: Removed global print(...) check.
    check_removed_global_print(file_label, code, masked_code, directives, diagnostics)

    # Pass 8: Input key validation for vise.input.is_down / just_pressed.
    check_input_keys(file_label, code, masked_code, directives, diagnostics)

    diagnostics.sort(key=lambda d: (d.line, d.column, d.severity, d.rule))
    return diagnostics, hashes_checked, names_checked


def collect_luau_files(targets: Iterable[pathlib.Path]) -> list[pathlib.Path]:
    files: list[pathlib.Path] = []
    seen: set[pathlib.Path] = set()
    for target in targets:
        if not target.exists():
            raise FileNotFoundError(f"Path not found: {target}")
        if target.is_file():
            resolved = target.resolve()
            if resolved not in seen:
                seen.add(resolved)
                files.append(target)
        elif target.is_dir():
            for path in sorted(target.rglob("*.luau")):
                if path.is_file():
                    resolved = path.resolve()
                    if resolved not in seen:
                        seen.add(resolved)
                        files.append(path)
    return files


def format_display_path(path: pathlib.Path) -> str:
    try:
        return path.resolve().relative_to(pathlib.Path.cwd().resolve()).as_posix()
    except ValueError:
        return path.as_posix()


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Validate VISE GTA VI 1.0.2.1 Luau mod scripts against native & ABI profiles."
    )
    parser.add_argument(
        "paths",
        nargs="*",
        default=None,
        help="One or more .luau files or directories to scan (default: scripts/).",
    )
    parser.add_argument(
        "--natives",
        type=pathlib.Path,
        default=DEFAULT_NATIVES_PATH,
        help=f"Path to natives profile JSON (default: {DEFAULT_NATIVES_PATH}).",
    )
    parser.add_argument(
        "--patches",
        type=pathlib.Path,
        default=DEFAULT_PATCHES_PATH,
        help=f"Path to ragetools ABI audit patches JSON (default: {DEFAULT_PATCHES_PATH}).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Emit machine-readable JSON diagnostics.",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Treat warnings as validation failures (exit code 1).",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="CI/check mode: concise summary and non-zero exit code on failure.",
    )
    return parser.parse_args(argv)


def main(argv: Optional[list[str]] = None) -> int:
    args = parse_args(sys.argv[1:] if argv is None else argv)

    if args.paths:
        target_paths = [pathlib.Path(p) for p in args.paths]
    else:
        cwd_scripts = pathlib.Path("scripts")
        target_paths = [cwd_scripts if cwd_scripts.exists() else REPO_ROOT / "scripts"]

    try:
        catalog = load_catalog(args.natives, args.patches)
        files = collect_luau_files(target_paths)
    except (FileNotFoundError, json.JSONDecodeError, OSError) as exc:
        if args.json:
            print(json.dumps({"error": str(exc)}, indent=2))
        else:
            print(f"error: {exc}", file=sys.stderr)
        return 2

    all_diagnostics: list[Diagnostic] = []
    scanned_files: list[str] = []
    total_hashes = 0
    total_names = 0

    for file_path in files:
        label = format_display_path(file_path)
        scanned_files.append(label)
        raw_bytes = file_path.read_bytes()
        source = raw_bytes.decode("utf-8", errors="replace")
        file_diags, h_count, n_count = validate_source(
            source, label, catalog, source_bytes=len(raw_bytes)
        )
        all_diagnostics.extend(file_diags)
        total_hashes += h_count
        total_names += n_count

    error_count = sum(1 for d in all_diagnostics if d.severity == "error")
    warning_count = sum(1 for d in all_diagnostics if d.severity == "warning")
    passed = error_count == 0 and (not args.strict or warning_count == 0)

    if args.json:
        payload = {
            "schema": "vise.luau-validator.v1",
            "build": catalog.build,
            "strict": args.strict,
            "check": args.check,
            "passed": passed,
            "summary": {
                "files_scanned": len(scanned_files),
                "native_hashes_checked": total_hashes,
                "native_names_checked": total_names,
                "errors": error_count,
                "warnings": warning_count,
            },
            "files": scanned_files,
            "diagnostics": [d.to_dict() for d in all_diagnostics],
        }
        print(json.dumps(payload, indent=2))
    else:
        for d in all_diagnostics:
            sev = d.severity.upper()
            print(f"{d.file}:{d.line}:{d.column}: {sev} [{d.rule}] {d.message}")

        status_tag = "OK" if passed else "FAIL"
        summary = (
            f"{status_tag}: scanned {len(scanned_files)} .luau file(s) "
            f"({total_names} native name(s), {total_hashes} 64-bit hash(es)) - "
            f"{error_count} error(s), {warning_count} warning(s)"
        )
        if args.strict:
            summary += " [strict]"
        if not args.check or not passed:
            print(summary)
        else:
            print(f"OK: {len(scanned_files)} .luau file(s) checked ({error_count} errors, {warning_count} warnings)")

    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
