"""Verify native stdout generation through real CLI build, run and test paths."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


class NativeGeneratorStdout(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="vix stdout generator cli ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.marker = self.root / "registered test proof"
        compiler = shutil.which("c++")
        self.assertIsNotNone(compiler, "the native fixture requires a C++ compiler")
        self.env = dict(os.environ, HOME=str(self.root / "home"), XDG_CACHE_HOME=str(self.root / "cache"),
            CXX=compiler, HOST_CXX=compiler, CXXFLAGS="", CPPFLAGS="", CFLAGS="", LDFLAGS="", NO_COLOR="1")
        for name in ("VIX_SELECTED_SDK_PREFIX", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "AR", "HOST_AR",
                     "HOST_LDFLAGS", "VIX_NATIVE_ENGINE_PLANNER", "VIX_REGISTRY_TOKEN"):
            self.env.pop(name, None)
        (self.root / "value").write_text("41")
        (self.root / "generator.cpp").write_text('#include <fstream>\n#include <iostream>\n'
            'int main(int argc,char**argv){if(argc!=2)return 17;int value=0;std::ifstream input(argv[1]);'
            'if(!(input>>value))return 18;std::cout<<"#pragma once\\ninline constexpr int value="<<value<<";\\n";}\n')
        (self.root / "main.cpp").write_text('#include <cstdio>\n#include <fstream>\n#include <value.hpp>\n'
            'int main(int argc,char**argv){if(argc>1)std::ofstream(argv[1])<<value;std::printf("%d\\n",value);}\n')
        self.manifest = self.root / "vix.toml"
        self.manifest.write_text('format=2\n[project]\nname="stdout-generator"\n'
            '[[generators]]\nname="header"\ntool={host-target="codegen"}\narguments=["{input:0}"]\n'
            'inputs=["value"]\noutputs=["include/value.hpp"]\nstdout-output="include/value.hpp"\n'
            '[[targets]]\nname="codegen"\nkind="executable"\nsources=["generator.cpp"]\nhost-tool=true\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
            'generated-includes=[{generator="header",path="include",visibility="private"}]\n'
            '[[tests]]\nname="app"\ntarget="app"\narguments=[' + json.dumps(str(self.marker)) + ']\n')

    def invoke(self, *arguments, expected=0):
        result = subprocess.run([VIX, *arguments], cwd=self.root, env=self.env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=40)
        self.assertEqual(result.returncode, expected, result.stdout)
        return result.stdout

    def test_build_run_test_and_incremental_generation(self):
        stamp = (self.root / "value").stat()
        for value in (41, 42, 41):
            (self.root / "value").write_text(str(value))
            os.utime(self.root / "value", ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
            self.invoke("build", "app")
            actual = self.invoke("run", "app", "--diagnostics=off")
            self.assertIn(str(value), actual.splitlines())
            if self.marker.exists():
                self.marker.unlink()
            self.invoke("test", "--diagnostics=off")
            self.assertEqual(self.marker.read_text(), str(value), "the registered test was not actually executed")
            self.invoke("build", "app")
        self.marker.unlink()
        self.invoke("test", "--diagnostics=off")
        self.assertEqual(self.marker.read_text(), "41", "repeated test execution was skipped")

    def test_invalid_semantics_precede_dependency_acquisition(self):
        self.manifest.write_text(self.manifest.read_text().replace('stdout-output="include/value.hpp"',
            'stdout-output="undeclared.txt"') + '\n[[packages]]\nalias="never-acquire"\nsource="git"\n'
            'repository="https://example.invalid/never-acquire.git"\n'
            'revision={commit="0123456789012345678901234567890123456789"}\n')
        original = self.manifest.read_bytes()
        failure = self.invoke("build", "app", expected=2)
        self.assertIn("generators.header.stdout-output", failure)
        self.assertIn("must name one declared", failure)
        self.assertEqual(self.manifest.read_bytes(), original)
        self.assertFalse((self.root / "vix.lock").exists(), "an invalid project created a dependency lockfile")
        self.assertFalse(self.marker.exists())


if __name__ == "__main__":
    unittest.main()
