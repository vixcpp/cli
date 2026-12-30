"""Use CMake's installed NDK configuration and verify actual target artifacts."""
import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import tomllib

from QualificationTools import require_tool_inputs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--toolchain", type=Path)
    args = parser.parse_args()
    configured = require_tool_inputs([('VIX_CLI_TEST_ANDROID_TOOLCHAIN', args.toolchain)])
    args.toolchain = Path(configured[0])
    cli = args.cli.absolute()
    ndk = args.toolchain.absolute().parents[3]
    toolchain = ndk / "build/cmake/android.toolchain.cmake"
    assert toolchain.is_file(), toolchain
    with tempfile.TemporaryDirectory(prefix="vix external Android ") as directory:
        root = Path(directory)
        env = dict(os.environ, HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                   XDG_CONFIG_HOME=str(root / "config"), NO_COLOR="1", CCACHE_DISABLE="1")
        for key in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "CMAKE_TOOLCHAIN_FILE",
                    "VIX_SELECTED_SDK_PREFIX", "VIX_REGISTRY_TOKEN"):
            env.pop(key, None)

        def run(project, *arguments, ok=True):
            result = subprocess.run([str(cli), "build", "--dir", str(project), *arguments], env=env,
                                    capture_output=True, text=True, timeout=90)
            assert (result.returncode == 0) == ok, (arguments, result.returncode, result.stdout, result.stderr)
            return result.stdout + result.stderr

        cases = (("arm64-v8a", "aarch64-unknown-linux-android21", 183, 2),
                 ("armeabi-v7a", "armv7-unknown-linux-androideabi21", 40, 1),
                 ("x86", "i686-unknown-linux-android21", 3, 1),
                 ("x86_64", "x86_64-unknown-linux-android21", 62, 2))
        for abi, triple, machine, elf_class in cases:
            project = root / ("project " + abi)
            project.mkdir()
            (project / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.23)\nproject(external_android LANGUAGES C CXX)\n"
                "add_library(base STATIC base.c)\nset_target_properties(base PROPERTIES POSITION_INDEPENDENT_CODE ON)\n"
                "add_library(shared SHARED shared.cpp)\ntarget_link_libraries(shared PRIVATE base)\n"
                "add_executable(app main.cpp)\ntarget_link_libraries(app PRIVATE shared)\n")
            (project / "base.c").write_text("int base(void){return 41;}\n")
            (project / "shared.cpp").write_text('extern "C" int base(void);extern "C" int shared(void){return base();}\n')
            (project / "main.cpp").write_text('extern "C" int shared(void);int main(){return shared()!=41;}\n')
            (project / "CMakePresets.json").write_text(json.dumps({"version": 6, "configurePresets": [{
                "name": "Debug", "generator": "Ninja", "toolchainFile": str(toolchain),
                "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug", "ANDROID_ABI": abi,
                                   "ANDROID_PLATFORM": "android-21", "ANDROID_STL": "c++_static"}}]}))
            command = ("--platform", triple)
            run(project, *command)
            backends = list((project / ".vix/build").glob("*/backend"))
            assert len(backends) == 1, backends
            backend = backends[0]
            context = tomllib.loads((backend.parent / "context.toml").read_text())
            assert context["platform"] == triple and context["compiler_identity"] == "cmake-configured", context
            assert context["compiler_identity_provenance"] == "configuration-inputs", context
            assert not (backend / "vix-toolchain.cmake").exists(), "Vix overrode CMake's NDK toolchain"
            index_path = max((backend / ".cmake/api/v1/reply").glob("index-*.json"), key=lambda p: p.stat().st_mtime_ns)
            reply = json.loads(index_path.read_text())["reply"]["client-vix"]["toolchains-v1"]
            facts = json.loads((index_path.parent / reply["jsonFile"]).read_text())["toolchains"]
            assert {entry["language"] for entry in facts} == {"C", "CXX"}, facts
            assert all(str(ndk) in entry["compiler"]["path"] and "android" in entry["compiler"]["target"] and
                       entry["compiler"]["target"].endswith("21") for entry in facts), facts
            files = [backend / "app", backend / "libshared.so", backend / "libbase.a"]
            for artifact in files[:2]:
                data = artifact.read_bytes()
                assert data[:4] == b"\x7fELF" and data[4] == elf_class and struct.unpack_from("<H", data, 18)[0] == machine, artifact
            assert files[2].read_bytes().startswith(b"!<arch>\n")
            before = [(p, p.stat().st_mtime_ns, p.read_bytes()) for p in files]
            run(project, *command)
            assert before == [(p, p.stat().st_mtime_ns, p.read_bytes()) for p in files], "warm CMake Android build republished outputs"
            wrong = "x86_64-unknown-linux-android21" if machine != 62 else "aarch64-unknown-linux-android21"
            rejected = run(project, "--platform", wrong, ok=False)
            assert "does not match --platform" in rejected, rejected
            if machine == 183:
                # A stale/foreign final file must not become a successful warm build.
                shutil.copyfile(cli, files[0])
                incompatible = run(project, *command, ok=False)
                assert "artifact does not satisfy --platform" in incompatible, incompatible
                files[0].unlink()
                run(project, *command)
                # Explicit arguments and environment toolchains have the same
                # authority as a preset; no triplet GCC binaries are needed.
                (project / "CMakePresets.json").unlink()
                options = ("--cmake=-DANDROID_ABI=arm64-v8a", "--cmake=-DANDROID_PLATFORM=android-21", "--cmake=-DANDROID_STL=c++_static")
                run(project, *command, "--cmake=-DCMAKE_TOOLCHAIN_FILE=" + str(toolchain), *options)
                env["CMAKE_TOOLCHAIN_FILE"] = str(toolchain)
                run(project, *command, *options)
                env.pop("CMAKE_TOOLCHAIN_FILE")
        if shutil.which("gcc") and shutil.which("g++"):
            # GCC ignores CMAKE_<LANG>_COMPILER_TARGET. A target property alone
            # must not certify the host compiler as an Android compiler.
            project = root / "ignored compiler target"; project.mkdir()
            (project / "CMakeLists.txt").write_text("cmake_minimum_required(VERSION 3.23)\nproject(ignored LANGUAGES CXX)\nadd_executable(app main.cpp)\n")
            (project / "main.cpp").write_text("int main(){return 0;}\n")
            target = "aarch64-unknown-linux-android21"
            ignored = run(project, "--platform", target, "--cmake=-DCMAKE_CXX_COMPILER=" + shutil.which("g++"),
                          "--cmake=-DCMAKE_CXX_COMPILER_TARGET=" + target, ok=False)
            assert "does not match --platform" in ignored, ignored
        print("external CMake Android: four real NDK ABI builds, configured compiler provenance, preset/argument/environment authority, warm reuse and false-success rejection passed; device execution NOT RUN")


if __name__ == "__main__":
    main()
