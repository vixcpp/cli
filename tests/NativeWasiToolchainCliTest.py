"""Real runtime-free WASI modules through Engine-backed CLI paths; no target execution."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

from QualificationTools import require_tool_inputs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--compiler", type=Path)
    parser.add_argument("--linker", type=Path)
    parser.add_argument("--archiver", type=Path)
    args = parser.parse_args()
    configured = require_tool_inputs([('VIX_CLI_TEST_FOREIGN_CLANG', args.compiler), ('VIX_CLI_TEST_WASM_LINKER', args.linker), ('VIX_CLI_TEST_WASI_ARCHIVER', args.archiver)])
    args.compiler = Path(configured[0])
    args.linker = Path(configured[1])
    args.archiver = Path(configured[2])
    cli, compiler, linker, archiver = (str(p.absolute()) for p in (args.cli, args.compiler, args.linker, args.archiver))
    with tempfile.TemporaryDirectory(prefix="vix CLI WASI modules ") as directory:
        fixture = Path(directory)
        tools = fixture / "configured tools"
        tools.mkdir()
        for bits in (32, 64):
            project = fixture / f"project {bits}"
            project.mkdir()
            cc, cxx = (tools / f"wasm{bits}-wasi-{suffix}" for suffix in ("clang", "clang++"))
            cc.symlink_to(compiler)
            cxx.symlink_to(compiler)
            env = dict(os.environ, CXX=str(cxx), CC=str(cc), AR=archiver, CPPFLAGS="", CFLAGS="", CXXFLAGS="", LDFLAGS="",
                       HOME=str(fixture / "home"), XDG_CACHE_HOME=str(fixture / "cache"), XDG_CONFIG_HOME=str(fixture / "config"),
                       NO_COLOR="1", CPATH="", C_INCLUDE_PATH="", CPLUS_INCLUDE_PATH="")
            for name in ("VIX_SELECTED_SDK_PREFIX", "VIX_NATIVE_ENGINE_PLANNER", "VIX_REGISTRY_TOKEN"):
                env.pop(name, None)
            triple = subprocess.check_output([str(cxx), "-dumpmachine"], text=True, env=env).strip()
            (project / "vix.toml").write_text('format=2\n[project]\nname="wasi-cli"\n[[targets]]\nname="base"\nkind="static"\nsources=["base.cpp"]\n'
                                              '[[targets]]\nname="app"\nkind="executable"\nsources=["entry.c"]\nuses={private=["base"]}\n')
            (project / "base.cpp").write_text('#ifdef SELECTED_ONLY\n#error compiler flags leaked to dependency\n#endif\nextern "C" int base(void){return 41;}\n')
            (project / "entry.c").write_text('#ifndef SELECTED_ONLY\n#error selected compiler flags missing\n#endif\nint base(void);volatile int result;void _start(void){result=base();}\n')

            def run(*command, cwd=project, ok=True):
                result = subprocess.run([cli, *command], cwd=cwd, env=env, capture_output=True, text=True, timeout=60)
                assert (result.returncode == 0) == ok, (command, result.returncode, result.stdout, result.stderr)
                return result.stdout + result.stderr

            def outputs(text):
                kinds = {"preprocessed", "assembly", "object", "artifact", "link-map", "dependencies", "disassembly"}
                return [(kind, Path(path)) for line in text.splitlines() if ": " in line
                        for kind, path in [line.split(": ", 1)] if kind in kinds]

            command = ("build", "app", "-r", "--platform=" + triple, "-c", "-DSELECTED_ONLY=1",
                       "-l", "-nostdlib", "-fuse-ld=" + linker, "-e", "artifact,link-map")
            first = outputs(run(*command))
            assert {kind for kind, _ in first} == {"artifact", "link-map"}, first
            module = next(path for kind, path in first if kind == "artifact")
            assert module.suffix == ".wasm" and module.read_bytes().startswith(b"\0asm\1\0\0\0")
            before = [(p, p.stat().st_mtime_ns, hashlib.sha256(p.read_bytes()).hexdigest()) for _, p in first]
            warm = run(*command, "--verbose")
            assert "Up to date" in warm and "Compiling " not in warm and "Linking " not in warm, warm
            assert before == [(p, p.stat().st_mtime_ns, hashlib.sha256(p.read_bytes()).hexdigest()) for p, _, _ in before]
            env["LDFLAGS"] = "-nostdlib -fuse-ld=" + linker
            inherited = outputs(run("build", "app", "-r", "--platform=" + triple, "-c", "-DSELECTED_ONLY=1", "-e", "artifact"))
            assert len(inherited) == 1 and inherited[0][0] == "artifact", inherited
            env["LDFLAGS"] = ""
            mismatch = run("build", "app", "-p", "aarch64-unknown-linux-android21", "-e", "object", ok=False)
            assert "must match" in mismatch, mismatch
            standalone = fixture / f"standalone {bits}"
            standalone.mkdir()
            source = standalone / "module source.cpp"
            source.write_text('extern "C" {volatile int value=41;void _start(void){value=value+1;}}\n')
            emitted = outputs(run(source.name, "--platform=" + triple, "-l", "-nostdlib", "-fuse-ld=" + linker,
                                  "-e", "all", cwd=standalone))
            assert {kind for kind, _ in emitted} == {"preprocessed", "assembly", "object", "artifact"}, emitted
            assert all(p.is_file() for _, p in emitted)
            assert not (standalone / ".vix").exists()
            destination = fixture / f"standalone output {bits}.wasm"
            scalar = outputs(run("build", source.name, "--platform=" + triple, "-l", "-nostdlib", "-fuse-ld=" + linker,
                                 "-e", "artifact", "-o", str(destination), cwd=standalone))
            assert scalar == [("artifact", destination)] and destination.read_bytes().startswith(b"\0asm\1\0\0\0"), scalar
        print("WASI CLI: real wasm32/wasm64 modules, C/C++ transitive archives, argument scope, map, warm reuse and standalone emission passed; SDK libc/libc++ and target execution NOT RUN")


if __name__ == "__main__":
    main()
