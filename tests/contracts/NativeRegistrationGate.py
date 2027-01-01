"""Check exact test identities in the canonical native registration table.

This is a static test-inventory check, not a manifest interpreter or build
planner. Engine retains all project validation and execution authority.
"""

from pathlib import Path
import sys
import tomllib


def registered(name: str, manifest: Path) -> bool:
    with manifest.open("rb") as stream:
        model = tomllib.load(stream)
    names = [entry["name"] for entry in model.get("tests", [])]
    if len(names) != len(set(names)):
        raise ValueError("canonical native test inventory contains duplicate identities")
    return name.startswith("cli::") and name.removeprefix("cli::") in names


if __name__ == "__main__":
    manifest = Path(__file__).resolve().parents[2] / "vix.toml"
    if len(sys.argv) != 2 or not registered(sys.argv[1], manifest):
        print("Contract must identify an exact registered native test", file=sys.stderr)
        raise SystemExit(1)
