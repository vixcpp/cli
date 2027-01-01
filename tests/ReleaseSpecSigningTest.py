"""Qualify local multi-component release metadata with public test vectors."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import zipfile

if sys.version_info < (3, 11):
    raise SystemExit("Release signing tests require Python 3.11 or newer")
import tomllib


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release_tool", type=Path)
    executable = parser.parse_args().release_tool.resolve(strict=True)
    # RFC8032's published test vector; never an official release authority.
    public_key = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
    test_key = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60" + public_key
    with tempfile.TemporaryDirectory(prefix="vix release spec Ω ") as temporary:
        root = Path(temporary)
        (root / "payload.txt").write_text("versioned target SDK archive fixture\n", encoding="utf-8")
        with tarfile.open(root / "archive.tar.gz", "w:gz", format=tarfile.GNU_FORMAT) as archive:
            archive.add(root / "payload.txt", arcname="payload.txt")
        with zipfile.ZipFile(root / "archive.zip", "w", compression=zipfile.ZIP_DEFLATED) as archive:
            archive.write(root / "payload.txt", arcname="payload.txt")
        trust = root / "trust.toml"
        trust.write_text('format=1\n[[trusted-key]]\nkey-id="runtime-test"\nalgorithm="ed25519"\n'
                         'public-key="' + public_key + '"\n', encoding="utf-8")
        spec = ('version="2.4.0"\nchannel="stable"\nsequence=8\n'
                '[[artifact]]\nid="host-linux"\nhost="x86_64-linux-gnu"\n'
                'location="https://releases.invalid/host.tar.gz"\narchive="tar.gz"\nfile="archive.tar.gz"\n'
                '[[artifact]]\nid="host-windows"\nhost="x86_64-windows-msvc"\n'
                'location="https://releases.invalid/host.zip"\narchive="zip"\nfile="archive.zip"\n'
                '[[component]]\nid="wasi-sdk-p2"\nkind="target-sdk"\ntarget="wasm32-wasip2"\n'
                'location="https://releases.invalid/wasi-sdk.tar.gz"\narchive="tar.gz"\nfile="archive.tar.gz"\n'
                'install-path="target-sdks"\n')
        (root / "release-spec.toml").write_text(spec, encoding="utf-8")
        environment = dict(os.environ, VIX_RELEASE_KEY_ID="runtime-test",
                           VIX_RELEASE_SIGNING_KEY_HEX=test_key, VIX_RELEASE_TRUST_FILE=str(trust))

        def invoke(name):
            return subprocess.run([str(executable), "--spec", name], cwd=root, env=environment,
                                  capture_output=True, text=True, encoding="utf-8", timeout=30)

        signed = invoke("release-spec.toml")
        require(signed.returncode == 0, "Valid release metadata was rejected: " + signed.stdout + signed.stderr)
        manifest_path, signature_path = root / "release-manifest.toml", root / "release-signature.toml"
        manifest_bytes, signature_bytes = manifest_path.read_bytes(), signature_path.read_bytes()
        manifest, signature = tomllib.loads(manifest_bytes.decode("utf-8")), tomllib.loads(signature_bytes.decode("utf-8"))
        require(any(item.get("host") == "x86_64-windows-msvc" and item.get("archive") == "zip"
                    for item in manifest["artifact"]), "Signed Windows ZIP artifact is missing")
        require(any(item.get("target") == "wasm32-wasip2" and item.get("kind") == "target-sdk"
                    for item in manifest["component"]), "Signed target SDK component is missing")
        require(signature.get("algorithm") == "ed25519", "Release signature algorithm changed")
        for name, invalid, reason in [
            ("traversal.toml", spec.replace('file="archive.tar.gz"', 'file="../archive.tar.gz"'),
             "artifact spec entry has missing or invalid fields"),
            # Change only the target identity in an otherwise valid spec. The
            # old script accidentally reused the traversal-invalid fixture.
            ("preview1.toml", spec.replace('target="wasm32-wasip2"', 'target="wasm32-wasi"'),
             "only complete target-sdk components are accepted"),
        ]:
            (root / name).write_text(invalid, encoding="utf-8")
            rejected = invoke(name)
            require(rejected.returncode != 0 and reason in rejected.stderr,
                    "Invalid spec did not fail for its intended reason: " + name + ": " + rejected.stderr)
            require(manifest_path.read_bytes() == manifest_bytes and signature_path.read_bytes() == signature_bytes,
                    "Failed signing altered previously valid metadata: " + name)
    print("Local release-spec signing contracts PASS; test authority only, no publication")


if __name__ == "__main__":
    main()
