# Signing VISE releases

The [release workflow](../.github/workflows/release.yml) signs the exact bytes of `SHA256SUMS.txt` with Minisign Ed25519. The signed comment is `VISE release v<version>`. Each published archive has one SHA-256 entry. Keep both `SHA256SUMS.txt` and `SHA256SUMS.txt.minisig` alongside the archives.

VISE Manager embeds one public key at compile time. It checks the signature, signed version, product, platform, filename and ZIP digest before extracting a Manager, Windows runner or Kelvaroq/Coroq update. A missing key or proof blocks installation, including forced reinstalls. Manager accepts newer versions only. A runner can be repaired at the installed version, but cannot be downgraded when the installed version is known.

## One-time publisher setup

1. On a trusted machine outside this checkout, create a dedicated Ed25519 signing pair. With [Minisign](https://jedisct1.github.io/minisign/) 2.x run `minisign -G -E -W -p vise-release.pub -s vise-release.key`. On Minisign 0.11 omit `-E`. The `-W` option produces an unencrypted secret key for unattended signing. Restrict its file permissions and keep an encrypted offline backup.
2. Set the GitHub Actions **repository variable** `VISE_RELEASE_PUBLIC_KEY` to the single Base64 line in `vise-release.pub`. Publish this public key through a trusted channel so users can verify their first download.
3. Create the GitHub **environment** `release-signing`. Restrict it to protected release tags and require a trusted reviewer. Store the complete multiline contents of `vise-release.key` as its **environment secret** `VISE_RELEASE_SECRET_KEY`. Never put the secret in source control, build variables, artifacts or logs. Review the tagged workflow and build inputs before granting [environment access](https://docs.github.com/en/actions/reference/workflows-and-actions/deployments-and-environments).
4. Keep Manager's Cargo version, lockfile, Tauri version and release tag aligned. For example, tag `v1.2.0` requires Manager to report `1.2.0`. The publish job verifies the signature against the configured public key before uploading any release assets.

## Distribution and recovery

- Distribute the first verifying Manager through a trusted channel. Older clients cannot authenticate that transition. For manual verification, use a previously trusted public key and run the following in a clean download directory. Confirm the trusted comment matches the expected tag, then check the desired archive's digest. The example assumes all five archives are present.

  ```sh
  minisign -V -p /trusted/path/vise-release.pub -m SHA256SUMS.txt -x SHA256SUMS.txt.minisig
  sha256sum -c SHA256SUMS.txt
  ```

- Mirrors must list both proof files in release metadata and serve them byte-for-byte, including line endings. A mirror cannot supply or override Manager's public key. The default upstream release source remains `letilav0/VISE`. A fork with a separate key needs releases signed by its own publisher.
- Use a new version for each release. An authentic signature alone cannot establish that a mirror is serving the newest release. For key rotation, distribute a trusted replacement Manager with the new public key before switching signers. If the private key is lost or compromised, stop releases, revoke access to the secret and distribute a replacement Manager and public key through an independent trusted channel.
- These checks cover Manager-driven software updates. They do not authenticate community mods or automatically verify manually extracted ZIPs.
