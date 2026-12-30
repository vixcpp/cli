"""Exercise real foreign intermediate formats through preconfigured Clang drivers."""
import hashlib
import os
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from QualificationTools import require_tool_inputs

if len(sys.argv) == 2:
    sys.argv.extend(require_tool_inputs([('VIX_CLI_TEST_FOREIGN_CLANG', None)]))

VIX, CLANG = (str(Path(sys.argv.pop(1)).resolve()) for _ in range(2))


class NativeForeignEmission(unittest.TestCase):
    def test_foreign_intermediates_and_explicit_backend_limits(self):
        cases = (("x86_64-pc-windows-msvc", b"\x64\x86"),
                 ("arm64-apple-darwin", b"\xcf\xfa\xed\xfe"),
                 ("aarch64-unknown-linux-android24", b"\x7fELF"),
                 ("wasm32-unknown-wasi", b"\0asm"))
        for triple, magic in cases:
            with self.subTest(triple=triple), tempfile.TemporaryDirectory(prefix="vix CLI foreign emission ") as temporary:
                fixture = Path(temporary)
                root = fixture / "project files"
                tools = fixture / "configured tools"
                root.mkdir(); tools.mkdir()
                cxx = tools / (triple + "-clang++")
                cc = tools / (triple + "-clang")
                cxx.symlink_to(CLANG); cc.symlink_to(CLANG)
                env = dict(os.environ, CXX=str(cxx), CC=str(cc), CXXFLAGS="", CFLAGS="", CPPFLAGS="", LDFLAGS="", AR="",
                           HOME=str(fixture / "home"), XDG_CACHE_HOME=str(fixture / "cache"), NO_COLOR="1")
                for name in ("VIX_SELECTED_SDK_PREFIX", "VIX_NATIVE_ENGINE_PLANNER", "CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH", "VIX_REGISTRY_TOKEN"):
                    env.pop(name, None)
                source = root / "main file.cpp"
                source.write_text("int main(){return 41;}\n")
                def invoke(*args, expected=0):
                    command = [VIX, *args]
                    if args[0] == "build":
                        command[2:2] = ["--jobs", "2"]
                    result = subprocess.run(command, cwd=root, env=env, capture_output=True, text=True, timeout=45)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    return result.stdout + result.stderr
                def outputs(text):
                    categories = {"preprocessed", "assembly", "object", "artifact", "dependencies", "disassembly"}
                    return [(kind, Path(path)) for line in text.splitlines() if ": " in line
                            for kind, path in [line.split(": ", 1)] if kind in categories]
                for emission in ("artifact", "all", "disassembly", "link-map"):
                    output = invoke("build", source.name, "-p", triple, "-e", emission, expected=2)
                    if triple.startswith(("wasm", "aarch64-unknown-linux-android", "arm64-apple")):
                        self.assertTrue(any(reason in output for reason in ("SDK", "runtime", "linker")), output)
                    else:
                        self.assertIn("intermediate-only", output)
                    self.assertEqual(outputs(output), [])
                args = ("build", source.name, "-p", triple, "-e", "preprocessed,assembly,object,dependencies")
                first = outputs(invoke(*args))
                self.assertEqual({kind for kind, _ in first}, {"preprocessed", "assembly", "object", "dependencies"})
                obj = next(path for kind, path in first if kind == "object")
                self.assertTrue(obj.read_bytes().startswith(magic))
                if magic == b"\x64\x86":
                    self.assertEqual(obj.suffix, ".obj")
                before = [(path, path.stat().st_mtime_ns, hashlib.sha256(path.read_bytes()).hexdigest()) for _, path in first]
                self.assertEqual(first, outputs(invoke(*args)))
                self.assertEqual(before, [(path, path.stat().st_mtime_ns, hashlib.sha256(path.read_bytes()).hexdigest()) for _, path in first],
                                 "an unchanged foreign emission republished or modified its files")
                direct = outputs(invoke(source.name, "--platform=" + triple, "--emit=object"))
                self.assertEqual([kind for kind, _ in direct], ["object"])
                self.assertTrue(direct[0][1].read_bytes().startswith(magic))
                destination = fixture / ("object result" + obj.suffix)
                scalar = outputs(invoke("build", source.name, "-p", triple, "-e", "object", "-o", str(destination)))
                self.assertEqual(scalar, [("object", destination)])
                self.assertTrue(destination.read_bytes().startswith(magic))
                if shutil.which("llvm-objdump", path=env.get("PATH")):
                    inspection_args = (source.name, "--platform=" + triple, "-e", "object,disassembly")
                    inspected = outputs(invoke(*inspection_args))
                    self.assertEqual({kind for kind, _ in inspected}, {"object", "disassembly"})
                    report = next(path for kind, path in inspected if kind == "disassembly")
                    report_text = report.read_text()
                    self.assertIn("Disassembly of section", report_text)
                    self.assertTrue("41" in report_text or "0x29" in report_text)
                    report_time = report.stat().st_mtime_ns
                    self.assertEqual(inspected, outputs(invoke(*inspection_args)))
                    self.assertEqual(report_time, report.stat().st_mtime_ns)
                else:
                    unavailable = invoke(source.name, "--platform=" + triple, "-e", "object,disassembly", expected=2)
                    self.assertIn("llvm-objdump", unavailable)
                    self.assertEqual(outputs(unavailable), [])
                self.assertFalse((root / ".vix").exists(), "standalone emission contaminated its sources")
                (root / "unit.c").write_text("#ifndef CLI_FOREIGN\n#error target argument missing\n#endif\nint value(void){return 41;}\n")
                source.write_text("#ifndef CLI_FOREIGN\n#error target argument missing\n#endif\nint main(){return 41;}\n")
                (root / "vix.toml").write_text('format=2\n[project]\nname="foreign-cli"\n'
                    '[[targets]]\nname="core"\nkind="static"\nsources=["main file.cpp","unit.c"]\n')
                native_args = ("build", "core", "--platform", triple, "-r", "-c", "-DCLI_FOREIGN=1", "-e", "object")
                native = outputs(invoke(*native_args))
                self.assertEqual([kind for kind, _ in native], ["object", "object"])
                self.assertTrue(all(path.read_bytes().startswith(magic) for _, path in native))
                native_times = [path.stat().st_mtime_ns for _, path in native]
                self.assertEqual(native, outputs(invoke(*native_args)))
                self.assertEqual(native_times, [path.stat().st_mtime_ns for _, path in native])
                if shutil.which("llvm-objdump", path=env.get("PATH")):
                    inspected_native_args = native_args[:-1] + ("object,disassembly",)
                    inspected_native = outputs(invoke(*inspected_native_args))
                    self.assertEqual([kind for kind, _ in inspected_native].count("object"), 2)
                    self.assertEqual([kind for kind, _ in inspected_native].count("disassembly"), 2)
                    self.assertNotIn("artifact", [kind for kind, _ in inspected_native])
                    self.assertTrue(all("Disassembly" in path.read_text() for kind, path in inspected_native if kind == "disassembly"))
                    inspection_times = [(path, path.stat().st_mtime_ns) for _, path in inspected_native]
                    self.assertEqual(inspected_native, outputs(invoke(*inspected_native_args)))
                    self.assertEqual(inspection_times, [(path, path.stat().st_mtime_ns) for _, path in inspected_native])
                else:
                    unavailable = invoke(*(native_args[:-1] + ("object,disassembly",)), expected=2)
                    self.assertIn("llvm-objdump", unavailable)
                    self.assertEqual(outputs(unavailable), [])
                sdk = fixture / "host SDK"
                (sdk / "include").mkdir(parents=True)
                env["VIX_SELECTED_SDK_PREFIX"] = str(sdk)
                rejected_sdk = invoke(*native_args, expected=2)
                self.assertIn("SDK", rejected_sdk)
                self.assertEqual(outputs(rejected_sdk), [])
                env.pop("VIX_SELECTED_SDK_PREFIX")
                archive_args = native_args[:-1] + ("artifact",)
                if triple.startswith("x86_64-pc-windows"):
                    rejected = invoke(*archive_args, expected=2)
                    self.assertIn("intermediate-only", rejected)
                    self.assertEqual(outputs(rejected), [])
                elif not shutil.which("llvm-ar"):
                    unavailable = invoke(*archive_args, expected=2)
                    self.assertIn("archiver", unavailable)
                    self.assertEqual(outputs(unavailable), [])
                else:
                    published = outputs(invoke(*archive_args))
                    self.assertEqual([kind for kind, _ in published], ["artifact"])
                    archive = published[0][1]
                    self.assertTrue(archive.read_bytes().startswith(b"!<arch>\n"))
                    stamp = archive.stat().st_mtime_ns
                    self.assertEqual(published, outputs(invoke(*archive_args)))
                    self.assertEqual(archive.stat().st_mtime_ns, stamp, "warm foreign build republished its archive")
                    all_outputs = outputs(invoke(*(native_args[:-1] + ("all",))))
                    for kind, count in (("preprocessed", 2), ("assembly", 2), ("object", 2), ("artifact", 1)):
                        self.assertEqual([category for category, _ in all_outputs].count(kind), count)
                    self.assertEqual(archive.stat().st_mtime_ns, stamp, "compiler inspection outputs republished an unchanged archive")
                    if shutil.which("llvm-objdump"):
                        inspected = outputs(invoke(*(native_args[:-1] + ("disassembly",))))
                        self.assertEqual([kind for kind, _ in inspected], ["disassembly"])
                        self.assertIn("Disassembly of section", inspected[0][1].read_text())
                        self.assertEqual(archive.stat().st_mtime_ns, stamp)
                        supplied = root / "supplied archive.a"
                        shutil.copyfile(archive, supplied)
                        provider_bytes, provider_stamp = supplied.read_bytes(), supplied.stat().st_mtime_ns
                        with (root / "vix.toml").open("a") as manifest:
                            manifest.write('[[targets]]\nname="provided"\nkind="static"\nartifact="supplied archive.a"\n')
                        imported = outputs(invoke("build", "provided", "-p", triple, "-e", "disassembly"))
                        self.assertEqual([kind for kind, _ in imported], ["disassembly"])
                        self.assertIn("Disassembly of section", imported[0][1].read_text())
                        self.assertEqual(provider_bytes, supplied.read_bytes())
                        self.assertEqual(provider_stamp, supplied.stat().st_mtime_ns)



if __name__ == "__main__":
    unittest.main()
