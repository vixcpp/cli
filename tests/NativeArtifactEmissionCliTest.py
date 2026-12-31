"""Exercise artifact selection through the actual CLI and native Engine backend."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


class NativeArtifactEmission(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vix emission cli ")
        self.addCleanup(self.temporary.cleanup)
        self.fixture = Path(self.temporary.name)
        self.root = self.fixture / "source files"
        self.root.mkdir()
        self.log = self.fixture / "compiler.jsonl"
        compiler = os.environ.get("VIX_EMISSION_TEST_COMPILER") or shutil.which("g++")
        self.assertIsNotNone(compiler, "the native backend fixture requires a compiler")
        wrapper = self.fixture / "compiler with spaces"
        wrapper.write_text("#!" + sys.executable + "\nimport os,sys,json\n" +
            "with open(" + repr(str(self.log)) + ",'a') as log: log.write(json.dumps(sys.argv[1:])+'\\n')\n" +
            "os.execv(" + repr(compiler) + ",[" + repr(compiler) + "]+sys.argv[1:])\n")
        wrapper.chmod(0o700)
        self.env = dict(os.environ, CXX=str(wrapper), CXXFLAGS="", CPPFLAGS="", CFLAGS="", LDFLAGS="",
            HOME=str(self.fixture / "home"), XDG_CACHE_HOME=str(self.fixture / "cache"),
            NO_COLOR="1", DEBUGINFOD_URLS="")
        for name in ("VIX_NATIVE_ENGINE_PLANNER", "VIX_SELECTED_SDK_PREFIX", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "AR", "VIX_REGISTRY_TOKEN"):
            self.env.pop(name, None)
        (self.root / "include space").mkdir()
        (self.root / "include space/value.hpp").write_text("inline constexpr int value=41;\n")
        self.source = self.root / "main file.cpp"
        self.source.write_text('#include <cstdio>\n#include "include space/value.hpp"\n'
            'int main(){if(auto *file=std::fopen("executed","w")){std::fputs("executed",file);std::fclose(file);}return value-41;}\n')

    def invoke(self, *arguments, expected=0):
        result = subprocess.run([VIX, *arguments], cwd=self.root, env=self.env,
            capture_output=True, text=True, timeout=45)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result.stdout + result.stderr

    def actual_commands(self):
        if not self.log.exists():
            return []
        return [args for args in map(json.loads, self.log.read_text().splitlines()) if "-o" in args and "-###" not in args]

    def outputs(self, text):
        categories = {"preprocessed", "assembly", "object", "artifact", "dependencies", "link-map", "disassembly"}
        return [(name, Path(path)) for line in text.splitlines() if ": " in line
            for name, path in [line.split(": ", 1)] if name in categories]

    def test_short_long_forms_output_ownership_and_no_execution(self):
        for arguments in (("-e", "object"), ("-e=object",), ("--emit", "object"), ("--emit=object",)):
            outputs = self.outputs(self.invoke("build", self.source.name, *arguments))
            self.assertEqual([kind for kind, _ in outputs], ["object"])
            self.assertTrue(outputs[0][1].is_file())
            self.assertFalse((self.root / "executed").exists())
        self.assertFalse((self.root / ".vix").exists(), "standalone emission wrote build state beside sources")
        for args in self.actual_commands():
            self.assertIn("-c", args, "object-only emission invoked a linker")
        before = len(self.actual_commands())
        self.invoke("build", self.source.name, "-e", "object")
        self.assertEqual(len(self.actual_commands()), before, "warm object emission repeated compiler work")
        output = self.root / "listing with spaces.s"
        self.invoke("build", self.source.name, "--emit=assembly", "-o", output.name)
        self.assertTrue(output.is_file())
        before = len(self.actual_commands())
        self.invoke("build", self.source.name, "--emit=assembly", "-o", output.name)
        self.assertEqual(len(self.actual_commands()), before, "owned -o output invalidated its own source namespace")
        output.write_text("maintainer data")
        self.invoke("build", self.source.name, "-e=assembly", "--out=" + output.name, expected=1)
        self.assertEqual(output.read_text(), "maintainer data")
        before = len(self.actual_commands())
        self.invoke("build", self.source.name, "-e=all", "-o", "ambiguous", expected=2)
        self.assertEqual(len(self.actual_commands()), before)
        all_outputs = self.outputs(self.invoke(self.source.name, "-e", "all"))
        self.assertEqual({kind for kind, _ in all_outputs}, {"preprocessed", "assembly", "object", "artifact"})
        self.assertFalse((self.root / "executed").exists(), "direct source emission executed the program")
        self.invoke(self.source.name, "--diagnostics=off")
        self.assertTrue((self.root / "executed").is_file(), "ordinary direct source stopped running its program")

    def test_include_namespace_changes_with_restored_directory_times(self):
        priority = self.root / "priority"
        fallback = self.root / "fallback"
        priority.mkdir(); fallback.mkdir()
        (fallback / "value.hpp").write_text("inline constexpr int value=41;\n")
        self.source.write_text("#include <value.hpp>\nint main(){return value;}\n")
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="include-search"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\n'
            'includes={private=["priority","fallback"]}\n')
        def build_value(expected):
            result = self.outputs(self.invoke("build", "app", "-r", "-e", "artifact"))
            self.assertEqual(len(result), 1)
            self.assertEqual(subprocess.run([str(result[0][1])], env=self.env, timeout=10).returncode, expected)
        build_value(41)
        timestamp = priority.stat()
        (priority / "value.hpp").write_text("inline constexpr int value=42;\n")
        os.utime(priority, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
        build_value(42)
        before = len(self.actual_commands())
        build_value(42)
        self.assertEqual(len(self.actual_commands()), before, "unchanged namespace repeated compiler/linker work")
        (priority / "value.hpp").unlink()
        os.utime(priority, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
        build_value(41)

    def test_unsupported_cross_options_are_never_ignored(self):
        for native in (False, True):
            if native:
                (self.root / "vix.toml").write_text('format=2\n[project]\nname="cross-option-boundary"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\n')
            selected = "app" if native else self.source.name
            for option in (("-p", "unsupported-unknown-triple"), ("--platform=unsupported-unknown-triple",),
                           ("--target=aarch64-linux-gnu",), ("--sysroot", str(self.fixture / "sysroot with spaces"))):
                with self.subTest(native=native, option=option):
                    output = self.invoke("build", selected, "-e", "object", *option, expected=2)
                    if option[0] == "-p" or option[0].startswith("--platform"):
                        self.assertIn("-p/--platform", output)
                    else:
                        self.assertIn("Unknown build option", output)
                    self.assertFalse(self.log.exists(), "unsupported cross options started a compiler or its probe")
                    self.assertFalse((self.root / ".vix").exists(), "unsupported options created native build state")

    def test_compiler_content_changes_with_restored_metadata(self):
        compiler = os.environ.get("VIX_EMISSION_TEST_COMPILER") or shutil.which("g++")
        wrapper = Path(self.env["CXX"])
        prefix = "#!" + sys.executable + "\nimport os,sys,json\n" + (
            "with open(" + repr(str(self.log)) + ", 'a') as log: log.write(json.dumps(sys.argv[1:])+'\\n')\n")
        def configure(value):
            wrapper.write_text(prefix + "os.execv(" + repr(compiler) + ",[" + repr(compiler) +
                ",'" + "-DNATIVE_TOOL_BODY_CODE=" + str(value) + "']+sys.argv[1:])\n")
        configure(41)
        self.source.write_text("int main(){return NATIVE_TOOL_BODY_CODE;}\n")
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="compiler-bytes"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\n')
        initial = wrapper.stat()
        def check_value(expected):
            output = self.outputs(self.invoke("build", "app", "-r", "-e", "artifact"))
            self.assertEqual(len(output), 1)
            self.assertEqual(subprocess.run([str(output[0][1])], env=self.env, timeout=10).returncode, expected)
            return output[0][1]
        first = check_value(41)
        configure(42)
        os.utime(wrapper, ns=(initial.st_atime_ns, initial.st_mtime_ns))
        self.assertEqual(wrapper.stat().st_size, initial.st_size)
        self.assertEqual(wrapper.stat().st_mtime_ns, initial.st_mtime_ns)
        second = check_value(42)
        self.assertNotEqual(first, second, "compiler bytes did not separate native contexts")
        before = len(self.actual_commands())
        check_value(42)
        self.assertEqual(len(self.actual_commands()), before, "unchanged compiler repeated build work")
        configure(41)
        os.utime(wrapper, ns=(initial.st_atime_ns, initial.st_mtime_ns))
        restored_before = len(self.actual_commands())
        self.assertEqual(check_value(41), first)
        self.assertEqual(len(self.actual_commands()), restored_before, "restored compiler context was not reused")

    def test_first_compile_header_mutation_cannot_certify_cache(self):
        header = self.root / "include space/value.hpp"
        self.source.write_text('#include "include space/value.hpp"\nint main(){return value;}\n')
        enabled = self.fixture / "mutate enabled"
        enabled.touch()
        compiler = os.environ.get("VIX_EMISSION_TEST_COMPILER") or shutil.which("g++")
        wrapper = Path(self.env["CXX"])
        wrapper.write_text("#!" + sys.executable + "\nimport os,sys,json,subprocess\n" +
            "with open(" + repr(str(self.log)) + ", 'a') as log: log.write(json.dumps(sys.argv[1:])+'\\n')\n" +
            "result=subprocess.run([" + repr(compiler) + "]+sys.argv[1:])\n" +
            "if result.returncode==0 and '-c' in sys.argv and '-###' not in sys.argv and os.path.exists(" + repr(str(enabled)) + "):\n" +
            " path=" + repr(str(header)) + "\n old=os.stat(path)\n" +
            " with open(path,'w') as output: output.write('inline constexpr int value=42;\\n')\n" +
            " os.utime(path,ns=(old.st_atime_ns,old.st_mtime_ns))\n" +
            "sys.exit(result.returncode)\n")
        result = subprocess.run([VIX, "build", self.source.name, "-r", "-e", "artifact"],
            cwd=self.root, env=self.env, capture_output=True, text=True, timeout=45)
        self.assertNotEqual(result.returncode, 0, "a successful compiler certified a header mutated after reading it")
        self.assertIn("native compiler", result.stdout + result.stderr)
        self.assertFalse(self.outputs(result.stdout + result.stderr))
        self.assertTrue(any("-c" in args for args in self.actual_commands()), "mutation never reached an actual compiler")
        enabled.unlink()
        result = self.outputs(self.invoke("build", self.source.name, "-r", "-e", "artifact"))
        self.assertEqual(subprocess.run([str(result[0][1])], env=self.env, timeout=10).returncode, 42)
        before = len(self.actual_commands())
        self.invoke("build", self.source.name, "-r", "-e", "artifact")
        self.assertEqual(len(self.actual_commands()), before, "recovery did not become up to date")

    def test_selection_errors_and_forwarding_boundaries(self):
        for value in ("", "object,", ",object", "object,,assembly", "unknown", " object"):
            self.invoke("build", self.source.name, "--emit=" + value, expected=2)
        result = self.invoke("build", self.source.name, "--compiler", "-DSELECTED=1", "-O2", "--emit=assembly,object", "-e", "object")
        self.assertEqual([kind for kind, _ in self.outputs(result)], ["assembly", "object"])
        self.assertFalse((self.root / "executed").exists())
        self.assertTrue(any("-DSELECTED=1" in args and args.index("-O2") > args.index("-O0") for args in self.actual_commands()))
        for arguments in (("-c", "-E", "-e", "object"), ("-c", "-o", "escape", "-e", "object"),
                          ("-l", "-lm", "-e", "object")):
            self.invoke("build", self.source.name, *arguments, expected=2)
        self.env["VIX_SELECTED_SDK_PREFIX"] = str(self.fixture / "invalid-sdk")
        self.assertIn("Selected native SDK metadata is unavailable", self.invoke("build", self.source.name, "-e=object", expected=1))

    def test_object_emission_does_not_require_an_unbuilt_dependency_private_sdk(self):
        (self.root / "library.cpp").write_text("#error unselected_library_must_not_compile\n")
        declarations = ('format=2\n[project]\nname="sdk-emission-scope"\n'
            '[[targets]]\nname="library"\nkind="static"\nsources=["library.cpp"]\n'
            'sdk={private=["Files"]}\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\n'
            'uses={private=["library"]}\n')
        manifest = self.root / "vix.toml"
        manifest.write_text(declarations)
        outputs = self.outputs(self.invoke("build", "app", "-r", "-e", "object"))
        self.assertEqual([kind for kind, _ in outputs], ["object"])
        self.assertTrue(outputs[0][1].is_file())
        commands = self.actual_commands()
        self.assertEqual(len(commands), 1)
        self.assertIn("-c", commands[0])
        self.assertFalse((self.root / "executed").exists())
        self.invoke("build", "app", "-r", "-e", "object")
        self.assertEqual(self.actual_commands(), commands, "warm emission repeated compilation")
        for content in (declarations, declarations.replace('private=["Files"]', 'public=["Files"]')):
            manifest.write_text(content)
            arguments = ["build", "app", "-r"]
            if 'public=["Files"]' in content:
                arguments += ["-e", "object"]
            result = subprocess.run([VIX, *arguments], cwd=self.root, env=self.env,
                capture_output=True, text=True, timeout=45)
            self.assertNotEqual(result.returncode, 0, "a required SDK was silently omitted")
            self.assertIn("SDK", result.stdout + result.stderr)
            self.assertNotIn("unselected_library_must_not_compile", result.stdout + result.stderr)
            self.assertEqual(self.actual_commands(), commands, "missing SDK admission started compilation or linkage")

    def test_native_test_artifact_arguments(self):
        archive_log = self.fixture / "archiver.jsonl"
        archiver = shutil.which("ar")
        self.assertIsNotNone(archiver)
        wrapper = self.fixture / "archiver with spaces"
        wrapper.write_text("#!" + sys.executable + "\nimport os,sys,json\n" +
            "with open(" + repr(str(archive_log)) + ", 'a') as stream: stream.write(json.dumps(sys.argv[1:])+'\\n')\n" +
            "os.execv(" + repr(archiver) + ",[" + repr(archiver) + "]+sys.argv[1:])\n")
        wrapper.chmod(0o700)
        self.env["AR"] = str(wrapper)
        def archive_calls():
            return [args for args in map(json.loads, archive_log.read_text().splitlines())
                if args and args[0] == "rcs"] if archive_log.exists() else []
        for workspace in (False, True):
            with self.subTest(workspace=workspace):
                owner = self.root / "member space" if workspace else self.root
                owner.mkdir(exist_ok=True)
                marker = self.fixture / ("workspace test reached" if workspace else "project test reached")
                (owner / "consumer.cpp").write_text('#include <cstdio>\n#include <cstring>\n'
                    'int main(int argc,char**argv){if(argc!=8||std::strcmp(argv[1],"--artifacts")||*argv[7])return 10;'
                    'for(int i=2;i<6;++i){auto*f=std::fopen(argv[i],"rb");if(!f)return 11;std::fclose(f);}'
                    'auto*f=std::fopen(argv[6],"wb");if(!f)return 12;std::fputs("executed",f);std::fclose(f);return 0;}\n')
                (owner / "fixture.cpp").write_text('int main(){return 41;}\n')
                (owner / "unit.cpp").write_text('int answer(){return 41;}\n')
                targets = ('format=2\n[project]\nname="artifact-arguments"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["consumer.cpp"]\ndefault-build=false\n'
                    '[[targets]]\nname="fixture"\nkind="executable"\nsources=["fixture.cpp"]\ndefault-build=false\n'
                    '[[targets]]\nname="archive"\nkind="static"\nsources=["unit.cpp"]\ndefault-build=false\n'
                    '[[targets]]\nname="shared"\nkind="shared"\nsources=["unit.cpp"]\ndefault-build=false\n')
                if workspace:
                    (self.root / "vix.toml").write_text('format=2\n[project]\nname="workspace"\n'
                        '[[workspace.members]]\nname="part"\npath="member space"\n')
                manifest = owner / "vix.toml"
                manifest.write_text(targets)
                target_name = "part::archive" if workspace else "archive"
                archive = self.outputs(self.invoke("build", target_name, "-e", "artifact"))[0][1]
                vendor = owner / "vendor"
                vendor.mkdir(exist_ok=True)
                shutil.copyfile(archive, vendor / "payload.data")
                declaration = ('[[targets]]\nname="imported"\nkind="static"\nartifact="vendor/payload.data"\n'
                    '[[tests]]\nname="consume"\ntarget="app"\narguments=' + json.dumps(["--artifacts", str(marker), ""]) + '\n'
                    'artifact-arguments=[{position=1,target="fixture"},{position=2,target="archive"},'
                    '{position=3,target="shared"},{position=4,target="imported"}]\n')
                manifest.write_text(targets + declaration)
                marker.unlink(missing_ok=True)
                self.assertIn("1 passed, 0 failed", self.invoke("test", "--diagnostics=off"))
                self.assertEqual(marker.read_text(), "executed")
                before = len(self.actual_commands())
                archived_before = len(archive_calls())
                self.assertGreater(archived_before, 0, "fixture did not observe an actual archive operation")
                marker.unlink()
                warm_output = self.invoke("test", "--diagnostics=off")
                self.assertIn("1 passed, 0 failed", warm_output)
                self.assertEqual(marker.read_text(), "executed")
                self.assertEqual(len(self.actual_commands()), before, "warm test preparation repeated compiler or linker work")
                self.assertEqual(len(archive_calls()), archived_before, "warm test preparation repeated archiver work")
                marker.unlink()
                manifest.write_text((targets + declaration).replace('position=4', 'position=3'))
                self.assertIn("distinct", self.invoke("test", "--diagnostics=off", expected=2))
                self.assertFalse(marker.exists(), "invalid bindings executed a stale consumer")
                self.assertEqual(len(self.actual_commands()), before)
                manifest.write_text(targets + declaration)
                (owner / "fixture.cpp").write_text('#error artifact_fixture_rejected\n')
                self.assertIn("artifact_fixture_rejected", self.invoke("test", "--diagnostics=off", expected=2))
                self.assertFalse(marker.exists(), "failed fixture build executed a stale consumer")

    def test_native_artifact_path_definitions(self):
        self.source.write_text('#include <cstdio>\nint main(){auto*f=std::fopen(HELPER_PATH,"rb");'
            'if(!f)return 21;std::fclose(f);std::puts(HELPER_PATH);return 0;}\n')
        helper = self.root / "helper.cpp"
        helper.write_text('int main(){return 41;}\n')
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="paths"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\n'
            'path-definitions=[{name="HELPER_PATH",target="helper",visibility="private"}]\n'
            '[[targets]]\nname="helper"\nkind="executable"\nsources=["helper.cpp"]\ndefault-build=false\n')
        self.invoke("build", "app", "-e", "object")
        self.assertFalse(any("helper.cpp" in arg for args in self.actual_commands() for arg in args))
        app = self.outputs(self.invoke("build", "app", "-e", "artifact"))[0][1]
        helper_path = Path(subprocess.check_output([str(app)], cwd=self.root, text=True).strip())
        self.assertEqual(subprocess.run([str(helper_path)]).returncode, 41)
        before = len(self.actual_commands())
        self.invoke("build", "app", "-e", "artifact")
        self.assertEqual(len(self.actual_commands()), before)
        app_bytes = app.read_bytes()
        helper.write_text('int main(){return 42;}\n')
        self.invoke("build", "app", "-e", "artifact")
        self.assertEqual(subprocess.run([str(helper_path)]).returncode, 42)
        self.assertEqual(app.read_bytes(), app_bytes)
        self.assertFalse(any("main file.cpp" in arg for args in self.actual_commands()[before:] for arg in args))

    def test_native_release_assertions_and_compiler_constraints(self):
        self.source.write_text('#include <cassert>\nint main(){int count=0;assert(++count==1);return count==1?41:42;}\n')
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="assertion-consumer"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\n'
            'compile={private={assertions=true}}\n')
        program = self.outputs(self.invoke("build", "app", "-r", "-e", "artifact"))[0][1]
        self.assertEqual(subprocess.run([str(program)], cwd=self.root).returncode, 41)
        before = len(self.actual_commands())
        self.invoke("build", "app", "-r", "-e", "artifact")
        self.assertEqual(len(self.actual_commands()), before)
        for macro in ("-DNDEBUG", "-DNDEBUG=0", "-DNDEBUG()=0"):
            self.assertIn("assertions", self.invoke("build", "app", "-r", "-c", macro, expected=2))
            self.assertEqual(len(self.actual_commands()), before)
        self.invoke("build", "app", "-r", "-c", "-UNDEBUG", "-e", "artifact")
        self.assertEqual(subprocess.run([str(program)], cwd=self.root).returncode, 41)

    def test_native_imported_shared_runtime(self):
        self.source.write_text('int answer();int main(){return answer();}\n')
        (self.root / "library.cpp").write_text('int answer(){return 41;}\n')
        manifest = self.root / "vix.toml"
        manifest.write_text('format=2\n[project]\nname="producer"\n'
            '[[targets]]\nname="library"\nkind="shared"\nsources=["library.cpp"]\n'
            'shared-version={version="1.2.3",abi="1"}\n')
        library = self.outputs(self.invoke("build", "library", "-e", "artifact"))[0][1]
        vendor = self.root / "vendor"
        vendor.mkdir()
        shutil.copyfile(library, vendor / "payload.data")
        manifest.write_text('format=2\n[project]\nname="consumer"\n'
            '[[targets]]\nname="imported"\nkind="shared"\nartifact="vendor/payload.data"\n'
            'runtime={name="liblibrary.so.1",system=["libc.so.6","libstdc++.so.6","libm.so.6","libgcc_s.so.1"]}\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\nuses={private=["imported"]}\n')
        program = self.outputs(self.invoke("build", "app", "-e", "artifact"))[0][1]
        self.assertEqual(subprocess.run([str(program)], cwd=self.root).returncode, 41)
        before = len(self.actual_commands())
        self.invoke("build", "app", "-e", "artifact")
        self.assertEqual(len(self.actual_commands()), before)
        manifest.write_text(manifest.read_text().replace("liblibrary.so.1", "missing.so.1"))
        self.assertIn("SONAME", self.invoke("build", "app", expected=2))
        self.assertEqual(len(self.actual_commands()), before)

    def test_explicit_native_names_and_shared_versions(self):
        self.source.write_text('int answer();int main(){return answer();}\n')
        (self.root / "library.cpp").write_text('int answer(){return 41;}\n')
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="named"\n'
            '[[targets]]\nname="core"\nkind="shared"\nsources=["library.cpp"]\n'
            'output-name="core_api"\nlibrary-prefix=""\nshared-version={version="1.2.3",abi="1"}\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\n'
            'output-name="selected app"\nuses={private=["core"]}\n')
        outputs = self.outputs(self.invoke("build", "app", "-e", "artifact"))
        self.assertEqual(len(outputs), 1)
        executable = outputs[0][1]
        self.assertEqual(executable.name, "selected app")
        self.assertEqual(subprocess.run([str(executable)], cwd=self.root).returncode, 41)
        for name in ("core_api.so", "core_api.so.1"):
            self.assertTrue((executable.parent / name).is_symlink())
            self.assertEqual(os.readlink(executable.parent / name), "core_api.so.1.2.3")
        before = len(self.actual_commands())
        self.invoke("build", "app", "-e", "artifact")
        self.assertEqual(len(self.actual_commands()), before)

    def test_native_platform_requirements_reach_the_selected_compiler(self):
        self.source.write_text('#ifndef LOCAL_PLATFORM\n#error missing_platform\n#endif\n'
            '#ifdef WINDOWS_ONLY\n#error wrong_platform\n#endif\nint main(){return LOCAL_PLATFORM;}\n')
        manifest = self.root / "vix.toml"
        manifest.write_text('format=2\n[project]\nname="platform"\n[[targets]]\nname="app"\n'
            'kind="executable"\nsources=["main file.cpp"]\n'
            '[[targets.platform-requirements]]\nwhen={os=["linux"]}\ndefinitions={private=["LOCAL_PLATFORM=41"]}\n'
            '[[targets.platform-requirements]]\nwhen={os=["windows"]}\ndefinitions={private=["WINDOWS_ONLY=1"]}\n'
            'system={private=["ws2_32","crypt32","advapi32"]}\n')
        outputs = self.outputs(self.invoke("build", "app", "-e", "artifact"))
        executable = outputs[0][1]
        self.assertEqual(subprocess.run([str(executable)], cwd=self.root).returncode, 41)
        before = len(self.actual_commands())
        self.invoke("build", "app", "-e", "artifact")
        self.assertEqual(len(self.actual_commands()), before)
        manifest.write_text(manifest.read_text().replace("LOCAL_PLATFORM=41", "LOCAL_PLATFORM=42"))
        self.invoke("build", "app", "-e", "artifact")
        self.assertEqual(subprocess.run([str(executable)], cwd=self.root).returncode, 42)
        manifest.write_text(manifest.read_text().replace("WINDOWS_ONLY=1", "-DINVALID=1"))
        result = self.invoke("build", "app", expected=2)
        self.assertIn("platform-requirements", result)
        self.assertIn("logical NAME", result)

    def test_disassembly_uses_the_published_machine_artifact(self):
        outputs = self.outputs(self.invoke(self.source.name, "--emit=disassembly"))
        self.assertEqual([kind for kind, _ in outputs], ["disassembly"])
        self.assertIn("<main>", outputs[0][1].read_text())
        self.assertFalse((self.root / "executed").exists(), "machine inspection executed the program")
        before = len(self.actual_commands())
        self.invoke("build", self.source.name, "-e", "disassembly")
        self.assertEqual(len(self.actual_commands()), before)
        destination = self.root / "disassembly with spaces.txt"
        self.invoke("build", self.source.name, "-e=disassembly", "-o", destination.name)
        self.assertIn("<main>", destination.read_text())
        self.assertFalse((self.root / "executed").exists())

    def test_link_map_is_bound_to_a_successful_link(self):
        outputs = self.outputs(self.invoke("build", self.source.name, "-l", "-Wl,--as-needed", "-e", "link-map"))
        self.assertEqual([kind for kind, _ in outputs], ["link-map"])
        path = outputs[0][1]
        self.assertIn("main", path.read_text())
        self.assertFalse((self.root / "executed").exists())
        before = len(self.actual_commands())
        self.invoke("build", self.source.name, "-l", "-Wl,--as-needed", "--emit=link-map")
        self.assertEqual(len(self.actual_commands()), before, "warm map emission repeated a compiler or linker")
        stamp = path.stat()
        content = path.read_bytes()
        path.write_bytes((b"X" if content[:1] != b"X" else b"Y") + content[1:])
        os.utime(path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        self.invoke("build", self.source.name, "-l", "-Wl,--as-needed", "-e=link-map")
        new_commands = self.actual_commands()[before:]
        self.assertEqual(len(new_commands), 1)
        self.assertNotIn("-c", new_commands[0], "map repair recompiled a valid object")
        output = self.root / "external map with spaces.map"
        self.invoke("build", self.source.name, "-l", "-Wl,--as-needed", "-e", "link-map", "-o", output.name)
        self.assertIn("main", output.read_text())
        self.assertFalse((self.root / "executed").exists())

    def test_native_target_scope_and_cmake_authority(self):
        self.source.write_text('int helper();int main(){return helper()-41;}\n')
        (self.root / "helper.cpp").write_text('#ifdef SELECTED_ONLY\n#error request_leaked\n#endif\nint helper(){return 41;}\n')
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="emission-native"\n'
            '[[targets]]\nname="core"\nkind="static"\nsources=["helper.cpp"]\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\nuses={private=["core"]}\n')
        result = self.invoke("build", "app", "-c", "-DSELECTED_ONLY=1", "-e", "object")
        self.assertEqual(len(self.outputs(result)), 1)
        self.assertTrue(all("helper.cpp" not in " ".join(args) and "-c" in args for args in self.actual_commands()))
        before = len(self.actual_commands())
        self.invoke("build", "app", "-c=-DSELECTED_ONLY=1", "--emit=object")
        self.assertEqual(len(self.actual_commands()), before)
        result = self.invoke("build", "app", "-c", "-DSELECTED_ONLY=1", "-l", "-Wl,--as-needed", "-e", "artifact")
        executable = self.outputs(result)[0][1]
        self.assertEqual(subprocess.run([str(executable)], cwd=self.root).returncode, 0)
        self.invoke("build", "core", "-l", "-Wl,--as-needed", expected=2)
        self.invoke("build", "core", "-e", "link-map", expected=2)
        (self.root / "vix.toml").unlink()
        (self.root / "CMakeLists.txt").write_text('cmake_minimum_required(VERSION 3.20)\nproject(external LANGUAGES CXX)\n')
        before = len(self.actual_commands())
        self.invoke("build", "--emit=object", expected=2)
        self.assertEqual(len(self.actual_commands()), before, "external CMake emission executed a native tool")

    def test_archive_and_import_inspection_keeps_provider_bytes(self):
        (self.root / "helper.cpp").write_text("int helper(){return 41;}\n")
        manifest = ('format=2\n[project]\nname="archive-inspection"\n'
                    '[[targets]]\nname="core"\nkind="static"\nsources=["helper.cpp"]\n')
        (self.root / "vix.toml").write_text(manifest)
        archive_outputs = self.outputs(self.invoke("build", "core", "-e", "artifact"))
        self.assertEqual([kind for kind, _ in archive_outputs], ["artifact"])
        archive = archive_outputs[0][1]
        self.assertTrue(archive.read_bytes().startswith(b"!<arch>\n"))
        before = len(self.actual_commands())
        archive_time = archive.stat().st_mtime_ns
        inspected = self.outputs(self.invoke("build", "core", "--emit=disassembly"))
        self.assertEqual([kind for kind, _ in inspected], ["disassembly"])
        self.assertIn("helper", inspected[0][1].read_text())
        report_time = inspected[0][1].stat().st_mtime_ns
        self.assertEqual(inspected, self.outputs(self.invoke("build", "core", "-e", "disassembly")))
        self.assertEqual(report_time, inspected[0][1].stat().st_mtime_ns)
        self.assertEqual(archive_time, archive.stat().st_mtime_ns)
        self.assertEqual(before, len(self.actual_commands()), "archive inspection recompiled or linked source files")
        supplied = self.root / "supplied.a"
        shutil.copyfile(archive, supplied)
        provider_bytes = supplied.read_bytes()
        provider_time = supplied.stat().st_mtime_ns
        (self.root / "vix.toml").write_text(manifest +
            '[[targets]]\nname="provided"\nkind="static"\nartifact="supplied.a"\n')
        imported = self.outputs(self.invoke("build", "provided", "-e", "disassembly"))
        self.assertEqual([kind for kind, _ in imported], ["disassembly"])
        self.assertIn("helper", imported[0][1].read_text())
        self.assertEqual(imported, self.outputs(self.invoke("build", "provided", "-e", "disassembly")))
        self.assertEqual(before, len(self.actual_commands()), "import inspection executed a compiler or linker")
        self.assertEqual(provider_bytes, supplied.read_bytes())
        self.assertEqual(provider_time, supplied.stat().st_mtime_ns, "inspection republished a provider's archive")

    def test_symlink_parent_include_observes_the_compilers_actual_header(self):
        sdk = self.root / "sdk"
        (sdk / "real/child").mkdir(parents=True)
        (sdk / "real/headers").mkdir()
        (sdk / "headers").mkdir()
        (sdk / "alias").symlink_to("real/child", target_is_directory=True)
        selected = sdk / "real/headers/value.hpp"
        selected.write_text("inline constexpr int value=41;\n")
        (sdk / "headers/value.hpp").write_text("inline constexpr int value=41;\n")
        self.source.write_text("#include <cstdio>\n#include <value.hpp>\nint main(){std::printf(\"%d\\n\",value);}\n")
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="logical-includes"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main file.cpp"]\n')
        arguments = ("build", "app", "-c", "-I", "sdk/alias/../headers", "-e", "artifact")
        for value in (41, 42, 41, 42):
            stamp = selected.stat()
            selected.write_text(f"inline constexpr int value={value};\n")
            os.utime(selected, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
            outputs = self.outputs(self.invoke(*arguments))
            self.assertEqual([kind for kind, _ in outputs], ["artifact"])
            program = subprocess.run([str(outputs[0][1])], cwd=self.root, capture_output=True, text=True, timeout=10)
            self.assertEqual(program.returncode, 0, program.stderr)
            self.assertEqual(program.stdout, f"{value}\n", "native cache validated a lexical sibling of the compiler's header")
        before = len(self.actual_commands())
        self.invoke(*arguments)
        self.assertEqual(before, len(self.actual_commands()), "unchanged logical inputs reran compiler or linker commands")


if __name__ == "__main__":
    unittest.main()
