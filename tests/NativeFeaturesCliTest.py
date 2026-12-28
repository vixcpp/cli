"""Feature selection uses the shared native graph and preserves cache validity."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native execution currently supports Linux")
class NativeFeatures(unittest.TestCase):
    def test_features_linkage_tests_and_workspace(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-native-feature-cli-") as temporary:
                root = Path(temporary)
                env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                    HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                    VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
                env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                def manifest(selection):
                    return ('format=2\n[project]\nname="feature-cli"\nfeatures=[' + selection + ']\n'
                        '[[features]]\nname="base"\n'
                        '[[features]]\nname="extra"\nrequires=["base"]\nconflicts=["tiny"]\n'
                        '[[features]]\nname="tiny"\n'
                        '[[targets]]\nname="optional"\nkind="static"\nrequires-features=["extra"]\n'
                        'sources=["optional.cpp"]\ndefinitions={public=["HAS_EXTRA"]}\n'
                        '[[targets]]\nname="unavailable"\nkind="executable"\nrequires-features=["tiny"]\n'
                        'sources=["unavailable.cpp"]\n'
                        '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                        '[[targets.feature-uses]]\ntarget="optional"\nvisibility="private"\nrequires-features=["extra"]\n'
                        '[[tests]]\nname="consumer"\ntarget="app"\n'
                        '[[tests]]\nname="disabled-consumer"\ntarget="unavailable"\n')
                (root / "main.cpp").write_text('#include <cstdio>\n#ifdef HAS_EXTRA\n'
                    'int optional_value();int main(){std::printf("%d\\n",optional_value());}\n'
                    '#else\nint main(){std::puts("0");}\n#endif\n')
                source_manifest = root / "vix.toml"
                def command(*arguments, status=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=env, capture_output=True,
                        text=True, timeout=60)
                    self.assertEqual(result.returncode, status, result.stdout + result.stderr)
                    return result.stdout + result.stderr
                source_manifest.write_text(manifest(""))
                self.assertIn("0\n", command("run", "app", "-r", "--diagnostics=off"))
                (root / "optional.cpp").write_text('int optional_value(){return 41;}\n')
                command("build", "-r")  # Record the same include namespace for both feature states.
                for index, selection in enumerate(('"extra"', '', '"extra"')):
                    source_manifest.write_text(manifest(selection))
                    build = command("build", "-r", "--verbose")
                    if index > 0:
                        self.assertNotIn("Compiling ", build)
                        self.assertIn("Linking ", build)
                    self.assertIn(("41" if selection else "0") + "\n", command("run", "app", "-r", "--diagnostics=off"))
                    listing = command("test", "--list", "-r")
                    self.assertIn("consumer", listing)
                    self.assertNotIn("disabled-consumer", listing)
                    self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                    self.assertIn("Up to date", command("build", "-r"))
                source_manifest.write_text(manifest('"extra","tiny"'))
                self.assertIn("conflict", command("build", "-r", status=2))
                source_manifest.write_text(manifest(""))
                self.assertIn("missing", command("build", "optional", "-r", status=2))
                member = root / "member"
                member.mkdir()
                for name in ("vix.toml", "main.cpp", "optional.cpp"):
                    (root / name).replace(member / name)
                source_manifest.write_text('format=2\n[project]\nname="workspace"\nfeatures=["extra"]\n'
                    '[[features]]\nname="extra"\n[[workspace.members]]\nname="member"\npath="member"\n')
                self.assertIn("0\n", command("run", "member::app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
