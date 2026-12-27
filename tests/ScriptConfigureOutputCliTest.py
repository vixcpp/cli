"""A successful standalone CMake configure must not write into program stdout."""

import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

VIX = str(pathlib.Path(sys.argv.pop(1)).resolve())


class ScriptConfigureOutput(unittest.TestCase):
    def test_configure_warning_is_retained_outside_program_streams(self):
        with tempfile.TemporaryDirectory(prefix="vix script configure ") as workspace:
            root = pathlib.Path(workspace)
            sdk = root / "fixture sdk"
            include = sdk / "include" / "vix"
            include.mkdir(parents=True)
            (include / "Print.hpp").write_text(
                '#include <cstdio>\nnamespace vix { inline void print(const char* value) '
                '{ std::puts(value); } }\n'
            )
            config = sdk / "lib" / "cmake" / "Vix" / "VixConfig.cmake"
            config.parent.mkdir(parents=True)
            config.write_text(
                'message(AUTHOR_WARNING "fixture configure warning")\n'
                'add_library(vix::vix_standard INTERFACE IMPORTED)\n'
                'set_target_properties(vix::vix_standard PROPERTIES '
                f'INTERFACE_INCLUDE_DIRECTORIES "{sdk / "include"}")\n'
            )
            source = root / "main source.cpp"
            source.write_text(
                '#include <vix/Print.hpp>\n'
                'int main(){vix::print("program-marker");}\n'
            )
            env = dict(os.environ, HOME=str(root), XDG_CACHE_HOME=str(root / "cache"),
                       VIX_ROOT=str(sdk), NO_COLOR="1", CCACHE_DISABLE="1")
            # This fixture deliberately exercises generated CMake discovery.
            # A CI job may have selected a complete native SDK for other tests.
            env.pop("VIX_SELECTED_SDK_PREFIX", None)
            env.pop("CMAKE_PREFIX_PATH", None)
            result = subprocess.run(
                [VIX, str(source), "--diagnostics=off"], cwd=root, env=env,
                capture_output=True, timeout=60
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.replace(b"\r\n", b"\n"), b"program-marker\n")
            self.assertEqual(result.stderr, b"")
            logs = list(root.rglob("configure.log"))
            self.assertEqual(len(logs), 1)
            self.assertIn(b"fixture configure warning", logs[0].read_bytes())
            generated = list(root.rglob("CMakeLists.txt"))
            self.assertEqual(len(generated), 1)
            cmake = generated[0].read_text()
            self.assertIn("-Wall -Wextra -Wno-unused-parameter", cmake)
            self.assertIn("-Wimplicit-fallthrough", cmake)
            self.assertIn("/W4 /wd4100", cmake)
            self.assertNotIn("-Wconversion", cmake)


if __name__ == "__main__":
    unittest.main(verbosity=2)
