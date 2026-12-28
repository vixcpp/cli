"""Real command regression, using the externally provisioned clang-format 18."""

import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(pathlib.Path(sys.argv.pop(1)).resolve())
FORMATTER = shutil.which("clang-format")


class Formatting(unittest.TestCase):
    def setUp(self):
        self.workspace = tempfile.TemporaryDirectory(prefix="vix-format-")
        self.root = pathlib.Path(self.workspace.name)
        self.file = self.root / "file with spaces.cpp"
        self.file.write_bytes(b"int main(){return 0;}\n")
        self.env = dict(
            os.environ,
            NO_COLOR="1",
            HOME=str(self.root),
            XDG_CACHE_HOME=str(self.root / "cache"),
        )

    def tearDown(self):
        self.root.chmod(0o700)
        self.workspace.cleanup()

    def run_fmt(self, *args, status=0, env=None):
        command = [VIX, "fmt", "--dir", str(self.root), *args]
        result = subprocess.run(
            command, capture_output=True, env=env or self.env, timeout=30
        )
        self.assertEqual(
            result.returncode, status, (command, result.stdout, result.stderr)
        )
        self.assertNotIn(b"\x1b", result.stdout + result.stderr)
        return result

    def test_file_integrity_check_and_idempotence(self):
        self.file.chmod(0o640)
        os.setxattr(self.file, "user.vix-test", b"metadata")
        before = self.file.read_bytes(), self.file.stat()
        self.run_fmt(self.file.name, "--check", status=1)
        self.assertEqual(self.file.read_bytes(), before[0])
        self.assertEqual(self.file.stat().st_mtime_ns, before[1].st_mtime_ns)
        self.run_fmt(self.file.name)
        after = self.file.stat()
        self.assertEqual(after.st_mode & 0o777, 0o640)
        self.assertEqual(os.getxattr(self.file, "user.vix-test"), b"metadata")
        self.run_fmt(self.file.name)
        self.assertEqual(self.file.stat().st_ino, after.st_ino)
        self.assertEqual(self.file.stat().st_mtime_ns, after.st_mtime_ns)
        self.run_fmt(self.file.name, "--check")

    def test_invalid_arguments_backend_and_empty(self):
        for args in [
            ("--unknown",),
            ("--verbose", "--quiet"),
            ("a.cpp", "b.cpp"),
            ("--dir",),
            ("--dir", "missing"),
        ]:
            self.run_fmt(*args, status=2)
        self.run_fmt(
            self.file.name, env=dict(self.env, PATH="/vix-missing-backend"), status=2
        )
        self.file.unlink()
        self.run_fmt(".", env=dict(self.env, PATH="/vix-missing-backend"))
        self.run_fmt("--help")

    def test_symlinks_hardlinks_exclusions(self):
        excluded = self.root / "vendor"
        excluded.mkdir()
        hidden = excluded / "untouched.hpp"
        hidden.write_text("int x=1;\n")
        self.run_fmt(".")
        self.assertEqual(hidden.read_text(), "int x=1;\n")
        link = self.root / "alias.cpp"
        link.symlink_to(self.file)
        self.run_fmt(link.name, status=2)
        alias = self.root / "alias"
        alias.symlink_to(excluded, target_is_directory=True)
        self.run_fmt("alias/untouched.hpp", status=2)
        hard = self.root / "hard.cpp"
        os.link(self.file, hard)
        self.run_fmt(hard.name, status=2)

    def test_native_ownership(self):
        header = self.root / "include"
        header.mkdir()
        (header / "h.hpp").write_text("int x=1;\n")
        other = self.root / "unowned.cpp"
        other.write_text("int y=2;\n")
        (self.root / "vix.toml").write_text(
            'format = 1\n[project]\nname = "owned"\n[[targets]]\nname = "app"\nkind = "executable"\nsources = ["file with spaces.cpp"]\n'
        )
        self.run_fmt()
        self.assertEqual(other.read_text(), "int y=2;\n")
        self.assertEqual((header / "h.hpp").read_text(), "int x=1;\n")
        manifest = self.root / "vix.toml"
        manifest.write_text(
            manifest.read_text() + '[targets.includes]\nprivate = ["include"]\n'
        )
        self.run_fmt()
        self.assertNotEqual((header / "h.hpp").read_text(), "int x=1;\n")
        self.assertFalse((self.root / ".vix").exists())

    def test_native_disabled_feature_ownership(self):
        inactive = self.root / "inactive.cpp"
        inactive.write_text("int value(){return 1;}\n")
        (self.root / "vix.toml").write_text(
            'format=2\n[project]\nname="feature-format"\n'
            '[[features]]\nname="extra"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["file with spaces.cpp"]\n'
            '[[targets]]\nname="inactive"\nkind="static"\nrequires-features=["extra"]\n'
            'sources=["inactive.cpp","unavailable.cpp"]\n')
        self.run_fmt()
        self.assertEqual(inactive.read_text(), "int value(){return 1;}\n")
        self.assertFalse((self.root / ".vix").exists())

    def test_native_platform_sources(self):
        active = self.root / "platform.cpp"
        c_source = self.root / "part.c"
        inactive = self.root / "inactive.cpp"
        for path in (active, c_source, inactive):
            path.write_text("int value(){return 1;}\n")
        (self.root / "vix.toml").write_text(
            'format=2\n[project]\nname="platform-format"\n[[targets]]\nname="app"\n'
            'kind="executable"\nsources=["file with spaces.cpp"]\n'
            '[[targets.source-groups]]\nsources=["platform.cpp","part.c"]\nwhen={os=["linux"]}\n'
            '[[targets.source-groups]]\nsources=["inactive.cpp","missing.cpp"]\nwhen={os=["windows"]}\n')
        self.run_fmt()
        self.assertEqual(active.read_text(), "int value() { return 1; }\n")
        self.assertEqual(c_source.read_text(), "int value() { return 1; }\n")
        self.assertEqual(inactive.read_text(), "int value(){return 1;}\n")
        self.assertFalse((self.root / ".vix").exists())

    def test_cmake_ownership_without_configure(self):
        cmake = self.root / "CMakeLists.txt"
        cmake.write_text(
            'cmake_minimum_required(VERSION 3.20)\nproject(owned LANGUAGES CXX)\nadd_executable(app "file with spaces.cpp")\n'
        )
        cmake.write_text(
            cmake.read_text()
            + 'file(WRITE "${CMAKE_BINARY_DIR}/machine.cpp" "int machine(){return 0;}\\n")\n'
            "set_source_files_properties(machine.cpp PROPERTIES GENERATED TRUE)\n"
            'target_sources(app PRIVATE "${CMAKE_BINARY_DIR}/machine.cpp")\n'
        )
        nested = self.root / "modules" / "core"
        nested.mkdir(parents=True)
        nested_file = nested / "new.cpp"
        nested_file.write_text("int new_source(){return 1;}\n")
        submodule = self.root / "modules" / "dependency"
        submodule.mkdir()
        (submodule / ".git").write_text("gitdir: elsewhere\n")
        borrowed = submodule / "borrowed.cpp"
        borrowed.write_text("int borrowed(){return 1;}\n")
        build_dir = self.root / "build-debug"
        build_dir.mkdir()
        (build_dir / "CMakeCache.txt").write_text("generated build directory\n")
        ignored = build_dir / "generated.cpp"
        ignored.write_text("int generated(){return 1;}\n")
        self.run_fmt()
        self.assertNotIn(b"main(){", self.file.read_bytes())
        self.assertNotIn("new_source(){", nested_file.read_text())
        self.assertIn("borrowed(){", borrowed.read_text())
        self.assertIn("generated(){", ignored.read_text())
        self.assertFalse((self.root / "build").exists())
        query = self.root / "build/.cmake/api/v1/query/client-vix"
        query.mkdir(parents=True)
        (query / "codemodel-v2").touch()
        subprocess.run(
            ["cmake", "-S", str(self.root), "-B", str(self.root / "build")],
            check=True,
            capture_output=True,
        )
        other = self.root / "unowned.cpp"
        other.write_text("int y=2;\n")
        generated = self.root / "build/generated.hpp"
        generated.write_text("int y=2;\n")
        self.run_fmt()
        self.assertEqual(other.read_text(), "int y = 2;\n")
        self.assertEqual(generated.read_text(), "int y=2;\n")
        self.assertNotIn(b"main(){", self.file.read_bytes())
        self.assertEqual(
            (self.root / "build" / "machine.cpp").read_text(), "int machine(){return 0;}\n"
        )

    def test_partial_batch_and_malformed(self):
        bad = self.root / "bad.cpp"
        bad.write_text("void f( {\n")
        result = self.run_fmt(".", "--check", status=2)
        self.assertIn(b"1 require formatting, 1 failed", result.stdout)
        self.assertEqual(result.stderr.count(b"error[T0000]"), 1)
        result = self.run_fmt(".", status=2)
        self.assertIn(b"1 formatted", result.stdout)
        self.assertEqual(bad.read_text(), "void f( {\n")

    def test_configuration_inheritance_and_line_endings(self):
        (self.root / ".clang-format").write_text(
            "BasedOnStyle: LLVM\nIndentWidth: 7\nInsertBraces: true\nSortIncludes: CaseSensitive\n"
        )
        self.file.write_bytes(
            b'#include "z.h"\r\n#include "a.h"\r\nvoid f(){if(true)f();}\r\n'
        )
        self.run_fmt(self.file.name)
        output = self.file.read_bytes()
        self.assertLess(output.index(b"z.h"), output.index(b"a.h"))
        self.assertIn(b"       ", output)
        self.assertEqual(output.count(b"{"), 1)
        self.assertNotIn(b"\n", output.replace(b"\r\n", b""))
        (self.root / ".clang-format").write_text("InvalidUnknownOption: true\n")
        self.run_fmt(self.file.name, status=2)
        self.assertEqual(self.file.read_bytes(), output)

    def test_readonly_and_commit_failure(self):
        before = self.file.read_bytes()
        self.file.chmod(0o444)
        self.run_fmt(self.file.name, status=2)
        self.assertEqual(self.file.read_bytes(), before)
        self.file.chmod(0o644)
        self.root.chmod(0o555)
        try:
            self.run_fmt(self.file.name, status=2)
        finally:
            self.root.chmod(0o700)
        self.assertEqual(self.file.read_bytes(), before)
        self.assertFalse(list(self.root.glob(".vix-format-*")))

    def fake_backend(self, body):
        folder = self.root / "tools"
        folder.mkdir(exist_ok=True)
        wrapper = folder / "clang-format"
        wrapper.write_text(
            "#!" + sys.executable + "\nimport sys, subprocess, pathlib\n" + body
        )
        wrapper.chmod(0o755)
        return dict(self.env, PATH=str(folder) + os.pathsep + self.env["PATH"])

    def test_concurrent_change_and_backend_version(self):
        env = self.fake_backend('print("clang-format version 17.0.0")\n')
        self.run_fmt(self.file.name, status=2, env=env)
        body = (
            'if "--version" in sys.argv:\n'
            ' print("clang-format version 18.1.3")\n'
            "else:\n"
            ' pathlib.Path(sys.argv[-1]).write_text("int concurrent_edit;\\n")\n'
            " print(\"<?xml version='1.0'?><replacements xml:space='preserve' incomplete_format='false'></replacements>\")\n"
        )
        env = self.fake_backend(body)
        self.run_fmt(self.file.name, status=2, env=env)
        self.assertEqual(self.file.read_text(), "int concurrent_edit;\n")
        self.assertFalse(list(self.root.glob(".vix-format-*")))

    def test_batch_counts_and_one_version_probe(self):
        for index in range(20):
            (self.root / (str(index) + ".hpp")).write_text("int x=1;\n")
        count = self.root / "versions"
        body = (
            'if "--version" in sys.argv:\n'
            " with open(" + repr(str(count)) + ',"a") as f:f.write("version\\n")\n'
            "sys.exit(subprocess.call([" + repr(FORMATTER) + "]+sys.argv[1:]))\n"
        )
        env = self.fake_backend(body)
        result = self.run_fmt(".", "--check", status=1, env=env)
        self.assertIn(b"21 require formatting, 0 failed", result.stdout)
        self.assertEqual(len(count.read_text().splitlines()), 1)
        self.run_fmt(".")
        result = self.run_fmt(".", "--check")
        self.assertIn(b"21 unchanged", result.stdout)

    def test_resource_and_unicode_cpp20(self):
        self.file.write_bytes(b"x" * (1024 * 1024 + 1))
        self.run_fmt(self.file.name, status=2)
        self.assertEqual(self.file.stat().st_size, 1024 * 1024 + 1)
        self.file.write_text(
            "#include <concepts>\n#include <iostream>\n"
            "#define PLUS(x) ((x)+1)\n"
            "template<class T> requires std::integral<T> T f(T x){return x+x;}\n"
            'int main(){std::cout<<PLUS(f(20))<<" héllo";}\n'
        )
        outputs = []
        for phase in ["original", "formatted"]:
            exe = self.root / phase
            subprocess.run(
                [
                    "c++",
                    "-std=c++20",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(self.file),
                    "-o",
                    str(exe),
                ],
                check=True,
                capture_output=True,
            )
            outputs.append(subprocess.check_output([str(exe)]))
            self.run_fmt(self.file.name)
        self.assertEqual(outputs, ["41 héllo".encode()] * 2)

    def test_include_order_before_after_compile(self):
        (self.root / "z.h").write_text("#define FLAG 1\n")
        (self.root / "a.h").write_text(
            "#ifdef FLAG\n#define VALUE 1\n#else\n#define VALUE 0\n#endif\n"
        )
        self.file.write_text(
            '#include "z.h"\n#include "a.h"\n#include <cstdio>\nint main(){printf("%d\\n",VALUE);}\n'
        )
        outputs = []
        for phase in ["before", "after"]:
            exe = self.root / phase
            subprocess.run(
                [
                    "c++",
                    "-std=c++20",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(self.file),
                    "-o",
                    str(exe),
                ],
                check=True,
                capture_output=True,
            )
            outputs.append(subprocess.check_output([str(exe)]))
            self.run_fmt(self.file.name)
        self.assertEqual(outputs, [b"1\n", b"1\n"])


if __name__ == "__main__":
    if not FORMATTER or "version 18." not in subprocess.check_output(
        [FORMATTER, "--version"], text=True
    ):
        print(
            "clang-format 18 is not provisioned; formatting CLI qualification unavailable"
        )
        raise SystemExit(77)
    unittest.main(verbosity=2)
