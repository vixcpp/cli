"""Foreign compiler checks use target eligibility and never execute target code."""
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve(strict=True))


@unittest.skipUnless(sys.platform.startswith("linux"), "explicit Linux cross-toolchain fixture")
class CrossCompileChecks(unittest.TestCase):
    def check_backend(self, operating_system, triple, compiler, macro):
        with tempfile.TemporaryDirectory(prefix="native cross compiler checks Ω ") as temporary:
            root = Path(temporary)
            source = root / "main.cpp"
            environment = dict(os.environ, CXX=str(compiler), CC="/unused-c-driver",
                               HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                               XDG_STATE_HOME=str(root / "state"), XDG_CONFIG_HOME=str(root / "config"),
                               XDG_DATA_HOME=str(root / "data"), NO_COLOR="1", DEBUGINFOD_URLS="")
            for name in ("CXXFLAGS", "CPPFLAGS", "LDFLAGS", "CPATH", "CPLUS_INCLUDE_PATH",
                         "VIX_NATIVE_ENGINE_PLANNER", "VIX_SELECTED_SDK_PREFIX", "VIX_SDK_ROOT"):
                environment.pop(name, None)

            def manifest(kind):
                text = ('format=2\n[project]\nname="cross-check"\n'
                        '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\ndefault-build=false\n'
                        '[[tests]]\nname="compiler-check"\ntarget="app"\nkind=' + json.dumps(kind) +
                        '\nwhen={os=[' + json.dumps(operating_system) + ']}\ntimeout-ms=30000\n')
                if kind == "compile-fail":
                    text += 'expected-diagnostic="VIX_FOREIGN_EXPECTED_ERROR"\n'
                (root / "vix.toml").write_text(text, encoding="utf-8")

            def invoke(expected):
                result = subprocess.run([VIX, "test", "compiler-check", "--platform", triple,
                                         "--diagnostics=off", "--verbose", "-r"],
                                        cwd=root, env=environment, capture_output=True,
                                        text=True, encoding="utf-8", timeout=90)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                self.assertNotIn("not run", result.stdout)
                self.assertFalse(any((root / ".vix/build").glob("*/backend/app")),
                                 "compiler checks published a target executable")
                return result.stdout + result.stderr

            source.write_text('#error VIX_FOREIGN_EXPECTED_ERROR\n', encoding="utf-8")
            manifest("compile-fail")
            self.assertIn("1 passed, 0 failed", invoke(0))
            source.write_text('int value(){return 42;}\n', encoding="utf-8")
            self.assertIn("compiler accepted a compile-fail test source", invoke(1))
            manifest("compile-pass")
            source.write_text('#ifndef ' + macro + '\n#error WRONG_COMPILER_TARGET\n#endif\n'
                              'int value(){return 42;}\n', encoding="utf-8")
            self.assertIn("1 passed, 0 failed", invoke(0))

    def test_android_compile_checks(self):
        ndk = os.environ.get("VIX_CLI_TEST_ANDROID_TOOLCHAIN")
        self.assertTrue(ndk, "the declared NDK qualification prerequisite is missing")
        compiler = Path(ndk) / "bin/aarch64-linux-android21-clang++"
        self.assertTrue(compiler.is_file())
        self.check_backend("android", "aarch64-linux-android21", compiler, "__ANDROID__")

    def test_wasi_compiler_checks_without_an_unused_target_runtime(self):
        clang = os.environ.get("VIX_CLI_TEST_FOREIGN_CLANG") or shutil.which("clang++")
        self.assertTrue(clang, "the declared Clang qualification prerequisite is missing")
        with tempfile.TemporaryDirectory(prefix="wasi compiler driver Ω ") as temporary:
            wrapper = Path(temporary) / "compiler"
            wrapper.write_text('#!/bin/sh\nexec ' + shlex.quote(clang) +
                               ' --target=wasm32-wasi "$@"\n', encoding="utf-8")
            wrapper.chmod(0o755)
            self.check_backend("wasi", "wasm32-wasi", wrapper, "__wasi__")


if __name__ == "__main__":
    unittest.main()
