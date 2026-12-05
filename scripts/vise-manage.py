#!/usr/bin/env python3
"""VISE One-Command Installer, Diagnostics Doctor & Mod Manager CLI.

Zero-dependency Python 3 standard library tool for installing, diagnosing,
and managing VISE plugins and Luau scripts on Windows (ReVIctory/Vesper)
and Linux (xmem/Linux Vesper).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import zipfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

CLI_VERSION = "0.1.0"

DEFAULT_VISE_INI = (
    "[vise]\n"
    "tick_hz = 60\n"
    "poll_interval_ms = 25\n"
    "log_level = info\n"
    "enable_luau_watch = true\n"
    "enable_overlay = false\n"
    "profiles_dir = profiles\n"
    "plugins_dir = plugins\n"
    "scripts_dir = scripts\n"
)

DEFAULT_CONFIG: Dict[str, Any] = {
    "tick_hz": 60,
    "poll_interval_ms": 25,
    "log_level": "info",
    "enable_luau_watch": True,
    "enable_overlay": False,
    "profiles_dir": "profiles",
    "plugins_dir": "plugins",
    "scripts_dir": "scripts",
}

VALID_LOG_LEVELS = frozenset({"trace", "debug", "info", "warn", "error"})
LUAU_MAX_SCRIPT_COUNT = 8
LUAU_MAX_SCRIPT_BYTES = 64 * 1024
LUAU_MAX_DIRECTORY_ENTRIES = 64
MAX_CONFIG_BYTES = 256 * 1024

WINDOWS_RESERVED_NAMES = frozenset(
    {
        "con",
        "prn",
        "aux",
        "nul",
        *(f"com{i}" for i in range(1, 10)),
        *(f"lpt{i}" for i in range(1, 10)),
    }
)

MANIFEST_FILE_NAME = ".vise-manage-manifest.json"
MANIFEST_SCHEMA = "vise.manage-manifest.v1"

# ---------------------------------------------------------------------------
# Path & Input Validation
# ---------------------------------------------------------------------------


class CliError(Exception):
    """User-facing CLI error."""


def is_safe_relative_subdir(value: str) -> bool:
    """Matches core/src/core_config.cpp is_safe_relative_subdir."""
    if not value:
        return False
    for ch in value:
        code = ord(ch)
        if code < 0x20 or code == 0x7F or ch == ":":
            return False
    if value[0] in ("/", "\\"):
        return False
    parts = re.split(r"[/\\]", value)
    if any(part == ".." for part in parts):
        return False
    p = Path(value)
    if p.is_absolute() or p.anchor:
        return False
    if ".." in p.parts:
        return False
    return True


def normalize_archive_relpath(raw_path: str) -> Optional[str]:
    """Validate and normalize a relative archive path; return None if unsafe."""
    if not raw_path or "\x00" in raw_path:
        return None
    normalized = raw_path.replace("\\", "/")
    # Reject drive letters or absolute paths
    if normalized.startswith("/") or re.match(r"^[A-Za-z]:", normalized):
        return None
    parts = [part for part in normalized.split("/") if part not in ("", ".")]
    if not parts:
        return None
    for part in parts:
        if part == ".." or ":" in part:
            return None
        if any(ord(c) < 0x20 or ord(c) == 0x7F for c in part):
            return None
    return "/".join(parts)


def validate_single_filename(raw_name: str, kind: str) -> str:
    """Strictly validate a plugin or script name (no path traversal or separators)."""
    name = raw_name.strip()
    if not name:
        raise CliError(f"Invalid {kind} name: name must not be empty.")
    if "\x00" in name or any(ord(c) < 0x20 or ord(c) == 0x7F for c in name):
        raise CliError(f"Invalid {kind} name '{raw_name}': control characters are not allowed.")
    if "/" in name or "\\" in name or ":" in name:
        raise CliError(
            f"Invalid {kind} name '{raw_name}': path separators and drive letters are not allowed."
        )
    if name in (".", "..", ".disabled") or ".." in name:
        raise CliError(
            f"Invalid {kind} name '{raw_name}': path traversal segments are not allowed."
        )
    if name.startswith("."):
        raise CliError(f"Invalid {kind} name '{raw_name}': hidden filenames are not allowed.")
    stem = Path(name).stem.lower()
    if name.lower() in WINDOWS_RESERVED_NAMES or stem in WINDOWS_RESERVED_NAMES:
        raise CliError(f"Invalid {kind} name '{raw_name}': reserved filename.")
    return name


def ensure_within_dir(base_dir: Path, candidate: Path) -> Path:
    """Resolve candidate and guarantee it stays strictly inside base_dir."""
    base_resolved = base_dir.resolve()
    cand_resolved = candidate.resolve()
    try:
        cand_resolved.relative_to(base_resolved)
    except ValueError as exc:
        raise CliError(f"Path '{candidate}' escapes managed directory '{base_dir}'.") from exc
    if cand_resolved == base_resolved:
        raise CliError(f"Path '{candidate}' must reference a file inside '{base_dir}'.")
    return cand_resolved


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().lower()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


# ---------------------------------------------------------------------------
# vise.ini Parser (mirrors core/src/core_config.cpp)
# ---------------------------------------------------------------------------


@dataclass
class ConfigParseResult:
    ok: bool = True
    file_found: bool = False
    config: Dict[str, Any] = field(default_factory=lambda: dict(DEFAULT_CONFIG))
    errors: List[str] = field(default_factory=list)
    explicit_keys: Dict[str, str] = field(default_factory=dict)


def _strip_inline_comment(line: str) -> str:
    for idx, ch in enumerate(line):
        if ch in ("#", ";"):
            line = line[:idx]
            break
    return line.strip(" \t\r")


def parse_vise_ini_text(text: str) -> ConfigParseResult:
    if text.startswith("\ufeff"):
        text = text[1:]

    result = ConfigParseResult(ok=True, file_found=True, config=dict(DEFAULT_CONFIG))
    lines = text.split("\n")
    for line_no, raw_line in enumerate(lines, start=1):
        line = _strip_inline_comment(raw_line)
        if not line:
            continue

        if line.startswith("["):
            if not line.endswith("]") or len(line) < 2:
                result.ok = False
                result.errors.append(f"line {line_no}: malformed section header")
                continue
            section = line[1:-1].strip(" \t\r")
            if section.lower() != "vise":
                result.ok = False
                result.errors.append(f"line {line_no}: unsupported section '[{section}]'")
            continue

        if "=" not in line:
            result.ok = False
            result.errors.append(f"line {line_no}: expected 'key = value'")
            continue

        raw_key, raw_val = line.split("=", 1)
        raw_key = raw_key.strip(" \t\r")
        value = raw_val.strip(" \t\r")
        if not raw_key:
            result.ok = False
            result.errors.append(f"line {line_no}: empty key name")
            continue
        if not value:
            result.ok = False
            result.errors.append(f"line {line_no}: empty value for key '{raw_key}'")
            continue

        key = raw_key.lower()
        result.explicit_keys[key] = value

        if key == "tick_hz":
            if not value.isdigit() or not (1 <= int(value) <= 240):
                result.ok = False
                result.errors.append(f"line {line_no}: tick_hz must be an integer in [1, 240]")
            else:
                result.config["tick_hz"] = int(value)
        elif key == "poll_interval_ms":
            if not value.isdigit() or not (5 <= int(value) <= 1000):
                result.ok = False
                result.errors.append(
                    f"line {line_no}: poll_interval_ms must be an integer in [5, 1000]"
                )
            else:
                result.config["poll_interval_ms"] = int(value)
        elif key == "log_level":
            lower = value.lower()
            if lower not in VALID_LOG_LEVELS:
                result.ok = False
                result.errors.append(
                    f"line {line_no}: log_level must be one of trace, debug, info, warn, error"
                )
            else:
                result.config["log_level"] = lower
        elif key in ("enable_luau_watch", "enable_overlay"):
            lower = value.lower()
            if lower in ("true", "1"):
                result.config[key] = True
            elif lower in ("false", "0"):
                result.config[key] = False
            else:
                result.ok = False
                result.errors.append(f"line {line_no}: {key} must be true, false, 1, or 0")
        elif key in ("profiles_dir", "plugins_dir", "scripts_dir"):
            if not is_safe_relative_subdir(value):
                result.ok = False
                result.errors.append(f"line {line_no}: {key} must be a safe relative subdirectory")
            else:
                result.config[key] = value
        else:
            result.ok = False
            result.errors.append(f"line {line_no}: unknown key '{raw_key}'")

    return result


def load_vise_ini(path: Path) -> ConfigParseResult:
    if not path.exists():
        return ConfigParseResult(ok=True, file_found=False, config=dict(DEFAULT_CONFIG))
    if not path.is_file():
        return ConfigParseResult(
            ok=False,
            file_found=True,
            config=dict(DEFAULT_CONFIG),
            errors=["vise.ini path is not a regular file"],
        )
    size = path.stat().st_size
    if size > MAX_CONFIG_BYTES:
        return ConfigParseResult(
            ok=False,
            file_found=True,
            config=dict(DEFAULT_CONFIG),
            errors=[f"vise.ini exceeds maximum allowed size ({MAX_CONFIG_BYTES} bytes)"],
        )
    text = path.read_text(encoding="utf-8", errors="replace")
    return parse_vise_ini_text(text)


def enforce_safe_default_vise_ini(raw_bytes: Optional[bytes]) -> bytes:
    """Ensure a newly installed vise.ini is valid and has enable_overlay = false."""
    if raw_bytes is None:
        return DEFAULT_VISE_INI.encode("utf-8")

    text = raw_bytes.decode("utf-8", errors="replace")
    parsed = parse_vise_ini_text(text)
    if not parsed.ok:
        return DEFAULT_VISE_INI.encode("utf-8")

    if "enable_overlay" in parsed.explicit_keys and parsed.config["enable_overlay"] is False:
        normalized = text.replace("\r\n", "\n")
        if not normalized.endswith("\n"):
            normalized += "\n"
        return normalized.encode("utf-8")

    # Rebuild/patch cleanly so enable_overlay = false is guaranteed.
    lines = text.replace("\r\n", "\n").splitlines()
    out_lines: List[str] = []
    replaced = False
    for line in lines:
        stripped = _strip_inline_comment(line)
        if "=" in stripped and not stripped.startswith("["):
            k = stripped.split("=", 1)[0].strip().lower()
            if k == "enable_overlay":
                out_lines.append("enable_overlay = false")
                replaced = True
                continue
        out_lines.append(line)
    if not replaced:
        out_lines.append("enable_overlay = false")
    return ("\n".join(out_lines) + "\n").encode("utf-8")


# ---------------------------------------------------------------------------
# Pure-Python PE64 & ELF64 Binary Inspector
# ---------------------------------------------------------------------------


@dataclass
class BinaryInfo:
    format: str  # "PE64", "ELF64", "UNKNOWN"
    valid: bool
    arch: str
    error: Optional[str] = None
    exports: List[str] = field(default_factory=list)

    @property
    def exports_vise_plugin_init(self) -> bool:
        return "vise_plugin_init" in self.exports

    @property
    def exports_vise_plugin_shutdown(self) -> bool:
        return "vise_plugin_shutdown" in self.exports

    @property
    def exports_vise_luau_watch(self) -> bool:
        return "vise_luau_watch_directory" in self.exports

    @property
    def exports_vise_core_bootstrap(self) -> bool:
        return (
            "vise_core_bootstrap" in self.exports
            or "vise_core_bootstrap_utf8" in self.exports
        )


def _read_c_string(data: bytes, offset: int, max_len: int = 512) -> Optional[str]:
    if offset < 0 or offset >= len(data):
        return None
    end = data.find(b"\x00", offset, min(len(data), offset + max_len))
    if end == -1:
        return None
    return data[offset:end].decode("ascii", errors="replace")


def _rva_to_offset(rva: int, sections: Sequence[Tuple[int, int, int, int]]) -> Optional[int]:
    for virt_addr, virt_size, raw_ptr, raw_size in sections:
        span = max(virt_size, raw_size)
        if virt_addr <= rva < virt_addr + span:
            file_off = raw_ptr + (rva - virt_addr)
            if file_off < raw_ptr + raw_size:
                return file_off
    return None


def inspect_pe64_bytes(data: bytes) -> BinaryInfo:
    if len(data) < 64 or data[:2] != b"MZ":
        return BinaryInfo(format="UNKNOWN", valid=False, arch="unknown", error="missing MZ header")

    e_lfanew = struct.unpack_from("<I", data, 60)[0]
    if e_lfanew < 64 or e_lfanew + 24 > len(data):
        return BinaryInfo(
            format="PE64", valid=False, arch="unknown", error=f"invalid PE offset ({e_lfanew})"
        )
    if data[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        return BinaryInfo(format="PE64", valid=False, arch="unknown", error="missing PE signature")

    coff_off = e_lfanew + 4
    machine, num_sections, _, _, _, opt_header_size, _ = struct.unpack_from(
        "<HHIIIHH", data, coff_off
    )
    if machine != 0x8664:
        return BinaryInfo(
            format="PE64",
            valid=False,
            arch=f"0x{machine:04X}",
            error=f"not x86_64 PE image (machine=0x{machine:04X})",
        )

    opt_off = coff_off + 20
    if opt_header_size < 112 or opt_off + opt_header_size > len(data):
        return BinaryInfo(
            format="PE64", valid=False, arch="x86_64", error="truncated PE optional header"
        )

    opt_magic = struct.unpack_from("<H", data, opt_off)[0]
    if opt_magic != 0x020B:
        return BinaryInfo(
            format="PE64",
            valid=False,
            arch="x86_64",
            error=f"not PE32+ image (magic=0x{opt_magic:04X})",
        )

    num_rva_and_sizes = struct.unpack_from("<I", data, opt_off + 108)[0]
    export_rva = 0
    export_size = 0
    if num_rva_and_sizes >= 1 and opt_header_size >= 120:
        export_rva, export_size = struct.unpack_from("<II", data, opt_off + 112)

    sec_off = opt_off + opt_header_size
    sections: List[Tuple[int, int, int, int]] = []
    for i in range(num_sections):
        entry_off = sec_off + i * 40
        if entry_off + 40 > len(data):
            break
        virt_size, virt_addr, raw_size, raw_ptr = struct.unpack_from(
            "<IIII", data, entry_off + 8
        )
        sections.append((virt_addr, virt_size, raw_ptr, raw_size))

    exports: List[str] = []
    if export_rva and export_size:
        exp_off = _rva_to_offset(export_rva, sections)
        if exp_off is not None and exp_off + 40 <= len(data):
            num_names = struct.unpack_from("<I", data, exp_off + 24)[0]
            addr_of_names_rva = struct.unpack_from("<I", data, exp_off + 32)[0]
            names_off = _rva_to_offset(addr_of_names_rva, sections)
            if names_off is not None:
                # Cap iteration defensively against corrupt headers
                limit = min(num_names, 65536)
                for idx in range(limit):
                    ptr_off = names_off + idx * 4
                    if ptr_off + 4 > len(data):
                        break
                    name_rva = struct.unpack_from("<I", data, ptr_off)[0]
                    name_file_off = _rva_to_offset(name_rva, sections)
                    if name_file_off is None:
                        continue
                    sym = _read_c_string(data, name_file_off)
                    if sym:
                        exports.append(sym)

    return BinaryInfo(format="PE64", valid=True, arch="x86_64", exports=exports)


def inspect_elf64_bytes(data: bytes) -> BinaryInfo:
    if len(data) < 64 or data[:4] != b"\x7fELF":
        return BinaryInfo(
            format="UNKNOWN", valid=False, arch="unknown", error="missing ELF magic"
        )

    ei_class = data[4]
    ei_data = data[5]
    if ei_class != 2:
        return BinaryInfo(
            format="ELF64", valid=False, arch="unknown", error=f"not ELF64 (class={ei_class})"
        )
    if ei_data != 1:
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch="unknown",
            error=f"not little-endian ELF64 (data={ei_data})",
        )

    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_machine != 62:  # EM_X86_64
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch=f"machine={e_machine}",
            error=f"not x86_64 ELF64 (e_machine={e_machine})",
        )
    if e_type != 3:  # ET_DYN
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch="x86_64",
            error=f"not ELF shared object (e_type={e_type}, expected ET_DYN=3)",
        )

    e_phoff, e_shoff = struct.unpack_from("<QQ", data, 32)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", data, 54)

    exports: List[str] = []

    # Primary path: parse SHT_DYNSYM (11) section headers
    if e_shoff and e_shnum and e_shentsize >= 64:
        shdrs: List[Tuple[int, int, int, int, int]] = []
        for idx in range(min(e_shnum, 4096)):
            off = e_shoff + idx * e_shentsize
            if off + 64 > len(data):
                break
            sh_type = struct.unpack_from("<I", data, off + 4)[0]
            sh_offset, sh_size = struct.unpack_from("<QQ", data, off + 24)
            sh_link = struct.unpack_from("<I", data, off + 40)[0]
            sh_entsize = struct.unpack_from("<Q", data, off + 56)[0]
            shdrs.append((sh_type, sh_offset, sh_size, sh_link, sh_entsize))

        for sh_type, sh_offset, sh_size, sh_link, sh_entsize in shdrs:
            if sh_type != 11:  # SHT_DYNSYM
                continue
            if sh_link >= len(shdrs):
                continue
            _, str_off, str_size, _, _ = shdrs[sh_link]
            if str_off + str_size > len(data):
                continue
            strtab = data[str_off : str_off + str_size]
            entsize = sh_entsize if sh_entsize >= 24 else 24
            count = min(sh_size // entsize, 65536)
            for s_idx in range(count):
                sym_off = sh_offset + s_idx * entsize
                if sym_off + 24 > len(data):
                    break
                st_name, st_info, _, st_shndx = struct.unpack_from("<IBBH", data, sym_off)
                st_bind = st_info >> 4
                # Defined global (1) or weak (2) symbol
                if st_shndx == 0 or st_bind not in (1, 2):
                    continue
                sym = _read_c_string(strtab, st_name)
                if sym:
                    exports.append(sym)

    # Fallback path: if section headers stripped, walk PT_DYNAMIC
    if not exports and e_phoff and e_phnum and e_phentsize >= 56:
        loads: List[Tuple[int, int, int]] = []  # (p_vaddr, p_offset, p_filesz)
        dyn_off = None
        dyn_size = 0
        for idx in range(min(e_phnum, 1024)):
            off = e_phoff + idx * e_phentsize
            if off + 56 > len(data):
                break
            p_type = struct.unpack_from("<I", data, off)[0]
            p_offset, p_vaddr, _, p_filesz = struct.unpack_from("<QQQQ", data, off + 8)
            if p_type == 1:  # PT_LOAD
                loads.append((p_vaddr, p_offset, p_filesz))
            elif p_type == 2:  # PT_DYNAMIC
                dyn_off = p_offset
                dyn_size = p_filesz

        def vaddr_to_off(vaddr: int) -> Optional[int]:
            for pv, po, pfs in loads:
                if pv <= vaddr < pv + pfs:
                    return po + (vaddr - pv)
            return None

        if dyn_off is not None and dyn_off + dyn_size <= len(data):
            dt_strtab = None
            dt_symtab = None
            dt_strsz = None
            dt_syment = 24
            dt_hash = None
            for off in range(dyn_off, dyn_off + dyn_size - 15, 16):
                d_tag, d_val = struct.unpack_from("<qQ", data, off)
                if d_tag == 0:
                    break
                if d_tag == 5:  # DT_STRTAB
                    dt_strtab = d_val
                elif d_tag == 6:  # DT_SYMTAB
                    dt_symtab = d_val
                elif d_tag == 10:  # DT_STRSZ
                    dt_strsz = d_val
                elif d_tag == 11:  # DT_SYMENT
                    dt_syment = d_val or 24
                elif d_tag == 4:  # DT_HASH
                    dt_hash = d_val

            if dt_strtab is not None and dt_symtab is not None and dt_strsz:
                str_off = vaddr_to_off(dt_strtab)
                sym_off = vaddr_to_off(dt_symtab)
                if str_off is not None and sym_off is not None and str_off + dt_strsz <= len(data):
                    strtab = data[str_off : str_off + dt_strsz]
                    nchain = 0
                    if dt_hash is not None:
                        h_off = vaddr_to_off(dt_hash)
                        if h_off is not None and h_off + 8 <= len(data):
                            _, nchain = struct.unpack_from("<II", data, h_off)
                    if nchain == 0 and str_off > sym_off:
                        nchain = (str_off - sym_off) // dt_syment
                    for s_idx in range(min(nchain, 65536)):
                        cur = sym_off + s_idx * dt_syment
                        if cur + 24 > len(data):
                            break
                        st_name, st_info, _, st_shndx = struct.unpack_from("<IBBH", data, cur)
                        st_bind = st_info >> 4
                        if st_shndx == 0 or st_bind not in (1, 2):
                            continue
                        sym = _read_c_string(strtab, st_name)
                        if sym:
                            exports.append(sym)

    return BinaryInfo(format="ELF64", valid=True, arch="x86_64", exports=exports)


def inspect_binary_file(path: Path) -> BinaryInfo:
    try:
        data = path.read_bytes()
    except OSError as exc:
        return BinaryInfo(format="UNKNOWN", valid=False, arch="unknown", error=str(exc))

    if data[:2] == b"MZ":
        return inspect_pe64_bytes(data)
    if data[:4] == b"\x7fELF":
        return inspect_elf64_bytes(data)
    return BinaryInfo(
        format="UNKNOWN",
        valid=False,
        arch="unknown",
        error="unrecognized binary magic (expected PE64 'MZ' or ELF64 '\\x7fELF')",
    )


# ---------------------------------------------------------------------------
# Platform Detection
# ---------------------------------------------------------------------------


def detect_platform(
    requested: str,
    target_dir: Optional[Path] = None,
    bundle_paths: Optional[Iterable[str]] = None,
) -> str:
    if requested in ("windows", "linux"):
        return requested

    if target_dir is not None and target_dir.is_dir():
        win_hints = (
            (target_dir / "vise_core.dll").is_file()
            or (target_dir / "xinput1_4.dll").is_file()
            or (target_dir / "victory.exe").is_file()
            or any(target_dir.glob("*.exe"))
            or any((target_dir / "plugins").glob("*.asi"))
        )
        linux_hints = (
            (target_dir / "libvise_core.so").is_file()
            or (target_dir / "xmem").is_file()
            or any((target_dir / "plugins").glob("*.so"))
        )
        if win_hints and not linux_hints:
            return "windows"
        if linux_hints and not win_hints:
            return "linux"

    if bundle_paths is not None:
        paths = list(bundle_paths)
        has_win = any(
            p.lower() in ("vise_core.dll", "xinput1_4.dll") or p.lower().endswith(".asi")
            for p in paths
        )
        has_linux = any(
            p == "libvise_core.so" or p.endswith(".so")
            for p in paths
        )
        if has_win and not has_linux:
            return "windows"
        if has_linux and not has_win:
            return "linux"

    return "windows" if os.name == "nt" else "linux"


# ---------------------------------------------------------------------------
# vise.log Parser & Actionable Fix Recommendations
# ---------------------------------------------------------------------------

RE_BOOTSTRAP = re.compile(
    r"^(?:\[INFO\]\s+)?(?:vise_core|libvise_core\.so)\s+bootstrap started;\s+root=(.+)$"
)
RE_MATCHED_IMAGE = re.compile(
    r"matched target image(?:\s+via\s+/proc/self/maps)?:\s*"
    r"build='([^']+)'\s+executable='([^']+)'\s+base=(0x[0-9A-Fa-f]+)"
    r"(?:\s+image_size=(\d+))?(?:\s+coff_timestamp=(0x[0-9A-Fa-f]+))?"
)
RE_NATIVE_VERIFY = re.compile(
    r"live native handler verification:\s*verified=(\d+),\s*skipped=(\d+)"
)
RE_NATIVE_DISCOVERY = re.compile(
    r"live native discovery complete:\s*named=(\d+),\s*pdata_total=(\d+),\s*total_registered=(\d+)"
)
RE_NATIVE_REGISTRY = re.compile(r"native registry attached to core\s*\(count=(\d+)\)")
RE_LOADED_PLUGIN = re.compile(r"loaded plugin\s+'([^']+)'")
RE_PLUGIN_SUMMARY = re.compile(
    r"plugin directory load complete:\s*loaded=(\d+),\s*failed=(\d+)"
)
RE_LUAU_WATCH_ACTIVE = re.compile(r"luau directory watch active:\s*'([^']+)'")
RE_LUAU_WATCH_SKIPPED = re.compile(r"luau directory watch skipped;\s*(.+)")
RE_HOOK_INSTALLED = re.compile(
    r"script-thread inline hook installed at\s+(0x[0-9A-Fa-f]+)\s*"
    r"\(rva=(0x[0-9A-Fa-f]+),\s*patch_len=(\d+)\)"
)
RE_HOOK_SKIPPED = re.compile(r"script-thread inline hook skipped\s*\((.+)\)")
RE_HOOK_UNINSTALLED = re.compile(r"script-thread inline hook uninstalled")
RE_OVERLAY_STATUS = re.compile(r"DX12 ImGui overlay\s+(.+)")


def suggest_fix_for_log_line(level: str, message: str) -> str:
    low = message.lower()
    if "vise.ini" in low or "config" in low:
        return "Check vise.ini syntax/keys or regenerate a clean config with 'vise-manage install --force-config'."
    if "script-thread inline hook skipped" in low:
        return (
            "Verify runner W^X/SELinux permissions and ensure nothing else patched RVA 0x03DE2550; "
            "VISE fell back to its worker tick loop."
        )
    if "luau directory watch skipped" in low:
        return "Create the scripts/ directory as a regular folder (not a symlink) and ensure enable_luau_watch = true."
    if "vise_plugin_init" in low or "abi" in low or "plugin" in low or "failed to load" in low:
        return (
            "Rebuild the failing plugin against VISE C ABI 1.1 or temporarily disable it with "
            "'vise-manage plugins disable <name> --target <runner_dir>'."
        )
    if "profile" in low or "native map" in low or "1.0.2.1" in low:
        return "Verify profiles/1.0.2.1.json and profiles/natives.1.0.2.1.json or reinstall profiles via 'vise-manage install'."
    if "vise_linux_skip_tls_check" in low:
        return "Unset VISE_LINUX_SKIP_TLS_CHECK unless your Linux runner uses a non-standard %gs TLS layout."
    if "overlay" in low or "dx12" in low:
        return "Set enable_overlay = false in vise.ini to disable the opt-in DX12 ImGui overlay."
    if level == "ERROR":
        return "Inspect vise.log around this error and verify installed core binaries, plugins, and profiles."
    return "Review this warning in vise.log to confirm it is expected for your runner setup."


def parse_vise_log(path: Path) -> Dict[str, Any]:
    info: Dict[str, Any] = {
        "exists": path.is_file(),
        "path": str(path),
        "line_count": 0,
        "bootstrap_root": None,
        "matched_image": None,
        "verified_natives": None,
        "skipped_natives": None,
        "pdata_natives": None,
        "total_registered_natives": None,
        "loaded_plugins": [],
        "plugin_load_counts": None,
        "luau_watch": {"status": "not_observed", "path": None, "detail": None},
        "script_thread_hook": {
            "status": "not_observed",
            "address": None,
            "rva": None,
            "patch_len": None,
            "detail": None,
        },
        "overlay_status": None,
        "warnings": [],
        "errors": [],
    }
    if not path.is_file():
        return info

    text = path.read_text(encoding="utf-8", errors="replace")
    lines = text.splitlines()
    info["line_count"] = len(lines)

    for idx, raw_line in enumerate(lines, start=1):
        line = raw_line.strip()
        if not line:
            continue

        level = "INFO"
        body = line
        m_lvl = re.match(r"^\[(TRACE|DEBUG|INFO|WARN|ERROR)\]\s*(.*)$", line)
        if m_lvl:
            level = m_lvl.group(1)
            body = m_lvl.group(2)

        if level == "ERROR":
            info["errors"].append(
                {
                    "line": idx,
                    "message": body,
                    "fix": suggest_fix_for_log_line("ERROR", body),
                }
            )
        elif level == "WARN":
            info["warnings"].append(
                {
                    "line": idx,
                    "message": body,
                    "fix": suggest_fix_for_log_line("WARN", body),
                }
            )

        m = RE_BOOTSTRAP.match(line)
        if m:
            info["bootstrap_root"] = m.group(1).strip()
            continue

        m = RE_MATCHED_IMAGE.search(body)
        if m:
            info["matched_image"] = {
                "build": m.group(1),
                "executable": m.group(2),
                "base": m.group(3),
                "image_size": int(m.group(4)) if m.group(4) else None,
                "coff_timestamp": m.group(5),
            }
            continue

        m = RE_NATIVE_VERIFY.search(body)
        if m:
            info["verified_natives"] = int(m.group(1))
            info["skipped_natives"] = int(m.group(2))
            continue

        m = RE_NATIVE_DISCOVERY.search(body)
        if m:
            info["pdata_natives"] = int(m.group(2))
            info["total_registered_natives"] = int(m.group(3))
            if info["verified_natives"] is None:
                info["verified_natives"] = int(m.group(1))
            continue

        m = RE_NATIVE_REGISTRY.search(body)
        if m and info["total_registered_natives"] is None:
            info["total_registered_natives"] = int(m.group(1))
            continue

        m = RE_LOADED_PLUGIN.search(body)
        if m:
            plugin_name = m.group(1)
            if plugin_name not in info["loaded_plugins"]:
                info["loaded_plugins"].append(plugin_name)
            continue

        m = RE_PLUGIN_SUMMARY.search(body)
        if m:
            info["plugin_load_counts"] = {
                "loaded": int(m.group(1)),
                "failed": int(m.group(2)),
            }
            continue

        m = RE_LUAU_WATCH_ACTIVE.search(body)
        if m:
            info["luau_watch"] = {"status": "active", "path": m.group(1), "detail": None}
            continue

        m = RE_LUAU_WATCH_SKIPPED.search(body)
        if m:
            info["luau_watch"] = {"status": "skipped", "path": None, "detail": m.group(1)}
            continue

        m = RE_HOOK_INSTALLED.search(body)
        if m:
            info["script_thread_hook"] = {
                "status": "installed",
                "address": m.group(1),
                "rva": m.group(2),
                "patch_len": int(m.group(3)),
                "detail": None,
            }
            continue

        m = RE_HOOK_SKIPPED.search(body)
        if m:
            info["script_thread_hook"] = {
                "status": "skipped",
                "address": None,
                "rva": None,
                "patch_len": None,
                "detail": m.group(1),
            }
            continue

        if RE_HOOK_UNINSTALLED.search(body):
            if info["script_thread_hook"]["status"] == "not_observed":
                info["script_thread_hook"]["status"] = "uninstalled"
            else:
                info["script_thread_hook"]["detail"] = "cleanly uninstalled on exit"
            continue

        m = RE_OVERLAY_STATUS.search(body)
        if m:
            info["overlay_status"] = m.group(1)

    return info


# ---------------------------------------------------------------------------
# Bundle Loading (Directory, ZIP, TAR.GZ) & Safe Installer
# ---------------------------------------------------------------------------


def _strip_single_top_dir(entries: Dict[str, bytes]) -> Dict[str, bytes]:
    """Strip a single wrapper folder like 'VISE-Runner-Bundle-0.1.0-windows-x64/' if present."""
    if not entries:
        return entries
    first_segments = {rel.split("/", 1)[0] for rel in entries}
    if len(first_segments) == 1 and all("/" in rel for rel in entries):
        top = next(iter(first_segments))
        if top.lower() not in ("plugins", "profiles", "scripts", "licenses"):
            prefix = top + "/"
            return {rel[len(prefix) :]: data for rel, data in entries.items()}
    return entries


def load_bundle_from_zip(zip_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    with zipfile.ZipFile(zip_path, "r") as zf:
        for info in zf.infolist():
            if info.is_dir():
                continue
            # Reject symlinks stored in ZIP (external_attr Unix mode)
            unix_mode = (info.external_attr >> 16) & 0xFFFF
            if stat.S_ISLNK(unix_mode):
                raise CliError(f"Unsafe symlink entry in ZIP archive: '{info.filename}'")
            rel = normalize_archive_relpath(info.filename)
            if rel is None:
                raise CliError(
                    f"Unsafe path traversal or absolute entry in ZIP archive: '{info.filename}'"
                )
            entries[rel] = zf.read(info)
    return _strip_single_top_dir(entries)


def load_bundle_from_tar(tar_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    with tarfile.open(tar_path, "r:*") as tf:
        for member in tf.getmembers():
            if member.isdir():
                continue
            if member.issym() or member.islnk():
                raise CliError(f"Unsafe link entry in tar archive: '{member.name}'")
            if not member.isfile():
                continue
            rel = normalize_archive_relpath(member.name)
            if rel is None:
                raise CliError(
                    f"Unsafe path traversal or absolute entry in tar archive: '{member.name}'"
                )
            fh = tf.extractfile(member)
            if fh is None:
                continue
            entries[rel] = fh.read()
    return _strip_single_top_dir(entries)


def load_bundle_from_dir(dir_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    root = dir_path.resolve()
    for item in sorted(root.rglob("*")):
        if item.is_symlink():
            raise CliError(f"Refusing to read symlink from bundle directory: '{item}'")
        if not item.is_file():
            continue
        rel = item.relative_to(root).as_posix()
        norm = normalize_archive_relpath(rel)
        if norm is None:
            raise CliError(f"Unsafe path in bundle directory: '{rel}'")
        entries[norm] = item.read_bytes()
    return _strip_single_top_dir(entries)


def discover_default_bundle(platform: str) -> Dict[str, bytes]:
    """Auto-discover a built bundle or repo build tree when --bundle is omitted."""
    repo_root = Path(__file__).resolve().parent.parent
    entries: Dict[str, bytes] = {}

    # 1. Prefer packaged runner bundle archive if present under build*/dist/
    dist_patterns = (
        ["VISE-Runner-Bundle-*-windows-x64.zip"]
        if platform == "windows"
        else ["VISE-Linux-Runner-Bundle-*-linux-x64.tar.gz"]
    )
    for build_candidate in ("build", "build/luau-x64", "build-linux", "build-release"):
        dist_dir = repo_root / build_candidate / "dist"
        if not dist_dir.is_dir():
            continue
        for pat in dist_patterns:
            matches = sorted(dist_dir.glob(pat))
            if matches:
                archive = matches[-1]
                if archive.suffix == ".zip":
                    return load_bundle_from_zip(archive)
                return load_bundle_from_tar(archive)

    # 2. Otherwise assemble from build tree + repo profiles/
    if platform == "windows":
        search_roots = [
            repo_root / "build",
            repo_root / "build" / "luau-x64",
            repo_root / "build-release",
        ]
        for bdir in search_roots:
            for cfg in ("Release", "Debug"):
                core_dll = bdir / "core" / cfg / "vise_core.dll"
                if not core_dll.is_file():
                    continue
                entries["vise_core.dll"] = core_dll.read_bytes()
                proxy_dll = bdir / "adapters" / "xinput1_4" / cfg / "xinput1_4.dll"
                if proxy_dll.is_file():
                    entries["xinput1_4.dll"] = proxy_dll.read_bytes()
                for plugin_rel, sub in (
                    ("plugins/vise-menu.asi", Path("plugins/vise-menu") / cfg / "vise-menu.asi"),
                    ("plugins/vise-luau.asi", Path("plugins/luau") / cfg / "vise-luau.asi"),
                    ("plugins/hello.asi", Path("plugins/hello-asi") / cfg / "hello.asi"),
                ):
                    p = bdir / sub
                    if p.is_file():
                        entries[plugin_rel] = p.read_bytes()
                break
            if "vise_core.dll" in entries:
                break
    else:
        for bdir in (repo_root / "build-linux", repo_root / "build"):
            core_so = bdir / "adapters" / "linux_preload" / "libvise_core.so"
            if not core_so.is_file():
                continue
            entries["libvise_core.so"] = core_so.read_bytes()
            luau_so = bdir / "plugins" / "luau" / "libvise-luau.so"
            if luau_so.is_file():
                entries["plugins/libvise-luau.so"] = luau_so.read_bytes()
            for cand in (
                bdir / "plugins" / "hello-asi" / "hello.so",
                bdir / "plugins" / "hello-asi" / "libhello.so",
            ):
                if cand.is_file():
                    entries["plugins/hello.so"] = cand.read_bytes()
                    break
            break

    # Always pull profiles from repo if present
    profiles_dir = repo_root / "profiles"
    if profiles_dir.is_dir():
        for prof_name in ("1.0.2.1.json", "natives.1.0.2.1.json"):
            p = profiles_dir / prof_name
            if p.is_file():
                entries[f"profiles/{prof_name}"] = p.read_bytes()

    if not entries:
        raise CliError(
            "No --bundle provided and no local VISE build or runner bundle archive was found. "
            "Pass --bundle <dir_or_zip_or_tar.gz>."
        )
    return entries


def load_bundle_entries(bundle_arg: Optional[str], platform_hint: str) -> Dict[str, bytes]:
    if not bundle_arg:
        return discover_default_bundle(platform_hint)

    bundle_path = Path(bundle_arg)
    if not bundle_path.exists():
        raise CliError(f"Bundle path does not exist: '{bundle_path}'")
    if bundle_path.is_dir():
        return load_bundle_from_dir(bundle_path)
    low_name = bundle_path.name.lower()
    if low_name.endswith(".zip"):
        return load_bundle_from_zip(bundle_path)
    if low_name.endswith((".tar.gz", ".tgz", ".tar", ".tar.xz", ".tar.bz2")):
        return load_bundle_from_tar(bundle_path)
    raise CliError(
        f"Unsupported bundle format '{bundle_path}'. Expected a directory, .zip, or .tar.gz archive."
    )


def _is_installable_vise_file(rel: str, platform: str) -> bool:
    """Strict allowlist of VISE runtime files so install NEVER touches user save files or runner binaries."""
    low = rel.lower()
    if low == "vise.ini":
        return True
    if platform == "windows":
        if low in ("vise_core.dll", "xinput1_4.dll"):
            return True
        if low.startswith("plugins/") and rel.count("/") == 1 and low.endswith(".asi"):
            return True
    else:
        if rel == "libvise_core.so":
            return True
        if rel.startswith("plugins/") and rel.count("/") == 1 and rel.endswith(".so"):
            return True

    if low.startswith("profiles/") and rel.count("/") == 1 and low.endswith(".json"):
        return True
    if low.startswith("scripts/") and low.endswith(".luau") and "/.disabled/" not in low:
        return True
    return False


def cmd_install(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    if target_dir.exists() and not target_dir.is_dir():
        raise CliError(f"Target path exists and is not a directory: '{target_dir}'")

    raw_entries = load_bundle_entries(args.bundle, detect_platform(args.platform, target_dir))
    platform = detect_platform(args.platform, target_dir, raw_entries.keys())

    # Filter bundle strictly through VISE allowlist (never touch saves or unrelated files)
    selected: Dict[str, bytes] = {}
    skipped_unrecognized: List[str] = []
    for rel, payload in sorted(raw_entries.items()):
        if _is_installable_vise_file(rel, platform):
            selected[rel] = payload
        else:
            skipped_unrecognized.append(rel)

    core_name = "vise_core.dll" if platform == "windows" else "libvise_core.so"
    if core_name not in selected:
        raise CliError(
            f"Bundle does not contain required {platform} core runtime '{core_name}'. "
            f"Check --platform ({platform}) or --bundle."
        )

    # Validate binary headers on core and plugins before writing anything
    for rel, payload in selected.items():
        low = rel.lower()
        if platform == "windows" and (low in ("vise_core.dll", "xinput1_4.dll") or low.endswith(".asi")):
            binfo = inspect_pe64_bytes(payload)
            if not binfo.valid:
                raise CliError(f"Bundle binary '{rel}' failed PE64 validation: {binfo.error}")
        elif platform == "linux" and (rel == "libvise_core.so" or rel.endswith(".so")):
            binfo = inspect_elf64_bytes(payload)
            if not binfo.valid:
                raise CliError(f"Bundle binary '{rel}' failed ELF64 validation: {binfo.error}")

    # Prepare vise.ini with safe enable_overlay=false default (case-insensitive)
    ini_dest = target_dir / "vise.ini"
    bundle_ini_bytes: Optional[bytes] = None
    for ini_key in [k for k in list(selected) if k.lower() == "vise.ini"]:
        raw_ini = selected.pop(ini_key)
        if ini_key == "vise.ini" or bundle_ini_bytes is None:
            bundle_ini_bytes = raw_ini
    safe_ini_bytes = enforce_safe_default_vise_ini(bundle_ini_bytes)

    actions: List[Dict[str, str]] = []
    if not target_dir.exists():
        actions.append({"action": "mkdir", "path": "."})

    # Respect existing vise.ini unless --force-config
    if ini_dest.is_file() and not args.force_config:
        actions.append(
            {
                "action": "keep",
                "path": "vise.ini",
                "detail": "existing vise.ini preserved (use --force-config to overwrite)",
            }
        )
    else:
        act = "update" if ini_dest.is_file() else "create"
        actions.append(
            {
                "action": act,
                "path": "vise.ini",
                "detail": "enable_overlay=false default enforced",
            }
        )
        selected["vise.ini"] = safe_ini_bytes

    # Guard pre-existing non-VISE xinput1_4.dll on fresh Windows installs
    backup_xinput = False
    if platform == "windows" and "xinput1_4.dll" in selected:
        dest_xinput = target_dir / "xinput1_4.dll"
        has_vise_markers = (
            (target_dir / "vise_core.dll").is_file()
            or (target_dir / MANIFEST_FILE_NAME).is_file()
            or (target_dir / ".vise-stage-manifest.json").is_file()
        )
        if dest_xinput.is_file() and not has_vise_markers:
            if sha256_file(dest_xinput) != sha256_bytes(selected["xinput1_4.dll"]):
                backup_xinput = True
                actions.append(
                    {
                        "action": "backup",
                        "path": "xinput1_4.dll",
                        "detail": "pre-existing non-VISE xinput1_4.dll -> xinput1_4.dll.pre-vise.bak",
                    }
                )

    for rel, payload in sorted(selected.items()):
        if rel == "vise.ini":
            continue
        dest = target_dir / rel
        if dest.is_file():
            if sha256_file(dest) == sha256_bytes(payload):
                actions.append({"action": "unchanged", "path": rel, "detail": "already up to date"})
            else:
                actions.append({"action": "update", "path": rel, "detail": f"{len(payload)} bytes"})
        else:
            actions.append({"action": "create", "path": rel, "detail": f"{len(payload)} bytes"})

    if not args.dry_run:
        target_dir.mkdir(parents=True, exist_ok=True)
        if backup_xinput:
            bak_path = target_dir / "xinput1_4.dll.pre-vise.bak"
            if not bak_path.exists():
                shutil.copy2(target_dir / "xinput1_4.dll", bak_path)

        manifest_files: List[Dict[str, str]] = []
        for rel, payload in sorted(selected.items()):
            dest = ensure_within_dir(target_dir, target_dir / rel)
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(payload)
            if platform == "linux" and (rel == "libvise_core.so" or rel.endswith(".so")):
                try:
                    os.chmod(dest, 0o755)
                except OSError:
                    pass
            manifest_files.append({"path": rel, "sha256": sha256_bytes(payload)})

        # Ensure standard VISE subdirectories exist
        for sub in ("plugins", "profiles", "scripts"):
            (target_dir / sub).mkdir(parents=True, exist_ok=True)

        manifest = {
            "schema": MANIFEST_SCHEMA,
            "platform": platform,
            "files": manifest_files,
        }
        (target_dir / MANIFEST_FILE_NAME).write_text(
            json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
        )

    result = {
        "schema": "vise.install.v1",
        "target": str(target_dir),
        "platform": platform,
        "dry_run": bool(args.dry_run),
        "actions": actions,
        "skipped_non_runtime_entries": skipped_unrecognized,
    }

    if args.json:
        print(json.dumps(result, indent=2))
    else:
        prefix = "[dry-run] " if args.dry_run else ""
        print(f"{prefix}VISE install ({platform}) -> {target_dir}")
        for act in actions:
            tag = act["action"].upper().ljust(9)
            detail = f" ({act['detail']})" if act.get("detail") else ""
            print(f"  [{tag}] {act['path']}{detail}")
        if args.dry_run:
            print("Dry run complete: no files were modified.")
        else:
            print("Install complete. Run 'vise-manage doctor --target ...' to verify.")
            if platform == "linux":
                print(
                    f"Linux launch hint: LD_PRELOAD={target_dir / 'libvise_core.so'} ./xmem ..."
                )
    return 0


# ---------------------------------------------------------------------------
# Doctor Subcommand
# ---------------------------------------------------------------------------


def _validate_profile_json(path: Path) -> Tuple[bool, Dict[str, Any], Optional[str]]:
    if not path.is_file():
        return False, {}, f"Missing build profile '{path.name}'."
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return False, {}, f"Failed to parse '{path.name}': {exc}"

    if not isinstance(data, dict):
        return False, {}, f"'{path.name}' root must be a JSON object."
    if data.get("schema") != "vise.profile.v1":
        return (
            False,
            data,
            f"'{path.name}' has unexpected schema '{data.get('schema')}' (expected 'vise.profile.v1').",
        )
    missing = [k for k in ("build", "executable", "pe_image_size", "coff_timestamp") if k not in data]
    if missing:
        return False, data, f"'{path.name}' missing required key(s): {', '.join(missing)}."
    hook = (data.get("hooks") or {}).get("script_tick")
    if not isinstance(hook, dict) or not hook.get("rva") or not hook.get("prologue"):
        return False, data, f"'{path.name}' missing valid hooks.script_tick descriptor."
    return True, data, None


def _validate_natives_json(path: Path) -> Tuple[bool, Dict[str, Any], Optional[str]]:
    if not path.is_file():
        return False, {}, f"Missing native catalog '{path.name}'."
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return False, {}, f"Failed to parse '{path.name}': {exc}"

    if not isinstance(data, dict):
        return False, {}, f"'{path.name}' root must be a JSON object."
    if data.get("schema") != "vise.native_map.v1":
        return (
            False,
            {},
            f"'{path.name}' has unexpected schema '{data.get('schema')}' (expected 'vise.native_map.v1').",
        )
    natives = data.get("natives")
    if not isinstance(natives, list) or len(natives) == 0:
        return False, {}, f"'{path.name}' has empty or invalid 'natives' array."

    malformed = 0
    for entry in natives:
        if (
            not isinstance(entry, dict)
            or not isinstance(entry.get("hash"), str)
            or not isinstance(entry.get("name"), str)
            or not isinstance(entry.get("rva"), str)
        ):
            malformed += 1
    if malformed > 0:
        return False, {"count": len(natives)}, f"'{path.name}' has {malformed} malformed native entry/entries."

    summary = {
        "schema": data.get("schema"),
        "build": data.get("build"),
        "count": len(natives),
    }
    return True, summary, None


def _scan_plugins(plugins_dir: Path) -> List[Dict[str, Any]]:
    results: List[Dict[str, Any]] = []
    pairs = [(plugins_dir, "enabled"), (plugins_dir / ".disabled", "disabled")]
    for directory, state in pairs:
        if not directory.is_dir():
            continue
        for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
            if not entry.is_file():
                continue
            ext = entry.suffix.lower()
            if ext not in (".asi", ".so"):
                continue
            binfo = inspect_binary_file(entry)
            results.append(
                {
                    "name": entry.name,
                    "state": state,
                    "path": str(entry),
                    "size_bytes": entry.stat().st_size,
                    "format": binfo.format,
                    "arch": binfo.arch,
                    "valid_binary": binfo.valid,
                    "binary_error": binfo.error,
                    "exports_vise_plugin_init": binfo.exports_vise_plugin_init,
                    "exports_vise_plugin_shutdown": binfo.exports_vise_plugin_shutdown,
                    "exports_vise_luau_watch": binfo.exports_vise_luau_watch,
                }
            )
    return results


def _scan_scripts(scripts_dir: Path) -> List[Dict[str, Any]]:
    results: List[Dict[str, Any]] = []
    pairs = [(scripts_dir, "enabled"), (scripts_dir / ".disabled", "disabled")]
    for directory, state in pairs:
        if not directory.is_dir():
            continue
        for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
            if not entry.is_file() or entry.suffix.lower() != ".luau":
                continue
            size = entry.stat().st_size
            results.append(
                {
                    "name": entry.name,
                    "state": state,
                    "path": str(entry),
                    "size_bytes": size,
                    "over_size_limit": size > LUAU_MAX_SCRIPT_BYTES,
                }
            )
    return results


def cmd_doctor(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    if not target_dir.is_dir():
        raise CliError(f"Target runner directory does not exist: '{target_dir}'")

    platform = detect_platform(args.platform, target_dir)
    checks: List[Dict[str, Any]] = []

    def add_check(check_id: str, status: str, message: str, fix: Optional[str] = None) -> None:
        item: Dict[str, Any] = {"id": check_id, "status": status, "message": message}
        if fix:
            item["fix"] = fix
        checks.append(item)

    # 1. Core runtime binaries
    runtime_binaries: Dict[str, Any] = {}
    if platform == "windows":
        proxy_path = target_dir / "xinput1_4.dll"
        if proxy_path.is_file():
            pinfo = inspect_binary_file(proxy_path)
            runtime_binaries["xinput1_4.dll"] = {
                "exists": True,
                "format": pinfo.format,
                "valid": pinfo.valid,
                "error": pinfo.error,
            }
            if pinfo.valid and pinfo.format == "PE64":
                add_check("core.xinput_proxy", "ok", "xinput1_4.dll present (valid PE64 x86_64)")
            else:
                add_check(
                    "core.xinput_proxy",
                    "error",
                    f"xinput1_4.dll invalid: {pinfo.error or pinfo.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install'.",
                )
        else:
            runtime_binaries["xinput1_4.dll"] = {"exists": False}
            add_check(
                "core.xinput_proxy",
                "error",
                "Missing xinput1_4.dll proxy loader",
                "Install VISE Windows runner bundle via 'vise-manage install --target <runner_dir>'.",
            )

        core_path = target_dir / "vise_core.dll"
        if core_path.is_file():
            cinfo = inspect_binary_file(core_path)
            runtime_binaries["vise_core.dll"] = {
                "exists": True,
                "format": cinfo.format,
                "valid": cinfo.valid,
                "exports_bootstrap": cinfo.exports_vise_core_bootstrap,
                "error": cinfo.error,
            }
            if cinfo.valid and cinfo.format == "PE64" and cinfo.exports_vise_core_bootstrap:
                add_check(
                    "core.runtime",
                    "ok",
                    "vise_core.dll present (valid PE64 x86_64, exports vise_core_bootstrap)",
                )
            elif cinfo.valid and cinfo.format == "PE64":
                add_check(
                    "core.runtime",
                    "warn",
                    "vise_core.dll is valid PE64 but missing vise_core_bootstrap export",
                    "Reinstall vise_core.dll from an official VISE build.",
                )
            else:
                add_check(
                    "core.runtime",
                    "error",
                    f"vise_core.dll invalid: {cinfo.error or cinfo.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install'.",
                )
        else:
            runtime_binaries["vise_core.dll"] = {"exists": False}
            add_check(
                "core.runtime",
                "error",
                "Missing vise_core.dll core runtime",
                "Install VISE Windows runner bundle via 'vise-manage install --target <runner_dir>'.",
            )
    else:
        core_path = target_dir / "libvise_core.so"
        if core_path.is_file():
            cinfo = inspect_binary_file(core_path)
            runtime_binaries["libvise_core.so"] = {
                "exists": True,
                "format": cinfo.format,
                "valid": cinfo.valid,
                "exports_bootstrap": cinfo.exports_vise_core_bootstrap,
                "error": cinfo.error,
            }
            if cinfo.valid and cinfo.format == "ELF64":
                add_check(
                    "core.runtime",
                    "ok",
                    "libvise_core.so present (valid ELF64 x86_64 shared object)",
                )
            else:
                add_check(
                    "core.runtime",
                    "error",
                    f"libvise_core.so invalid: {cinfo.error or cinfo.format}",
                    "Reinstall VISE Linux runner bundle via 'vise-manage install --platform linux'.",
                )
        else:
            runtime_binaries["libvise_core.so"] = {"exists": False}
            add_check(
                "core.runtime",
                "error",
                "Missing libvise_core.so Linux LD_PRELOAD runtime",
                "Install VISE Linux runner bundle via 'vise-manage install --platform linux --target <runner_dir>'.",
            )

    # 2. vise.ini
    ini_path = target_dir / "vise.ini"
    cfg_result = load_vise_ini(ini_path)
    if not cfg_result.file_found:
        add_check(
            "config.vise_ini",
            "ok",
            "vise.ini not present (runtime will use built-in defaults; enable_overlay=false)",
        )
    elif cfg_result.ok:
        add_check(
            "config.vise_ini",
            "ok",
            (
                f"vise.ini valid (tick_hz={cfg_result.config['tick_hz']}, "
                f"log_level={cfg_result.config['log_level']}, "
                f"enable_luau_watch={str(cfg_result.config['enable_luau_watch']).lower()}, "
                f"enable_overlay={str(cfg_result.config['enable_overlay']).lower()})"
            ),
        )
        if cfg_result.config["enable_overlay"]:
            add_check(
                "config.overlay_opt_in",
                "warn",
                "enable_overlay=true is enabled in vise.ini (opt-in DX12 overlay)",
                "Set enable_overlay = false if you only use vise-menu.asi or hit DX12 swapchain issues.",
            )
    else:
        for err in cfg_result.errors:
            add_check(
                "config.vise_ini",
                "error",
                f"vise.ini error: {err}",
                "Fix the invalid line in vise.ini or run 'vise-manage install --force-config'.",
            )

    cfg = cfg_result.config
    profiles_dir = target_dir / cfg["profiles_dir"]
    plugins_dir = target_dir / cfg["plugins_dir"]
    scripts_dir = target_dir / cfg["scripts_dir"]

    # 3. Profiles integrity
    profile_path = profiles_dir / "1.0.2.1.json"
    natives_path = profiles_dir / "natives.1.0.2.1.json"
    prof_ok, prof_data, prof_err = _validate_profile_json(profile_path)
    nat_ok, nat_data, nat_err = _validate_natives_json(natives_path)

    if prof_ok:
        hook_rva = prof_data["hooks"]["script_tick"]["rva"]
        add_check(
            "profiles.build",
            "ok",
            f"profiles/1.0.2.1.json valid (exe={prof_data['executable']}, script_tick={hook_rva})",
        )
    else:
        add_check(
            "profiles.build",
            "error",
            prof_err or "Invalid profiles/1.0.2.1.json",
            "Reinstall profiles/1.0.2.1.json via 'vise-manage install'.",
        )

    if nat_ok:
        nat_count = nat_data["count"]
        add_check(
            "profiles.natives",
            "ok",
            f"profiles/natives.1.0.2.1.json valid ({nat_count:,} native entries)",
        )
        if nat_count < 1000:
            add_check(
                "profiles.natives_count",
                "warn",
                f"profiles/natives.1.0.2.1.json contains only {nat_count} entries (expected ~6,829)",
                "Update profiles/natives.1.0.2.1.json from the latest VISE release.",
            )
    else:
        add_check(
            "profiles.natives",
            "error",
            nat_err or "Invalid profiles/natives.1.0.2.1.json",
            "Reinstall profiles/natives.1.0.2.1.json via 'vise-manage install'.",
        )

    # 4. Plugins inventory & PE64/ELF64 + vise_plugin_init checks
    plugins = _scan_plugins(plugins_dir)
    expected_format = "PE64" if platform == "windows" else "ELF64"
    expected_ext = ".asi" if platform == "windows" else ".so"
    enabled_plugins = [p for p in plugins if p["state"] == "enabled"]
    disabled_plugins = [p for p in plugins if p["state"] == "disabled"]
    has_enabled_luau_plugin = False

    if not plugins_dir.is_dir():
        add_check(
            "plugins.dir",
            "warn",
            f"Plugins directory '{cfg['plugins_dir']}' does not exist",
            f"Create '{plugins_dir}' or run 'vise-manage install'.",
        )
    else:
        for p in enabled_plugins:
            if p["exports_vise_luau_watch"]:
                has_enabled_luau_plugin = True
            if not p["name"].lower().endswith(expected_ext):
                add_check(
                    f"plugin.{p['name']}",
                    "warn",
                    f"Plugin '{p['name']}' does not match {platform} extension '{expected_ext}'",
                    f"Disable or replace with a {platform} ({expected_ext}) build.",
                )
            elif not p["valid_binary"] or p["format"] != expected_format:
                add_check(
                    f"plugin.{p['name']}",
                    "error",
                    f"Plugin '{p['name']}' is not a valid {expected_format} binary ({p['binary_error'] or p['format']})",
                    f"Rebuild or disable with 'vise-manage plugins disable {p['name']} --target {target_dir}'.",
                )
            elif not p["exports_vise_plugin_init"]:
                add_check(
                    f"plugin.{p['name']}",
                    "error",
                    f"Plugin '{p['name']}' is valid {expected_format} but does not export 'vise_plugin_init'",
                    f"Export VISE_PLUGIN_ENTRY / vise_plugin_init or disable with 'vise-manage plugins disable {p['name']} --target {target_dir}'.",
                )
            else:
                add_check(
                    f"plugin.{p['name']}",
                    "ok",
                    f"Plugin '{p['name']}' valid ({p['format']} {p['arch']}, exports vise_plugin_init)",
                )

        if not enabled_plugins:
            add_check(
                "plugins.inventory",
                "ok",
                f"No active plugins installed ({len(disabled_plugins)} disabled)",
            )

    # 5. Luau scripts inventory
    scripts = _scan_scripts(scripts_dir)
    enabled_scripts = [s for s in scripts if s["state"] == "enabled"]
    disabled_scripts = [s for s in scripts if s["state"] == "disabled"]

    if enabled_scripts:
        add_check(
            "scripts.inventory",
            "ok",
            f"Found {len(enabled_scripts)} active Luau script(s), {len(disabled_scripts)} disabled",
        )
        if not has_enabled_luau_plugin:
            expected_luau = "vise-luau.asi" if platform == "windows" else "libvise-luau.so"
            add_check(
                "scripts.luau_plugin",
                "warn",
                f"Active Luau scripts found, but no enabled Luau plugin ({expected_luau}) exporting vise_luau_watch_directory",
                f"Install or enable {expected_luau} so scripts/*.luau will execute.",
            )
        if not cfg["enable_luau_watch"]:
            add_check(
                "scripts.luau_watch_disabled",
                "warn",
                "Active Luau scripts found, but enable_luau_watch=false in vise.ini",
                "Set enable_luau_watch = true in vise.ini to run scripts automatically.",
            )
        if len(enabled_scripts) > LUAU_MAX_SCRIPT_COUNT:
            add_check(
                "scripts.count_limit",
                "warn",
                f"{len(enabled_scripts)} active Luau scripts exceed the watcher limit of {LUAU_MAX_SCRIPT_COUNT}",
                "Disable unused scripts with 'vise-manage scripts disable <name> --target <runner_dir>'.",
            )
        for s in enabled_scripts:
            if s["over_size_limit"]:
                add_check(
                    f"script.{s['name']}",
                    "warn",
                    f"Script '{s['name']}' ({s['size_bytes']} bytes) exceeds 64 KiB watcher limit",
                    "Trim script size below 65,536 bytes or split shared code into scripts/lib/.",
                )
    else:
        add_check(
            "scripts.inventory",
            "ok",
            f"No active Luau scripts ({len(disabled_scripts)} disabled)",
        )

    if scripts_dir.is_dir():
        try:
            direct_script_entries = sum(1 for _ in scripts_dir.iterdir())
        except OSError:
            direct_script_entries = 0
        if direct_script_entries > LUAU_MAX_DIRECTORY_ENTRIES:
            add_check(
                "scripts.directory_limit",
                "warn",
                (
                    f"scripts/ contains {direct_script_entries} direct entries, exceeding "
                    f"DirectoryWatch's directory_limit of {LUAU_MAX_DIRECTORY_ENTRIES}"
                ),
                "Remove or move excess files/subdirectories out of scripts/ so DirectoryWatch can monitor all scripts.",
            )

    # 5b. Install manifest SHA-256 verification (when present)
    manifest_path = target_dir / MANIFEST_FILE_NAME
    manifest_info: Dict[str, Any] = {
        "present": manifest_path.is_file(),
        "checked": 0,
        "modified": [],
        "missing": [],
    }
    if manifest_path.is_file():
        try:
            manifest_data = json.loads(manifest_path.read_text(encoding="utf-8"))
            if not isinstance(manifest_data, dict) or not isinstance(manifest_data.get("files"), list):
                raise ValueError("missing 'files' list")
        except (OSError, json.JSONDecodeError, ValueError) as exc:
            manifest_info["error"] = str(exc)
            add_check(
                "manifest.integrity",
                "warn",
                f"{MANIFEST_FILE_NAME} is unreadable or malformed: {exc}",
                "Re-run 'vise-manage install' to regenerate the install manifest.",
            )
        else:
            missing_files: List[str] = []
            modified_files: List[str] = []
            checked_files = 0
            for entry in manifest_data["files"]:
                if not isinstance(entry, dict):
                    continue
                rel = entry.get("path")
                expected_sha = entry.get("sha256")
                if not isinstance(rel, str) or not isinstance(expected_sha, str):
                    continue
                norm_rel = normalize_archive_relpath(rel)
                if not norm_rel:
                    modified_files.append(rel)
                    continue
                checked_files += 1
                try:
                    file_path = ensure_within_dir(target_dir, target_dir / norm_rel)
                except CliError:
                    modified_files.append(rel)
                    continue
                if not file_path.is_file():
                    missing_files.append(norm_rel)
                elif sha256_file(file_path).lower() != expected_sha.lower():
                    modified_files.append(norm_rel)
            manifest_info["checked"] = checked_files
            manifest_info["missing"] = missing_files
            manifest_info["modified"] = modified_files
            if missing_files:
                add_check(
                    "manifest.missing",
                    "warn",
                    f"Install manifest reports {len(missing_files)} missing file(s): {', '.join(missing_files)}",
                    "Re-run 'vise-manage install' to restore missing files.",
                )
            if modified_files:
                add_check(
                    "manifest.modified",
                    "warn",
                    f"Install manifest reports {len(modified_files)} modified file(s): {', '.join(modified_files)}",
                    "Verify intentional edits or re-run 'vise-manage install' to restore original files.",
                )
            if not missing_files and not modified_files:
                add_check(
                    "manifest.integrity",
                    "ok",
                    f"Install manifest verified ({checked_files} file(s) match SHA-256)",
                )

    # 6. vise.log analysis
    log_info = parse_vise_log(target_dir / "vise.log")
    if not log_info["exists"]:
        add_check(
            "log.presence",
            "ok",
            "No vise.log yet (launch the runner once to capture live runtime diagnostics)",
        )
    else:
        if log_info["matched_image"]:
            mi = log_info["matched_image"]
            add_check(
                "log.matched_image",
                "ok",
                f"Matched {mi['executable']} ({mi['build']}) at base {mi['base']}",
            )
        else:
            add_check(
                "log.matched_image",
                "warn",
                "vise.log has no matched target image (runner may have stayed in WAITING_FOR_IMAGE)",
                "Verify profiles/1.0.2.1.json matches your title build and the runner mapped game_scarlett_master.exe.",
            )

        if log_info["verified_natives"] is not None:
            skipped = log_info["skipped_natives"] or 0
            add_check(
                "log.natives",
                "ok",
                f"Live natives verified: {log_info['verified_natives']} verified, {skipped} skipped",
            )

        hook_st = log_info["script_thread_hook"]
        if hook_st["status"] == "installed":
            add_check(
                "log.script_hook",
                "ok",
                f"Script-thread inline hook installed at {hook_st['address']} (rva={hook_st['rva']}, len={hook_st['patch_len']})",
            )
        elif hook_st["status"] == "skipped":
            add_check(
                "log.script_hook",
                "warn",
                f"Script-thread inline hook skipped ({hook_st['detail']})",
                "Check runner W^X/SELinux settings or conflicting hooks at 0x03DE2550.",
            )

        if log_info["plugin_load_counts"] and log_info["plugin_load_counts"]["failed"] > 0:
            failed_n = log_info["plugin_load_counts"]["failed"]
            add_check(
                "log.plugin_failures",
                "error",
                f"vise.log reports {failed_n} plugin load failure(s)",
                "Check the [ERROR] lines in vise.log and disable or rebuild failing plugins.",
            )

        for w in log_info["warnings"]:
            add_check("log.warn", "warn", f"vise.log:{w['line']}: {w['message']}", w["fix"])
        for e in log_info["errors"]:
            add_check("log.error", "error", f"vise.log:{e['line']}: {e['message']}", e["fix"])

    error_count = sum(1 for c in checks if c["status"] == "error")
    warn_count = sum(1 for c in checks if c["status"] == "warn")
    ok_count = sum(1 for c in checks if c["status"] == "ok")
    overall = "unhealthy" if error_count > 0 else ("warnings" if warn_count > 0 else "healthy")

    report = {
        "schema": "vise.doctor.v1",
        "target": str(target_dir),
        "platform": platform,
        "status": overall,
        "summary": {"ok": ok_count, "warnings": warn_count, "errors": error_count},
        "runtime_binaries": runtime_binaries,
        "config": {
            "path": str(ini_path),
            "exists": cfg_result.file_found,
            "ok": cfg_result.ok,
            "values": cfg_result.config,
            "errors": cfg_result.errors,
        },
        "profiles": {
            "dir": str(profiles_dir),
            "build_profile_ok": prof_ok,
            "build_profile": prof_data if prof_ok else None,
            "natives_catalog_ok": nat_ok,
            "natives_catalog": nat_data if nat_ok else None,
        },
        "plugins": plugins,
        "scripts": scripts,
        "manifest": manifest_info,
        "log": log_info,
        "checks": checks,
    }

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(f"VISE Doctor ({platform}) - {target_dir}")
        print(f"Status: {overall.upper()} ({ok_count} ok, {warn_count} warning(s), {error_count} error(s))")
        print()
        for chk in checks:
            tag = {"ok": "OK  ", "warn": "WARN", "error": "ERR "}[chk["status"]]
            print(f"  [{tag}] {chk['message']}")
            if chk.get("fix"):
                print(f"         Fix: {chk['fix']}")

        if log_info["exists"]:
            print()
            print("Runtime Log Summary (vise.log):")
            if log_info["matched_image"]:
                mi = log_info["matched_image"]
                print(f"  Image Base     : {mi['base']} ({mi['executable']} {mi['build']})")
            if log_info["verified_natives"] is not None:
                print(
                    f"  Verified Native: {log_info['verified_natives']} "
                    f"(skipped={log_info['skipped_natives']}, registered={log_info['total_registered_natives']})"
                )
            if log_info["loaded_plugins"]:
                print(f"  Loaded Plugins : {', '.join(log_info['loaded_plugins'])}")
            hook_st = log_info["script_thread_hook"]
            print(
                f"  Script Hook    : {hook_st['status']}"
                + (f" @ {hook_st['address']}" if hook_st.get("address") else "")
            )
            if log_info["luau_watch"]["status"] != "not_observed":
                lw = log_info["luau_watch"]
                print(f"  Luau Watch     : {lw['status']}" + (f" ({lw['path']})" if lw.get("path") else ""))

    return 1 if error_count > 0 else 0


# ---------------------------------------------------------------------------
# Plugins & Scripts Enable / Disable / List
# ---------------------------------------------------------------------------


def _resolve_managed_dirs(target_dir: Path, key: str, default_subdir: str) -> Tuple[Path, Path]:
    if not target_dir.is_dir():
        raise CliError(f"Target runner directory does not exist: '{target_dir}'")
    cfg = load_vise_ini(target_dir / "vise.ini").config
    rel = cfg.get(key, default_subdir)
    if not is_safe_relative_subdir(rel):
        rel = default_subdir
    active_dir = ensure_within_dir(target_dir, target_dir / rel)
    disabled_dir = active_dir / ".disabled"
    return active_dir, disabled_dir


def _find_item_in_dir(
    directory: Path, validated_name: str, extensions: Sequence[str], kind: str
) -> Path:
    if not directory.is_dir():
        raise CliError(f"Directory does not exist: '{directory}'")

    direct = directory / validated_name
    if direct.is_file():
        return ensure_within_dir(directory, direct)

    # Case-insensitive exact match or extension-completed match
    candidates: List[Path] = []
    lower_target = validated_name.lower()
    possible_names = {lower_target}
    if not any(lower_target.endswith(ext) for ext in extensions):
        for ext in extensions:
            possible_names.add(lower_target + ext)

    for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
        if entry.is_file() and entry.name.lower() in possible_names:
            candidates.append(entry)

    if len(candidates) == 1:
        return ensure_within_dir(directory, candidates[0])
    if len(candidates) > 1:
        names = ", ".join(c.name for c in candidates)
        raise CliError(
            f"Ambiguous {kind} name '{validated_name}': matches {names}. Specify the full filename."
        )
    raise CliError(f"{kind.capitalize()} '{validated_name}' not found in '{directory}'.")


def _toggle_item(
    src_dir: Path,
    dst_dir: Path,
    raw_name: str,
    extensions: Sequence[str],
    kind: str,
    action_label: str,
    force: bool = False,
) -> Dict[str, str]:
    safe_name = validate_single_filename(raw_name, kind)
    try:
        src_file = _find_item_in_dir(src_dir, safe_name, extensions, kind)
    except CliError as src_err:
        if not str(src_err).startswith("Ambiguous ") and dst_dir.is_dir():
            try:
                existing_dst = _find_item_in_dir(dst_dir, safe_name, extensions, kind)
            except CliError:
                existing_dst = None
            if existing_dst is not None:
                raise CliError(
                    f"{kind.capitalize()} '{existing_dst.name}' is already {action_label} ('{existing_dst}')."
                ) from None
        raise src_err
    dst_dir.mkdir(parents=True, exist_ok=True)
    dst_file = ensure_within_dir(dst_dir, dst_dir / src_file.name)

    if dst_file.exists() and not force:
        raise CliError(
            f"Destination '{dst_file}' already exists. Re-run with --force to replace it."
        )

    shutil.move(str(src_file), str(dst_file))
    return {
        "name": src_file.name,
        "action": action_label,
        "from": str(src_file),
        "to": str(dst_file),
    }


def cmd_plugins(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    plugins_dir, disabled_dir = _resolve_managed_dirs(target_dir, "plugins_dir", "plugins")

    if args.action == "list":
        items = _scan_plugins(plugins_dir)
        payload = {
            "schema": "vise.plugins.v1",
            "target": str(target_dir),
            "plugins_dir": str(plugins_dir),
            "plugins": items,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE Plugins - {plugins_dir}")
            if not items:
                print("  (no plugins found)")
            for p in items:
                state = "ENABLED " if p["state"] == "enabled" else "DISABLED"
                abi = "ABI-OK" if p["exports_vise_plugin_init"] else "NO-INIT"
                print(
                    f"  [{state}] {p['name']} ({p['format']} {p['arch']}, {abi}, {p['size_bytes']} bytes)"
                )
        return 0

    if not args.name:
        raise CliError(f"'plugins {args.action}' requires a plugin <name>.")

    if args.action == "disable":
        res = _toggle_item(
            plugins_dir,
            disabled_dir,
            args.name,
            (".asi", ".so"),
            "plugin",
            "disabled",
            force=args.force,
        )
    elif args.action == "enable":
        res = _toggle_item(
            disabled_dir,
            plugins_dir,
            args.name,
            (".asi", ".so"),
            "plugin",
            "enabled",
            force=args.force,
        )
    else:
        raise CliError(f"Unknown plugins action '{args.action}'.")

    if args.json:
        print(json.dumps(res, indent=2))
    else:
        print(f"Plugin '{res['name']}' {res['action']}: {res['to']}")
    return 0


def cmd_scripts(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    scripts_dir, disabled_dir = _resolve_managed_dirs(target_dir, "scripts_dir", "scripts")

    if args.action == "list":
        items = _scan_scripts(scripts_dir)
        payload = {
            "schema": "vise.scripts.v1",
            "target": str(target_dir),
            "scripts_dir": str(scripts_dir),
            "scripts": items,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE Luau Scripts - {scripts_dir}")
            if not items:
                print("  (no .luau scripts found)")
            for s in items:
                state = "ENABLED " if s["state"] == "enabled" else "DISABLED"
                warn = " [>64KiB]" if s["over_size_limit"] else ""
                print(f"  [{state}] {s['name']} ({s['size_bytes']} bytes){warn}")
        return 0

    if not args.name:
        raise CliError(f"'scripts {args.action}' requires a script <name>.")

    if args.action == "disable":
        res = _toggle_item(
            scripts_dir,
            disabled_dir,
            args.name,
            (".luau",),
            "script",
            "disabled",
            force=args.force,
        )
    elif args.action == "enable":
        res = _toggle_item(
            disabled_dir,
            scripts_dir,
            args.name,
            (".luau",),
            "script",
            "enabled",
            force=args.force,
        )
    else:
        raise CliError(f"Unknown scripts action '{args.action}'.")

    if args.json:
        print(json.dumps(res, indent=2))
    else:
        print(f"Script '{res['name']}' {res['action']}: {res['to']}")
    return 0


# ---------------------------------------------------------------------------
# Offline Terminal Lookup (1.0.2.1 Binary-Verified Datasets)
# ---------------------------------------------------------------------------

LOOKUP_KINDS = ("all", "native", "vehicle", "weapon", "explosion", "radio", "mod", "protagonist", "landmark")

_LOOKUP_KIND_ORDER: Dict[str, int] = {
    "native": 0,
    "vehicle": 1,
    "weapon": 2,
    "explosion": 3,
    "radio": 4,
    "mod": 5,
    "protagonist": 6,
    "landmark": 7,
}

_KNOWN_NATIVE_ABI_NOTES: Dict[str, str] = {
    "0X895CEAF912BFC7FF": "DEAD write-only queue in 1.0.2.1; use PERSCHAR swap",
    "0X91D0AAF83DCF226A": "Returns RADIANS (not degrees) in 1.0.2.1",
    "0XA7D6A859FDAD2D4A": "Returns RADIANS (not degrees) in 1.0.2.1",
    "0XA0A1CFBB9A79C349": "Always pass scriptResourceId=0 (-1 crashes on bit 30)",
}


def discover_repo_root(repo_arg: Optional[str] = None) -> Path:
    """Resolve the VISE repository root containing profiles/ and docs/re-deep/."""
    if repo_arg:
        repo_path = Path(repo_arg).resolve()
        if not repo_path.is_dir():
            raise CliError(f"Repository path does not exist or is not a directory: '{repo_path}'")
        return repo_path

    candidates = [
        Path(__file__).resolve().parent.parent,
        Path.cwd().resolve(),
    ]
    for cand in candidates:
        if (cand / "profiles" / "natives.1.0.2.1.json").is_file() or (
            cand / "docs" / "re-deep"
        ).is_dir():
            return cand
    return candidates[0]


def _normalize_hex_str(raw: str) -> str:
    s = raw.strip().lower()
    if s.startswith("0x"):
        s = s[2:]
    return s.lstrip("0") or "0"


def _parse_hex_query(query: str) -> Optional[str]:
    s = query.strip().lower()
    if s.startswith("0x"):
        body = s[2:]
        if body and all(ch in "0123456789abcdef" for ch in body):
            return body.lstrip("0") or "0"
        return None
    if len(s) in (8, 16) and all(ch in "0123456789abcdef" for ch in s):
        return s.lstrip("0") or "0"
    return None


def _compact_note(text: str, limit: int = 120) -> str:
    clean = " ".join(text.split())
    if len(clean) <= limit:
        return clean
    return clean[: limit - 3].rstrip() + "..."


def _score_lookup_candidate(
    query_low: str,
    query_hex: Optional[str],
    *,
    name: str,
    hashes: Sequence[str],
    exact_ids: Sequence[str] = (),
    primary_fields: Sequence[str] = (),
    secondary_fields: Sequence[str] = (),
) -> Optional[int]:
    """Return a match tier (0=best .. 4=broadest) or None if no match."""
    name_low = name.lower()
    short_name_low = name_low.split("::", 1)[1] if "::" in name_low else name_low

    # Tier 0: Exact match on hash, canonical/short name, or explicit numeric ID
    if query_hex is not None:
        for h in hashes:
            if h and _normalize_hex_str(h) == query_hex:
                return 0
    if query_low == name_low or query_low == short_name_low:
        return 0
    for eid in exact_ids:
        if eid and query_low == eid.lower():
            return 0
    if name_low.startswith("exp_tag_") and query_low == name_low[8:]:
        return 0
    if name_low.startswith("radio_genre_") and query_low == name_low[12:]:
        return 0
    if name_low.startswith("weapon_") and query_low == name_low[7:]:
        return 0

    # Tier 1: Prefix match on name, short name, or stripped enum prefix
    if (
        name_low.startswith(query_low)
        or short_name_low.startswith(query_low)
        or (name_low.startswith("exp_tag_") and name_low[8:].startswith(query_low))
        or (name_low.startswith("radio_genre_") and name_low[12:].startswith(query_low))
        or (name_low.startswith("weapon_") and name_low[7:].startswith(query_low))
    ):
        return 1
    for pf in primary_fields:
        if pf and pf.lower() == query_low:
            return 1

    # Tier 2: Underscore/space token match in name or primary fields
    tokens = [t for t in re.split(r"[^a-z0-9]+", name_low) if t]
    if query_low in tokens:
        return 2
    for pf in primary_fields:
        if not pf:
            continue
        p_low = pf.lower()
        if p_low.startswith(query_low) or query_low in [
            t for t in re.split(r"[^a-z0-9]+", p_low) if t
        ]:
            return 2

    # Tier 3: Substring match in name, hashes, or primary fields
    if query_low in name_low:
        return 3
    if query_hex is not None:
        for h in hashes:
            if h and query_hex in _normalize_hex_str(h):
                return 3
    for pf in primary_fields:
        if pf and query_low in pf.lower():
            return 3

    # Tier 4: Substring match in secondary metadata/notes
    for sf in secondary_fields:
        if sf and query_low in sf.lower():
            return 4

    return None


def _load_json_optional(
    path: Path,
    rel_label: str,
    loaded: List[str],
    missing: List[str],
) -> Optional[Dict[str, Any]]:
    if not path.is_file():
        missing.append(rel_label)
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise CliError(f"Failed to parse dataset '{path}': {exc}") from exc
    if not isinstance(data, dict):
        raise CliError(f"Dataset '{path}' root must be a JSON object.")
    loaded.append(rel_label)
    return data


def perform_lookup(
    query: str,
    *,
    kind: str = "all",
    limit: int = 25,
    repo_root: Optional[Path] = None,
) -> Dict[str, Any]:
    """Search VISE's offline binary-verified 1.0.2.1 datasets."""
    clean_query = query.strip()
    if not clean_query:
        raise CliError("Lookup query must not be empty.")
    if kind not in LOOKUP_KINDS:
        raise CliError(f"Invalid --kind '{kind}'. Expected one of: {', '.join(LOOKUP_KINDS)}.")
    if limit < 1:
        raise CliError("--limit must be a positive integer (>= 1).")

    root = repo_root if repo_root is not None else discover_repo_root()
    q_low = clean_query.lower()
    q_hex = _parse_hex_query(clean_query)

    datasets_loaded: List[str] = []
    datasets_missing: List[str] = []
    scored: List[Tuple[Tuple[int, int, int, str], Dict[str, Any]]] = []

    def add_match(tier: int, entry: Dict[str, Any]) -> None:
        sort_key = (
            tier,
            _LOOKUP_KIND_ORDER.get(str(entry["kind"]), 99),
            len(str(entry["name"])),
            str(entry["name"]).lower(),
        )
        scored.append((sort_key, entry))

    # 1. Natives: profiles/natives.1.0.2.1.json + docs/re-deep/discovered-unnamed-natives.json
    #    (+ optional ABI audit enrichment from docs/ragetools-pr-patches.json)
    if kind in ("all", "native"):
        natives_data = _load_json_optional(
            root / "profiles" / "natives.1.0.2.1.json",
            "profiles/natives.1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        disc_data = _load_json_optional(
            root / "docs" / "re-deep" / "discovered-unnamed-natives.json",
            "docs/re-deep/discovered-unnamed-natives.json",
            datasets_loaded,
            datasets_missing,
        )
        patches_path = root / "docs" / "ragetools-pr-patches.json"
        patches_by_hash: Dict[str, Dict[str, Any]] = {}
        if patches_path.is_file():
            try:
                pdata = json.loads(patches_path.read_text(encoding="utf-8"))
                for patch in pdata.get("patches", []):
                    ph = str(patch.get("hash", "")).strip().upper()
                    if ph:
                        patches_by_hash[ph] = patch
                datasets_loaded.append("docs/ragetools-pr-patches.json")
            except (OSError, json.JSONDecodeError):
                pass

        disc_by_hash: Dict[str, Dict[str, Any]] = {}
        if disc_data:
            for item in disc_data.get("discoveries", []):
                dh = str(item.get("hash", "")).strip().upper()
                if dh:
                    disc_by_hash[dh] = item

        seen_native_hashes: Dict[str, bool] = {}

        def evaluate_native(
            h_raw: str,
            name: str,
            rva: str,
            source: str,
            disc_item: Optional[Dict[str, Any]],
        ) -> None:
            h_upper = h_raw.upper()
            patch = patches_by_hash.get(h_upper)
            ns = name.split("::", 1)[0] if "::" in name else (
                str(disc_item.get("namespace", "")) if disc_item else ""
            )

            primary: List[str] = [ns, rva]
            secondary: List[str] = []
            notes_parts: List[str] = []

            if rva:
                notes_parts.append(f"RVA {rva}")

            if disc_item:
                prop = str(disc_item.get("proposed_name", "")).strip()
                orig = str(disc_item.get("original_handlers_name", "")).strip()
                prior = str(disc_item.get("prior_vi_name", "")).strip()
                abi_sig = str(disc_item.get("abi_sig", "")).strip()
                conf = str(disc_item.get("confidence", "")).strip()
                if prop and prop != name:
                    primary.append(prop)
                    notes_parts.append(f"proposed={prop}")
                if orig:
                    primary.append(orig)
                if prior and prior != name:
                    secondary.append(prior)
                if abi_sig:
                    notes_parts.append(f"sig={abi_sig}")
                    secondary.append(abi_sig)
                if conf:
                    notes_parts.append(f"discovered:{conf}")
                for ev in disc_item.get("evidence_strings") or []:
                    secondary.append(str(ev))

            if patch:
                vsig = str(patch.get("verified_x64_sig", "")).strip()
                sev = str(patch.get("severity", "")).strip()
                cats = [str(c) for c in (patch.get("categories") or [])]
                if vsig:
                    notes_parts.append(f"x64={vsig}")
                    secondary.append(vsig)
                if sev == "critical_crash_hazard":
                    notes_parts.append("CRASH-HAZARD")
                elif "noop_or_const_stub" in cats:
                    notes_parts.append("NOOP/STUB")
                elif "u64_width_mismatch" in cats:
                    notes_parts.append("u64-arg")
                pnote = str(patch.get("note", "")).strip()
                if pnote:
                    secondary.append(pnote)

            known_note = _KNOWN_NATIVE_ABI_NOTES.get(h_upper)
            if known_note:
                notes_parts.append(known_note)
                secondary.append(known_note)

            tier = _score_lookup_candidate(
                q_low,
                q_hex,
                name=name,
                hashes=[h_raw],
                primary_fields=primary,
                secondary_fields=secondary,
            )
            if tier is None:
                return

            entry: Dict[str, Any] = {
                "kind": "native",
                "name": name,
                "hash": h_raw,
                "id_or_class": ns or "-",
                "rva": rva,
                "abi_notes": "; ".join(notes_parts) if notes_parts else "-",
                "source": source,
            }
            if disc_item:
                entry["discovered_unnamed"] = True
                entry["confidence"] = disc_item.get("confidence")
                if disc_item.get("abi_sig"):
                    entry["abi_sig"] = disc_item["abi_sig"]
                if disc_item.get("proposed_name"):
                    entry["proposed_name"] = disc_item["proposed_name"]
                if disc_item.get("original_handlers_name"):
                    entry["original_handlers_name"] = disc_item["original_handlers_name"]
            if patch:
                if patch.get("verified_x64_sig"):
                    entry["verified_x64_sig"] = patch["verified_x64_sig"]
                if patch.get("severity"):
                    entry["abi_severity"] = patch["severity"]
                if patch.get("categories"):
                    entry["abi_categories"] = list(patch["categories"])
            add_match(tier, entry)

        if natives_data:
            for n in natives_data.get("natives", []):
                h_raw = str(n.get("hash", "")).strip()
                name = str(n.get("name", "")).strip()
                rva = str(n.get("rva", "")).strip()
                if not h_raw or not name:
                    continue
                h_upper = h_raw.upper()
                seen_native_hashes[h_upper] = True
                disc_item = disc_by_hash.get(h_upper)
                src = (
                    "profiles/natives.1.0.2.1.json+discovered-unnamed-natives.json"
                    if disc_item
                    else "profiles/natives.1.0.2.1.json"
                )
                evaluate_native(h_raw, name, rva, src, disc_item)

        if disc_data:
            for item in disc_data.get("discoveries", []):
                h_raw = str(item.get("hash", "")).strip()
                if not h_raw or h_raw.upper() in seen_native_hashes:
                    continue
                name = str(
                    item.get("proposed_name")
                    or item.get("original_handlers_name")
                    or h_raw
                ).strip()
                rva = str(item.get("rva", "")).strip()
                evaluate_native(
                    h_raw,
                    name,
                    rva,
                    "docs/re-deep/discovered-unnamed-natives.json",
                    item,
                )

    # 2. Vehicles & Landmarks: docs/re-deep/scarlett-1.0.2.1-assets.json
    if kind in ("all", "vehicle", "landmark"):
        assets_data = _load_json_optional(
            root / "docs" / "re-deep" / "scarlett-1.0.2.1-assets.json",
            "docs/re-deep/scarlett-1.0.2.1-assets.json",
            datasets_loaded,
            datasets_missing,
        )
        if assets_data:
            veh_sec = (assets_data.get("vehicles") or {}) if kind in ("all", "vehicle") else {}
            for v in veh_sec.get("catalog", []):
                model = str(v.get("model", "")).strip()
                mm3 = str(v.get("mm3_lo64", "")).strip()
                joaat = str(v.get("joaat32", "")).strip()
                disp = str(v.get("display_name", "")).strip()
                cat = str(v.get("category", "")).strip()
                gxt = str(v.get("gxt_label", "")).strip()
                verified = bool(v.get("binary_verified", False))
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=model,
                    hashes=[mm3, joaat],
                    primary_fields=[disp, cat, gxt],
                )
                if tier is not None:
                    v_tag = "binary-verified" if verified else "catalog"
                    notes = f"{disp} ({v_tag}); MM3_lo64 u64 model hash"
                    if joaat:
                        notes += f"; joaat32={joaat}"
                    add_match(
                        tier,
                        {
                            "kind": "vehicle",
                            "name": model,
                            "hash": mm3,
                            "id_or_class": cat or "-",
                            "display_name": disp,
                            "category": cat,
                            "mm3_lo64": mm3,
                            "joaat32": joaat,
                            "binary_verified": verified,
                            "abi_notes": notes,
                            "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                        },
                    )

            for v in veh_sec.get("binary_only_extra_vehicle_hashes", []):
                model = str(v.get("model", "")).strip()
                mm3 = str(v.get("mm3_lo64", "")).strip()
                vnotes = str(v.get("notes", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=model,
                    hashes=[mm3],
                    secondary_fields=[vnotes],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "vehicle",
                            "name": model,
                            "hash": mm3,
                            "id_or_class": "binary_only_extra",
                            "mm3_lo64": mm3,
                            "binary_verified": True,
                            "abi_notes": f"MM3_lo64 u64; {_compact_note(vnotes, 90)}"
                            if vnotes
                            else "MM3_lo64 u64 (binary-only extra)",
                            "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                        },
                    )

            # Landmarks included in `all` and `landmark` queries
            if kind in ("all", "landmark"):
                coords_sec = assets_data.get("leonida_map_coordinates") or {}
                for lm in coords_sec.get("binary_verified_coordinates", []):
                    lm_id = str(lm.get("id", "")).strip()
                    region = str(lm.get("region", "")).strip()
                    x = lm.get("x")
                    y = lm.get("y")
                    z = lm.get("z")
                    safe_z = lm.get("safe_teleport_z", z)
                    proof = str(lm.get("proof", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=lm_id,
                        hashes=[],
                        primary_fields=[region, str(lm.get("kind", ""))],
                        secondary_fields=[proof],
                    )
                    if tier is not None:
                        coord_str = f"({x:.1f}, {y:.1f}, {z:.1f})" if isinstance(x, (int, float)) else "-"
                        add_match(
                            tier,
                            {
                                "kind": "landmark",
                                "name": lm_id,
                                "hash": str(lm.get("rdata_rva", "-")),
                                "id_or_class": region or "leonida",
                                "coords": {"x": x, "y": y, "z": z, "safe_teleport_z": safe_z},
                                "abi_notes": f"pos={coord_str} safe_z={safe_z}",
                                "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                            },
                        )

                for anc in coords_sec.get("live_gameplay_reference_anchors", []):
                    aname = str(anc.get("name", "")).strip()
                    x = anc.get("x")
                    y = anc.get("y")
                    z = anc.get("z")
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=aname,
                        hashes=[],
                        primary_fields=["leonida", "anchor"],
                        secondary_fields=[str(anc.get("source", ""))],
                    )
                    if tier is not None:
                        coord_str = f"({x:.2f}, {y:.2f}, {z:.2f})" if isinstance(x, (int, float)) else "-"
                        add_match(
                            tier,
                            {
                                "kind": "landmark",
                                "name": aname,
                                "hash": "-",
                                "id_or_class": "live_anchor",
                                "coords": {"x": x, "y": y, "z": z},
                                "abi_notes": f"live-verified pos={coord_str}",
                                "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                            },
                        )

    # 3. Explosions, Radio Genres & Weapons: docs/re-deep/explosions-radio-weapons-1.0.2.1.json
    if kind in ("all", "explosion", "radio", "weapon"):
        erw_data = _load_json_optional(
            root / "docs" / "re-deep" / "explosions-radio-weapons-1.0.2.1.json",
            "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        if erw_data:
            if kind in ("all", "explosion"):
                exp_sec = erw_data.get("explosions") or {}
                for tag in exp_sec.get("tags", []):
                    tid = tag.get("id")
                    tname = str(tag.get("name") or f"EXP_TAG_#{tid}").strip()
                    jl = str(tag.get("joaat32_lower", "")).strip()
                    jcs = str(tag.get("joaat32_case_sensitive", "")).strip()
                    status = str(tag.get("status", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=tname,
                        hashes=[jl, jcs],
                        exact_ids=[str(tid)],
                        primary_fields=["eExplosionTag", status],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "explosion",
                                "name": tname,
                                "hash": jl or jcs or "-",
                                "id_or_class": f"id={tid}",
                                "id": tid,
                                "joaat32_lower": jl,
                                "joaat32_case_sensitive": jcs,
                                "status": status,
                                "abi_notes": (
                                    f"eExplosionTag={tid} ({status}); "
                                    "FIRE::ADD_EXPLOSION takes 7-cell packed Vec3"
                                ),
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

            if kind in ("all", "radio"):
                radio_sec = erw_data.get("radio") or {}
                genre_enum = radio_sec.get("radio_genre_enum") or {}
                for g in genre_enum.get("entries", []):
                    idx = g.get("index")
                    gname = str(g.get("name") or f"RadioGenre_{idx}").strip()
                    jl = str(g.get("joaat32_lower", "")).strip()
                    jcs = str(g.get("joaat32_case_sensitive", "")).strip()
                    status = str(g.get("status", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=gname,
                        hashes=[jl, jcs],
                        exact_ids=[str(idx)],
                        primary_fields=["RadioGenre", status],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "radio",
                                "name": gname,
                                "hash": jl or jcs or "-",
                                "id_or_class": f"genre[{idx}]",
                                "index": idx,
                                "joaat32_lower": jl,
                                "joaat32_case_sensitive": jcs,
                                "status": status,
                                "abi_notes": f"RadioGenre[{idx}] ({status}); JOAAT32 u32",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for st in radio_sec.get("binary_verified_station_identifiers", []):
                    sname = str(st.get("name", "")).strip()
                    jl = str(st.get("joaat32_lower", "")).strip()
                    proof = str(st.get("proof", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=sname,
                        hashes=[jl] if ".." not in jl else [],
                        primary_fields=["radio_station"],
                        secondary_fields=[proof],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "radio",
                                "name": sname,
                                "hash": jl or "-",
                                "id_or_class": "station_id",
                                "abi_notes": f"JOAAT32 u32; {_compact_note(proof, 90)}",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

            if kind in ("all", "weapon"):
                weap_sec = erw_data.get("weapons_and_ammo") or {}
                for w in weap_sec.get("binary_verified_weapon_hashes", []):
                    wname = str(w.get("name", "")).strip()
                    jl = str(w.get("joaat32_lower", "")).strip()
                    fn_rva = str(w.get("example_fn_rva", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=wname,
                        hashes=[jl],
                        primary_fields=["weapon_hash", fn_rva],
                        secondary_fields=[str(w.get("example_disasm", ""))],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "weapon",
                                "name": wname,
                                "hash": jl,
                                "id_or_class": "weapon_hash",
                                "joaat32_lower": jl,
                                "abi_notes": f"JOAAT32 u32 weapon hash (verified @ {fn_rva})",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for wg in weap_sec.get("binary_verified_weapon_groups", []):
                    gname = str(wg.get("name", "")).strip()
                    jl = str(wg.get("joaat32_lower", "")).strip()
                    sw_idx = wg.get("switch_index_0x0049F170")
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=gname,
                        hashes=[jl],
                        primary_fields=["weapon_group"],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "weapon",
                                "name": gname,
                                "hash": jl,
                                "id_or_class": "weapon_group",
                                "joaat32_lower": jl,
                                "abi_notes": f"JOAAT32 u32 weapon group (switch_idx={sw_idx})",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for enum_name, enum_obj in (weap_sec.get("enums") or {}).items():
                    if not isinstance(enum_obj, dict):
                        continue
                    for item in enum_obj.get("entries", []):
                        ename = str(item.get("name", "")).strip()
                        val = item.get("value")
                        ehash = str(
                            item.get("joaat32_lower")
                            or item.get("joaat32_case_sensitive")
                            or ""
                        ).strip()
                        tier = _score_lookup_candidate(
                            q_low,
                            q_hex,
                            name=ename,
                            hashes=[ehash],
                            exact_ids=[str(val)] if val is not None else (),
                            primary_fields=[enum_name],
                        )
                        if tier is not None:
                            add_match(
                                tier,
                                {
                                    "kind": "weapon",
                                    "name": ename,
                                    "hash": ehash or "-",
                                    "id_or_class": f"{enum_name}={val}",
                                    "value": val,
                                    "abi_notes": f"{enum_name} value={val}",
                                    "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                                },
                            )

    # 4. Vehicle Mod Slots/Parts & Protagonist PersChar Hashes:
    #    docs/re-deep/player-swap-and-mods-1.0.2.1.json
    if kind in ("all", "mod", "protagonist"):
        pm_data = _load_json_optional(
            root / "docs" / "re-deep" / "player-swap-and-mods-1.0.2.1.json",
            "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        if pm_data:
            vm_sec = (pm_data.get("vehicle_mod_system") or {}) if kind in ("all", "mod") else {}
            for slot in vm_sec.get("binary_verified_mod_slots_and_categories", []):
                sname = str(slot.get("name", "")).strip()
                shash = str(slot.get("hash", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=sname,
                    hashes=[shash],
                    primary_fields=["mod_slot", "vehicle_mod"],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "mod",
                            "name": sname,
                            "hash": shash,
                            "id_or_class": "mod_slot",
                            "abi_notes": "Vehicle mod slot/category (JOAAT32 u32; hash-addressed Mod Shop)",
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

            for part in vm_sec.get("binary_verified_mod_parts", []):
                pname = str(part.get("name", "")).strip()
                phash = str(part.get("hash", "")).strip()
                pslot = str(part.get("slot", "")).strip()
                proofs = [str(p) for p in (part.get("proof") or [])]
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=pname,
                    hashes=[phash],
                    primary_fields=["mod_part", pslot],
                    secondary_fields=proofs,
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "mod",
                            "name": pname,
                            "hash": phash,
                            "id_or_class": f"slot:{pslot}" if pslot else "mod_part",
                            "slot": pslot,
                            "abi_notes": f"Vehicle mod shop item (slot={pslot or 'unknown'}, JOAAT32 u32)",
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

            ps_sec = pm_data.get("player_swap_and_perschar") or {}
            for prot in ps_sec.get("protagonists", []):
                pname = str(prot.get("name", "")).strip()
                short = str(prot.get("short_name", "")).strip()
                pchash = str(prot.get("perschar_hash", "")).strip()
                short_j = str(prot.get("short_name_joaat32", "")).strip()
                slot_id = str(prot.get("story_slot_id", "")).strip()
                mm3 = str(prot.get("mm3_lo64", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=pname,
                    hashes=[pchash, short_j, slot_id, mm3],
                    primary_fields=[short, "protagonist", "perschar"],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "protagonist",
                            "name": pname,
                            "hash": pchash,
                            "id_or_class": f"perschar ({slot_id})",
                            "short_name": short,
                            "perschar_hash": pchash,
                            "short_name_joaat32": short_j,
                            "story_slot_id": slot_id,
                            "mm3_lo64": mm3,
                            "abi_notes": (
                                f"MM3_lo64={mm3}; swap via _CHANGE_PLAYER_PERSCHAR_ASYNC(hash, 0)"
                            ),
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

    if not datasets_loaded:
        raise CliError(
            f"No VISE 1.0.2.1 lookup datasets found under '{root}'. "
            "Run from the VISE repository root or pass --repo <path>."
        )

    scored.sort(key=lambda pair: pair[0])
    total_matches = len(scored)
    results = [item for _, item in scored[:limit]]

    return {
        "schema": "vise.lookup.v1",
        "build": "1.0.2.1",
        "repo_root": str(root),
        "query": clean_query,
        "kind": kind,
        "limit": limit,
        "total_matches": total_matches,
        "returned": len(results),
        "datasets_loaded": datasets_loaded,
        "datasets_missing": datasets_missing,
        "results": results,
    }


def _format_lookup_table(payload: Dict[str, Any]) -> str:
    results = payload["results"]
    header = (
        f"VISE Lookup ({payload['build']}) - query='{payload['query']}' "
        f"kind={payload['kind']} ({payload['returned']} of {payload['total_matches']} match(es))"
    )
    if not results:
        return header + "\n  No matches found."

    rows: List[Tuple[str, str, str, str, str]] = []
    for item in results:
        rows.append(
            (
                str(item.get("kind", "-")),
                str(item.get("name", "-")),
                str(item.get("hash", "-")),
                str(item.get("id_or_class", "-")),
                _compact_note(str(item.get("abi_notes", "-")), 96),
            )
        )

    cols = ("KIND", "NAME", "HASH", "ID / CLASS", "ABI / NOTES")
    widths = [
        max(len(cols[i]), max(len(r[i]) for r in rows))
        for i in range(4)
    ]
    # Cap overly wide NAME / ID columns so table remains readable in terminals
    widths[1] = min(widths[1], 46)
    widths[3] = min(widths[3], 24)

    def fmt_row(vals: Tuple[str, str, str, str, str]) -> str:
        parts = []
        for idx in range(4):
            cell = vals[idx]
            if len(cell) > widths[idx]:
                cell = cell[: widths[idx] - 3] + "..."
            parts.append(cell.ljust(widths[idx]))
        parts.append(vals[4])
        return "  ".join(parts)

    lines = [
        header,
        "",
        fmt_row(cols),
        "  ".join("-" * w for w in widths) + "  " + ("-" * 11),
    ]
    for r in rows:
        lines.append(fmt_row(r))

    if payload["total_matches"] > payload["returned"]:
        lines.append(
            f"\nShowing top {payload['returned']} of {payload['total_matches']} matches "
            "(pass --limit N to show more)."
        )
    return "\n".join(lines)


def cmd_lookup(args: argparse.Namespace) -> int:
    repo_root = discover_repo_root(args.repo)
    payload = perform_lookup(
        args.query,
        kind=args.kind,
        limit=args.limit,
        repo_root=repo_root,
    )
    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        print(_format_lookup_table(payload))
    return 0


# ---------------------------------------------------------------------------
# validate Subcommand (delegates to scripts/validate-luau-scripts.py)
# ---------------------------------------------------------------------------


def cmd_validate(args: argparse.Namespace) -> int:
    scripts_root = Path(__file__).resolve().parent
    validator = scripts_root / "validate-luau-scripts.py"
    if not validator.is_file():
        msg = (
            f"Luau validator script not found: '{validator}'. "
            "Ensure scripts/validate-luau-scripts.py is present."
        )
        if args.json:
            print(json.dumps({"error": msg}, indent=2))
            return 2
        raise CliError(msg)

    cmd = [sys.executable, "-B", str(validator)]
    if args.paths:
        cmd.extend(args.paths)
    if args.repo:
        repo_root = discover_repo_root(args.repo)
        cmd.extend(["--natives", str(repo_root / "profiles" / "natives.1.0.2.1.json")])
        cmd.extend(["--patches", str(repo_root / "docs" / "ragetools-pr-patches.json")])
    if args.strict:
        cmd.append("--strict")
    if args.check:
        cmd.append("--check")
    if args.json:
        cmd.append("--json")

    proc = subprocess.run(cmd, check=False)
    return int(proc.returncode)


# ---------------------------------------------------------------------------
# new-mod Subcommand (delegates to create-vise-mod.ps1 / create-vise-mod.sh)
# ---------------------------------------------------------------------------


def cmd_new_mod(args: argparse.Namespace) -> int:
    scripts_root = Path(__file__).resolve().parent
    ps1 = scripts_root / "create-vise-mod.ps1"
    sh = scripts_root / "create-vise-mod.sh"

    if os.name == "nt":
        if not ps1.is_file():
            raise CliError(f"Mod scaffolder not found: '{ps1}'")
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            raise CliError("Neither 'pwsh' nor 'powershell' was found on PATH.")
        cmd = [
            shell,
            "-NoProfile",
            "-ExecutionPolicy",
            "Bypass",
            "-File",
            str(ps1),
            "-Name",
            args.name,
            "-Language",
            args.template,
            "-OutDir",
            args.out,
        ]
        if args.author:
            cmd.extend(["-Author", args.author])
        if args.vise_root:
            cmd.extend(["-ViseRoot", args.vise_root])
        if args.force:
            cmd.append("-Force")
    else:
        if not sh.is_file():
            raise CliError(f"Mod scaffolder not found: '{sh}'")
        bash = shutil.which("bash")
        if not bash:
            raise CliError("'bash' was not found on PATH.")
        cmd = [
            bash,
            str(sh),
            "--name",
            args.name,
            "--lang",
            args.template,
            "--out",
            args.out,
        ]
        if args.author:
            cmd.extend(["--author", args.author])
        if args.vise_root:
            cmd.extend(["--vise-root", args.vise_root])
        if args.force:
            cmd.append("--force")

    proc = subprocess.run(cmd, check=False)
    return int(proc.returncode)


# ---------------------------------------------------------------------------
# CLI Argument Parser
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="vise-manage",
        description="VISE One-Command Installer, Diagnostics Doctor & Mod Manager CLI.",
    )
    parser.add_argument("--version", action="version", version=f"vise-manage {CLI_VERSION}")
    sub = parser.add_subparsers(dest="command", required=True)

    # install
    p_install = sub.add_parser(
        "install",
        help="Install or update VISE runtime, profiles, plugins, and config into a runner directory.",
    )
    p_install.add_argument("--target", required=True, help="Target runner directory (e.g. ReVIctory or xmem dir).")
    p_install.add_argument(
        "--bundle",
        default=None,
        help="Path to VISE runner bundle directory, .zip, or .tar.gz (auto-discovered if omitted).",
    )
    p_install.add_argument(
        "--platform",
        choices=("auto", "windows", "linux"),
        default="auto",
        help="Target platform (default: auto).",
    )
    p_install.add_argument(
        "--dry-run",
        action="store_true",
        help="Preview planned file operations without modifying the filesystem.",
    )
    p_install.add_argument(
        "--force-config",
        action="store_true",
        help="Overwrite existing vise.ini (still enforces safe enable_overlay=false default).",
    )
    p_install.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_install.set_defaults(func=cmd_install)

    # doctor
    p_doctor = sub.add_parser(
        "doctor",
        help="Run comprehensive health checks on a VISE runner installation and vise.log.",
    )
    p_doctor.add_argument("--target", required=True, help="Target runner directory to inspect.")
    p_doctor.add_argument(
        "--platform",
        choices=("auto", "windows", "linux"),
        default="auto",
        help="Runner platform (default: auto).",
    )
    p_doctor.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_doctor.set_defaults(func=cmd_doctor)

    # plugins
    p_plugins = sub.add_parser(
        "plugins",
        help="List, enable, or disable native VISE plugins (.asi / .so).",
    )
    p_plugins.add_argument("action", choices=("list", "enable", "disable"), help="Plugin action.")
    p_plugins.add_argument("name", nargs="?", default=None, help="Plugin filename or stem (for enable/disable).")
    p_plugins.add_argument("--target", required=True, help="Target runner directory.")
    p_plugins.add_argument("--force", action="store_true", help="Overwrite if destination already exists.")
    p_plugins.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_plugins.set_defaults(func=cmd_plugins)

    # scripts
    p_scripts = sub.add_parser(
        "scripts",
        help="List, enable, or disable Luau scripts (.luau).",
    )
    p_scripts.add_argument("action", choices=("list", "enable", "disable"), help="Script action.")
    p_scripts.add_argument("name", nargs="?", default=None, help="Script filename or stem (for enable/disable).")
    p_scripts.add_argument("--target", required=True, help="Target runner directory.")
    p_scripts.add_argument("--force", action="store_true", help="Overwrite if destination already exists.")
    p_scripts.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_scripts.set_defaults(func=cmd_scripts)

    # new-mod
    p_new = sub.add_parser(
        "new-mod",
        help="Scaffold a new C++20, C11, or Luau VISE mod project.",
    )
    p_new.add_argument("name", help="Mod display name (e.g. MyCoolMod).")
    p_new.add_argument(
        "--template",
        "--lang",
        dest="template",
        choices=("cpp", "c", "luau"),
        required=True,
        help="Mod template language.",
    )
    p_new.add_argument("--out", "--out-dir", dest="out", required=True, help="Output directory.")
    p_new.add_argument("--author", default=None, help="Author name embedded in plugin metadata.")
    p_new.add_argument("--vise-root", default=None, help="Optional path to VISE repository or SDK root.")
    p_new.add_argument("--force", action="store_true", help="Allow writing into a non-empty directory.")
    p_new.set_defaults(func=cmd_new_mod)

    # lookup
    p_lookup = sub.add_parser(
        "lookup",
        help="Instant offline search across VISE 1.0.2.1 natives, vehicles, weapons, explosions, radio, and mods.",
    )
    p_lookup.add_argument(
        "query",
        help="Search term, native name, numeric ID, or 0x... hash.",
    )
    p_lookup.add_argument(
        "--kind",
        choices=LOOKUP_KINDS,
        default="all",
        help="Filter dataset category (default: all).",
    )
    p_lookup.add_argument(
        "--limit",
        type=int,
        default=25,
        help="Maximum number of results to display (default: 25).",
    )
    p_lookup.add_argument(
        "--repo",
        default=None,
        help="Path to VISE repository root (auto-discovered if omitted).",
    )
    p_lookup.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_lookup.set_defaults(func=cmd_lookup)

    # validate
    p_validate = sub.add_parser(
        "validate",
        help="Validate .luau mod script(s) or a scripts/ folder against 1.0.2.1 native & ABI profiles.",
    )
    p_validate.add_argument(
        "paths",
        nargs="*",
        default=None,
        help="One or more .luau files or directories to validate (default: scripts/).",
    )
    p_validate.add_argument(
        "--strict",
        action="store_true",
        help="Treat warnings as validation failures (exit code 1).",
    )
    p_validate.add_argument(
        "--check",
        action="store_true",
        help="Concise CI check mode.",
    )
    p_validate.add_argument(
        "--repo",
        default=None,
        help="Optional path to VISE repository root for native & ABI profiles.",
    )
    p_validate.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_validate.set_defaults(func=cmd_validate)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except CliError as exc:
        if getattr(args, "json", False):
            print(json.dumps({"error": str(exc)}))
        else:
            print(f"Error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
