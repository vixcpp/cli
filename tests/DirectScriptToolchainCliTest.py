"""Verify tool content and publication through the actual standalone run path."""
import os
from pathlib import Path
import shutil
import shlex
import signal
import time
import subprocess
import sys
import tempfile
import unittest

VIX, RELAY = (str(Path(sys.argv.pop(1)).resolve()) for _ in range(2))


class DirectScriptToolchain(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vix direct toolchain ")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.compiler = self.root / "configured compiler"
        shutil.copy2(RELAY, self.compiler)
        with self.compiler.open("ab") as stream:
            stream.write(b"A")
        self.source = self.root / "main file.cpp"
        self.source.write_text('#include <cstdio>\nint main(){std::printf("%d\\n",VIX_RELAY_VALUE);}\n')
        self.log = self.root / "actual compilations"
        self.env = dict(os.environ, HOME=str(self.root / "home"), XDG_CACHE_HOME=str(self.root / "cache"), CXX=str(self.compiler),
                        NO_COLOR="1", VIX_TEST_RELAY_LOG=str(self.log))
        for name in ("VIX_SELECTED_SDK_PREFIX", "VIX_REGISTRY_TOKEN", "CXXFLAGS", "CPPFLAGS", "CFLAGS", "LDFLAGS",
                     "CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX",
                     "VIX_TEST_RELAY_REPLACE_AFTER_COMPILE", "VIX_TEST_RELAY_REPLACE_AFTER_QUERY", "VIX_TEST_RELAY_DELAY_QUERY",
                     "VIX_NATIVE_WRAPPER_VALUE"):
            self.env.pop(name, None)

    def replace(self, marker):
        before = self.compiler.stat()
        pending = self.root / "python compiler replacement"
        shutil.copy2(self.compiler, pending)
        with pending.open("r+b") as stream:
            stream.seek(-1, 2)
            stream.write(marker.encode())
        os.utime(pending, ns=(before.st_atime_ns, before.st_mtime_ns))
        os.replace(pending, self.compiler)
        self.assertEqual(self.compiler.stat().st_size, before.st_size)
        self.assertEqual(self.compiler.stat().st_mtime_ns, before.st_mtime_ns)

    def run_script(self, *options, value=None, failure=None):
        result = subprocess.run([VIX, "run", str(self.source), "--diagnostics=off", *options],
                                cwd=self.root, env=self.env, text=True, capture_output=True, timeout=45)
        if failure:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(failure, result.stdout + result.stderr)
            self.assertFalse(any(line.strip() in ("41", "42") for line in result.stdout.splitlines()),
                             "an artifact ran despite failed tool validation")
        else:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(result.stdout.strip(), str(value), result.stdout + result.stderr)
        return result

    def compilations(self):
        return self.log.read_text().splitlines() if self.log.exists() else []

    def test_content_changes_and_failed_build_recovery(self):
        self.run_script(value=41)
        self.run_script(value=41)
        self.assertEqual(self.compilations(), ["A"])
        for marker, value, count in (("B", 42, 2), ("A", 41, 2), ("B", 42, 2)):
            self.replace(marker)
            self.run_script(value=value)
            self.run_script(value=value)
            self.assertEqual(len(self.compilations()), count, "verified cache reuse repeated compiler work")
        self.source.write_text('#include <cstdio>\n#if VIX_RELAY_VALUE==41\n#error REJECT_COMPILER_A\n#endif\n'
                               'int main(){std::printf("%d\\n",VIX_RELAY_VALUE);}\n')
        self.replace("A")
        self.run_script(failure="REJECT_COMPILER_A")
        failures = len(self.compilations())
        self.run_script(failure="REJECT_COMPILER_A")
        self.assertEqual(len(self.compilations()), failures + 1, "failed builds must remain retryable")
        self.replace("B")
        self.run_script(value=42)
        self.assertEqual(len(self.compilations()), failures + 2)

    def test_replacement_during_preparation_and_compilation(self):
        self.run_script(value=41)
        self.replace("B")
        self.run_script(value=42)
        self.replace("A")
        before = len(self.compilations())
        trigger = self.root / "change after target query"
        trigger.write_text("B")
        self.env["VIX_TEST_RELAY_REPLACE_AFTER_QUERY"] = str(trigger)
        self.run_script(failure="toolchain changed")
        self.assertFalse(trigger.exists(), "the compiler query replacement never occurred")
        self.assertEqual(len(self.compilations()), before)
        self.env.pop("VIX_TEST_RELAY_REPLACE_AFTER_QUERY")
        self.run_script(value=42)
        self.assertEqual(len(self.compilations()), before)
        self.replace("A")
        trigger = self.root / "change after compile"
        trigger.write_text("B")
        self.env["VIX_TEST_RELAY_REPLACE_AFTER_COMPILE"] = str(trigger)
        extra = "--compiler-arg=-DREQUEST_MARKER=1"
        self.run_script(extra, failure="toolchain changed during compilation")
        self.assertFalse(trigger.exists(), "the compile-time replacement never occurred")
        self.assertEqual(len(self.compilations()), before + 1)
        self.assertEqual(list(self.root.rglob("*.pending")), [], "failed publication retained incomplete candidates")
        self.env.pop("VIX_TEST_RELAY_REPLACE_AFTER_COMPILE")
        self.run_script(extra, value=42)
        self.run_script(extra, value=42)
        self.assertEqual(len(self.compilations()), before + 2)

        self.source.write_text('#include <cstdio>\n#if VIX_RELAY_VALUE==41\n#error UNCACHEABLE_TOOL_FAILURE\n#endif\n'
                               'int main(){std::printf("%d\\n",VIX_RELAY_VALUE);}\n')
        self.replace("A")
        trigger = self.root / "change during failed compile"
        trigger.write_text("B")
        self.env["VIX_TEST_RELAY_REPLACE_AFTER_COMPILE"] = str(trigger)
        failed = self.run_script(failure="UNCACHEABLE_TOOL_FAILURE")
        self.assertIn("will not be cached", failed.stderr)
        self.assertEqual(list(self.root.rglob("failure.meta")), [], "changed tools certified a failed compilation")
        self.env.pop("VIX_TEST_RELAY_REPLACE_AFTER_COMPILE")
        self.replace("A")
        failed_count = len(self.compilations())
        self.run_script(failure="UNCACHEABLE_TOOL_FAILURE")
        self.assertEqual(len(self.compilations()), failed_count + 1)
        self.replace("B")
        self.run_script(value=42)

    def test_observed_wrapper_macros_participate_in_script_identity(self):
        self.compiler.write_text('#!/bin/sh\nexec ' + shlex.quote(RELAY) +
                                 ' "-DWRAPPER_VALUE=${VIX_NATIVE_WRAPPER_VALUE:-41}" "$@"\n')
        self.source.write_text('#include <cstdio>\nint main(){std::printf("%d\\n",WRAPPER_VALUE);}\n')
        for value in (41, 42, 41, 42):
            self.env["VIX_NATIVE_WRAPPER_VALUE"] = str(value)
            self.run_script(value=value)
            before = len(self.compilations())
            self.run_script(value=value)
            self.assertEqual(len(self.compilations()), before, "unchanged wrapper settings repeated compilation")
        self.assertEqual(len(self.compilations()), 2, "verified wrapper A/B contexts were not reused")
        self.assertFalse((self.root / ".vix").exists(), "compiler probe state polluted the source directory")

    def test_system_headers_remain_observed_cache_inputs(self):
        sdk = self.root / "SDK system headers"
        sdk.mkdir()
        header = sdk / "standalone_value.hpp"
        header.write_text("inline constexpr int standalone_value=41;\n")
        self.env["CPLUS_INCLUDE_PATH"] = str(sdk)
        self.source.write_text('#include <cstdio>\n#include <standalone_value.hpp>\n'
                               'int main(){std::printf("%d\\n",standalone_value);}\n')
        for value in (41, 42, 41, 42):
            stamp = header.stat()
            header.write_text(f"inline constexpr int standalone_value={value};\n")
            os.utime(header, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
            self.run_script(value=value)
            before = len(self.compilations())
            self.run_script(value=value)
            self.assertEqual(len(self.compilations()), before, "unchanged system headers repeated compilation")

    def test_missing_empty_header_does_not_match_its_old_content(self):
        header = self.root / "empty.hpp"
        header.write_text("")
        self.source.write_text('#include "empty.hpp"\n#include <cstdio>\n'
                               'int main(){std::printf("%d\\n",VIX_RELAY_VALUE);}\n')
        self.run_script(value=41)
        header.unlink()
        self.run_script(failure="empty.hpp")
        header.write_text("")
        self.run_script(value=41)
        before = len(self.compilations())
        self.run_script(value=41)
        self.assertEqual(len(self.compilations()), before, "restored empty header repeated compilation")

    def test_logical_header_paths_keep_the_compilers_lookup_semantics(self):
        (self.root / "real/child").mkdir(parents=True)
        (self.root / "real/headers").mkdir()
        (self.root / "headers").mkdir()
        (self.root / "alias").symlink_to("real/child", target_is_directory=True)
        header = self.root / "real/headers/standalone_value.hpp"
        header.write_text("inline constexpr int standalone_value=41;\n")
        (self.root / "headers/standalone_value.hpp").write_text("inline constexpr int standalone_value=41;\n")
        self.source.write_text('#include <cstdio>\n#include <standalone_value.hpp>\n'
                               'int main(){std::printf("%d\\n",standalone_value);}\n')
        include = "--compiler-arg=-I" + str(self.root / "alias/../headers")
        for value in (41, 42, 41, 42):
            stamp = header.stat()
            header.write_text(f"inline constexpr int standalone_value={value};\n")
            os.utime(header, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
            self.run_script(include, value=value)
            before = len(self.compilations())
            self.run_script(include, value=value)
            self.assertEqual(len(self.compilations()), before, "unchanged logical headers repeated compilation")

    def test_metadata_cancellation_retires_the_compiler_process(self):
        delay = self.root / "metadata query gate"
        delay.write_text("wait")
        self.env["VIX_TEST_RELAY_DELAY_QUERY"] = str(delay)
        child = subprocess.Popen([VIX, "run", str(self.source), "--diagnostics=off"],
                                 cwd=self.root, env=self.env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 8
            while not Path(str(delay) + ".started").exists() and child.poll() is None and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertTrue(Path(str(delay) + ".started").exists(), "the actual metadata process never reached its gate")
            child.send_signal(signal.SIGINT)
            stdout, stderr = child.communicate(timeout=8)
            self.assertEqual(child.returncode, 130, stdout + stderr)
            self.assertEqual(self.compilations(), [])
            delay.unlink()
            time.sleep(0.2)
            self.assertFalse(Path(str(delay) + ".resumed").exists(), "a compiler metadata process survived cancellation")
            self.assertEqual(list(self.root.rglob("*.pending")), [])
        finally:
            if child.poll() is None:
                child.kill()
                child.communicate(timeout=5)
            delay.unlink(missing_ok=True)
        self.env.pop("VIX_TEST_RELAY_DELAY_QUERY")
        self.run_script(value=41)


if __name__ == "__main__":
    unittest.main()
