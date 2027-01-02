"""Check actual project guidance without acquisition or source inference."""

import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve(strict=True))


class Guidance(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="native guidance Ω ")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.environment = dict(os.environ, NO_COLOR="1", HOME=str(self.root))

    def run_vix(self, *arguments, status):
        result = subprocess.run([VIX, *arguments], cwd=self.root, env=self.environment,
                                text=True, capture_output=True, timeout=45)
        self.assertEqual(result.returncode, status, (arguments, result.stdout, result.stderr))
        return result.stdout + result.stderr

    def test_new_occupied_directory_preserves_content_and_points_to_init(self):
        occupied = self.root / "occupied"
        occupied.mkdir()
        preserved = occupied / "existing.cpp"
        preserved.write_bytes(b"// existing project\n")
        before = preserved.read_bytes(), preserved.stat().st_mtime_ns
        text = self.run_vix("new", "occupied", status=1)
        self.assertIn("not empty", text)
        self.assertIn("vix init", text)
        self.assertEqual((preserved.read_bytes(), preserved.stat().st_mtime_ns), before)
        self.assertEqual(list(occupied.iterdir()), [preserved])

    def test_init_provides_an_adaptable_example_without_guessing_targets(self):
        preserved = self.root / "existing.cpp"
        preserved.write_bytes(b"int main(){return 0;}\n")
        before = preserved.read_bytes(), preserved.stat().st_mtime_ns
        self.run_vix("init", status=0)
        manifest = (self.root / "vix.toml").read_text()
        self.assertIn("https://vixcpp.com/docs/toolchain/", manifest)
        parsed = tomllib.loads(manifest)
        self.assertEqual(parsed.get("targets", []), [])
        self.assertEqual((preserved.read_bytes(), preserved.stat().st_mtime_ns), before)
        offset = manifest.index("# [[targets]]")
        adapted = manifest[:offset].replace("targets = []\n", "", 1) + "\n".join(line.removeprefix("# ") for line in manifest[offset:].splitlines())
        example = tomllib.loads(adapted)["targets"]
        self.assertEqual(example, [dict(name="app", kind="executable", sources=["path/to/main.cpp"])])
        identity = hashlib.sha256((self.root / "vix.toml").read_bytes()).hexdigest()
        self.assertIn("no buildable targets", self.run_vix("build", status=2))
        self.assertIn("no executable target", self.run_vix("run", status=2))
        self.assertEqual(hashlib.sha256((self.root / "vix.toml").read_bytes()).hexdigest(), identity)

    def test_add_without_manifest_explains_initialization(self):
        text = self.run_vix("add", "vixcpp/diagnostics", status=1)
        self.assertIn("vix.toml", text)
        self.assertIn("vix init", text)
        self.assertNotIn("native-project-required", text)
        self.assertFalse((self.root / "vix.toml").exists())
        self.assertFalse((self.root / "vix.lock").exists())

    def test_multiple_executables_require_an_explicit_selection(self):
        (self.root / "vix.toml").write_text(
            'format=1\n[project]\nname="multiple"\n'
            '[[targets]]\nname="first"\nkind="executable"\nsources=["first.cpp"]\n'
            '[[targets]]\nname="second"\nkind="executable"\nsources=["second.cpp"]\n')
        for source in ("first.cpp", "second.cpp"):
            (self.root / source).write_text("int main(){return 0;}\n")
        text = self.run_vix("run", status=2)
        self.assertIn("multiple native executable targets", text)
        self.assertIn("vix run <target>", text)
        self.assertNotIn("no executable target", text)


if __name__ == "__main__":
    unittest.main()
