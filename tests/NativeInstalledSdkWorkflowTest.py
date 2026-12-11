#!/usr/bin/env python3
"""Qualify installed native SDK consumers through the private Engine planner.

Run explicitly with --cli and --sdk after staging a complete distribution.
This is an installed-product test, so it is not part of checkout-only CTest.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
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
    environment = dict(os.environ, VIX_SELECTED_SDK_PREFIX=str(sdk), CXX=compiler, AR=archiver,
                       PATH=str(tools), HOME=str(workspace / "home"))
    environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)
    (workspace / "home").mkdir()

    project = workspace / "consumer with spaces"
    (project / "tests/support").mkdir(parents=True)
    (project / "tests/sdk_tls_consumer").mkdir()
    (project / "src/http/tests").mkdir(parents=True)
    for name in ("standard", "files", "process", "network", "concurrency",
                 "transport", "transport_main", "shared_tls", "shared_tls_main"):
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
[[targets]]
name="tls_shared"
kind="shared"
sources=["shared_tls.cpp"]
[targets.sdk]
private=["TLS"]
[[targets]]
name="tls_shared_app"
kind="executable"
sources=["shared_tls_main.cpp"]
[targets.uses]
private=["tls_shared"]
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
        sdk_metadata = json.loads((sdk / "share/vix/native-sdk-usage.json").read_text())
        if sdk_metadata["format"] != 2 or sdk_metadata["cxx_standard_library"] != "libstdc++":
            raise RuntimeError("installed SDK lacks the qualified libstdc++ ABI identity")
        mismatched_abi = "0" if sdk_metadata["libstdcxx_abi"] == "1" else "1"
        abi_project = workspace / "mismatched ABI consumer"
        abi_project.mkdir()
        shutil.copy2(fixture / "files.cpp", abi_project / "files.cpp")
        (abi_project / "vix.toml").write_text(
            'format=1\n[project]\nname="abi-mismatch"\n'
            '[[targets]]\nname="files"\nkind="executable"\nsources=["files.cpp"]\n'
            '[targets.sdk]\nprivate=["Files"]\n'
            '[targets.definitions]\nprivate=["_GLIBCXX_USE_CXX11_ABI=' + mismatched_abi + '"]\n')
        abi_rejected = subprocess.run([str(cli), "build", "files"], cwd=abi_project,
                                      env=environment, capture_output=True, timeout=30)
        observations.append({"case": "native-libstdcxx-abi-mismatch-rejected",
                             "status": abi_rejected.returncode,
                             "stdout": abi_rejected.stdout.decode(errors="replace"),
                             "stderr": abi_rejected.stderr.decode(errors="replace")})
        if abi_rejected.returncode == 0 or b"selects libstdc++ ABI" not in abi_rejected.stderr or \
                list((abi_project / ".vix/build").rglob("backend/files")):
            raise RuntimeError("incompatible libstdc++ ABI was linked or published")
        wrapped_project = workspace / "wrapped compiler consumer"
        wrapped_project.mkdir()
        shutil.copy2(fixture / "files.cpp", wrapped_project / "files.cpp")
        (wrapped_project / "vix.toml").write_text(
            'format=1\n[project]\nname="wrapped-abi"\n'
            '[[targets]]\nname="files"\nkind="executable"\nsources=["files.cpp"]\n'
            '[targets.sdk]\nprivate=["Files"]\n')
        wrapper = workspace / "wrapped-g++"
        wrapper.write_text('#!/bin/sh\nexec /usr/bin/g++ -D_GLIBCXX_USE_CXX11_ABI=' +
                           mismatched_abi + ' "$@"\n')
        wrapper.chmod(0o755)
        wrapped_env = dict(environment, CXX=str(wrapper))
        wrapped_rejected = subprocess.run([str(cli), "build", "files"],
                                          cwd=wrapped_project, env=wrapped_env,
                                          capture_output=True, timeout=30)
        observations.append({"case": "wrapped-libstdcxx-abi-mismatch-rejected",
                             "status": wrapped_rejected.returncode,
                             "stdout": wrapped_rejected.stdout.decode(errors="replace"),
                             "stderr": wrapped_rejected.stderr.decode(errors="replace")})
        if wrapped_rejected.returncode == 0 or b"uses compiler libstdc++ ABI" not in wrapped_rejected.stderr or \
                list((wrapped_project / ".vix/build").rglob("backend/files")):
            raise RuntimeError("compiler wrapper's incompatible ABI was accepted")
        wrapper.write_text('#!/bin/sh\n# ABI corrected\nexec /usr/bin/g++ -D_GLIBCXX_USE_CXX11_ABI=' +
                           sdk_metadata["libstdcxx_abi"] + ' "$@"\n')
        wrapped_good = run("wrapped-libstdcxx-abi-matching", "run", "--diagnostics=off",
                           "files", cwd=wrapped_project, env=wrapped_env)
        if b"FILES_OK" not in wrapped_good.stdout:
            raise RuntimeError("corrected compiler wrapper did not execute Files")
        dynamic_project = workspace / "environment controlled compiler consumer"
        dynamic_project.mkdir()
        shutil.copy2(fixture / "files.cpp", dynamic_project / "files.cpp")
        (dynamic_project / "vix.toml").write_text(
            'format=1\n[project]\nname="dynamic-abi"\n'
            '[[targets]]\nname="files"\nkind="executable"\nsources=["files.cpp"]\n'
            '[targets.sdk]\nprivate=["Files"]\n')
        dynamic_wrapper = workspace / "dynamic-g++"
        dynamic_wrapper.write_text(
            '#!/bin/sh\nexec /usr/bin/g++ -D_GLIBCXX_USE_CXX11_ABI="${VIX_TEST_ABI_MODE}" "$@"\n')
        dynamic_wrapper.chmod(0o755)
        dynamic_env = dict(environment, CXX=str(dynamic_wrapper),
                           VIX_TEST_ABI_MODE=sdk_metadata["libstdcxx_abi"])
        dynamic_good = run("dynamic-wrapper-matching", "run", "--diagnostics=off",
                           "files", cwd=dynamic_project, env=dynamic_env)
        if b"FILES_OK" not in dynamic_good.stdout:
            raise RuntimeError("environment-controlled wrapper did not execute Files")
        dynamic_artifacts = list((dynamic_project / ".vix/build").rglob("backend/files"))
        if len(dynamic_artifacts) != 1:
            raise RuntimeError("environment-controlled wrapper has no unique prior artifact")
        prior_digest = hashlib.sha256(dynamic_artifacts[0].read_bytes()).hexdigest()
        (dynamic_project / "files.cpp").write_text(
            (dynamic_project / "files.cpp").read_text() + "\n// force ABI-sensitive rebuild\n")
        dynamic_bad_env = dict(dynamic_env, VIX_TEST_ABI_MODE=mismatched_abi)
        dynamic_bad = subprocess.run([str(cli), "build", "files"],
                                     cwd=dynamic_project, env=dynamic_bad_env,
                                     capture_output=True, timeout=30)
        observations.append({"case": "dynamic-libstdcxx-abi-mismatch-rejected",
                             "status": dynamic_bad.returncode,
                             "stdout": dynamic_bad.stdout.decode(errors="replace"),
                             "stderr": dynamic_bad.stderr.decode(errors="replace")})
        preserved = subprocess.run([str(dynamic_artifacts[0])], cwd=dynamic_project,
                                   capture_output=True, timeout=20)
        if dynamic_bad.returncode == 0 or b"uses compiler libstdc++ ABI" not in dynamic_bad.stderr or \
                len(list((dynamic_project / ".vix/build").rglob("backend/files"))) != 1 or \
                hashlib.sha256(dynamic_artifacts[0].read_bytes()).hexdigest() != prior_digest or \
                preserved.returncode != 0 or b"FILES_OK" not in preserved.stdout:
            raise RuntimeError("environment-controlled ABI change replaced the prior executable")
        clang = shutil.which("clang++")
        if clang:
            clang_project = workspace / "clang SDK consumer"
            shutil.copytree(project, clang_project,
                            ignore=shutil.ignore_patterns(".vix"))
            clang_env = dict(environment, CXX=clang)
            for name in ("standard", "files", "process", "network",
                         "concurrency", "http", "tls", "https",
                         "transport_app", "tls_shared_app"):
                executed = run(f"clang-{name}", "run", "--diagnostics=off", name,
                               cwd=clang_project, env=clang_env)
                expected = {"standard": b"STANDARD_OK", "files": b"FILES_OK",
                            "process": b"PROCESS_OK", "network": b"NETWORK_OK",
                            "concurrency": b"CONCURRENCY_OK",
                            "transport_app": b"TRANSPORT_OK",
                            "tls_shared_app": b"TLS_SHARED_OK"}.get(name)
                if expected and expected not in executed.stdout:
                    raise RuntimeError(f"Clang {name} SDK operation did not execute")
            direct_env = dict(clang_env, PATH="/nonexistent")
            direct_env.pop("LD_LIBRARY_PATH", None)
            for name in ("tls", "https", "tls_shared_app"):
                artifacts = list((clang_project / ".vix/build").rglob(f"backend/{name}"))
                if len(artifacts) != 1:
                    raise RuntimeError(f"Clang {name} executable is unavailable")
                direct = subprocess.run([str(artifacts[0])], cwd=clang_project,
                                        env=direct_env, capture_output=True, timeout=30)
                observations.append({"case": f"clang-direct-{name}",
                                     "status": direct.returncode,
                                     "stdout": direct.stdout.decode(errors="replace"),
                                     "stderr": direct.stderr.decode(errors="replace")})
                if direct.returncode or (name == "tls_shared_app" and
                                         b"TLS_SHARED_OK" not in direct.stdout):
                    raise RuntimeError(f"Clang {name} executable did not run independently")
            cross_project = workspace / "unsupported cross target"
            cross_project.mkdir()
            (cross_project / "vix.toml").write_text(
                'format=1\n[project]\nname="cross-target"\n'
                '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
            )
            (cross_project / "main.cpp").write_text('int main() { return 0; }\n')
            cross_compiler = workspace / "clang-aarch64"
            cross_compiler.write_text(
                '#!/bin/sh\nexec ' + shlex.quote(clang) +
                ' --target=aarch64-linux-gnu "$@"\n'
            )
            cross_compiler.chmod(0o755)
            cross_env = dict(environment, CXX=str(cross_compiler))
            cross_result = subprocess.run([str(cli), "build", "app"],
                                          cwd=cross_project, env=cross_env,
                                          capture_output=True, timeout=30)
            observations.append({"case": "clang-cross-target-rejected",
                                 "status": cross_result.returncode,
                                 "stdout": cross_result.stdout.decode(errors="replace"),
                                 "stderr": cross_result.stderr.decode(errors="replace")})
            if cross_result.returncode == 0 or \
                    b"requires a Linux compiler targeting the host architecture" not in cross_result.stderr or \
                    list((cross_project / ".vix/build").rglob("backend/app")):
                raise RuntimeError("private native planner accepted an unqualified cross target")
        if args.trace:
            trace = (workspace / "build.execve").read_text()
            if re.search(r'execve\("[^"]*/(?:cmake|ninja)"', trace, re.IGNORECASE):
                raise RuntimeError("private native consumer executed CMake or Ninja")
        run("warm-build", "build", "-j", "1")
        for name in ("standard", "files", "process", "network", "concurrency", "http",
                     "tls", "https", "transport_app", "tls_shared_app"):
            result = run(f"run-{name}", "run", "--diagnostics=off", name)
            expected = {"standard": b"STANDARD_OK", "files": b"FILES_OK", "process": b"PROCESS_OK",
                        "network": b"NETWORK_OK", "concurrency": b"CONCURRENCY_OK",
                        "transport_app": b"TRANSPORT_OK",
                        "tls_shared_app": b"TLS_SHARED_OK"}.get(name)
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
        backend = http.parent
        deployment = workspace / "deployed native artifacts with spaces"
        deployment.mkdir()
        shutil.copytree(backend / ".vix-runtime", deployment / ".vix-runtime",
                        symlinks=True)
        runtime_environment = {"HOME": str(workspace / "home"),
                               "PATH": str(tools)}
        for name in ("tls", "https"):
            artifact = backend / name
            dynamic = subprocess.check_output(["/usr/bin/readelf", "-d", str(artifact)],
                                              text=True)
            runpaths = re.findall(r"\((?:RUNPATH|RPATH)\).*?\[(.*?)\]", dynamic)
            if not any("$ORIGIN/.vix-runtime/" in path for path in runpaths) or \
                    any(str(sdk) in path for path in runpaths):
                raise RuntimeError(f"native {name} lacks a relocatable managed runtime path")
            shutil.copy2(artifact, deployment / name)
            direct = subprocess.run([str(deployment / name)], cwd=deployment,
                                    env=runtime_environment, capture_output=True,
                                    timeout=30)
            observations.append({"case": f"deployed-native-{name}",
                                 "status": direct.returncode,
                                 "stdout": direct.stdout.decode(errors="replace"),
                                 "stderr": direct.stderr.decode(errors="replace")})
            if direct.returncode:
                raise RuntimeError(f"relocated native {name} did not execute")
            loaded = subprocess.check_output(["/usr/bin/ldd", str(deployment / name)],
                                             env=runtime_environment, text=True)
            if str(deployment / ".vix-runtime") not in loaded:
                raise RuntimeError(f"relocated native {name} did not load managed runtime libraries")
        shared = backend / "libtls_shared.so"
        shared_app = backend / "tls_shared_app"
        app_dynamic = subprocess.check_output(["/usr/bin/readelf", "-d", str(shared_app)],
                                              text=True)
        library_dynamic = subprocess.check_output(["/usr/bin/readelf", "-d", str(shared)],
                                                  text=True)
        if "libssl.so" in app_dynamic or "libcrypto.so" in app_dynamic or \
                "libssl.so" not in library_dynamic or \
                "$ORIGIN/.vix-runtime/" not in library_dynamic:
            raise RuntimeError("private TLS shared-library usage leaked or lacks runtime metadata")
        shutil.copy2(shared, deployment / shared.name)
        shutil.copy2(shared_app, deployment / shared_app.name)
        shared_direct = subprocess.run([str(deployment / shared_app.name)],
                                       cwd=deployment, env=runtime_environment,
                                       capture_output=True, timeout=30)
        observations.append({"case": "deployed-native-tls-shared",
                             "status": shared_direct.returncode,
                             "stdout": shared_direct.stdout.decode(errors="replace"),
                             "stderr": shared_direct.stderr.decode(errors="replace")})
        if shared_direct.returncode or b"TLS_SHARED_OK" not in shared_direct.stdout:
            raise RuntimeError("relocated native private TLS shared library did not execute")
        shared_loaded = subprocess.check_output(
            ["/usr/bin/ldd", str(deployment / shared.name)],
            env=runtime_environment, text=True)
        if str(deployment / ".vix-runtime") not in shared_loaded:
            raise RuntimeError("relocated private TLS shared library loaded unmanaged SSL/Crypto")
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
        prior_tls = hashlib.sha256((backend / "tls").read_bytes()).hexdigest()
        tls_dynamic = subprocess.check_output(["/usr/bin/readelf", "-d", str(backend / "tls")],
                                              text=True)
        runtime_path = re.search(r"\$ORIGIN/(\.vix-runtime/[^:\]]+)", tls_dynamic)
        if runtime_path is None:
            raise RuntimeError("native TLS artifact has no managed runtime search path")
        managed_ssl = backend / runtime_path.group(1) / "libssl.so.3"
        if not managed_ssl.is_file():
            raise RuntimeError("native TLS artifact's managed SSL library is missing")
        with managed_ssl.open("ab") as output:
            output.write(b"tampered by native runtime regression")
        rejected = subprocess.run([str(cli), "build", "tls"], cwd=project,
                                  env=environment, capture_output=True,
                                  timeout=30)
        observations.append({"case": "native-runtime-tamper-rejected",
                             "status": rejected.returncode,
                             "stdout": rejected.stdout.decode(errors="replace"),
                             "stderr": rejected.stderr.decode(errors="replace")})
        if rejected.returncode == 0 or b"changed outside Vix" not in rejected.stderr or \
                hashlib.sha256((backend / "tls").read_bytes()).hexdigest() != prior_tls:
            raise RuntimeError("tampered native runtime library replaced a valid artifact")
        print(json.dumps({"cases": len(observations), "result": "PASS",
                          "sdk": str(sdk)}, sort_keys=True))
    finally:
        (workspace / "observations.json").write_text(json.dumps(observations, indent=2))
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    main()
