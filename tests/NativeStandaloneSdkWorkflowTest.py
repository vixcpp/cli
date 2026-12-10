#!/usr/bin/env python3
"""Exercise every installed SDK component through standalone direct Engine builds."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def run_case(observations, name, argv, cwd, env, timeout=90):
    result = subprocess.run([str(item) for item in argv], cwd=cwd, env=env,
                            text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=timeout,
                            check=False)
    observations.append({"case": name, "status": result.returncode,
                         "stdout": result.stdout, "stderr": result.stderr,
                         "argv": [str(item) for item in argv]})
    if result.returncode:
        raise AssertionError(f"{name} failed: {result.stderr[-1200:]}")
    return result


def needed_libraries(binary):
    output = subprocess.run(["readelf", "-d", str(binary)], text=True,
                            capture_output=True, check=True).stdout
    needed = re.findall(r"\(NEEDED\).*?\[(.*?)\]", output)
    runpaths = re.findall(r"\((?:RUNPATH|RPATH)\).*?\[(.*?)\]", output)
    return needed, runpaths


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", required=True, type=Path)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--trace", action="store_true")
    parser.add_argument("--skip-relocation", action="store_true")
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)
    sdk = args.sdk.resolve(strict=True)
    root = Path(__file__).resolve().parents[3]
    fixture = root / "modules/cli/tests/fixtures/native_sdk"
    work = args.artifacts or Path(tempfile.mkdtemp(prefix="vix-standalone-sdk-"))
    work.mkdir(parents=True, exist_ok=True)
    (work / "home").mkdir(exist_ok=True)
    (work / "tests/support").mkdir(parents=True, exist_ok=True)
    (work / "tests/sdk_tls_consumer").mkdir(exist_ok=True)
    (work / "src/http/tests").mkdir(parents=True, exist_ok=True)
    for name in ("standard", "files", "process", "network", "concurrency"):
        shutil.copy2(fixture / f"{name}.cpp", work / f"{name}.cpp")
    shutil.copy2(root / "tests/sdk_http_consumer/main.cpp", work / "http.cpp")
    shutil.copy2(root / "tests/sdk_tls_consumer/main.cpp",
                 work / "tests/sdk_tls_consumer/main.cpp")
    shutil.copy2(root / "domains/http/tests/https_public_api_test.cpp",
                 work / "src/http/tests/https_public_api_test.cpp")
    shutil.copy2(root / "tests/support/TemporaryFile.hpp",
                 work / "tests/support/TemporaryFile.hpp")

    # The source does not spell a Vix include; the compiler follows this header.
    files = work / "files.cpp"
    files.write_text(files.read_text().replace(
        "#include <vix/files/Files.hpp>", '#include "files_wrapper.hpp"'))
    (work / "files_wrapper.hpp").write_text("#include <vix/files/Files.hpp>\n")

    compiler = shutil.which("g++")
    if not compiler:
        raise RuntimeError("GCC is required for this Linux SDK qualification")
    environment = dict(os.environ, HOME=str(work / "home"), NO_COLOR="1",
                       CCACHE_DISABLE="1", CXX=compiler,
                       VIX_SELECTED_SDK_PREFIX=str(sdk))
    cases = (
        ("standard", "standard.cpp", "STANDARD_OK"),
        ("files", "files.cpp", "FILES_OK"),
        ("process", "process.cpp", "PROCESS_OK"),
        ("network", "network.cpp", "NETWORK_OK"),
        ("concurrency", "concurrency.cpp", "CONCURRENCY_OK"),
        ("http", "http.cpp", ""),
        ("tls", "tests/sdk_tls_consumer/main.cpp", ""),
        ("https", "src/http/tests/https_public_api_test.cpp", ""),
    )
    observations = []
    for name, source, expected in cases:
        command = [cli, "run", source, "--diagnostics=off", "--verbose"]
        if name == "standard" and args.trace:
            trace = work / "standalone.execve"
            command = ["/usr/bin/strace", "-f", "-s", "4096", "-e",
                       "trace=execve", "-o", trace, *command]
        first = run_case(observations, f"run-{name}", command, work, environment)
        if "script strategy: direct" not in first.stderr or \
                (expected and expected not in first.stdout):
            raise AssertionError(f"{name} did not use direct SDK execution")
        if name == "standard" and args.trace:
            trace_text = trace.read_text()
            if "/cmake" in trace_text or "/ninja" in trace_text or \
                    "/g++" not in trace_text:
                raise AssertionError("standalone direct build invoked CMake/Ninja")

        direct = run_case(observations, f"direct-{name}",
                          [cli, source, "--diagnostics=off"], work, environment)
        if "Compiling" in direct.stderr or (expected and expected not in direct.stdout):
            raise AssertionError(f"{name} direct invocation did not reuse Run")

        output = work / f"{name}-out"
        build = run_case(observations, f"build-{name}",
                         [cli, "build", source, "-o", output, "--verbose"],
                         work, environment)
        if "Compiling" in build.stdout + build.stderr or not output.is_file() or \
                not os.access(output, os.X_OK):
            raise AssertionError(f"{name} Build did not export the cached executable")
        needed, runpaths = needed_libraries(output)
        ssl_needed = any(lib.startswith(("libssl", "libcrypto")) for lib in needed)
        if ssl_needed != (name in ("tls", "https")) or \
                any(str(sdk) in path for path in runpaths):
            raise AssertionError(f"{name} has incorrect runtime dependencies: {needed}, {runpaths}")
        runtime = dict(environment)
        if name in ("tls", "https"):
            runtime["LD_LIBRARY_PATH"] = str(sdk / "lib64")
        executed = run_case(observations, f"exported-{name}", [output], work, runtime)
        if expected and expected not in executed.stdout:
            raise AssertionError(f"{name} exported executable did not perform its operation")
        observations[-1]["size"] = output.stat().st_size
        observations[-1]["needed"] = needed
        observations[-1]["runpaths"] = runpaths

    if not args.skip_relocation:
        relocated = work / "relocated full SDK with spaces"
        shutil.copytree(sdk, relocated, symlinks=True)
        relocated_cli = relocated / "bin/vix"
        relocated_env = dict(environment, VIX_SELECTED_SDK_PREFIX=str(relocated),
                             HOME=str(work / "relocated-home"))
        (work / "relocated-home").mkdir()
        for name, source in (("files", "files.cpp"),
                             ("tls", "tests/sdk_tls_consumer/main.cpp"),
                             ("https", "src/http/tests/https_public_api_test.cpp")):
            relocated_run = run_case(observations, f"relocated-{name}",
                                     [relocated_cli, "run", source,
                                      "--diagnostics=off", "--verbose"],
                                     work, relocated_env)
            if "script strategy: direct" not in relocated_run.stderr:
                raise AssertionError(f"relocated {name} used generated CMake")

        metadata_path = relocated / "share/vix/native-sdk-usage.json"
        metadata = json.loads(metadata_path.read_text())
        metadata["components"]["Files"]["library_sha256"] = "0" * 64
        metadata_path.write_text(json.dumps(metadata))
        rejected = subprocess.run(
            [str(relocated_cli), "run", "files.cpp", "--diagnostics=off"],
            cwd=work, env=relocated_env, text=True, capture_output=True,
            timeout=30, check=False)
        observations.append({"case": "mutated-sdk-rejected",
                             "status": rejected.returncode,
                             "stdout": rejected.stdout,
                             "stderr": rejected.stderr})
        if rejected.returncode == 0 or \
                "error[T0000]" not in rejected.stderr or \
                "SDK component library changed: Files" not in rejected.stderr:
            raise AssertionError("standalone build accepted mutated SDK metadata")

    (work / "observations.json").write_text(json.dumps(observations, indent=2))
    print(json.dumps({"cases": len(observations), "result": "PASS",
                      "artifacts": str(work)}))


if __name__ == "__main__":
    main()
