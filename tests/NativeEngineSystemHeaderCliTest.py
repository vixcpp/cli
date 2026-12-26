"""Native Engine depfiles must invalidate objects for system-search headers."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native planner is Linux-only")
class SystemHeaderInvalidation(unittest.TestCase):
    def test_header_from_compiler_system_search_path_rebuilds(self):
        with tempfile.TemporaryDirectory(prefix="vix-native-system-header-") as temporary:
            root = Path(temporary)
            project = root / "project"
            project.mkdir()
            headers = root / "system headers"
            headers.mkdir()
            (root / "home").mkdir()
            (project / "vix.toml").write_text(
                'format = 1\n[project]\nname = "system-header"\n'
                '[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n'
            )
            (project / "main.cpp").write_text(
                '#include <system_value.hpp>\n#include <cstdio>\n'
                'int main() { std::puts(SYSTEM_VALUE); }\n'
            )
            header = headers / "system_value.hpp"
            header.write_text('#define SYSTEM_VALUE "SYSTEM_OLD"\n')
            environment = dict(os.environ, HOME=str(root / "home"),
                               VIX_NATIVE_ENGINE_PLANNER="1", CXX="/usr/bin/g++",
                               CPLUS_INCLUDE_PATH=str(headers), NO_COLOR="1",
                               CCACHE_DISABLE="1")

            def build():
                return subprocess.run([VIX, "build", "app"], cwd=project,
                                      env=environment, capture_output=True,
                                      timeout=30, check=False)

            first = build()
            self.assertEqual(first.returncode, 0, (first.stdout, first.stderr))
            backend = project / ".vix" / "build"
            depfiles = list(backend.rglob("*.o.d"))
            self.assertEqual(len(depfiles), 1, depfiles)
            self.assertIn(str(header).replace(" ", "\\ "), depfiles[0].read_text(),
                          "compiler depfile omitted the system-search header")
            artifacts = list(backend.glob("*/backend/app"))
            self.assertEqual(len(artifacts), 1, artifacts)
            initial = subprocess.run([artifacts[0]], cwd=project,
                                     capture_output=True, timeout=10, check=False)
            self.assertEqual((initial.returncode, initial.stdout),
                             (0, b"SYSTEM_OLD\n"), initial.stderr)

            original_mtime = header.stat().st_mtime_ns
            header.write_text('#define SYSTEM_VALUE "SYSTEM_NEW"\n')
            os.utime(header, ns=(original_mtime, original_mtime))
            second = build()
            self.assertEqual(second.returncode, 0, (second.stdout, second.stderr))
            self.assertIn(b"Compiling app", second.stdout + second.stderr)
            updated = subprocess.run([artifacts[0]], cwd=project,
                                     capture_output=True, timeout=10, check=False)
            self.assertEqual((updated.returncode, updated.stdout),
                             (0, b"SYSTEM_NEW\n"), updated.stderr)

            warm = build()
            self.assertEqual(warm.returncode, 0, (warm.stdout, warm.stderr))
            self.assertNotIn(b"Compiling app", warm.stdout + warm.stderr)

            depfiles[0].write_text("incomplete dependency rule\n")
            repaired = build()
            self.assertEqual(repaired.returncode, 0, (repaired.stdout, repaired.stderr))
            self.assertIn(b"Compiling app", repaired.stdout + repaired.stderr)
            self.assertIn(str(header).replace(" ", "\\ "), depfiles[0].read_text())


if __name__ == "__main__":
    unittest.main()
