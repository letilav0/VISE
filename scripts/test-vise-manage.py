#!/usr/bin/env python3
"""Automated unittest suite for scripts/vise-manage.py."""

from __future__ import annotations

import io
import json
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from typing import Iterable, List, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
CLI_PATH = SCRIPT_DIR / "vise-manage.py"


def build_minimal_pe64(exports: Iterable[str]) -> bytes:
    """Construct a valid minimal PE32+ (x86_64) DLL with an IMAGE_EXPORT_DIRECTORY."""
    export_names = [name.encode("ascii") for name in exports]

    dos_header = bytearray(0x80)
    dos_header[0:2] = b"MZ"
    struct.pack_into("<I", dos_header, 0x3C, 0x80)  # e_lfanew = 0x80

    # Build .edata section payload at RVA 0x2000, file offset 0x200
    edata_rva = 0x2000
    edata_raw_off = 0x200

    edata = bytearray()
    if export_names:
        num = len(export_names)
        # Layout inside .edata:
        #   0x00..0x27 : IMAGE_EXPORT_DIRECTORY (40 bytes)
        #   0x28..     : AddressOfFunctions (4 * num)
        #   ...        : AddressOfNames (4 * num)
        #   ...        : AddressOfNameOrdinals (2 * num)
        #   ...        : ASCII strings (null-terminated)
        funcs_off = 40
        names_off = funcs_off + 4 * num
        ords_off = names_off + 4 * num
        strings_off = ords_off + 2 * num

        name_rvas: List[int] = []
        string_blob = bytearray()
        dll_name_rva = edata_rva + strings_off
        string_blob.extend(b"test.dll\x00")
        for nm in export_names:
            name_rvas.append(edata_rva + strings_off + len(string_blob))
            string_blob.extend(nm + b"\x00")

        edata.extend(bytearray(40))
        struct.pack_into(
            "<IIIIIIIIII",
            edata,
            0,
            0,  # Characteristics
            0,  # TimeDateStamp
            0,  # Major/MinorVersion
            dll_name_rva,  # Name
            1,  # Base
            num,  # NumberOfFunctions
            num,  # NumberOfNames
            edata_rva + funcs_off,  # AddressOfFunctions
            edata_rva + names_off,  # AddressOfNames
            edata_rva + ords_off,  # AddressOfNameOrdinals
        )
        for i in range(num):
            edata.extend(struct.pack("<I", 0x1000 + i * 16))
        for rva in name_rvas:
            edata.extend(struct.pack("<I", rva))
        for i in range(num):
            edata.extend(struct.pack("<H", i))
        edata.extend(string_blob)

    edata_virt_size = len(edata)
    edata_raw_size = ((max(len(edata), 1) + 0x1FF) // 0x200) * 0x200
    edata_padded = bytes(edata).ljust(edata_raw_size, b"\x00")

    pe_sig = b"PE\x00\x00"
    opt_size = 240  # Standard PE32+ Optional Header size (112 + 16*8)
    coff = struct.pack(
        "<HHIIIHH",
        0x8664,  # Machine: AMD64
        1,  # NumberOfSections
        0,  # TimeDateStamp
        0,  # PointerToSymbolTable
        0,  # NumberOfSymbols
        opt_size,
        0x2022,  # Characteristics: EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DLL
    )

    opt = bytearray(opt_size)
    struct.pack_into("<H", opt, 0, 0x020B)  # PE32+ Magic
    struct.pack_into("<I", opt, 56, 0x4000)  # SizeOfImage
    struct.pack_into("<I", opt, 60, 0x200)  # SizeOfHeaders
    struct.pack_into("<I", opt, 108, 16)  # NumberOfRvaAndSizes
    if export_names:
        struct.pack_into("<II", opt, 112, edata_rva, edata_virt_size)

    sec = bytearray(40)
    sec[0:6] = b".edata"
    struct.pack_into("<IIII", sec, 8, edata_virt_size, edata_rva, edata_raw_size, edata_raw_off)
    struct.pack_into("<I", sec, 36, 0x40000040)

    headers = bytes(dos_header) + pe_sig + coff + bytes(opt) + bytes(sec)
    assert len(headers) <= edata_raw_off
    return headers.ljust(edata_raw_off, b"\x00") + edata_padded


def build_minimal_elf64(exports: Iterable[str]) -> bytes:
    """Construct a valid minimal ELF64 x86-64 shared object (ET_DYN) with SHT_DYNSYM."""
    export_names = [name.encode("ascii") for name in exports]

    # Section 0: SHT_NULL
    # Section 1: SHT_STRTAB (.dynstr)
    # Section 2: SHT_DYNSYM (.dynsym)
    dynstr = bytearray(b"\x00")
    dynsym = bytearray(24)  # STN_UNDEF null symbol

    for nm in export_names:
        name_off = len(dynstr)
        dynstr.extend(nm + b"\x00")
        st_info = (1 << 4) | 2  # STB_GLOBAL | STT_FUNC
        dynsym.extend(
            struct.pack("<IBBHQQ", name_off, st_info, 0, 1, 0x1000, 16)
        )

    dynstr_off = 64
    dynsym_off = dynstr_off + len(dynstr)
    # Align to 8 bytes
    pad_len = (8 - (dynsym_off % 8)) % 8
    dynsym_off += pad_len
    shoff = dynsym_off + len(dynsym)
    sh_pad = (8 - (shoff % 8)) % 8
    shoff += sh_pad

    ehdr = bytearray(64)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 2  # ELFCLASS64
    ehdr[5] = 1  # ELFDATA2LSB
    ehdr[6] = 1  # EV_CURRENT
    struct.pack_into("<HHI", ehdr, 16, 3, 62, 1)  # ET_DYN, EM_X86_64, EV_CURRENT
    struct.pack_into("<QQQ", ehdr, 24, 0, 0, shoff)  # e_entry, e_phoff, e_shoff
    struct.pack_into("<IHHHHHH", ehdr, 48, 0, 64, 0, 0, 64, 3, 0)  # e_shnum=3, e_shentsize=64

    sh0 = bytes(64)
    sh1 = struct.pack(
        "<IIQQQQIIQQ",
        0,  # sh_name
        3,  # SHT_STRTAB
        2,  # SHF_ALLOC
        0,
        dynstr_off,
        len(dynstr),
        0,
        0,
        1,
        0,
    )
    sh2 = struct.pack(
        "<IIQQQQIIQQ",
        0,  # sh_name
        11,  # SHT_DYNSYM
        2,  # SHF_ALLOC
        0,
        dynsym_off,
        len(dynsym),
        1,  # sh_link -> section 1 (.dynstr)
        1,  # sh_info
        8,
        24,  # sh_entsize
    )

    return bytes(ehdr) + bytes(dynstr) + (b"\x00" * pad_len) + bytes(dynsym) + (b"\x00" * sh_pad) + sh0 + sh1 + sh2


def sample_profile_bytes() -> bytes:
    return (
        json.dumps(
            {
                "schema": "vise.profile.v1",
                "build": "1.0.2.1",
                "executable": "game_scarlett_master.exe",
                "pe_image_size": 184995840,
                "coff_timestamp": "0x6AF783D4",
                "hooks": {
                    "script_tick": {
                        "rva": "0x03DE2550",
                        "prologue": "41 57 41 56",
                        "patch_len": 19,
                    }
                },
            },
            indent=2,
        )
        + "\n"
    ).encode("utf-8")


def sample_natives_bytes(count: int = 1200) -> bytes:
    natives = [
        {
            "hash": f"0x{0x1000000000000000 + i:016X}",
            "name": f"TEST::NATIVE_{i}",
            "rva": f"0x{0x04000000 + i * 16:08X}",
        }
        for i in range(count)
    ]
    return (
        json.dumps(
            {
                "schema": "vise.native_map.v1",
                "build": "1.0.2.1",
                "natives": natives,
            }
        )
        + "\n"
    ).encode("utf-8")


def run_cli(*cli_args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(CLI_PATH), *cli_args],
        capture_output=True,
        text=True,
        check=False,
    )


class ViseManageTests(unittest.TestCase):
    def _create_windows_bundle_zip(self, zip_path: Path, ini_override: str | None = None) -> None:
        prefix = "VISE-Runner-Bundle-0.1.0-windows-x64/"
        with zipfile.ZipFile(zip_path, "w") as zf:
            zf.writestr(prefix + "xinput1_4.dll", build_minimal_pe64(["XInputGetState"]))
            zf.writestr(prefix + "vise_core.dll", build_minimal_pe64(["vise_core_bootstrap"]))
            zf.writestr(
                prefix + "plugins/vise-menu.asi",
                build_minimal_pe64(["vise_plugin_init", "vise_plugin_shutdown"]),
            )
            zf.writestr(
                prefix + "plugins/vise-luau.asi",
                build_minimal_pe64(
                    ["vise_plugin_init", "vise_plugin_shutdown", "vise_luau_watch_directory"]
                ),
            )
            zf.writestr(prefix + "profiles/1.0.2.1.json", sample_profile_bytes())
            zf.writestr(prefix + "profiles/natives.1.0.2.1.json", sample_natives_bytes())
            zf.writestr(prefix + "scripts/vise_trainer.luau", b"vise.log('trainer')\n")
            if ini_override is not None:
                zf.writestr(prefix + "vise.ini", ini_override.encode("utf-8"))

    def _create_linux_bundle_tar(self, tar_path: Path) -> None:
        prefix = "VISE-Linux-Runner-Bundle-0.1.0-linux-x64/"
        files = {
            prefix + "libvise_core.so": build_minimal_elf64(["vise_core_bootstrap_utf8"]),
            prefix + "plugins/libvise-luau.so": build_minimal_elf64(
                ["vise_plugin_init", "vise_plugin_shutdown", "vise_luau_watch_directory"]
            ),
            prefix + "profiles/1.0.2.1.json": sample_profile_bytes(),
            prefix + "profiles/natives.1.0.2.1.json": sample_natives_bytes(),
            prefix + "scripts/heartbeat.luau": b"vise.log('hb')\n",
            prefix + "vise.ini": b"[vise]\ntick_hz = 60\nenable_luau_watch = true\n",
        }
        with tarfile.open(tar_path, "w:gz") as tf:
            for name, payload in files.items():
                ti = tarfile.TarInfo(name=name)
                ti.size = len(payload)
                tf.addfile(ti, io.BytesIO(payload))

    def test_install_dry_run_real_preserve_config_and_saves(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle_zip = root / "bundle.zip"
            # Intentionally put enable_overlay = true in bundle ini to verify safe default override!
            self._create_windows_bundle_zip(
                bundle_zip, ini_override="[vise]\ntick_hz = 60\nenable_overlay = true\n"
            )

            target = root / "runner"
            target.mkdir()
            # Pre-existing user save & runner files that must NEVER be touched
            save_dir = target / "data" / "7952987A"
            save_dir.mkdir(parents=True)
            save_file = save_dir / "save01.sav"
            save_payload = b"USER_SAVE_BYTES_DO_NOT_TOUCH_12345"
            save_file.write_bytes(save_payload)
            runner_cfg = target / "victory.toml"
            runner_cfg.write_text("fullscreen = false\n", encoding="utf-8")

            # 1. Dry-run must not write any files
            res = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
                "--dry-run",
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("[dry-run]", res.stdout)
            self.assertFalse((target / "vise_core.dll").exists())
            self.assertFalse((target / "vise.ini").exists())

            # 2. Real install
            res = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue((target / "xinput1_4.dll").is_file())
            self.assertTrue((target / "vise_core.dll").is_file())
            self.assertTrue((target / "plugins" / "vise-menu.asi").is_file())
            self.assertTrue((target / "plugins" / "vise-luau.asi").is_file())
            self.assertTrue((target / "profiles" / "1.0.2.1.json").is_file())
            self.assertTrue((target / "profiles" / "natives.1.0.2.1.json").is_file())
            self.assertTrue((target / "scripts" / "vise_trainer.luau").is_file())

            # Verify enable_overlay = false enforced on new install
            ini_text = (target / "vise.ini").read_text(encoding="utf-8")
            self.assertIn("enable_overlay = false", ini_text)
            self.assertNotIn("enable_overlay = true", ini_text)

            # Verify user saves & runner config untouched
            self.assertEqual(save_file.read_bytes(), save_payload)
            self.assertEqual(runner_cfg.read_text(encoding="utf-8"), "fullscreen = false\n")

            # 3. Customize vise.ini and re-run install -> must preserve vise.ini
            custom_ini = "[vise]\ntick_hz = 120\nlog_level = debug\nenable_overlay = false\n"
            (target / "vise.ini").write_text(custom_ini, encoding="utf-8")
            res2 = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
            )
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertEqual((target / "vise.ini").read_text(encoding="utf-8"), custom_ini)

            # 4. --force-config overwrites vise.ini while enforcing enable_overlay=false
            res3 = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
                "--force-config",
            )
            self.assertEqual(res3.returncode, 0, res3.stderr)
            forced_ini = (target / "vise.ini").read_text(encoding="utf-8")
            self.assertIn("tick_hz = 60", forced_ini)
            self.assertIn("enable_overlay = false", forced_ini)
            self.assertEqual(save_file.read_bytes(), save_payload)

    def test_install_linux_tar_gz_and_directory_bundle(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tar_path = root / "VISE-Linux-Runner-Bundle-0.1.0-linux-x64.tar.gz"
            self._create_linux_bundle_tar(tar_path)

            target = root / "xmem_runner"
            res = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(tar_path),
                "--platform",
                "auto",
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue((target / "libvise_core.so").is_file())
            self.assertTrue((target / "plugins" / "libvise-luau.so").is_file())
            self.assertTrue((target / "profiles" / "1.0.2.1.json").is_file())
            self.assertTrue((target / "scripts" / "heartbeat.luau").is_file())
            self.assertIn("enable_overlay = false", (target / "vise.ini").read_text(encoding="utf-8"))

            # Also verify directory bundle install
            dir_bundle = root / "dir_bundle"
            (dir_bundle / "plugins").mkdir(parents=True)
            (dir_bundle / "profiles").mkdir(parents=True)
            (dir_bundle / "libvise_core.so").write_bytes(build_minimal_elf64(["vise_core_bootstrap_utf8"]))
            (dir_bundle / "profiles" / "1.0.2.1.json").write_bytes(sample_profile_bytes())
            (dir_bundle / "profiles" / "natives.1.0.2.1.json").write_bytes(sample_natives_bytes())
            target2 = root / "xmem_runner2"
            res_dir = run_cli(
                "install",
                "--target",
                str(target2),
                "--bundle",
                str(dir_bundle),
                "--platform",
                "linux",
            )
            self.assertEqual(res_dir.returncode, 0, res_dir.stderr)
            self.assertTrue((target2 / "libvise_core.so").is_file())

    def test_install_rejects_archive_path_traversal(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            evil_zip = root / "evil.zip"
            with zipfile.ZipFile(evil_zip, "w") as zf:
                zf.writestr("../escape.dll", b"evil")
                zf.writestr("vise_core.dll", build_minimal_pe64(["vise_core_bootstrap"]))

            target = root / "runner"
            target.mkdir()
            res = run_cli("install", "--target", str(target), "--bundle", str(evil_zip))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("traversal", res.stderr.lower())
            self.assertFalse((root / "escape.dll").exists())

            evil_tar = root / "evil.tar.gz"
            with tarfile.open(evil_tar, "w:gz") as tf:
                ti = tarfile.TarInfo(name="../../escape.so")
                data = b"evil"
                ti.size = len(data)
                tf.addfile(ti, io.BytesIO(data))

            res_tar = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(evil_tar),
                "--platform",
                "linux",
            )
            self.assertNotEqual(res_tar.returncode, 0)
            self.assertIn("traversal", res_tar.stderr.lower())

    def test_doctor_healthy_windows_and_linux_json(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Windows healthy runner
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            win_dir = root / "win_runner"
            self.assertEqual(
                run_cli("install", "--target", str(win_dir), "--bundle", str(win_zip)).returncode,
                0,
            )
            (win_dir / "vise.log").write_text(
                "\n".join(
                    [
                        f"[INFO] vise_core bootstrap started; root={win_dir}",
                        "[INFO] matched target image: build='1.0.2.1' executable='game_scarlett_master.exe' base=0x00007FFB2A510000 image_size=184995840 coff_timestamp=0x6AF783D4",
                        "[INFO] live native handler verification: verified=6814, skipped=15",
                        "[INFO] live native discovery complete: named=6814, pdata_total=6805, total_registered=6814",
                        "[INFO] loaded plugin 'vise-luau.asi'",
                        "[INFO] loaded plugin 'vise-menu.asi'",
                        "[INFO] plugin directory load complete: loaded=2, failed=0",
                        f"[INFO] luau directory watch active: '{win_dir / 'scripts'}'",
                        "[INFO] script-thread inline hook installed at 0x00007FFB2E2F2550 (rva=0x03DE2550, patch_len=19)",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )

            res_win = run_cli("doctor", "--target", str(win_dir), "--json")
            self.assertEqual(res_win.returncode, 0, res_win.stdout + res_win.stderr)
            report = json.loads(res_win.stdout)
            self.assertEqual(report["schema"], "vise.doctor.v1")
            self.assertEqual(report["platform"], "windows")
            self.assertEqual(report["status"], "healthy")
            self.assertEqual(report["log"]["matched_image"]["base"], "0x00007FFB2A510000")
            self.assertEqual(report["log"]["verified_natives"], 6814)
            self.assertEqual(report["log"]["loaded_plugins"], ["vise-luau.asi", "vise-menu.asi"])
            self.assertEqual(report["log"]["script_thread_hook"]["status"], "installed")

            # Linux healthy runner
            lin_tar = root / "lin.tar.gz"
            self._create_linux_bundle_tar(lin_tar)
            lin_dir = root / "lin_runner"
            self.assertEqual(
                run_cli(
                    "install",
                    "--target",
                    str(lin_dir),
                    "--bundle",
                    str(lin_tar),
                    "--platform",
                    "linux",
                ).returncode,
                0,
            )
            (lin_dir / "vise.log").write_text(
                "\n".join(
                    [
                        f"[INFO] libvise_core.so bootstrap started; root={lin_dir}",
                        "[INFO] matched target image via /proc/self/maps: build='1.0.2.1' executable='game_scarlett_master.exe' base=0x00007F0010000000 image_size=184995840 coff_timestamp=0x6AF783D4",
                        "[INFO] live native handler verification: verified=6814, skipped=15",
                        "[INFO] loaded plugin 'libvise-luau.so'",
                        "[INFO] plugin directory load complete: loaded=1, failed=0",
                        f"[INFO] luau directory watch active: '{lin_dir / 'scripts'}'",
                        "[INFO] script-thread inline hook installed at 0x00007F0013DE2550 (rva=0x03DE2550, patch_len=19)",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            res_lin = run_cli("doctor", "--target", str(lin_dir), "--json")
            self.assertEqual(res_lin.returncode, 0, res_lin.stdout + res_lin.stderr)
            lin_report = json.loads(res_lin.stdout)
            self.assertEqual(lin_report["platform"], "linux")
            self.assertEqual(lin_report["status"], "healthy")
            self.assertEqual(lin_report["log"]["matched_image"]["base"], "0x00007F0010000000")

    def test_doctor_detects_broken_config_bad_plugin_and_log_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "broken_runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Break vise.ini
            (target / "vise.ini").write_text(
                "[vise]\ntick_hz = 999\nbogus_key = yes\nplugins_dir = ../escape\n",
                encoding="utf-8",
            )
            # Drop a plugin missing vise_plugin_init
            (target / "plugins" / "no_init.asi").write_bytes(build_minimal_pe64(["some_other_fn"]))
            # Write vise.log with warnings and errors
            (target / "vise.log").write_text(
                "\n".join(
                    [
                        "[WARN] script-thread inline hook skipped (mprotect denied)",
                        "[ERROR] failed to load plugin 'no_init.asi': missing vise_plugin_init",
                        "[INFO] plugin directory load complete: loaded=2, failed=1",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )

            res = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            self.assertEqual(report["status"], "unhealthy")
            self.assertFalse(report["config"]["ok"])
            self.assertGreaterEqual(len(report["config"]["errors"]), 3)
            self.assertEqual(report["log"]["script_thread_hook"]["status"], "skipped")
            self.assertEqual(len(report["log"]["errors"]), 1)
            self.assertTrue(report["log"]["errors"][0]["fix"])
            self.assertEqual(len(report["log"]["warnings"]), 1)
            self.assertTrue(report["log"]["warnings"][0]["fix"])

            bad_plugin = next(p for p in report["plugins"] if p["name"] == "no_init.asi")
            self.assertTrue(bad_plugin["valid_binary"])
            self.assertFalse(bad_plugin["exports_vise_plugin_init"])

    def test_plugins_and_scripts_enable_disable_list_and_json(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Disable plugin by stem
            res_dis = run_cli("plugins", "disable", "vise-menu", "--target", str(target))
            self.assertEqual(res_dis.returncode, 0, res_dis.stderr)
            self.assertFalse((target / "plugins" / "vise-menu.asi").exists())
            self.assertTrue((target / "plugins" / ".disabled" / "vise-menu.asi").is_file())

            # List plugins --json
            res_list = run_cli("plugins", "list", "--target", str(target), "--json")
            self.assertEqual(res_list.returncode, 0, res_list.stderr)
            pdata = json.loads(res_list.stdout)
            states = {p["name"]: p["state"] for p in pdata["plugins"]}
            self.assertEqual(states["vise-menu.asi"], "disabled")
            self.assertEqual(states["vise-luau.asi"], "enabled")

            # Re-enable plugin by full name
            res_en = run_cli("plugins", "enable", "vise-menu.asi", "--target", str(target))
            self.assertEqual(res_en.returncode, 0, res_en.stderr)
            self.assertTrue((target / "plugins" / "vise-menu.asi").is_file())
            self.assertFalse((target / "plugins" / ".disabled" / "vise-menu.asi").exists())

            # Disable script by stem
            res_sdis = run_cli("scripts", "disable", "vise_trainer", "--target", str(target))
            self.assertEqual(res_sdis.returncode, 0, res_sdis.stderr)
            self.assertFalse((target / "scripts" / "vise_trainer.luau").exists())
            self.assertTrue((target / "scripts" / ".disabled" / "vise_trainer.luau").is_file())

            # List scripts --json
            res_slist = run_cli("scripts", "list", "--target", str(target), "--json")
            self.assertEqual(res_slist.returncode, 0, res_slist.stderr)
            sdata = json.loads(res_slist.stdout)
            self.assertEqual(sdata["scripts"][0]["name"], "vise_trainer.luau")
            self.assertEqual(sdata["scripts"][0]["state"], "disabled")

            # Re-enable script
            res_sen = run_cli("scripts", "enable", "vise_trainer.luau", "--target", str(target))
            self.assertEqual(res_sen.returncode, 0, res_sen.stderr)
            self.assertTrue((target / "scripts" / "vise_trainer.luau").is_file())

    def test_path_traversal_rejected_on_plugins_and_scripts(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target = root / "runner"
            (target / "plugins").mkdir(parents=True)
            (target / "scripts").mkdir(parents=True)
            (target / "vise_core.dll").write_bytes(build_minimal_pe64(["vise_core_bootstrap"]))
            (target / "vise.ini").write_text("[vise]\ntick_hz = 60\n", encoding="utf-8")

            bad_names = [
                "../vise_core.dll",
                "..\\vise_core.dll",
                "../vise.ini",
                "/etc/passwd",
                "C:\\Windows\\System32\\cmd.exe",
                "sub/mod.asi",
                "sub\\mod.luau",
                "..",
                ".disabled",
                "a..b.asi",
            ]
            for bad in bad_names:
                for cmd in ("plugins", "scripts"):
                    for action in ("disable", "enable"):
                        res = run_cli(cmd, action, bad, "--target", str(target))
                        self.assertNotEqual(
                            res.returncode,
                            0,
                            f"Expected rejection for {cmd} {action} {bad!r}",
                        )

            # Ensure critical files outside plugins/scripts were never moved
            self.assertTrue((target / "vise_core.dll").is_file())
            self.assertTrue((target / "vise.ini").is_file())

    def test_doctor_corrupted_profiles_and_bad_elf64(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            lin_tar = root / "lin.tar.gz"
            self._create_linux_bundle_tar(lin_tar)
            target = root / "lin_bad"
            self.assertEqual(
                run_cli(
                    "install",
                    "--target",
                    str(target),
                    "--bundle",
                    str(lin_tar),
                    "--platform",
                    "linux",
                ).returncode,
                0,
            )

            # Corrupt 1.0.2.1.json and remove natives catalog
            (target / "profiles" / "1.0.2.1.json").write_text("{not valid json", encoding="utf-8")
            (target / "profiles" / "natives.1.0.2.1.json").unlink()
            # Add an ELF64 plugin missing vise_plugin_init and a corrupt plugin
            (target / "plugins" / "no_init.so").write_bytes(build_minimal_elf64(["other_symbol"]))
            (target / "plugins" / "corrupt.so").write_bytes(b"NOT_AN_ELF_FILE")

            res = run_cli("doctor", "--target", str(target), "--platform", "linux", "--json")
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            self.assertEqual(report["status"], "unhealthy")
            self.assertFalse(report["profiles"]["build_profile_ok"])
            self.assertFalse(report["profiles"]["natives_catalog_ok"])

            by_name = {p["name"]: p for p in report["plugins"]}
            self.assertTrue(by_name["no_init.so"]["valid_binary"])
            self.assertFalse(by_name["no_init.so"]["exports_vise_plugin_init"])
            self.assertFalse(by_name["corrupt.so"]["valid_binary"])

    def test_new_mod_delegates_to_scaffolder(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            luau_dir = Path(tmp) / "my_luau_mod"
            res = run_cli(
                "new-mod",
                "TestCliMod",
                "--template",
                "luau",
                "--out",
                str(luau_dir),
                "--author",
                "Tester",
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertTrue((luau_dir / "test_cli_mod.luau").is_file())
            self.assertTrue((luau_dir / ".luaurc").is_file())
            self.assertTrue((luau_dir / ".vscode" / "settings.json").is_file())

            cpp_dir = Path(tmp) / "my_cpp_mod"
            res_cpp = run_cli(
                "new-mod",
                "TestCppMod",
                "--template",
                "cpp",
                "--out",
                str(cpp_dir),
                "--author",
                "Tester",
            )
            self.assertEqual(res_cpp.returncode, 0, res_cpp.stdout + res_cpp.stderr)
            self.assertTrue((cpp_dir / "CMakeLists.txt").is_file())
            self.assertTrue((cpp_dir / "src" / "plugin.cpp").is_file())

    def test_lookup_natives_vehicles_explosions_mods_radio_weapons_and_json(self) -> None:
        # 1. Native by name
        res_nat = run_cli("lookup", "PLAYER::GET_PLAYER_PED", "--kind", "native", "--json")
        self.assertEqual(res_nat.returncode, 0, res_nat.stderr)
        data_nat = json.loads(res_nat.stdout)
        self.assertEqual(data_nat["schema"], "vise.lookup.v1")
        self.assertEqual(data_nat["build"], "1.0.2.1")
        self.assertGreaterEqual(data_nat["returned"], 1)
        self.assertEqual(data_nat["results"][0]["name"], "PLAYER::GET_PLAYER_PED")
        self.assertTrue(data_nat["results"][0]["hash"].startswith("0x"))
        self.assertTrue(data_nat["results"][0]["rva"].startswith("0x"))

        # 2. Native by 64-bit hex hash (canonical + discovered unnamed native)
        res_hex = run_cli("lookup", "0x5192505EB68D5FDD", "--kind", "native", "--json")
        self.assertEqual(res_hex.returncode, 0, res_hex.stderr)
        data_hex = json.loads(res_hex.stdout)
        self.assertEqual(data_hex["results"][0]["name"], "AICOVERPOINT::TASK_ENTER_COVER")

        res_disc = run_cli("lookup", "0xF03D6B0B7AB5351B", "--kind", "native", "--json")
        self.assertEqual(res_disc.returncode, 0, res_disc.stderr)
        data_disc = json.loads(res_disc.stdout)
        self.assertEqual(data_disc["results"][0]["name"], "AUDIO::_ADD_BLACKBOARD_DATA_ARRAY")
        self.assertTrue(data_disc["results"][0].get("discovered_unnamed"))

        # 3. Vehicle lookup
        res_veh = run_cli("lookup", "bmx", "--kind", "vehicle", "--json")
        self.assertEqual(res_veh.returncode, 0, res_veh.stderr)
        data_veh = json.loads(res_veh.stdout)
        self.assertEqual(data_veh["results"][0]["kind"], "vehicle")
        self.assertEqual(data_veh["results"][0]["name"], "bmx")
        self.assertEqual(data_veh["results"][0]["mm3_lo64"], "0x70D54E4D43616BCB")
        self.assertEqual(data_veh["results"][0]["category"], "bicycles")

        # 4. Explosion tags: ROCKET=38 and FLASHBANG=53
        res_rocket = run_cli("lookup", "ROCKET", "--kind", "explosion", "--json")
        self.assertEqual(res_rocket.returncode, 0, res_rocket.stderr)
        data_rocket = json.loads(res_rocket.stdout)
        rocket_entry = next(r for r in data_rocket["results"] if r["name"] == "EXP_TAG_ROCKET")
        self.assertEqual(rocket_entry["id"], 38)

        res_flash = run_cli("lookup", "FLASHBANG", "--kind", "explosion", "--json")
        self.assertEqual(res_flash.returncode, 0, res_flash.stderr)
        data_flash = json.loads(res_flash.stdout)
        flash_entry = next(r for r in data_flash["results"] if r["name"] == "EXP_TAG_FLASHBANG")
        self.assertEqual(flash_entry["id"], 53)

        # Tabular output sanity check
        res_tbl = run_cli("lookup", "rocket", "--kind", "explosion")
        self.assertEqual(res_tbl.returncode, 0, res_tbl.stderr)
        self.assertIn("EXP_TAG_ROCKET", res_tbl.stdout)
        self.assertIn("id=38", res_tbl.stdout)

        # 5. Vehicle mod shop item + protagonist PersChar hash
        res_mod = run_cli("lookup", "NITROUS_BOOST_BASIC", "--kind", "mod", "--json")
        self.assertEqual(res_mod.returncode, 0, res_mod.stderr)
        data_mod = json.loads(res_mod.stdout)
        self.assertEqual(data_mod["results"][0]["name"], "NITROUS_BOOST_BASIC")
        self.assertEqual(data_mod["results"][0]["hash"], "0x587B20F4")
        self.assertEqual(data_mod["results"][0]["slot"], "BOOST")

        res_jason = run_cli("lookup", "jason", "--kind", "mod", "--json")
        self.assertEqual(res_jason.returncode, 0, res_jason.stderr)
        data_jason = json.loads(res_jason.stdout)
        jason_entry = next(r for r in data_jason["results"] if r["name"] == "player_jason")
        self.assertEqual(jason_entry["perschar_hash"], "0x072B3FF4")

        # 6. Radio genre, weapon, and --limit cap
        res_radio = run_cli("lookup", "Radio_Genre_All", "--kind", "radio", "--json")
        self.assertEqual(res_radio.returncode, 0, res_radio.stderr)
        self.assertEqual(json.loads(res_radio.stdout)["results"][0]["index"], 0)

        res_weap = run_cli("lookup", "WEAPON_UNARMED", "--kind", "weapon", "--json")
        self.assertEqual(res_weap.returncode, 0, res_weap.stderr)
        self.assertEqual(json.loads(res_weap.stdout)["results"][0]["hash"], "0xA2719263")

        res_lim = run_cli("lookup", "a", "--kind", "vehicle", "--limit", "3", "--json")
        self.assertEqual(res_lim.returncode, 0, res_lim.stderr)
        data_lim = json.loads(res_lim.stdout)
        self.assertEqual(data_lim["returned"], 3)
        self.assertGreater(data_lim["total_matches"], 3)

    def test_validate_valid_and_invalid_luau_scripts(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            good_script = root / "good_mod.luau"
            good_script.write_text(
                "\n".join(
                    [
                        "-- Valid VISE Luau script",
                        "vise.on_tick(function(_dt: number)",
                        '    if not vise.native.available() then return end',
                        '    local _ok, _h = pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32")',
                        '    local _ok2, _p = pcall(vise.native.call, "PLAYER::GET_PLAYER_PED", "i32->h", 0)',
                        "end)",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            res_ok = run_cli("validate", str(good_script), "--strict", "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            ok_data = json.loads(res_ok.stdout)
            self.assertEqual(ok_data["schema"], "vise.luau-validator.v1")
            self.assertTrue(ok_data["passed"])
            self.assertEqual(ok_data["summary"]["errors"], 0)
            self.assertEqual(ok_data["summary"]["warnings"], 0)

            bad_script = root / "bad_mod.luau"
            bad_script.write_text(
                "\n".join(
                    [
                        "-- Invalid VISE Luau script",
                        'vise.native.call("PLAYER::FAKE_NONEXISTENT_NATIVE", "->i32")',
                        'vise.native.call("0xDEADBEEF12345678", "->i32")',
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            res_bad = run_cli("validate", str(bad_script), "--json")
            self.assertEqual(res_bad.returncode, 1, res_bad.stdout + res_bad.stderr)
            bad_data = json.loads(res_bad.stdout)
            self.assertFalse(bad_data["passed"])
            self.assertGreaterEqual(bad_data["summary"]["errors"], 2)

    def test_new_mod_luau_template_passes_strict_validation_and_wave2_refs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            luau_dir = Path(tmp) / "strict_luau_mod"
            res = run_cli(
                "new-mod",
                "StrictWaveTwoMod",
                "--template",
                "luau",
                "--out",
                str(luau_dir),
                "--author",
                "Tester",
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            luau_file = luau_dir / "strict_wave_two_mod.luau"
            self.assertTrue(luau_file.is_file())
            luau_text = luau_file.read_text(encoding="utf-8")
            for token in ("vise.events", "vise.storage", "vise.input", "vise-manage lookup"):
                self.assertIn(token, luau_text)

            val = run_cli("validate", str(luau_file), "--strict", "--json")
            self.assertEqual(val.returncode, 0, val.stdout + val.stderr)
            val_data = json.loads(val.stdout)
            self.assertTrue(val_data["passed"])
            self.assertEqual(val_data["summary"]["errors"], 0)
            self.assertEqual(val_data["summary"]["warnings"], 0)

            cpp_dir = Path(tmp) / "wave2_cpp_mod"
            res_cpp = run_cli(
                "new-mod",
                "WaveTwoCppMod",
                "--template",
                "cpp",
                "--out",
                str(cpp_dir),
                "--author",
                "Tester",
            )
            self.assertEqual(res_cpp.returncode, 0, res_cpp.stdout + res_cpp.stderr)
            cpp_text = (cpp_dir / "src" / "plugin.cpp").read_text(encoding="utf-8")
            for helper in (
                "vise::game::Protagonist",
                "vise::game::Vehicle",
                "vise::game::Fire",
                "vise::game::Audio",
                "vise::game::Object",
            ):
                self.assertIn(helper, cpp_text)


    def test_install_case_insensitive_vise_ini_cannot_bypass_safety_or_preserve(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle_zip = root / "upper_ini.zip"
            prefix = "VISE-Runner-Bundle-0.1.0-windows-x64/"
            with zipfile.ZipFile(bundle_zip, "w") as zf:
                zf.writestr(prefix + "xinput1_4.dll", build_minimal_pe64(["XInputGetState"]))
                zf.writestr(prefix + "vise_core.dll", build_minimal_pe64(["vise_core_bootstrap"]))
                zf.writestr(prefix + "profiles/1.0.2.1.json", sample_profile_bytes())
                zf.writestr(prefix + "profiles/natives.1.0.2.1.json", sample_natives_bytes())
                zf.writestr(prefix + "VISE.ini", b"[vise]\ntick_hz = 60\nenable_overlay = true\n")

            target = root / "runner"
            res = run_cli(
                "install", "--target", str(target), "--bundle", str(bundle_zip), "--platform", "windows"
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue((target / "vise.ini").is_file())
            self.assertNotIn("VISE.ini", {p.name for p in target.iterdir()})
            ini_text = (target / "vise.ini").read_text(encoding="utf-8")
            self.assertIn("enable_overlay = false", ini_text)
            self.assertNotIn("enable_overlay = true", ini_text)

            # Customize vise.ini and re-install without --force-config -> preserved
            custom_ini = "[vise]\ntick_hz = 120\nenable_overlay = false\n"
            (target / "vise.ini").write_text(custom_ini, encoding="utf-8")
            res2 = run_cli(
                "install", "--target", str(target), "--bundle", str(bundle_zip), "--platform", "windows"
            )
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertEqual((target / "vise.ini").read_text(encoding="utf-8"), custom_ini)
            self.assertNotIn("VISE.ini", {p.name for p in target.iterdir()})

            # Re-install with --force-config -> overwritten with safe default
            res3 = run_cli(
                "install",
                "--target",
                str(target),
                "--bundle",
                str(bundle_zip),
                "--platform",
                "windows",
                "--force-config",
            )
            self.assertEqual(res3.returncode, 0, res3.stderr)
            forced_ini = (target / "vise.ini").read_text(encoding="utf-8")
            self.assertIn("tick_hz = 60", forced_ini)
            self.assertIn("enable_overlay = false", forced_ini)

    def test_lookup_protagonist_and_landmark_kinds(self) -> None:
        res_prot = run_cli("lookup", "jason", "--kind", "protagonist", "--json")
        self.assertEqual(res_prot.returncode, 0, res_prot.stderr)
        data_prot = json.loads(res_prot.stdout)
        self.assertEqual(data_prot["kind"], "protagonist")
        self.assertGreaterEqual(data_prot["returned"], 1)
        self.assertTrue(all(r["kind"] == "protagonist" for r in data_prot["results"]))
        jason = next(r for r in data_prot["results"] if r["name"] == "player_jason")
        self.assertEqual(jason["perschar_hash"], "0x072B3FF4")

        res_lm = run_cli("lookup", "leonida", "--kind", "landmark", "--json")
        self.assertEqual(res_lm.returncode, 0, res_lm.stderr)
        data_lm = json.loads(res_lm.stdout)
        self.assertEqual(data_lm["kind"], "landmark")
        self.assertGreaterEqual(data_lm["returned"], 1)
        self.assertTrue(all(r["kind"] == "landmark" for r in data_lm["results"]))

    def test_json_cli_error_outputs_json_and_exits_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            missing_dir = Path(tmp) / "does_not_exist"
            res = run_cli("doctor", "--target", str(missing_dir), "--json")
            self.assertEqual(res.returncode, 2)
            self.assertEqual(res.stderr, "")
            payload = json.loads(res.stdout)
            self.assertEqual(set(payload.keys()), {"error"})
            self.assertIn("does not exist", payload["error"])

            res_lookup = run_cli("lookup", "   ", "--json")
            self.assertEqual(res_lookup.returncode, 2)
            self.assertEqual(res_lookup.stderr, "")
            lookup_err = json.loads(res_lookup.stdout)
            self.assertIn("empty", lookup_err["error"].lower())

            res_plain = run_cli("doctor", "--target", str(missing_dir))
            self.assertEqual(res_plain.returncode, 2)
            self.assertIn("Error:", res_plain.stderr)

    def test_doctor_manifest_sha256_and_scripts_directory_limit(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Clean install: manifest matches all files
            res_ok = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            rep_ok = json.loads(res_ok.stdout)
            self.assertTrue(rep_ok["manifest"]["present"])
            self.assertGreater(rep_ok["manifest"]["checked"], 0)
            self.assertEqual(rep_ok["manifest"]["modified"], [])
            self.assertEqual(rep_ok["manifest"]["missing"], [])
            self.assertTrue(
                any(c["id"] == "manifest.integrity" and c["status"] == "ok" for c in rep_ok["checks"])
            )

            # Modify one installed file, delete another, and exceed 64 entries in scripts/
            (target / "scripts" / "vise_trainer.luau").write_text("-- modified\n", encoding="utf-8")
            (target / "plugins" / "vise-menu.asi").unlink()
            for idx in range(65):
                (target / "scripts" / f"extra_{idx:02d}.txt").write_text("x", encoding="utf-8")

            res_warn = run_cli("doctor", "--target", str(target), "--json")
            self.assertEqual(res_warn.returncode, 0, res_warn.stdout + res_warn.stderr)
            rep_warn = json.loads(res_warn.stdout)
            self.assertIn("scripts/vise_trainer.luau", rep_warn["manifest"]["modified"])
            self.assertIn("plugins/vise-menu.asi", rep_warn["manifest"]["missing"])
            checks_by_id = {c["id"]: c for c in rep_warn["checks"]}
            self.assertEqual(checks_by_id["manifest.modified"]["status"], "warn")
            self.assertEqual(checks_by_id["manifest.missing"]["status"], "warn")
            self.assertEqual(checks_by_id["scripts.directory_limit"]["status"], "warn")
            self.assertIn("64", checks_by_id["scripts.directory_limit"]["message"])

    def test_toggle_item_already_enabled_and_already_disabled_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            win_zip = root / "win.zip"
            self._create_windows_bundle_zip(win_zip)
            target = root / "runner"
            self.assertEqual(
                run_cli("install", "--target", str(target), "--bundle", str(win_zip)).returncode,
                0,
            )

            # Enabling an already-enabled plugin reports already enabled
            res_pen = run_cli("plugins", "enable", "vise-menu", "--target", str(target))
            self.assertEqual(res_pen.returncode, 2)
            self.assertIn("already enabled", res_pen.stderr.lower())

            res_pen_json = run_cli("plugins", "enable", "vise-menu", "--target", str(target), "--json")
            self.assertEqual(res_pen_json.returncode, 2)
            self.assertIn("already enabled", json.loads(res_pen_json.stdout)["error"].lower())

            # Disabling twice reports already disabled on the second call
            self.assertEqual(
                run_cli("plugins", "disable", "vise-menu", "--target", str(target)).returncode, 0
            )
            res_pdis2 = run_cli("plugins", "disable", "vise-menu", "--target", str(target))
            self.assertEqual(res_pdis2.returncode, 2)
            self.assertIn("already disabled", res_pdis2.stderr.lower())

            # Same for scripts
            res_sen = run_cli("scripts", "enable", "vise_trainer", "--target", str(target))
            self.assertEqual(res_sen.returncode, 2)
            self.assertIn("already enabled", res_sen.stderr.lower())

            self.assertEqual(
                run_cli("scripts", "disable", "vise_trainer", "--target", str(target)).returncode, 0
            )
            res_sdis2 = run_cli("scripts", "disable", "vise_trainer", "--target", str(target))
            self.assertEqual(res_sdis2.returncode, 2)
            self.assertIn("already disabled", res_sdis2.stderr.lower())

if __name__ == "__main__":
    unittest.main(verbosity=2)
