"""Unmodelled linker inputs cannot certify an old native executable."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class NativeLinkOptions(unittest.TestCase):
    def test_untracked_options_fail_before_reuse_and_declared_archives_remain_correct(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-link-options-") as temporary:
                base = Path(temporary)
                root = base / "project"
                (root / "vendor").mkdir(parents=True)
                cc = shutil.which("gcc") or shutil.which("clang")
                ar = shutil.which("ar")
                self.assertIsNotNone(cc)
                self.assertIsNotNone(ar)
                archives = []
                for value in (41, 42):
                    source = base / "value.c"
                    source.write_text(f'int value(void){{return {value};}}\n')
                    archive = base / f"value-{value}.a"
                    subprocess.run([cc, "-c", str(source), "-o", str(base / "value.o")], check=True, capture_output=True, timeout=60)
                    subprocess.run([ar, "rcs", str(archive), str(base / "value.o")], check=True, capture_output=True, timeout=60)
                    archives.append(archive.read_bytes())
                self.assertEqual(len(archives[0]), len(archives[1]))
                self.assertNotEqual(archives[0], archives[1])
                imported = root / "vendor/linked.a"
                imported.write_bytes(archives[0])
                stamp = imported.stat()
                (root / "vix.toml").write_text('format=2\n[project]\nname="link-inputs"\n'
                    '[[targets]]\nname="library"\nkind="static"\nlanguage="c"\nartifact="vendor/linked.a"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\nuses={private=["library"]}\n'
                    '[[tests]]\nname="consumer"\ntarget="app"\n')
                (root / "main.cpp").write_text('#include <cstdio>\nextern "C" int value(void);int main(){std::printf("value=%d\\n",value());}\n')
                environment = dict(os.environ, HOME=str(base / "home"), XDG_CACHE_HOME=str(base / "cache"),
                    CXX=compiler, AR=ar, VIX_SELECTED_SDK_PREFIX=str(base / "no-sdk"), NO_COLOR="1", DEBUGINFOD_URLS="",
                    LDFLAGS="-Wl,-O1,--as-needed,-z,relro,-z,now")
                environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)

                def command(*arguments, expected=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=environment,
                        capture_output=True, text=True, timeout=120)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    return result.stdout + result.stderr

                def observe(value):
                    self.assertIn(f"value={value}", command("run", "app", "-r", "--diagnostics=off"))

                command("build", "-r")
                observe(41)
                binary = next((root / ".vix/build").glob("*/backend/app"))
                digest = hashlib.sha256(binary.read_bytes()).hexdigest()
                for flags in (str(base / "value-42.a"), "@response.rsp", "-Wl,--version-script=exports.map", "-Lvendor -lcomponent"):
                    environment["LDFLAGS"] = flags
                    self.assertIn("consumer", command("test", "--list"))
                    for arguments in (("build", "-r"), ("run", "app", "-r", "--diagnostics=off"), ("test", "-r", "--diagnostics=off")):
                        refused = command(*arguments, expected=2)
                        self.assertIn("LDFLAGS: unsupported or untracked", refused)
                        self.assertIn("declare file and library inputs", refused)
                        self.assertNotIn("Up to date", refused)
                        self.assertNotIn("Compiling ", refused)
                        self.assertNotIn("Linking ", refused)
                        self.assertEqual(hashlib.sha256(binary.read_bytes()).hexdigest(), digest)
                environment["LDFLAGS"] = "-Wl,-O1,--as-needed,-z,relro,-z,now"
                for data, value in ((archives[1], 42), (archives[0], 41)):
                    imported.write_bytes(data)
                    os.utime(imported, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
                    built = command("build", "-r", "--verbose")
                    self.assertNotIn("Compiling ", built)
                    self.assertIn("Linking ", built)
                    observe(value)
                    self.assertIn("Up to date", command("build", "-r"))
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
