# Antivirus & Release Verification FAQ

VISE is 100% open-source (MIT) and compiled transparently on GitHub Actions. Because VISE is an unsigned game script extender that loads into a running game process, antivirus scanners occasionally flag freshly published builds. This guide explains why that happens and how to verify that every file you run is an authentic VISE release.

## Why antivirus tools flag VISE

1. **Game hooking and DLL proxy loading.** VISE loads through a standard `xinput1_4.dll` proxy into the runner process, patches in-memory script dispatch sites (`vise_core.dll`), and loads `.asi` plugins (`plugins/vise-menu.asi`, `plugins/vise-luau.asi`, etc.). That technique is how script extenders work, and heuristic / machine-learning models often score it similarly to game cheats or injectors.
2. **Unsigned open-source binaries.** Official VISE builds do not carry a paid commercial EV code-signing certificate. Every new release produces brand-new file hashes with zero prior reputation, which frequently triggers Microsoft Defender machine-learning alerts such as `Trojan:Win32/Wacatac.B!ml` or Malwarebytes generic detections until enough users have seen the build.
3. **Hardened plugin surface.** All 7 shipped Windows `.asi` plugins are verified in CI to statically import only `KERNEL32.dll`, and the core runtime makes no outbound network requests (only VISE Manager performs opt-in update checks and Mod Hub downloads).

## Verify an official release before restoring anything

Never whitelist or restore an unverified download. Always download VISE directly from the official [GitHub Releases](https://github.com/letilav0/VISE/releases) page, then verify its cryptographic signature and SHA-256 digests:

1. **Verify the Minisign Ed25519 signature** on `SHA256SUMS.txt` using `SHA256SUMS.txt.minisig` and the published VISE release public key (see [Release Signing](release-signing.md) for full details):
   ```sh
   minisign -V -p /path/to/vise-release.pub -m SHA256SUMS.txt -x SHA256SUMS.txt.minisig
   ```
   Confirm the trusted comment matches the exact release tag (`VISE release v<version>`).
2. **Verify the archive and extracted file SHA-256 hashes:**
   - **Windows PowerShell:**
     ```powershell
     Get-FileHash -Algorithm SHA256 .\VISE-Runner-Bundle-<version>-windows-x64.zip
     ```
     Compare the hex digest against `SHA256SUMS.txt`. Each extracted bundle also contains its own inner `SHA256SUMS.txt`, which `Install-VISE.cmd` and `vise-manage` check automatically before copying files.
   - **Linux / macOS / WSL:**
     ```sh
     sha256sum -c SHA256SUMS.txt
     ```
3. **Checking VirusTotal:** If you upload an official release file or look up its SHA-256 on VirusTotal, confirm the SHA-256 matches `SHA256SUMS.txt` first. A few generic/ML hits (such as `!ml`, `Heuristic`, or `Generic`) on a freshly published unsigned hook DLL are common false positives when the Minisign signature and SHA-256 match the official CI artifact.

## Why local source builds have different SHA-256 hashes

Compiling VISE from source on your own machine produces different binary bytes — and therefore a different SHA-256 hash — than the official GitHub Releases archive. Differences in MSVC/Clang minor version, Windows SDK version, timestamps, and build paths change the PE output. Only compare hashes against `SHA256SUMS.txt` for official release archives downloaded from GitHub Releases.

## Recovering quarantined files safely

If `Install-VISE.cmd` reports missing files from `SHA256SUMS.txt` after you verified the download:

1. Open **Windows Security -> Virus & threat protection -> Protection history** (or your antivirus quarantine log) to confirm which file was removed.
2. Restore the file only if the archive passed `SHA256SUMS.txt` / Minisign verification, or add a folder exclusion for your runner directory, then extract the ZIP into a fresh folder and re-run `Install-VISE.cmd`.

## Reporting a new detection

If a specific antivirus engine flags an official VISE release, please open a report on [GitHub Issues](https://github.com/letilav0/VISE/issues) with:

- Exact VISE release version (e.g. `v1.2.6`) and archive name
- Exact filename that flagged (e.g. `vise_core.dll` or `plugins/vise-menu.asi`)
- Exact SHA-256 digest from `Get-FileHash -Algorithm SHA256 <file>`
- Antivirus product name, definition version, and exact detection name (e.g. `Trojan:Win32/Wacatac.B!ml`)
- VirusTotal report URL (if available)
