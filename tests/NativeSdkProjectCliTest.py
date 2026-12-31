"""Consume a declarative SDK through actual native targets and standalone files.

The small ELF producer is a Linux integration fixture, not a qualified SDK
distribution or a substitute for execution on Windows and macOS.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "real ELF SDK fixture")
class NativeSdkProject(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vix native SDK é ")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.compiler = os.environ.get("VIX_EMISSION_TEST_COMPILER") or shutil.which("g++")
        self.assertIsNotNone(self.compiler, "a C++ compiler is required")
        self.log = self.root / "compiler.jsonl"
        self.forbidden = self.root / "forbidden-build-tool"
        self.marker = self.root / "execution markers" / "executed"
        self.marker.parent.mkdir()
        self.tools = self.root / "tools"
        self.tools.mkdir()
        wrapper = self.tools / "compiler with spaces"
        wrapper.write_text("#!" + sys.executable + "\nimport os,sys,json\n" +
            "with open(" + repr(str(self.log)) + ", 'a') as log: log.write(json.dumps(sys.argv[1:])+'\\n')\n" +
            "os.execv(" + repr(self.compiler) + ", [" + repr(self.compiler) + "]+sys.argv[1:])\n")
        wrapper.chmod(0o700)
        for name in ("cmake", "ctest", "ninja"):
            path = self.tools / name
            path.write_text("#!" + sys.executable + "\nfrom pathlib import Path\n" +
                "Path(" + repr(str(self.forbidden)) + ").write_text(" + repr(name) + ")\nraise SystemExit(99)\n")
            path.chmod(0o700)
        self.env = dict(os.environ, CXX=str(wrapper), CC=shutil.which("gcc") or "gcc",
            PATH=str(self.tools) + os.pathsep + os.environ.get("PATH", ""),
            HOME=str(self.root / "home"), XDG_CACHE_HOME=str(self.root / "cache"),
            XDG_STATE_HOME=str(self.root / "state"), XDG_CONFIG_HOME=str(self.root / "config"),
            XDG_DATA_HOME=str(self.root / "data"), TMPDIR=str(self.root / "tmp"),
            CXXFLAGS="", CPPFLAGS="", CFLAGS="", LDFLAGS="", NO_COLOR="1", DEBUGINFOD_URLS="",
            SDK_EXECUTION_MARKER=str(self.marker))
        for name in ("VIX_SELECTED_SDK_PREFIX", "VIX_NATIVE_ENGINE_PLANNER", "CPATH",
                     "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "AR", "VIX_REGISTRY_TOKEN"):
            self.env.pop(name, None)
        for name in ("HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "TMPDIR"):
            Path(self.env[name]).mkdir()
        self.producer = self.root / "producer"
        self.producer.mkdir()
        (self.producer / "value.cpp").write_text("int sdk_value(){return 41;}\n")
        (self.producer / "dynamic.cpp").write_text('extern "C" int sdk_dynamic(){return 1;}\n')
        (self.producer / "vix.toml").write_text('format=2\n[project]\nname="sdk-producer"\n'
            '[[targets]]\nname="value"\nkind="static"\nsources=["value.cpp"]\n'
            '[[targets]]\nname="dynamic"\nkind="shared"\nsources=["dynamic.cpp"]\n')
        artifacts = {}
        for target in ("value", "dynamic"):
            output = self.invoke("build", target, "-r", "-j", "1", "-e", "artifact", cwd=self.producer)
            selected = self.outputs(output)
            self.assertEqual(len(selected), 1, output)
            artifacts[target] = selected[0][1]
        self.sdk = self.root / "SDK préfixe with spaces"
        (self.sdk / "lib").mkdir(parents=True)
        (self.sdk / "include/vix").mkdir(parents=True)
        (self.sdk / "share/vix").mkdir(parents=True)
        self.libraries = {}
        for name, artifact in artifacts.items():
            self.libraries[name] = self.sdk / "lib" / artifact.name
            shutil.copyfile(artifact, self.libraries[name])
        dynamic = self.libraries["dynamic"]
        image = subprocess.check_output(["readelf", "-d", str(dynamic)], text=True)
        runtime_name = re.search(r"\(SONAME\).*\[([^\]]+)\]", image)
        self.assertIsNotNone(runtime_name, "native shared producer did not set a loader identity")
        systems = re.findall(r"\(NEEDED\).*\[([^\]]+)\]", image)
        (self.sdk / "include/vix/fixture.hpp").write_text('int sdk_value();\nextern "C" int sdk_dynamic();\n')
        self.document = ('format=2\n[project]\nname="fixture-sdk"\ncxx-standard="c++20"\n'
            '[[targets]]\nname="standard"\nkind="interface"\nincludes={interface=["include"]}\n'
            'definitions={interface=["SDK_PUBLIC=1"]}\n'
            '[[targets]]\nname="files"\nkind="static"\nartifact=' + json.dumps("lib/" + self.libraries["value"].name) + '\n'
            'uses={public=["standard"]}\n'
            '[[targets]]\nname="process"\nkind="shared"\nartifact=' + json.dumps("lib/" + dynamic.name) + '\n'
            'uses={public=["standard"]}\n'
            'runtime={name=' + json.dumps(runtime_name[1]) + ',system=' + json.dumps(systems) + '}\n')
        (self.sdk / "vix.toml").write_text(self.document)
        triple = subprocess.check_output([self.compiler, "-dumpmachine"], text=True).strip()
        architecture = {"x86_64": "x86_64", "aarch64": "aarch64"}.get(triple.split("-")[0])
        self.assertIsNotNone(architecture, "this ELF fixture requires an x86-64 or ARM64 host compiler")
        macros = subprocess.check_output([self.compiler, "-dM", "-E", "-x", "c++", "-include", "string", "-"],
            input="", text=True, env=self.env)
        abi = re.search(r"^#define _GLIBCXX_USE_CXX11_ABI ([01])$", macros, re.MULTILINE)
        self.assertIsNotNone(abi, "this ELF fixture requires the observed libstdc++ ABI")
        self.metadata = dict(format=3, distribution=hashlib.sha256(self.document.encode()).hexdigest()[:40],
            platform="Linux", architecture=architecture,
            compiler_id="Clang" if "clang" in Path(self.compiler).name else "GNU",
            compiler_version=subprocess.check_output([self.compiler, "--version"], text=True).splitlines()[0],
            compiler_target=triple, binary_abi="ELF", library_architecture="", cxx_standard_library="libstdc++",
            libstdcxx_abi=abi[1], native_project_sha256=hashlib.sha256(self.document.encode()).hexdigest(),
            artifact_sha256={"lib/" + path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                            for path in self.libraries.values()}, components={
                "Standard": dict(target="standard", status="stable", cmake_target="vix::vix_standard", cmake_component="Standard"),
                "Files": dict(target="files", status="stable", cmake_target="vix::vix_files", cmake_component="Files"),
                "Process": dict(target="process", status="stable", cmake_target="vix::vix_process", cmake_component="Process")})
        (self.sdk / "share/vix/native-sdk-usage.json").write_text(json.dumps(self.metadata))
        self.env["VIX_SELECTED_SDK_PREFIX"] = str(self.sdk)
        self.consumer = self.root / "consumer"
        self.consumer.mkdir()
        self.source = self.root / "standalone files" / "main é file.cpp"
        self.source.parent.mkdir()
        source = ('#include <cstdio>\n#include <cstdlib>\n#include <vix/fixture.hpp>\n#if SDK_PUBLIC != 1\n#error incorrect SDK requirement\n#endif\n'
            'int main(){std::puts("42");if(auto*p=std::getenv("SDK_EXECUTION_MARKER")){if(auto*f=std::fopen(p,"w")){std::fclose(f);}}return sdk_value()+sdk_dynamic()-42;}\n')
        self.source.write_text(source)
        (self.consumer / "main.cpp").write_text(source)
        (self.consumer / "vix.toml").write_text('format=2\n[project]\nname="sdk-consumer"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\nsdk={private=["Files","Process"]}\n')
        self.log.write_text("")

    def invoke(self, *arguments, cwd=None, expected=0):
        result = subprocess.run([VIX, *arguments], cwd=cwd or self.source.parent, env=self.env,
            capture_output=True, text=True, timeout=45)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        self.assertFalse(self.forbidden.exists(), "native SDK consumption invoked an external build backend")
        return result.stdout + result.stderr

    def commands(self):
        return [args for args in map(json.loads, self.log.read_text().splitlines())
                if "-o" in args and "-###" not in args]

    @staticmethod
    def outputs(text):
        kinds = {"preprocessed", "assembly", "object", "artifact", "dependencies", "link-map", "disassembly"}
        return [(kind, Path(path)) for line in text.splitlines() if ": " in line
                for kind, path in [line.split(": ", 1)] if kind in kinds]

    def test_native_and_standalone_use_common_sdk_graph_and_runtime_publication(self):
        output = self.invoke("build", "app", "-r", "-j", "1", "-e", "artifact", cwd=self.consumer)
        executable = self.outputs(output)[0][1]
        run = subprocess.run([str(executable)], cwd=self.consumer, env=self.env, capture_output=True, text=True, timeout=10)
        self.assertEqual((run.returncode, run.stdout), (0, "42\n"), run.stderr)
        initial = self.commands()
        self.assertEqual(sum("-c" in args for args in initial), 1, "SDK imports were compiled again")
        self.invoke("build", "app", "-r", "-j", "1", "-e", "artifact", cwd=self.consumer)
        self.assertEqual(self.commands(), initial, "warm native SDK target repeated compiler work")
        self.assertIn("42\n", self.invoke(self.source.name, "--diagnostics=off"))
        self.assertTrue(self.marker.is_file())
        direct = self.commands()
        self.invoke(self.source.name, "--diagnostics=off")
        self.assertEqual(self.commands(), direct, "warm native SDK script repeated compiler work")
        self.marker.unlink()
        outputs = self.outputs(self.invoke(self.source.name, "-r", "-e", "all"))
        self.assertEqual({kind for kind, _ in outputs}, {"preprocessed", "assembly", "object", "artifact"})
        self.assertTrue(all(path.is_file() for _, path in outputs))
        self.assertFalse(self.marker.exists(), "source emission executed the program")
        self.assertFalse((self.source.parent / ".vix").exists(), "standalone SDK wrote build state beside sources")
        publication = self.root / "publication"
        publication.mkdir()
        destination = publication / "published executable"
        self.invoke("build", self.source.name, "-r", "-o", str(destination))
        relocated = self.root / "relocated output"
        # Preserve the publisher's complete directory layout and relative
        # runtime aliases rather than depending on an implementation spelling.
        shutil.copytree(publication, relocated, symlinks=True)
        run = subprocess.run([str(relocated / destination.name)], cwd=relocated, env=self.env,
            capture_output=True, text=True, timeout=10)
        self.assertEqual((run.returncode, run.stdout), (0, "42\n"), run.stderr)
        before = self.commands()
        changed = self.libraries["value"]
        original = changed.read_bytes()
        timestamp = changed.stat()
        changed.write_bytes(b"invalid SDK content")
        os.utime(changed, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
        failure = self.invoke("build", "app", "-r", "-j", "1", "-e", "artifact", cwd=self.consumer, expected=2)
        self.assertIn("SHA-256", failure)
        self.assertEqual(self.commands(), before, "corrupt SDK content reached compilation")
        changed.write_bytes(original)
        os.utime(changed, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
        self.invoke("build", "app", "-r", "-j", "1", "-e", "artifact", cwd=self.consumer)
        self.assertEqual(self.commands(), before, "valid SDK recovery lost warm artifacts")
        (self.sdk / "vix.toml").write_text(self.document + "\n# modified SDK document\n")
        failure = self.invoke(self.source.name, "-e", "object", expected=1)
        self.assertIn("expected SHA-256", failure)
        self.assertEqual(self.commands(), before, "a stale SDK document reached compilation")

    def test_sdk_locator_retargeted_after_frontend_load_is_rejected(self):
        alternative = self.root / "alternative SDK"
        shutil.copytree(self.sdk, alternative)
        header = alternative / "include/vix/fixture.hpp"
        header.write_text("#undef SDK_PUBLIC\n#define SDK_PUBLIC 2\n" + header.read_text())
        alias = self.root / "selected SDK alias"
        alias.symlink_to(self.sdk, target_is_directory=True)
        self.env["VIX_SELECTED_SDK_PREFIX"] = str(alias)
        once = self.root / "retarget once"
        once.touch()
        wrapper = Path(self.env["CXX"])
        original = wrapper.read_text()
        trigger = ("if '-dM' in sys.argv and os.path.exists(" + repr(str(once)) + "):\n" +
            " os.unlink(" + repr(str(once)) + ")\n os.unlink(" + repr(str(alias)) + ")\n" +
            " os.symlink(" + repr(str(alternative)) + ", " + repr(str(alias)) + ")\n")
        wrapper.write_text(original.replace("os.execv(", trigger + "os.execv(", 1))
        result = subprocess.run([VIX, self.source.name, "--diagnostics=off"], cwd=self.source.parent,
            env=self.env, capture_output=True, text=True, timeout=45)
        failure = result.stdout + result.stderr
        self.assertFalse(once.exists(), "fixture did not reach actual toolchain observation")
        self.assertEqual(alias.resolve(), alternative.resolve())
        self.assertEqual(result.returncode, 2, failure)
        self.assertFalse(self.forbidden.exists(), "SDK locator failure invoked an external build backend")
        self.assertIn("SDK source locator changed after loading", failure)
        self.assertFalse(any("-c" in arguments for arguments in self.commands()),
                         "a stale SDK locator reached consumer compilation")


if __name__ == "__main__":
    unittest.main()
