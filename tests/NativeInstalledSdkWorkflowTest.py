#!/usr/bin/env python3
"""Qualify installed native SDK consumers through the private Engine planner.

Run explicitly with --cli and --sdk after staging a complete distribution.
This is an installed-product test, so it is not part of checkout-only CTest.
"""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--trace", action="store_true")
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)
    sdk = args.sdk.resolve(strict=True)
    adjacent_sdk = cli.parent.parent / "share/vix/native-sdk-usage.json"
    if adjacent_sdk.is_file() and cli.parent.parent != sdk:
        raise ValueError("an installed CLI must be qualified with its adjacent SDK")
    root = Path(__file__).resolve().parents[3]
    fixture = Path(__file__).with_name("fixtures") / "native_sdk"
    temporary = None
    if args.artifacts:
        workspace = args.artifacts.resolve()
        workspace.mkdir(parents=True, exist_ok=False)
    else:
        temporary = tempfile.TemporaryDirectory(prefix="vix-native-installed-sdk-")
        workspace = Path(temporary.name)
    tools = workspace / "compiler-tools"
    tools.mkdir()
    for name, source in (("as", shutil.which("as")), ("ld", shutil.which("ld")),
                         ("sh", "/bin/sh")):
        if not source:
            raise RuntimeError(f"compiler tool is unavailable: {name}")
        (tools / name).symlink_to(source)
    compiler = shutil.which("g++")
    archiver = shutil.which("ar")
    if not compiler or not archiver:
        raise RuntimeError("GCC and ar are required for this installed Linux qualification")
    environment = dict(os.environ, VIX_NATIVE_ENGINE_PLANNER="1",
                       VIX_SELECTED_SDK_PREFIX=str(sdk), CXX=compiler, AR=archiver,
                       PATH=str(tools), HOME=str(workspace / "home"))
    (workspace / "home").mkdir()

    project = workspace / "consumer with spaces"
    (project / "tests/support").mkdir(parents=True)
    (project / "tests/sdk_tls_consumer").mkdir()
    (project / "src/http/tests").mkdir(parents=True)
    for name in ("standard", "files", "process", "network", "concurrency",
                 "transport", "transport_main"):
        shutil.copy2(fixture / f"{name}.cpp", project / f"{name}.cpp")
    shutil.copy2(root / "tests/sdk_http_consumer/main.cpp", project / "http.cpp")
    shutil.copy2(root / "tests/sdk_tls_consumer/main.cpp",
                 project / "tests/sdk_tls_consumer/main.cpp")
    shutil.copy2(root / "domains/http/tests/https_public_api_test.cpp",
                 project / "src/http/tests/https_public_api_test.cpp")
    shutil.copy2(root / "tests/support/TemporaryFile.hpp",
                 project / "tests/support/TemporaryFile.hpp")
    (project / "inc_high").mkdir()
    (project / "inc_low").mkdir()
    (project / "inc_low/choice.hpp").write_text("#define CHOICE 1\n")
    (project / "candidate.cpp").write_text(
        "#include <choice.hpp>\n#include <iostream>\n"
        "int main() { std::cout << CHOICE << '\\n'; }\n")
    manifest = '''format = 1
[project]
name = "native-installed-sdk"
[[targets]]
name="standard"
kind="executable"
sources=["standard.cpp"]
[[targets]]
name="candidate"
kind="executable"
sources=["candidate.cpp"]
[targets.includes]
private=["inc_high", "inc_low"]
'''
    for name, source, component in (
        ("files", "files.cpp", "Files"),
        ("process", "process.cpp", "Process"),
        ("network", "network.cpp", "Network"),
        ("concurrency", "concurrency.cpp", "Concurrency"),
        ("http", "http.cpp", "HTTP"),
        ("tls", "tests/sdk_tls_consumer/main.cpp", "TLS"),
        ("https", "src/http/tests/https_public_api_test.cpp", "HTTPS"),
    ):
        manifest += (f'[[targets]]\nname="{name}"\nkind="executable"\n'
                     f'sources=["{source}"]\n[targets.sdk]\nprivate=["{component}"]\n')
    manifest += '''[[targets]]
name="transport"
kind="static"
sources=["transport.cpp"]
[targets.sdk]
public=["Network"]
private=["Files"]
[[targets]]
name="transport_app"
kind="executable"
sources=["transport_main.cpp"]
[targets.uses]
private=["transport"]
[[tests]]
name="files-test"
target="files"
'''
    (project / "vix.toml").write_text(manifest)

    observations = []

    def run(label, *argv, cwd=project, env=environment, executable=cli):
        command = [str(executable), *argv]
        if label == "cold-build" and args.trace:
            trace = workspace / "build.execve"
            command = ["/usr/bin/strace", "-f", "-s", "4096", "-e",
                       "trace=execve", "-o", str(trace), *command]
        result = subprocess.run(command, cwd=cwd, env=env, capture_output=True,
                                timeout=120)
        observations.append({"case": label, "status": result.returncode,
                             "stdout": result.stdout.decode(errors="replace"),
                             "stderr": result.stderr.decode(errors="replace")})
        if result.returncode:
            raise RuntimeError(f"{label} failed: {result.returncode}: "
                               f"{result.stdout!r} {result.stderr!r}")
        return result

    try:
        run("cold-build", "build", "-j", "1")
        if args.trace:
            trace = (workspace / "build.execve").read_text()
            if "cmake" in trace.lower() or "ninja" in trace.lower():
                raise RuntimeError("private native consumer executed CMake or Ninja")
        run("warm-build", "build", "-j", "1")
        for name in ("standard", "files", "process", "network", "concurrency", "http",
                     "tls", "https", "transport_app"):
            result = run(f"run-{name}", "run", "--diagnostics=off", name)
            expected = {"standard": b"STANDARD_OK", "files": b"FILES_OK", "process": b"PROCESS_OK",
                        "network": b"NETWORK_OK", "concurrency": b"CONCURRENCY_OK",
                        "transport_app": b"TRANSPORT_OK"}.get(name)
            if expected and expected not in result.stdout:
                raise RuntimeError(f"{name} did not perform the expected operation")
        if run("candidate-before", "run", "--diagnostics=off",
               "candidate").stdout.strip() != b"1":
            raise RuntimeError("initial include search order was incorrect")
        (project / "inc_high/choice.hpp").write_text("#define CHOICE 2\n")
        if run("candidate-after", "run", "--diagnostics=off",
               "candidate").stdout.strip() != b"2":
            raise RuntimeError("new higher-priority include candidate did not invalidate the object")
        run("test", "test")
        http = next((project / ".vix/build").rglob("backend/http"))
        dependencies = subprocess.check_output(["/usr/bin/ldd", str(http)])
        if b"libssl" in dependencies or b"libcrypto" in dependencies:
            raise RuntimeError("HTTP-only consumer acquired OpenSSL")
        relocated = workspace / "relocated SDK with spaces"
        shutil.copytree(sdk, relocated, symlinks=True)
        relocated_env = dict(environment, VIX_SELECTED_SDK_PREFIX=str(relocated))
        relocated_cli = relocated / "bin/vix"
        if not relocated_cli.is_file():
            relocated_cli = cli
        for name in ("files", "tls", "https"):
            run(f"relocated-{name}", "run", "--diagnostics=off", name,
                env=relocated_env, executable=relocated_cli)
        metadata_path = relocated / "share/vix/native-sdk-usage.json"
        metadata = json.loads(metadata_path.read_text())
        files_library = relocated / metadata["components"]["Files"]["library"]
        with files_library.open("ab") as output:
            output.write(b"invalidated")
        rejected = subprocess.run([str(relocated_cli), "build", "files"], cwd=project,
                                  env=relocated_env, capture_output=True,
                                  timeout=30)
        if rejected.returncode == 0 or b"SDK component library changed" not in rejected.stderr:
            raise RuntimeError("changed SDK library was accepted as a cached artifact")
        shutil.copy2(sdk / metadata["components"]["Files"]["library"],
                     files_library)
        metadata["format"] = 999
        metadata_path.write_text(json.dumps(metadata))
        rejected = subprocess.run([str(relocated_cli), "build", "files"], cwd=project,
                                  env=relocated_env, capture_output=True,
                                  timeout=30)
        if rejected.returncode == 0 or b"unsupported native SDK metadata format" not in rejected.stderr:
            raise RuntimeError("unsupported SDK metadata format was accepted")
        print(json.dumps({"cases": len(observations), "result": "PASS",
                          "sdk": str(sdk)}, sort_keys=True))
    finally:
        (workspace / "observations.json").write_text(json.dumps(observations, indent=2))
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    main()
