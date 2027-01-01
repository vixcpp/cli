import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import time
import tomllib


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--runtime", type=Path, required=True)
    args = parser.parse_args()
    runtime = args.runtime.resolve(strict=True)
    if os.name == "nt":
        raise RuntimeError("This test exercises POSIX process termination; Windows qualification is separate")
    with tempfile.TemporaryDirectory(prefix="vix installation interruption ") as temporary:
        for migration in (False, True):
            for checkpoint in ("downloaded", "extracted", "promoted", "activated", "receipt", "exposed"):
                root = Path(temporary) / ("migration" if migration else "fresh") / checkpoint
                root.mkdir(parents=True)
                command = [str(runtime), "--installation-interruption-worker", str(root)]
                prefix = "migration:" if migration else ""
                process = subprocess.Popen([*command, prefix + checkpoint], stdin=subprocess.DEVNULL,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                try:
                    deadline = time.monotonic() + 30
                    while not (root / "checkpoint").exists():
                        if process.poll() is not None or time.monotonic() >= deadline:
                            raise RuntimeError(f"Installation did not reach its {checkpoint} barrier")
                        time.sleep(0.02)
                    # Kill only the child owned by this fixture, after a persistent
                    # filesystem barrier. No production or unrelated process is signalled.
                    process.kill()
                    output, error = process.communicate(timeout=10)
                    if process.returncode != -9:
                        raise RuntimeError(f"Unexpected interruption result: {process.returncode}")
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.communicate(timeout=10)
                intent = root / "installation/install.pending.toml"
                if not intent.is_file():
                    raise RuntimeError(f"{checkpoint}: interrupted candidate intent was lost")
                result = subprocess.run([*command, prefix + "finish"], stdin=subprocess.DEVNULL,
                                        capture_output=True, text=True, timeout=30)
                if result.returncode:
                    raise RuntimeError(f"{checkpoint}: recovery failed: {result.stdout}{result.stderr}")
                receipt = tomllib.loads((root / "installation/install.toml").read_text())
                if receipt["version"] != "2.4.0" or intent.exists():
                    raise RuntimeError(f"{checkpoint}: recovery published incorrect metadata")
                ownership = tomllib.loads((root / "installation/ownership/2.4.0.toml").read_text())
                if (ownership["format"] != 1 or ownership["version"] != "2.4.0" or
                        ownership["installation-root"] != str(root / "installation") or
                        ownership["host"] != receipt["host"] or
                        "bin/vix" not in dict(ownership["entries"])):
                    raise RuntimeError(f"{checkpoint}: recovery did not preserve authenticated ownership")
                executable = root / "bin/vix"
                if executable.read_bytes() != b"fixture executable contents":
                    raise RuntimeError(f"{checkpoint}: exposure does not refer to the authenticated release")
                stage = root / "installation/staging"
                if stage.exists() and list(stage.iterdir()):
                    raise RuntimeError(f"{checkpoint}: interrupted staging was not retired")
                if migration:
                    backup = root / "bin/vix.before-vix-managed"
                    if not backup.is_symlink() or backup.read_bytes() != b"legacy fixture contents":
                        raise RuntimeError(f"{checkpoint}: unmanaged recovery copy was lost or corrupted")
                    if (root / "legacy/bin/vix").read_bytes() != b"legacy fixture contents":
                        raise RuntimeError(f"{checkpoint}: original unmanaged distribution was modified")
    print("Twelve fresh-install/migration interruption points recovered with authenticated archives and preserved unmanaged recovery copies: PASS")


if __name__ == "__main__":
    main()
