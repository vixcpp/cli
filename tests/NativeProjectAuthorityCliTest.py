"""Explicit project authority preserves default ambiguity and backend isolation."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


class ProjectAuthority(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vix-authority-")
        self.addCleanup(self.temporary.cleanup)
        self.base = Path(self.temporary.name)
        self.root = self.base / "dual project Ω"
        self.root.mkdir()
        self.environment = dict(os.environ, HOME=str(self.base / "home"),
            XDG_CACHE_HOME=str(self.base / "cache"), NO_COLOR="1",
            VIX_SELECTED_SDK_PREFIX=str(self.base / "no-sdk"),
            CXX=os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++") or "c++",
            CMAKE_BUILD_PARALLEL_LEVEL="2")
        self.environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)
        for name in ("CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "CMAKE_GENERATOR"):
            self.environment.pop(name, None)
        (self.root / "vix.toml").write_text('''format=2
[project]
name="dual"
[[targets]]
name="app"
kind="executable"
sources=["native.cpp"]
[[tests]]
name="native-authority"
target="app"
''', encoding="utf-8")
        (self.root / "native.cpp").write_text('#include <cstdio>\nint main(){std::puts("NATIVE-AUTHORITY");}\n')
        (self.root / "cmake.cpp").write_text('#include <cstdio>\nint main(){std::puts("CMAKE-AUTHORITY");}\n')
        (self.root / "CMakeLists.txt").write_text('''cmake_minimum_required(VERSION 3.20)
project(dual LANGUAGES CXX)
add_executable(app cmake.cpp)
enable_testing()
add_test(NAME cmake-authority COMMAND app)
''', encoding="utf-8")
        self.original = {name: (self.root / name).read_bytes() for name in
            ("vix.toml", "CMakeLists.txt", "native.cpp", "cmake.cpp")}

    def command(self, *arguments, expected=0):
        result = subprocess.run([VIX, *arguments], cwd=self.root,
            env=self.environment, capture_output=True, text=True, timeout=90)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result.stdout + result.stderr

    def assert_sources_preserved(self):
        for name, data in self.original.items():
            self.assertEqual((self.root / name).read_bytes(), data)

    def test_explicit_native_build_run_tests_and_warm_reuse(self):
        for arguments in (("build",), ("run", "app"), ("test", "--list")):
            self.assertIn("authority is ambiguous", self.command(*arguments, expected=1))
        self.assertFalse((self.root / ".vix").exists())
        built = self.command("build", "app", "-r", "-j", "2", "-c", "-DCHOICE=1", "--backend", "native")
        self.assertNotIn("CMAKE-AUTHORITY", built)
        artifacts = list((self.root / ".vix").rglob("backend/app"))
        if os.name == "nt":
            artifacts = list((self.root / ".vix").rglob("backend/app.exe"))
        self.assertEqual(len(artifacts), 1)
        self.assertIn("NATIVE-AUTHORITY", subprocess.check_output([str(artifacts[0])], text=True))
        self.assertIn("NATIVE-AUTHORITY", self.command("run", "app", "-r", "--diagnostics=off", "--backend=native", "--", "--backend=cmake"))
        self.assertIn("native-authority", self.command("test", "--list", "--backend", "native"))
        self.command("test", "native-authority", "-r", "--diagnostics=off", "--backend=native")
        warm = self.command("build", "app", "-r", "--backend=native", "--verbose", "-j", "2")
        self.assertIn("Up to date", warm)
        self.assertNotIn("Compiling ", warm)
        self.assertNotIn("Linking ", warm)
        self.assert_sources_preserved()

    def test_unused_sdk_prefix_preserves_compiled_artifacts(self):
        self.environment["VIX_SELECTED_SDK_PREFIX"] = ""
        self.command("build", "app", "-r", "-j", "2", "--backend=native")
        artifacts = list((self.root / ".vix/build").glob("*/backend/app"))
        self.assertEqual(len(artifacts), 1)
        before = artifacts[0].read_bytes(), artifacts[0].stat().st_mtime_ns
        self.environment["VIX_SELECTED_SDK_PREFIX"] = str(self.base / "unused SDK Ω")
        warmed = self.command("build", "app", "-r", "-j", "2", "--backend=native", "--verbose")
        self.assertIn("Up to date", warmed)
        self.assertNotIn("Compiling ", warmed)
        self.assertNotIn("Linking ", warmed)
        self.assertEqual((artifacts[0].read_bytes(), artifacts[0].stat().st_mtime_ns), before)
        self.assert_sources_preserved()

    def test_invalid_and_conflicting_selection(self):
        for command in ("build", "run", "test", "dev"):
            for values in (("--backend",), ("--backend=" ,), ("--backend=unknown",),
                           ("--backend=native", "--backend=cmake")):
                with self.subTest(command=command, values=values):
                    self.assertIn("--backend", self.command(command, *values, expected=2))
        self.assertFalse((self.root / ".vix").exists())
        self.command("build", "app", "--backend=native", "-m", "-DFOO=ON", expected=2)
        self.command("build", "native.cpp", "--backend=native", expected=2)
        self.command("run", "native.cpp", "--backend=native", expected=2)
        self.command("dev", "native.cpp", "--backend=native", expected=2)
        (self.root / "CMakeLists.txt").unlink()
        for arguments in (("build",), ("run", "app"), ("test", "--list")):
            self.assertIn("unavailable in the nearest project",
                self.command(*arguments, "--backend=cmake", expected=1))

    def test_explicit_native_workspace_member(self):
        member = self.root / "member"
        member.mkdir()
        (member / "vix.toml").write_text((self.root / "vix.toml").read_text(), encoding="utf-8")
        (member / "native.cpp").write_bytes((self.root / "native.cpp").read_bytes())
        (member / "CMakeLists.txt").write_text('message(FATAL_ERROR "wrong member authority")\n')
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="workspace"\n'
            '[[workspace.members]]\nname="member"\npath="member"\n')
        self.command("build", "member::app", "-r", "-j", "2", "--backend=native")
        self.assertIn("NATIVE-AUTHORITY", self.command("run", "member::app", "-r",
            "--diagnostics=off", "--backend=native"))
        self.assertIn("member::native-authority", self.command("test", "--list", "--backend=native"))

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "external CMake tools unavailable")
    def test_explicit_external_cmake_keeps_its_own_sources(self):
        self.command("build", "app", "-r", "-j", "2", "--backend=cmake")
        self.assertIn("CMAKE-AUTHORITY", self.command("run", "app", "-r", "--backend", "cmake"))
        self.assertIn("cmake-authority", self.command("test", "--list", "--backend=cmake"))
        self.assertNotIn("NATIVE-AUTHORITY", self.command("test", "--backend=cmake"))
        self.assert_sources_preserved()


if __name__ == "__main__":
    unittest.main()
