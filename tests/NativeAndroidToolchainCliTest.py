"""Installed NDK, signed local Registry and real Android artifacts; no target execution."""
import argparse
import base64
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from RegistryReferenceAuthority import ReferenceAuthority, sha256

from QualificationTools import require_tool_inputs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--signer", type=Path, required=True)
    parser.add_argument("--toolchain", type=Path)
    features = parser.add_mutually_exclusive_group()
    features.add_argument("--ipo", action="store_true")
    features.add_argument("--sanitizers", action="store_true")
    args = parser.parse_args()
    configured = require_tool_inputs([('VIX_CLI_TEST_ANDROID_TOOLCHAIN', args.toolchain)])
    args.toolchain = Path(configured[0])
    cli, signer, toolchain = args.cli.resolve(), args.signer.resolve(), args.toolchain.resolve()
    with tempfile.TemporaryDirectory(prefix="vix-cli-android-packages-") as temporary:
        root = Path(temporary)
        project = root / "project with spaces"
        project.mkdir()
        key, public = root / "key.pem", root / "key.pub"
        subprocess.run([str(signer), "--generate", str(key), str(public)], check=True)
        authority = ReferenceAuthority(root / "site", "corp", "corp-root", "test-key", key, signer,
                                       {"acme": "fixture-token"})
        contract = ('format=1\n[package]\nsource="registry"\nregistry="corp"\npublisher="acme"\n'
                    'name="leaf"\nversion="1.0.0"\n[integration]\ntype="native-vix"\n'
                    'include-roots=["include"]\n[[exports]]\nname="core"\nproject-target="leaf"\n')
        files = {
            "vix.package.toml": contract,
            "vix.toml": ('format=1\n[project]\nname="leaf"\n[[targets]]\nname="leaf"\nkind="static"\n'
                         'sources=["value.cpp"]\n[targets.includes]\npublic=["include"]\n'),
            "include/leaf.hpp": "#pragma once\nint leaf();\n",
            "value.cpp": '#include <leaf.hpp>\nint leaf(){return 41;}\n',
        }
        content = f"VIX-PACKAGE-CONTENT-v1\nentry-count={len(files)}\n".encode()
        for path, text in sorted(files.items()):
            payload = text.encode()
            content += (f"entry\npath={len(path)}:{path}\ntype=4:file\nexecutable=1:0\ncontent={len(payload)}:".encode()
                        + payload + b"\n")
        status, response = authority.submit("fixture-token", {
            "protocol": "vix-package-publication-v1", "registry": "corp", "publisher": "acme", "package": "leaf",
            "version": "1.0.0", "contract_toml": contract, "content_id": sha256(content),
            "content_p10o_base64": base64.b64encode(content).decode(),
        })
        assert status in (200, 201), (status, response)
        config = root / "registries.toml"
        config.write_text(f'format=1\n[[registry]]\nid="corp"\nauthority-id="corp-root"\nlocations=["{authority.root.as_uri()}"]\n'
                          f'[[trusted-key]]\nauthority-id="corp-root"\nkey-id="test-key"\nalgorithm="ed25519"\npublic-key="{public.read_bytes().hex()}"\n')
        env = dict(os.environ, HOME=str(root / "home"), XDG_CONFIG_HOME=str(root / "config"),
                   XDG_CACHE_HOME=str(root / "cache"), XDG_STATE_HOME=str(root / "state"), VIX_REGISTRY_CONFIG=str(config),
                   CPATH="", C_INCLUDE_PATH="", CPLUS_INCLUDE_PATH="", CXXFLAGS="", CFLAGS="", CPPFLAGS="", LDFLAGS="", NO_COLOR="1")
        Path(env["HOME"]).mkdir()
        for name in ("CXX", "CC", "AR", "VIX_REGISTRY_TOKEN", "VIX_SELECTED_SDK_PREFIX", "VIX_NATIVE_ENGINE_PLANNER"):
            env.pop(name, None)
        (project / "vix.toml").write_text(f'format={2 if args.ipo else 1}\n[project]\nname="consumer"\n[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n' +
                                          ('interprocedural-optimization=true\n' if args.ipo else ''))
        (project / "main.cpp").write_text('#include <leaf.hpp>\nint main(){return leaf()-41;}\n')

        def run(*command, cwd=project, ok=True):
            if command and (command[0] == "build" or command[0].endswith(".cpp")):
                command = (*command, "--jobs", "2")
            result = subprocess.run([str(cli), *command], cwd=cwd, env=env, capture_output=True, text=True, timeout=90)
            assert (result.returncode == 0) == ok, (command, result.returncode, result.stdout, result.stderr)
            return result.stdout + result.stderr

        def artifacts(text):
            return [Path(line[len("artifact: "):]) for line in text.splitlines() if line.startswith("artifact: ")]

        run("add", "acme/leaf", "--version", "exact=1.0.0", "--registry", "corp")
        run("install")
        run("install", "--offline")
        if args.sanitizers:
            locked = (project / "vix.lock").read_bytes()
            sources = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in (project / ".vix/packages").rglob("*") if p.is_file()}
            assert sources, "no materialized package source was verified"
            env.update(CXX=str(toolchain / "bin/aarch64-linux-android21-clang++"),
                       CC=str(toolchain / "bin/aarch64-linux-android21-clang"), AR=str(toolchain / "bin/llvm-ar"))
            selected = ("build", "app", "-r", "--platform=aarch64-unknown-linux-android21", "--asan", "-e", "artifact")
            binaries = artifacts(run(*selected))
            assert len(binaries) == 1
            binary = binaries[0]
            libraries = list(binary.parent.glob("libvix_pkg_*.a"))
            assert libraries, "instrumented Registry dependency did not produce an Android archive"
            for artifact in [binary, *libraries]:
                header = subprocess.check_output([str(toolchain / "bin/llvm-readelf"), "-h", str(artifact)], text=True)
                assert "AArch64" in header and "X86-64" not in header, header
            dynamic = subprocess.check_output([str(toolchain / "bin/llvm-readelf"), "-d", str(binary)], text=True)
            assert "libclang_rt.asan-aarch64-android.so" in dynamic, dynamic
            before = [(p, hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mtime_ns) for p in [binary, *libraries]]
            warm = run(*selected, "--verbose")
            assert "Up to date" in warm and "Compiling " not in warm and "Linking " not in warm, warm
            assert before == [(p, hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mtime_ns) for p, _, _ in before]
            rejected = run("build", "app", "--platform=aarch64-unknown-linux-android21", "--tsan", ok=False)
            assert "ThreadSanitizer" in rejected and "API 24" in rejected and not artifacts(rejected), rejected
            assert before == [(p, hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mtime_ns) for p, _, _ in before]
            standalone = root / "standalone sanitizer"
            standalone.mkdir()
            (standalone / "main.cpp").write_text("int main(){return 41;}\n")
            emitted = artifacts(run("main.cpp", "--platform=aarch64-unknown-linux-android21", "--san", "-e", "all", cwd=standalone))
            assert len(emitted) == 1 and emitted[0].read_bytes()[:4] == b"\x7fELF" and not (standalone / ".vix").exists()
            dynamic = subprocess.check_output([str(toolchain / "bin/llvm-readelf"), "-d", str(emitted[0])], text=True)
            assert "libclang_rt.asan-aarch64-android.so" in dynamic, dynamic
            assert (project / "vix.lock").read_bytes() == locked
            assert all(hashlib.sha256(p.read_bytes()).hexdigest() == identity for p, identity in sources.items())
            print("Android sanitizer CLI: signed locked Registry package, actual ARM64 ASan/SAN artifacts, warm reuse and API rejection passed; target execution NOT RUN")
            return
        host = artifacts(run("build", "app", "-r", "-e", "artifact"))
        assert len(host) == 1
        subprocess.run([str(host[0])], check=True)
        host_identity = hashlib.sha256(host[0].read_bytes()).hexdigest()
        host_date = host[0].stat().st_mtime_ns
        locked = (project / "vix.lock").read_bytes()
        sources = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in (project / ".vix/packages").rglob("*") if p.is_file()}
        assert sources, "no materialized package files were verified"
        env.update(CXX=str(toolchain / "bin/aarch64-linux-android21-clang++"),
                   CC=str(toolchain / "bin/aarch64-linux-android21-clang"), AR=str(toolchain / "bin/llvm-ar"))
        output = run("build", "app", "-r", "--platform=aarch64-unknown-linux-android21", "-e", "artifact")
        android = artifacts(output)
        assert len(android) == 1 and android != host
        package_archives = list(android[0].parent.glob("libvix_pkg_*.a"))
        assert package_archives, "Registry dependency was not rebuilt as an Android archive"
        for artifact in [android[0], *package_archives]:
            inspected = subprocess.check_output([str(toolchain / "bin/llvm-readelf"), "-h", str(artifact)], text=True)
            assert "AArch64" in inspected and "X86-64" not in inspected, inspected
        before = [(p, hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mtime_ns) for p in [android[0], *package_archives]]
        warm = run("build", "app", "-r", "--platform=aarch64-unknown-linux-android21", "-e", "artifact", "--verbose")
        assert "Up to date" in warm and "Compiling " not in warm and "Linking " not in warm, warm
        assert before == [(p, hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mtime_ns) for p, _, _ in before]
        equivalent = artifacts(run("build", "app", "-r", "--platform=aarch64-none-linux-android21", "-e", "artifact", "--verbose"))
        assert equivalent == android, "a vendor-only assertion selected a different native Android context"
        assert before == [(p, hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mtime_ns) for p, _, _ in before]
        assert (project / "vix.lock").read_bytes() == locked
        assert all(hashlib.sha256(p.read_bytes()).hexdigest() == identity for p, identity in sources.items())
        assert host[0].stat().st_mtime_ns == host_date and hashlib.sha256(host[0].read_bytes()).hexdigest() == host_identity
        env["CXX"] = shutil.which("c++") or "/unavailable compiler"
        mismatch = run("build", "app", "--platform=aarch64-unknown-linux-android21", ok=False)
        assert "must match" in mismatch, mismatch
        env["CXX"] = str(toolchain / "bin/aarch64-linux-android21-clang++")
        standalone = root / "standalone"
        standalone.mkdir()
        (standalone / "main.cpp").write_text("int main(){return 41;}\n")
        implicit = run("build", "main.cpp", cwd=standalone, ok=False)
        assert "explicit --platform and --emit" in implicit and "Host SDK" in implicit, implicit
        emitted = run("main.cpp", "--platform=aarch64-unknown-linux-android21", "-e", "all", cwd=standalone)
        assert len(artifacts(emitted)) == 1 and not (standalone / ".vix").exists(), emitted
        # The SDK is selected by Engine, not by opaque compiler arguments.
        sdk = toolchain / "sysroot"
        explicit = artifacts(run("build", "app", "-r", "--platform=aarch64-unknown-linux-android21",
                                 "--sysroot", str(sdk), "-e", "artifact"))
        assert len(explicit) == 1 and explicit != android
        inspected = subprocess.check_output([str(toolchain / "bin/llvm-readelf"), "-h", str(explicit[0])], text=True)
        assert "AArch64" in inspected and "X86-64" not in inspected, inspected
        warm_sdk = run("build", "app", "-r", "--platform=aarch64-unknown-linux-android21",
                       "--sysroot=" + str(sdk), "-e", "artifact", "--verbose")
        assert "Up to date" in warm_sdk and "Compiling " not in warm_sdk and "Linking " not in warm_sdk, warm_sdk
        standalone_sdk = run("build", "main.cpp", "--platform=aarch64-unknown-linux-android21",
                             "--sysroot", os.path.relpath(sdk, standalone), "-e", "object", cwd=standalone)
        assert "object:" in standalone_sdk, standalone_sdk
        missing_sdk = run("build", "app", "--platform=aarch64-unknown-linux-android21",
                          "--sysroot", str(root / "missing SDK"), ok=False)
        assert "sysroot" in missing_sdk, missing_sdk
        assert (project / "vix.lock").read_bytes() == locked
        assert all(hashlib.sha256(p.read_bytes()).hexdigest() == identity for p, identity in sources.items())
        direct_sdk = run("main.cpp", "--platform=aarch64-unknown-linux-android21",
                         "--sysroot=" + str(sdk), "-e", "object", cwd=standalone)
        assert "object:" in direct_sdk, direct_sdk
        external = root / "external CMake"
        external.mkdir()
        (external / "CMakeLists.txt").write_text("cmake_minimum_required(VERSION 3.20)\nproject(sdk LANGUAGES CXX)\n")
        external_sdk = run("build", "--sysroot", str(sdk), cwd=external, ok=False)
        assert "CMAKE_SYSROOT" in external_sdk and not (external / ".vix").exists(), external_sdk
        host_sdk = root / "host SDK"
        (host_sdk / "include").mkdir(parents=True)
        env["VIX_SELECTED_SDK_PREFIX"] = str(host_sdk)
        rejected_sdk = run("build", "app", "--platform=aarch64-unknown-linux-android21", ok=False)
        assert "SDK" in rejected_sdk and not artifacts(rejected_sdk), rejected_sdk
        print("Android CLI" + (" IPO/LTO" if args.ipo else "") + ": locked signed Registry dependency, actual ARM64 artifacts, host/target isolation, warm reuse, --platform and standalone --emit passed; target execution NOT RUN")


if __name__ == "__main__":
    main()
