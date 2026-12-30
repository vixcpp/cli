"""Qualify native CLI cross builds without executing target machine artifacts."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from QualificationTools import require_tool_inputs

if len(sys.argv) == 2:
    sys.argv.extend(require_tool_inputs([('VIX_CLI_TEST_CROSS_CXX', None), ('VIX_CLI_TEST_CROSS_C', None), ('VIX_CLI_TEST_CROSS_AR', None), ('VIX_CLI_TEST_HOST_CXX', None)]))

VIX, CROSS_CXX, CROSS_C, CROSS_AR, HOST_CXX = (str(Path(sys.argv.pop(1)).resolve()) for _ in range(5))


class NativeCrossTarget(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="vix CLI cross target ")
        self.addCleanup(temporary.cleanup)
        self.fixture = Path(temporary.name)
        self.root = self.fixture / "project with spaces"
        self.root.mkdir()
        self.log = self.fixture / "tools.jsonl"
        self.env = dict(os.environ, CXXFLAGS="", CPPFLAGS="", CFLAGS="", LDFLAGS="",
                        HOME=str(self.fixture / "home"), XDG_CACHE_HOME=str(self.fixture / "cache"), NO_COLOR="1")
        for name in ("VIX_SELECTED_SDK_PREFIX", "VIX_NATIVE_ENGINE_PLANNER", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                     "VIX_REGISTRY_TOKEN", "COMPILER_PATH", "GCC_EXEC_PREFIX", "LIBRARY_PATH"):
            self.env.pop(name, None)
        for name, compiler in (("CXX", CROSS_CXX), ("CC", CROSS_C), ("HOST_CXX", HOST_CXX)):
            path = self.fixture / (name + " tool wrapper")
            path.write_text("#!" + sys.executable + "\nimport os,sys,json\nwith open(" + repr(str(self.log)) +
                            ", 'a') as log: log.write(json.dumps([" + repr(name) + ",sys.argv[1:]])+'\\n')\n" +
                            "os.execv(" + repr(compiler) + ",[" + repr(compiler) + "]+sys.argv[1:])\n")
            path.chmod(0o700)
            self.env[name] = str(path)
        self.env["AR"] = CROSS_AR
        self.env["HOST_AR"] = shutil.which("ar") or "ar"

    def invoke(self, *args, expected=0):
        result = subprocess.run([VIX, *args], cwd=self.root, env=self.env, text=True, capture_output=True, timeout=45)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result.stdout + result.stderr

    def outputs(self, text):
        categories = {"preprocessed", "assembly", "object", "artifact", "dependencies", "link-map", "disassembly"}
        return [(kind, Path(path)) for line in text.splitlines() if ": " in line
                for kind, path in [line.split(": ", 1)] if kind in categories]

    def machine(self, path):
        with path.open("rb") as source:
            header = source.read(20)
        self.assertEqual(header[:4], b"\x7fELF")
        return struct.unpack("<H" if header[5] == 1 else ">H", header[18:20])[0]

    def commands(self):
        return [entry for entry in map(json.loads, self.log.read_text().splitlines())
                if "-o" in entry[1] and "-###" not in entry[1]] if self.log.exists() else []

    def test_standalone_emission_and_platform_assertion(self):
        source = self.root / "main file.cpp"
        source.write_text('#ifndef __aarch64__\n#error target was ignored\n#endif\nint main(){return 41;}\n')
        first = self.outputs(self.invoke("build", source.name, "-p", "aarch64-linux-gnu", "-e", "all", "-r"))
        self.assertEqual({kind for kind, _ in first}, {"preprocessed", "assembly", "object", "artifact"})
        for kind, path in first:
            self.assertTrue(path.is_file())
            if kind in ("object", "artifact"):
                self.assertEqual(self.machine(path), 183)
        before = self.commands()
        again = self.outputs(self.invoke("build", source.name, "--platform=aarch64-linux-gnu", "-e=all", "-r"))
        self.assertEqual(first, again)
        direct = self.outputs(self.invoke(source.name, "-p", "aarch64-linux-gnu", "-e", "all", "-r"))
        self.assertEqual(first, direct)
        self.assertEqual(before, self.commands(), "warm standalone cross build repeated compilation or linkage")
        self.assertFalse((self.root / ".vix").exists())
        self.invoke("build", source.name, "-p", "aarch64-linux-gnu", expected=2)
        self.env["CXX"] = HOST_CXX
        output = self.invoke("build", source.name, "-p", "aarch64-linux-gnu", "-e", "object", expected=2)
        self.assertIn("targetTriple", output)

    def test_target_source_conditions_do_not_require_an_unused_cxx_driver(self):
        self.env["CXX"] = str(self.fixture / "unavailable CXX")
        (self.root / "arm.c").write_text('#ifndef __aarch64__\n#error wrong target\n#endif\nint main(void){return 0;}\n')
        (self.root / "wrong.cpp").write_text('#error host source selected\n')
        (self.root / "vix.toml").write_text('''format=2
[project]
name="cross-c-only"
[[targets]]
name="app"
kind="executable"
[[targets.source-groups]]
sources=["arm.c"]
when={architecture=["aarch64"]}
[[targets.source-groups]]
sources=["wrong.cpp"]
when={architecture=["x86_64"]}
''')
        text = self.invoke("build", "app", "-p=aarch64-linux-gnu", "-e", "object")
        outputs = self.outputs(text)
        self.assertEqual([kind for kind, _ in outputs], ["object"])
        self.assertEqual(self.machine(outputs[0][1]), 183)
        before = self.commands()
        self.invoke("build", "app", "--platform", "aarch64-linux-gnu", "-e", "object")
        self.assertEqual(before, self.commands())
        self.assertTrue(all("-c" in arguments for _, arguments in before))

    def test_target_assertion_rejects_mismatched_drivers(self):
        (self.root / "main.cpp").write_text('int unit();int main(){return unit();}\n')
        (self.root / "unit.c").write_text('int unit(void){return 1;}\n')
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="driver-mismatch"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp","unit.c"]\n')
        self.env["CC"] = HOST_CXX
        output = self.invoke("build", "app", "-p", "aarch64-linux-gnu", expected=2)
        self.assertIn("C compiler does not match", output)
        self.assertEqual(self.commands(), [], "a mismatched C driver reached compilation")
        self.env["CXX"] = HOST_CXX
        output = self.invoke("build", "app", "-p", "aarch64-linux-gnu", expected=2)
        self.assertIn("match the selected compiler target", output)
        self.assertEqual(self.commands(), [], "a mismatched C++ driver reached compilation")

    def test_workspace_host_generator_and_target_dependencies(self):
        tools = self.root / "host tools"
        tools.mkdir()
        (tools / "vix.toml").write_text('''format=2
[project]
name="tools"
[[targets]]
name="codegen"
kind="executable"
host-tool=true
output-name="host-codegen"
sources=["codegen.cpp"]
''')
        (tools / "codegen.cpp").write_text('''#include <fstream>
#ifndef NDEBUG
#error target Debug profile leaked to the host
#endif
#ifndef __EXCEPTIONS
#error target exception requirements leaked to the host
#endif
#ifdef CLI_SCOPE
#error target compiler arguments leaked to the host
#endif
int main(int argc,char**argv){if(argc!=3)return 2;std::ifstream in(argv[1]);int n=0;in>>n;std::ofstream out(argv[2]);out<<"inline constexpr int value="<<n<<";\\n";return in&&out?0:3;}
''')
        data = self.root / "data"
        data.write_text("40")
        (self.root / "base.c").write_text('#ifndef __aarch64__\n#error wrong C target\n#endif\n#ifdef CLI_SCOPE\n#error target options leaked to dependency\n#endif\nint base(void){return 1;}\n')
        (self.root / "main.cpp").write_text('#include <value.hpp>\n#ifndef __aarch64__\n#error wrong C++ target\n#endif\n#ifndef CLI_SCOPE\n#error target options missing\n#endif\nextern "C" int base();int main(){return value+base();}\n')
        (self.root / "vix.toml").write_text('''format=2
[project]
name="cross-workspace"
[[workspace.members]]
name="tools"
path="host tools"
[[generators]]
name="header"
tool={host-target="codegen",member="tools"}
arguments=["{input:0}","{output:0}"]
inputs=["data"]
outputs=["value.hpp"]
when={architecture=["aarch64"]}
[[targets]]
name="base"
kind="static"
sources=["base.c"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["base"]}
compile={private={exceptions=false}}
generated-includes=[{generator="header",visibility="private"}]
''')
        args = ("build", "app", "-p", "aarch64-linux-gnu", "-c", "-DCLI_SCOPE=1", "-e", "all")
        outputs = self.outputs(self.invoke(*args))
        self.assertEqual({kind for kind, _ in outputs}, {"preprocessed", "assembly", "object", "artifact"})
        for kind, path in outputs:
            if kind in ("object", "artifact"):
                self.assertEqual(self.machine(path), 183)
        artifact_path = next(path for kind, path in outputs if kind == "artifact")
        first_bytes = artifact_path.read_bytes()
        host_tools = list((self.root / ".vix").rglob("host-codegen"))
        self.assertEqual(len(host_tools), 1)
        host_machine = 183 if os.uname().machine == "aarch64" else 62
        self.assertEqual(self.machine(host_tools[0]), host_machine)
        before = self.commands()
        self.invoke(*args)
        self.assertEqual(before, self.commands(), "warm cross workspace repeated native work")
        self.invoke("build", "app", "-p", "aarch64-linux-gnu", "-c", "-DCLI_SCOPE=1")
        self.assertEqual(before, self.commands(), "ordinary native cross build repeated current artifact work")
        timestamp = data.stat()
        data.write_text("41")
        os.utime(data, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
        self.invoke(*args)
        after = self.commands()[len(before):]
        self.assertTrue(after, "changed generator input reused obsolete target artifacts")
        self.assertNotEqual(first_bytes, artifact_path.read_bytes(), "changed generated content left the final target artifact stale")
        self.assertFalse(any(name == "HOST_CXX" for name, _ in after), "a target input recompiled its unchanged host generator")
        self.assertFalse(any(name == "CC" for name, _ in after), "a generated C++ header recompiled an unrelated C dependency")
        self.assertTrue(any(path.read_text().strip() == "inline constexpr int value=41;"
                            for path in (self.root / ".vix").rglob("value.hpp")))
        self.invoke(*args, "-r")
        self.assertTrue(any(name == "CXX" and "-O3" in argv for name, argv in self.commands()))


if __name__ == "__main__":
    unittest.main()
