"""Exercise the maintainer SDK frontend without release signing credentials."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tool", required=True, type=Path)
    parser.add_argument("--compiler", default=os.environ.get("CXX", ""))
    parser.add_argument("--c-compiler", default=os.environ.get("CC", ""))
    parser.add_argument("--target-triple")
    parser.add_argument("--sysroot", type=Path)
    args = parser.parse_args()
    tool = args.tool.resolve()
    with tempfile.TemporaryDirectory(prefix="vix sdk preparation ") as directory:
        base = Path(directory)
        root = base / "sources é with spaces"
        (root / "include").mkdir(parents=True)
        (root / "include/answer.h").write_text("int answer();\n", encoding="utf-8")
        source = root / "answer.cpp"
        source.write_text('#include <answer.h>\nint answer(){return 42;}\n', encoding="utf-8")
        (root / "vix.toml").write_text('''format=2
[project]
name='sdk-preparation-fixture'
[[targets]]
name='core'
kind='static'
sources=['answer.cpp']
includes={public=['include']}
[[targets.public-headers]]
root='include'
files=['answer.h']
[[targets]]
name='sdk'
kind='interface'
uses={interface=['core']}
''', encoding="utf-8")
        environment = dict(os.environ)
        for name in ("VIX_RELEASE_SIGNING_KEY_HEX", "VIX_RELEASE_KEY_ID", "VIX_RELEASE_TRUST_FILE",
                     "CXXFLAGS", "CFLAGS", "CPPFLAGS", "LDFLAGS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH"):
            environment.pop(name, None)
        for name, child in (("HOME", "home"), ("XDG_CACHE_HOME", "cache"),
                            ("XDG_STATE_HOME", "state"), ("XDG_CONFIG_HOME", "config"),
                            ("XDG_DATA_HOME", "data")):
            (base / child).mkdir()
            environment[name] = str(base / child)
        for arguments in (("--sdk-spec",), ("--sdk-spec", "one", "two", "three")):
            result = subprocess.run([str(tool), *arguments], cwd=base, env=environment,
                                    text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            require(result.returncode == 2 and "Usage:" in result.stderr,
                    "malformed SDK invocation entered the signing path")
        state = base / "build state"
        prefix = base / "SDK é candidate"
        fields = dict(format=1, version="1.2.3", revision="a" * 40,
                      **{"project-root": root.name, "state-directory": state.name,
                         "output-prefix": prefix.name, "target": "sdk", "profile": "release", "jobs": 1})
        if args.compiler:
            fields["compiler"] = args.compiler
        if args.c_compiler:
            fields["c-compiler"] = args.c_compiler
        if args.target_triple:
            fields["target-triple"] = args.target_triple
        if args.sysroot:
            fields["sysroot"] = str(args.sysroot.resolve(strict=True))
        spec = base / "SDK préparation.toml"

        def invoke(changed=None, component="Standard", target="core", suffix=""):
            selected = dict(fields)
            if changed:
                selected.update(changed)
            text = "\n".join(name + " = " + json.dumps(value, ensure_ascii=False)
                             for name, value in selected.items())
            text += "\n[components]\n" + component + " = " + json.dumps(target) + "\n" + suffix
            spec.write_text(text, encoding="utf-8")
            return subprocess.run([str(tool), "--sdk-spec", str(spec)], cwd=base,
                                  env=environment, text=True, encoding="utf-8",
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)

        invalid = [({"format": 2}, "format must be 1"), ({"format": True}, "format must be 1"),
                   ({"jobs": 0}, "jobs must be"), ({"jobs": 1.5}, "jobs must be"),
                   ({"profile": "unknown"}, "profile must be"), ({"version": "1.2"}, "exact native semantic version"),
                   ({"revision": "moving-branch"}, "exact lowercase"),
                   ({"compiler": "bad\ncompiler"}, "control characters"),
                   ({"unknown": "field"}, "unknown SDK preparation field")]
        for change, reason in invalid:
            result = invoke(change)
            require(result.returncode != 0 and reason in result.stderr,
                    "invalid specification lost its expected diagnostic: " + reason + result.stderr)
            require(not state.exists() and not prefix.exists(), "invalid specification executed a native build")
        result = invoke(component="Diagnostics")
        require(result.returncode != 0 and "unknown official SDK component" in result.stderr,
                "internal library entered the official SDK catalog")
        result = invoke(target="absent")
        require(result.returncode != 0 and "unknown workspace target" in result.stderr,
                "component target admission failed")
        require(not state.exists(), "unknown component triggered a native build")
        result = invoke()
        require(result.returncode == 0, "actual SDK preparation failed: " + result.stderr)
        require("Candidate unchanged: no" in result.stdout, "first SDK transaction was not published")
        require((prefix / "share/vix/native-sdk-usage.json").is_file(), "native metadata was omitted")
        metadata = json.loads((prefix / "share/vix/native-sdk-usage.json").read_text())
        require(metadata["cxx_standard_library"] in ("libstdc++", "libc++", "msvc-stl"),
                "SDK export did not retain observed standard-library facts")
        if args.target_triple:
            # Engine validates equivalent target spellings. The SDK must retain
            # the compiler's observed spelling rather than copy our assertion.
            require(metadata["compiler_target"] not in ("", "unknown"),
                    "cross SDK export lost its observed compiler target")
            require((prefix / "share/vix/target-sdk.toml").is_file(),
                    "cross SDK export omitted its validated target identity")
        require((prefix / "lib/cmake/Vix/VixConfig.cmake").is_file(), "CMake compatibility projection was omitted")
        require(not (root / ".vix").exists(), "release frontend ignored its separate build state")
        inventory = {str(path.relative_to(prefix)): hashlib.sha256(path.read_bytes()).hexdigest()
                     for path in prefix.rglob("*") if path.is_file()}
        result = invoke()
        require(result.returncode == 0 and "Build tasks: 0" in result.stdout and
                "Candidate unchanged: yes" in result.stdout,
                "warm SDK preparation repeated work or changed publication: " + result.stderr)
        result = invoke({"version": "1.2.4"})
        require(result.returncode != 0 and "existing" in result.stderr,
                "different version overwrote an immutable SDK candidate: " + result.stderr)
        retained = {str(path.relative_to(prefix)): hashlib.sha256(path.read_bytes()).hexdigest()
                    for path in prefix.rglob("*") if path.is_file()}
        require(retained == inventory, "failed SDK publication changed the previous candidate")
        source.write_text('#include <answer.h>\n#error SDK_EXPECTED_COMPILE_FAILURE\n', encoding="utf-8")
        result = invoke()
        require(result.returncode != 0 and "SDK_EXPECTED_COMPILE_FAILURE" in result.stderr,
                "native compilation failure lost original compiler evidence")
        retained = {str(path.relative_to(prefix)): hashlib.sha256(path.read_bytes()).hexdigest()
                    for path in prefix.rglob("*") if path.is_file()}
        require(retained == inventory, "compilation failure changed the published candidate")
        source.write_text('#include <answer.h>\nint answer(){return 42;}\n', encoding="utf-8")
        result = invoke()
        require(result.returncode == 0 and "Candidate unchanged: yes" in result.stdout,
                "SDK preparation did not recover from a failed native build: " + result.stderr)
        print("Maintainer native SDK preparation, strict admission, warm reuse, immutable publication and recovery: PASS")


if __name__ == "__main__":
    main()
