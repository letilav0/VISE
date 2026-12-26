use crate::http_client;
use crate::models::{ViseError, ViseResult};
use crate::updater::{
    find_asset_checksum, validate_release_url, MAX_CHECKSUMS_BYTES, SHA256SUMS_NAME,
};
use minisign_verify::{PublicKey, Signature};
use serde_json::Value;
use std::io::Read;

const SIGNATURE_NAME: &str = "SHA256SUMS.txt.minisig";
const MAX_SIGNATURE_BYTES: u64 = 4096;
const PUBLIC_KEY: Option<&str> = option_env!("VISE_RELEASE_PUBLIC_KEY");

pub(crate) fn proof_urls(
    assets: &[Value],
    mirror: Option<&str>,
) -> ViseResult<(Option<String>, Option<String>)> {
    let lookup = |name: &str| -> ViseResult<Option<String>> {
        let mut matches = assets.iter().filter(|a| a["name"].as_str() == Some(name));
        let Some(asset) = matches.next() else {
            return Ok(None);
        };
        if matches.next().is_some() {
            return Err(ViseError::update(format!(
                "Duplicate release asset: {name}"
            )));
        }
        let url = asset["browser_download_url"]
            .as_str()
            .ok_or_else(|| ViseError::update(format!("Missing download URL for {name}")))?;
        validate_release_url(url, mirror)?;
        Ok(Some(url.to_owned()))
    };
    Ok((lookup(SHA256SUMS_NAME)?, lookup(SIGNATURE_NAME)?))
}

fn fetch(url: &str, name: &str, limit: u64) -> ViseResult<Vec<u8>> {
    validate_release_url(url, None)?;
    let response = http_client::build_client(30)?
        .get(url)
        .send()
        .and_then(reqwest::blocking::Response::error_for_status)
        .map_err(|e| ViseError::update(format!("Failed to download {name}: {e}")))?;
    let mut bytes = Vec::new();
    response.take(limit + 1).read_to_end(&mut bytes)?;
    if bytes.len() as u64 > limit {
        return Err(ViseError::update(format!("{name} exceeds {limit} bytes")));
    }
    Ok(bytes)
}

fn publisher_key(encoded: Option<&str>) -> ViseResult<PublicKey> {
    let encoded = encoded
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .ok_or_else(|| {
            ViseError::update("Updates disabled: this Manager build has no release public key.")
        })?;
    PublicKey::from_base64(encoded)
        .map_err(|_| ViseError::update("Updates disabled: invalid embedded release public key."))
}

fn verify(
    key: &PublicKey,
    version: &str,
    name: &str,
    sums: &[u8],
    signature: &[u8],
) -> ViseResult<String> {
    let invalid = || ViseError::update("Update blocked: invalid VISE publisher signature.");
    let text = std::str::from_utf8(signature).map_err(|_| invalid())?;
    let signature = Signature::decode(text).map_err(|_| invalid())?;
    key.verify(sums, &signature, false).map_err(|_| invalid())?;
    if signature.trusted_comment() != format!("VISE release v{version}") {
        return Err(ViseError::update(
            "Update blocked: signed release version mismatch.",
        ));
    }
    find_asset_checksum(name, sums)
}

pub(crate) fn verified_checksum(
    version: &str,
    name: &str,
    expected_name: &str,
    sums_url: Option<&str>,
    signature_url: Option<&str>,
) -> ViseResult<String> {
    if name != expected_name {
        return Err(ViseError::update(
            "Update blocked: unexpected release filename.",
        ));
    }
    let missing =
        |name: &str| ViseError::update(format!("Update blocked: release is missing {name}."));
    let sums_url = sums_url.ok_or_else(|| missing(SHA256SUMS_NAME))?;
    let signature_url = signature_url.ok_or_else(|| missing(SIGNATURE_NAME))?;
    let key = publisher_key(PUBLIC_KEY)?;
    let signature = fetch(signature_url, SIGNATURE_NAME, MAX_SIGNATURE_BYTES)?;
    let sums = fetch(sums_url, SHA256SUMS_NAME, MAX_CHECKSUMS_BYTES)?;
    verify(&key, version, name, &sums, &signature)
}

#[cfg(test)]
mod tests {
    use super::*;

    const KEY: &str = "RWTD8RKo+WfyWbaN023tr9KLcaz4qj2kRgg1H9ZILVwqtOrE8GoyJtxz";
    const SUMS: &[u8] = b"8b2085f74dfa9c78a23b7d573c23d27d6d0b0e50c82a9b13138b193325be3814  VISE-Manager-1.2.0-windows-x64.zip\n\
bc95db11b37aa671b84a846f6a45ef48ad5e10bb9804abcb8e632136ac36fe47  VISE-Runner-Bundle-1.2.0-windows-x64.zip\n\
036cec0301ca00ac83c1e6ca1363d6452d189700cfefe740e4f812aab9493406  VISE-Kelvaroq-1.2.0-windows-x64.zip\n";
    const SIG: &[u8] = b"untrusted comment: signature from minisign secret key\n\
RUTD8RKo+WfyWVHiPssDQ3L6IfBDKqsxjvkM7L04u3ezFdpDxm4Qribf1UdPuhg2FmknfszNPbf8mvJ0A8vrQHaf8OLZTeEDrgw=\n\
trusted comment: VISE release v1.2.0\n\
58GhgWKJbbJKHC/91Xn1m8D8/kIs95AIqcCC1Hzq2WDibT/RqV10SW7+umxMSh2Z8hV6Sk3zTq334wAzCCPQBA==\n";

    #[test]
    fn configured_build_key_is_valid() {
        if let Some(key) = PUBLIC_KEY {
            publisher_key(Some(key)).expect("Invalid VISE_RELEASE_PUBLIC_KEY at build time");
        }
    }

    #[test]
    fn authenticates_all_three_products() {
        use sha2::{Digest, Sha256};
        let key = publisher_key(Some(KEY)).unwrap();
        for product in ["Manager", "Runner-Bundle", "Kelvaroq"] {
            let name = format!("VISE-{product}-1.2.0-windows-x64.zip");
            let hash = verify(&key, "1.2.0", &name, SUMS, SIG).unwrap();
            assert_eq!(hash, hex::encode(Sha256::digest(product.as_bytes())));
        }
    }

    #[test]
    fn rejects_invalid_proof_and_relabelled_releases() {
        let key = publisher_key(Some(KEY)).unwrap();
        let name = "VISE-Manager-1.2.0-windows-x64.zip";
        let mut changed = SUMS.to_vec();
        changed[0] = b'0';
        assert!(verify(&key, "1.2.0", name, &changed, SIG).is_err());
        assert!(verify(&key, "1.2.0", name, SUMS, b"invalid").is_err());
        let mut bad_sig = SIG.to_vec();
        bad_sig[SIG.len() - 6] ^= 1;
        assert!(verify(&key, "1.2.0", name, SUMS, &bad_sig).is_err());
        assert!(verify(&key, "1.2.1", name, SUMS, SIG).is_err());
        assert!(verify(&key, "1.2.0", "other.zip", SUMS, SIG).is_err());
        assert!(publisher_key(None).is_err());
        assert!(publisher_key(Some("invalid")).is_err());
    }

    #[test]
    fn rejects_duplicate_proofs_and_off_mirror_urls() {
        let asset = serde_json::json!({
            "name": SIGNATURE_NAME,
            "browser_download_url": "https://vise.website/api/v1/releases/1/SHA256SUMS.txt.minisig",
        });
        assert!(proof_urls(&[asset.clone(), asset.clone()], None).is_err());
        assert!(proof_urls(&[asset], Some("https://mirror.example")).is_err());
    }
}
