"""Exercise native Mach-O publication through real preconfigured Clang/LLD tools.

This Linux-hosted cross test does not supply an Apple SDK or execute target code.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from QualificationTools import require_tool_inputs

if len(sys.argv) == 2:
    sys.argv.extend(require_tool_inputs([('VIX_CLI_TEST_FOREIGN_CLANG', None), ('VIX_CLI_TEST_APPLE_LINKER', None), ('VIX_CLI_TEST_APPLE_ARCHIVER', None)]))

VIX, CLANG, LINKER, ARCHIVER = (str(Path(sys.argv.pop(1)).absolute()) for _ in range(4))


class NativeAppleToolchain(unittest.TestCase):
    def test_native_graph_and_cache(self):
        for triple, cpu in (("x86_64-apple-macos11.0", 0x01000007),
                            ("arm64-apple-macos11.0", 0x0100000C)):
            with self.subTest(triple=triple), tempfile.TemporaryDirectory(prefix="vix CLI Apple ") as temporary:
                fixture = Path(temporary)
                root = fixture / "project é files"
                tools = fixture / "configured tools"
                root.mkdir(); tools.mkdir()
                compiler = tools / "selected compiler"
                compiler.write_text("#!" + sys.executable + "\n" +
                    "import os,sys\n" +
                    "args=sys.argv[1:]\n" +
                    "link=not any(a in ('-c','-E','-S','-fsyntax-only','-dumpmachine') or a.startswith('-print-') for a in args)\n" +
                    "tool=" + repr(CLANG) + "\n" +
                    "os.execv(tool,[tool," + repr("--target=" + triple) + "]+(['-mlinker-version=820'] if link else [])+args)\n")
                compiler.chmod(0o755)
                linker = tools / "ld64.lld"
                linker.symlink_to(LINKER)  # Preserve LLD's argv[0] role.
                env = dict(os.environ, CXX=str(compiler), CC=str(compiler), AR=ARCHIVER,
                           CFLAGS="", CXXFLAGS="", CPPFLAGS="", NO_COLOR="1",
                           HOME=str(fixture / "home"), XDG_CACHE_HOME=str(fixture / "cache"),
                           LDFLAGS='-nostdlib -Wl,-fixup_chains -fuse-ld="' + str(linker) + '"')
                for name in ("VIX_SELECTED_SDK_PREFIX", "VIX_NATIVE_ENGINE_PLANNER", "CPATH",
                             "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH", "VIX_REGISTRY_TOKEN", "SDKROOT",
                             "MACOSX_DEPLOYMENT_TARGET"):
                    env.pop(name, None)
                (root / "vix.toml").write_text('format=2\n[project]\nname="apple-cli"\n'
                    '[[targets]]\nname="core"\nkind="static"\nsources=["value.c"]\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    'uses={private=["core"]}\n')
                (root / "main.cpp").write_text('extern "C" int value(void);int main(){return value();}\n')
                (root / "value.c").write_text('#include "value.h"\nint value(void){return VALUE;}\n')
                header = root / "value.h"
                header.write_text("#define VALUE 41\n")

                def invoke(*args, success=True):
                    command = [VIX, "build", "app", "--jobs", "2", "--platform", triple, *args]
                    result = subprocess.run(command, cwd=root, env=env, capture_output=True, text=True, timeout=45)
                    output = result.stdout + result.stderr
                    self.assertEqual(result.returncode == 0, success, output)
                    self.assertNotIn("not yet implemented", output)
                    return output

                def outputs(text):
                    categories = {"preprocessed", "assembly", "object", "artifact", "dependencies", "link-map"}
                    return [(kind, Path(path)) for line in text.splitlines() if ": " in line
                            for kind, path in [line.split(": ", 1)] if kind in categories]

                emitted = outputs(invoke("-r", "-e", "all,link-map"))
                self.assertEqual({kind for kind, _ in emitted}, {"preprocessed", "assembly", "object", "artifact", "link-map"})
                binary = next(path for kind, path in emitted if kind == "artifact")
                self.assertEqual(binary.read_bytes()[:4], b"\xcf\xfa\xed\xfe")
                self.assertEqual(int.from_bytes(binary.read_bytes()[4:8], "little"), cpu)
                before = [(path, path.stat().st_mtime_ns, hashlib.sha256(path.read_bytes()).hexdigest()) for _, path in emitted]
                self.assertEqual(emitted, outputs(invoke("-r", "-e", "all,link-map")))
                self.assertEqual(before, [(path, path.stat().st_mtime_ns, hashlib.sha256(path.read_bytes()).hexdigest()) for _, path in emitted])
                original = binary.read_bytes()
                times = (header.stat().st_atime_ns, header.stat().st_mtime_ns)
                header.write_text("#define VALUE 42\n"); os.utime(header, ns=times)
                invoke("-r", "-e", "artifact")
                self.assertNotEqual(binary.read_bytes(), original)
                header.write_text("#define VALUE 41\n"); os.utime(header, ns=times)
                invoke("-r", "-e", "artifact")
                self.assertEqual(binary.read_bytes(), original)

                (root / "main.cpp").write_text('int missing_symbol();int main(){return missing_symbol();}\n')
                failure = invoke("-r", "-e", "artifact", success=False)
                self.assertIn("missing_symbol", failure)
                self.assertEqual(binary.read_bytes(), original)
                (root / "main.cpp").write_text('extern "C" int value(void);int main(){return value();}\n')
                invoke("-r", "-e", "artifact")
                self.assertEqual(binary.read_bytes(), original)
                debug = outputs(invoke("-e", "artifact"))
                self.assertNotEqual(next(path for kind, path in debug if kind == "artifact"), binary)
                invoke("-r", "-e", "artifact")
                self.assertEqual(binary.read_bytes(), original)

                # A deliberately synthetic C SDK tests the frontend's actual
                # sysroot and dependency-observation path, not Apple deployment.
                root = fixture / "C SDK consumer"
                root.mkdir()
                sdk = fixture / "synthetic SDK"
                (sdk / "usr/lib").mkdir(parents=True)
                sdk_stub = sdk / "usr/lib/libSystem.tbd"
                stub = ("--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos, arm64-macos ]\n"
                        "install-name: '/usr/lib/libSystem.dylib'\nexports:\n"
                        "  - targets: [ x86_64-macos, arm64-macos ]\n    symbols: [ _sdk_value ]\n"
                        "reexported-libraries:\n  - targets: [ x86_64-macos, arm64-macos ]\n"
                        "    libraries: [ '/usr/lib/libembedded.dylib' ]\n"
                        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos, arm64-macos ]\n"
                        "install-name: '/usr/lib/libembedded.dylib'\nexports:\n"
                        "  - targets: [ x86_64-macos, arm64-macos ]\n    symbols: [ _embedded ]\n...\n")
                sdk_stub.write_text(stub)
                embedded_stub = sdk / "usr/lib/libembedded.tbd"
                external_embedded = ("--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos, arm64-macos ]\n"
                                     "install-name: '/usr/lib/libembedded.dylib'\nexports:\n"
                                     "  - targets: [ x86_64-macos, arm64-macos ]\n    symbols: [ _embedded ]\n...\n")
                embedded_stub.write_text(external_embedded)
                framework = sdk / "System/Library/Frameworks/Fixture.framework/Fixture.tbd"
                framework.parent.mkdir(parents=True)
                framework.write_text("--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos, arm64-macos ]\n"
                    "install-name: '/System/Library/Frameworks/Fixture.framework/Fixture'\nexports:\n"
                    "  - targets: [ x86_64-macos, arm64-macos ]\n    symbols: [ _framework_value ]\n...\n")
                c_driver = tools / "selected C compiler"
                c_driver.write_text(compiler.read_text().replace("tool=", "args=['--driver-mode=gcc',*args]\ntool=", 1))
                c_driver.chmod(0o755)
                env["CC"] = str(c_driver)
                env["LDFLAGS"] = '-Wl,-fixup_chains -fuse-ld="' + str(linker) + '"'
                (root / "vix.toml").write_text('format=2\n[project]\nname="sdk-consumer"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.c"]\nsystem={private=["framework:Fixture"]}\n')
                (root / "main.c").write_text('int sdk_value(void);int embedded(void);int framework_value(void);int main(void){return sdk_value()+embedded()+framework_value();}\n')
                sdk_args = ("-r", "--sysroot", str(sdk), "-e", "artifact")
                sdk_outputs = outputs(invoke(*sdk_args))
                sdk_binary = next(path for kind, path in sdk_outputs if kind == "artifact")
                sdk_original, sdk_time = sdk_binary.read_bytes(), sdk_binary.stat().st_mtime_ns
                self.assertEqual(int.from_bytes(sdk_original[4:8], "little"), cpu)
                self.assertEqual(sdk_outputs, outputs(invoke(*sdk_args)))
                self.assertEqual((sdk_binary.read_bytes(), sdk_binary.stat().st_mtime_ns), (sdk_original, sdk_time))
                stub_times = (sdk_stub.stat().st_atime_ns, sdk_stub.stat().st_mtime_ns)
                sdk_stub.write_text(stub.replace("_sdk_value", "_bad_value")); os.utime(sdk_stub, ns=stub_times)
                self.assertIn("sdk_value", invoke(*sdk_args, success=False))
                self.assertEqual(sdk_binary.read_bytes(), sdk_original)
                sdk_stub.write_text(stub); os.utime(sdk_stub, ns=stub_times)
                invoke(*sdk_args)
                self.assertEqual(sdk_binary.read_bytes(), sdk_original)
                embedded_times = (embedded_stub.stat().st_atime_ns, embedded_stub.stat().st_mtime_ns)
                embedded_stub.write_text(external_embedded.replace("_embedded", "_missingx"))
                os.utime(embedded_stub, ns=embedded_times)
                self.assertIn("embedded", invoke(*sdk_args, success=False))
                self.assertEqual(sdk_binary.read_bytes(), sdk_original)
                embedded_stub.write_text(external_embedded); os.utime(embedded_stub, ns=embedded_times)
                invoke(*sdk_args)
                self.assertEqual(sdk_binary.read_bytes(), sdk_original)
                ordered_sdk_args = (*sdk_args, "-l", "-Wl,-search_dylibs_first,-search_paths_first")
                ordered_outputs = outputs(invoke(*ordered_sdk_args))
                self.assertEqual([kind for kind, _ in ordered_outputs], ["artifact"])
                ordered_binary = ordered_outputs[0][1]
                self.assertEqual(int.from_bytes(ordered_binary.read_bytes()[4:8], "little"), cpu)
                ordered_time = ordered_binary.stat().st_mtime_ns
                self.assertEqual(ordered_outputs, outputs(invoke(*ordered_sdk_args)))
                self.assertEqual(ordered_binary.stat().st_mtime_ns, ordered_time)
                # The same SDK locator can supply JSON v5. Acquisition bytes
                # stay authoritative; no platform-specific preparation occurs.
                def json_library(name, symbol):
                    return {"target_info": [{"target": "x86_64-macos"}, {"target": "arm64-macos"}],
                            "install_names": [{"name": name}], "exported_symbols": [{"text": {"global": [symbol]}}]}
                main_library = json_library("/usr/lib/libSystem.dylib", "_sdk_value")
                main_library["reexported_libraries"] = [{"names": ["/usr/lib/libembedded.dylib"]}]
                json_stub = json.dumps({"tapi_tbd_version": 5, "main_library": main_library,
                                       "libraries": [json_library("/usr/lib/libembedded.dylib", "_embedded")]})
                sdk_stub.write_text(json_stub); os.utime(sdk_stub, ns=stub_times)
                json_outputs = outputs(invoke(*sdk_args))
                self.assertEqual([kind for kind, _ in json_outputs], ["artifact"])
                json_binary = json_outputs[0][1]
                json_original = json_binary.read_bytes()
                self.assertEqual(int.from_bytes(json_original[4:8], "little"), cpu)
                json_time = json_binary.stat().st_mtime_ns
                self.assertEqual(json_outputs, outputs(invoke(*sdk_args)))
                self.assertEqual(json_binary.stat().st_mtime_ns, json_time)
                sdk_stub.write_text(json_stub.replace("_sdk_value", "_bad_value")); os.utime(sdk_stub, ns=stub_times)
                self.assertIn("sdk_value", invoke(*sdk_args, success=False))
                self.assertEqual(json_binary.read_bytes(), json_original)
                sdk_stub.write_text(json_stub); os.utime(sdk_stub, ns=stub_times)
                invoke(*sdk_args)
                self.assertEqual(json_binary.read_bytes(), json_original)


if __name__ == "__main__":
    unittest.main()
