"""Qualification copies reuse the existing native parser and serializer."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import tomllib
import unittest

parser = argparse.ArgumentParser()
parser.add_argument("--tool", required=True, type=Path)
options, remaining = parser.parse_known_args()
TOOL = options.tool.resolve(strict=True)


class Configuration(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="native qualification Ω ")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name) / "project with spaces"
        self.root.mkdir()
        self.manifest = self.root / "vix.toml"
        self.manifest.write_text('format=2\ntargets=[]\n[project]\nname="qualification"\n'
            '[[features]]\nname="root-feature"\n[[workspace.members]]\nname="member"\npath="member"\n'
            '[[workspace.members]]\nname="other"\npath="other"\nfeatures=["kept"]\n')
        member = self.root / "member"
        member.mkdir()
        (member / "vix.toml").write_text('format=2\n[project]\nname="member"\n'
            '[[features]]\nname="extra"\nconflicts=["incompatible"]\n'
            '[[features]]\nname="incompatible"\n'
            '[[targets]]\nname="optional"\nkind="interface"\nrequires-features=["extra"]\n'
            '[[tests]]\nname="host-check"\ncommand=["must-not-be-executed", "literal $HOME"]\n')
        other = self.root / "other"
        other.mkdir()
        (other / "vix.toml").write_text('format=2\ntargets=[]\n[project]\nname="other"\n'
                                       '[[features]]\nname="kept"\n')
        self.originals = {path: path.read_bytes() for path in self.root.rglob("*") if path.is_file()}

    def invoke(self, *arguments, expected=0):
        environment = dict(os.environ, PATH="", CC="/missing/compiler", CXX="/missing/compiler",
                           AR="/missing/archiver")
        result = subprocess.run([str(TOOL), str(self.root), *arguments], cwd=self.root.parent,
                                env=environment, text=True, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        self.assertEqual(self.originals, {path: path.read_bytes() for path in self.root.rglob("*") if path.is_file()})
        if expected:
            self.assertEqual(result.stdout, "")
        return result

    def test_member_selection_preserves_canonical_declarations(self):
        result = self.invoke("member=extra")
        value = tomllib.loads(result.stdout)
        self.assertEqual(value["workspace"]["members"], [
            dict(name="member", path="member", features=["extra"]),
            dict(name="other", path="other", features=["kept"])])
        self.assertEqual(value["project"]["name"], "qualification")
        self.assertFalse((self.root / ".vix").exists())
        self.assertIn('literal $HOME', (self.root / 'member/vix.toml').read_text())

    def test_explicit_qualification_deadlines_preserve_other_test_semantics(self):
        projected = json.loads(self.invoke("--documents", '--test-timeouts={"member::host-check":120000}').stdout)
        member = next(tomllib.loads(item["manifest"]) for item in projected["documents"] if item["path"] == "member/vix.toml")
        self.assertEqual(member["tests"][0]["timeout-ms"], 120000)
        self.assertEqual(member["tests"][0]["command"], ["must-not-be-executed", "literal $HOME"])
        for value in ('{}', '[]', '{"member::missing":1000}', '{"member::host-check":0}',
                      '{"member::host-check":600001}', '{"member::host-check":true}',
                      '{"member::host-check":1.5}', '{"member::host-check":18446744073709551615}'):
            self.invoke("--documents", "--test-timeouts=" + value, expected=1)
        self.invoke("member=", '--test-timeouts={"member::host-check":120000}', expected=1)

    def test_root_and_empty_member_selection_are_explicit(self):
        value = tomllib.loads(self.invoke(".=root-feature", "member=").stdout)
        self.assertEqual(value["project"]["features"], ["root-feature"])
        self.assertEqual(value["workspace"]["members"][0]["features"], [])
        self.assertEqual(value["workspace"]["members"][1]["features"], ["kept"])

    def test_invalid_bindings_and_features_have_no_partial_output(self):
        for arguments, reason in [
            (("unknown=extra",), "unknown qualification member"),
            (("member=unknown",), "unknown native feature"),
            (("member=extra,incompatible",), "conflict"),
            (("member=extra", "member=extra"), "duplicate qualification member"),
            (("member=extra,extra",), "duplicate native feature"),
            (("member=,extra",), "empty names"),
            (("member=extra,",), "end with a comma"),
            (("member",), "MEMBER=FEATURE"),
            (("member=extra=other",), "MEMBER=FEATURE"),
            ((".=unknown",), "unknown native feature"),
        ]:
            with self.subTest(arguments=arguments):
                self.assertIn(reason, self.invoke(*arguments, expected=1).stderr)

    def test_oversized_binding_set_is_rejected(self):
        result = self.invoke(*(["member=extra"] * 257), expected=1)
        self.assertIn("explicit feature selections", result.stderr)

    def test_invalid_source_manifest_is_rejected(self):
        self.manifest.write_text('format=999\n')
        self.originals[self.manifest] = self.manifest.read_bytes()
        self.assertIn("format", self.invoke("member=extra", expected=1).stderr)

    def test_empty_override_does_not_certify_a_legacy_member(self):
        path = self.root / "member/vix.toml"
        path.write_text('format=1\ntargets=[]\n[project]\nname="legacy"\n')
        self.originals[path] = path.read_bytes()
        self.assertIn("require native manifest format 2", self.invoke("member=", expected=1).stderr)

    def test_document_projection_partitions_only_execution_and_retains_test_contracts(self):
        path = self.root / "member/vix.toml"
        with path.open("a") as stream:
            stream.write('[[targets]]\nname="program"\nkind="executable"\nsources=["program.cpp"]\n'
                         '[[tests]]\nname="compiled"\ntarget="program"\narguments=["literal $HOME"]\n'
                         'timeout-ms=4321\nexpected-exit-code=7\n'
                         '[[tests]]\nname="wrapped"\ntarget="program"\nrunner=["existing-runner"]\n')
        self.originals[path] = path.read_bytes()
        complete = json.loads(self.invoke("--documents", "member=extra").stdout)
        self.assertEqual(complete["format"], 1)
        self.assertEqual({entry["path"] for entry in complete["documents"]},
                         {"vix.toml", "member/vix.toml", "other/vix.toml"})
        parsed = {entry["path"]: tomllib.loads(entry["manifest"]) for entry in complete["documents"]}
        self.assertEqual(parsed["vix.toml"]["workspace"]["members"][0]["features"], ["extra"])
        for policy, expected in [("compiled", ["compiled"]), ("commands", ["host-check", "wrapped"])]:
            projected = json.loads(self.invoke("--documents", "--tests=" + policy).stdout)
            value = next(tomllib.loads(item["manifest"]) for item in projected["documents"]
                         if item["path"] == "member/vix.toml")
            self.assertEqual([test["name"] for test in value["tests"]], expected)
            self.assertEqual(value["targets"], parsed["member/vix.toml"]["targets"])
            if policy == "compiled":
                self.assertEqual(value["tests"][0]["timeout-ms"], 4321)
                self.assertEqual(value["tests"][0]["expected-exit-code"], 7)
                self.assertEqual(value["tests"][0]["arguments"], ["literal $HOME"])

    def test_projection_policies_are_explicit_and_do_not_execute_tools(self):
        path = self.root / "member/vix.toml"
        with path.open("a") as stream:
            stream.write('[[targets]]\nname="compiled"\nkind="static"\nsources=["absent.cpp"]\n')
        self.originals[path] = path.read_bytes()
        data = json.loads(self.invoke("--documents", "--ipo=on").stdout)
        member = next(tomllib.loads(item["manifest"]) for item in data["documents"] if item["path"] == "member/vix.toml")
        self.assertTrue(member["targets"][1]["interprocedural-optimization"])
        self.assertNotIn("interprocedural-optimization", member["targets"][0])
        for arguments, reason in [
            (("--documents", "--documents"), "duplicate"),
            (("--documents", "--tests=other"), "test policy"),
            (("--documents", "--tests=all", "--tests=commands"), "duplicate"),
            (("--documents", "--ipo=off", "--ipo=on"), "duplicate"),
            (("--documents", "--ipo=maybe"), "IPO selection"),
            (("member=extra", "--tests=compiled"), "require --documents"),
        ]:
            with self.subTest(arguments=arguments):
                self.assertIn(reason, self.invoke(*arguments, expected=1).stderr)


    def test_inventory_uses_common_platform_eligibility_without_executing_tools(self):
        path = self.root / "member/vix.toml"
        with path.open("a") as stream:
            stream.write('[[targets]]\nname="program"\nkind="executable"\ndefault-build=false\nsources=["program.cpp"]\n'
                         '[[tests]]\nname="native-run"\ntarget="program"\nwhen={os=["linux"]}\n'
                         '[[tests]]\nname="wasi-run"\ntarget="program"\nwhen={os=["wasi"]}\n'
                         '[[tests]]\nname="accept"\ntarget="program"\nkind="compile-pass"\n')
        (path.parent / "program.cpp").write_text("int main(){return 0;}\n")
        self.originals = {file: file.read_bytes() for file in self.root.rglob("*") if file.is_file()}
        value = json.loads(self.invoke("--test-inventory=member::", "--platform=wasm32-wasip2").stdout)
        self.assertEqual(value["format"], 1)
        self.assertEqual([test["name"] for test in value["tests"]],
                         ["member::host-check", "member::wasi-run", "member::accept"])
        self.assertEqual(value["tests"][-1], dict(name="member::accept", target="member::program", kind="compile-pass"))
        self.assertEqual(value["tests"][0]["target"], "")
        for arguments in (("--test-inventory=member::",), ("--platform=wasm32-wasip2",),
                          ("--test-inventory=member::", "--platform=unknown-platform"),
                          ("--test-inventory=member::", "--platform=wasm32-wasip2", "--documents")):
            self.invoke(*arguments, expected=1)


    def test_explicit_release_identity_and_installer_bytes_use_native_declarations(self):
        cli = self.root / "cli"
        cli.mkdir()
        (cli / "vix.toml").write_text('format=2\n[project]\nname="vix-cli"\n'
            '[[targets]]\nname="cli"\nkind="executable"\nsources=["main.cpp"]\n'
            '[[targets.configured-headers]]\ninput="version.in"\noutput="vix_cli_version.hpp"\n'
            'visibility="private"\nvalues={VIX_CLI_VERSION="dev"}\n'
            '[[targets]]\nname="installer"\nkind="executable"\nsources=["main.cpp"]\n'
            '[[targets.configured-headers]]\ninput="template.in"\noutput="vix_installer_provisioned.hpp"\n'
            'visibility="private"\nvalues={VIX_INSTALLER_TRUST_HEX="",VIX_INSTALLER_SOURCE_HEX=""}\n')
        with self.manifest.open("a") as stream:
            stream.write('[[workspace.members]]\nname="cli"\npath="cli"\n')
        self.originals = {path: path.read_bytes() for path in self.root.rglob("*") if path.is_file()}
        trust, source = self.root.parent / "public trust Ω.toml", self.root.parent / "public source Ω.toml"
        trust.write_bytes(b"explicit public trust\n"); source.write_bytes(b"explicit public source\n")
        arguments = ("--documents", "--release-version=1.2.3-dev.fixture", "--installer-trust=" + str(trust),
                     "--installer-source=" + str(source))
        output = json.loads(self.invoke(*arguments).stdout)
        value = next(tomllib.loads(document["manifest"]) for document in output["documents"] if document["path"] == "cli/vix.toml")
        self.assertEqual(value["targets"][0]["configured-headers"][0]["values"], {"VIX_CLI_VERSION": "1.2.3-dev.fixture"})
        self.assertEqual(value["targets"][1]["configured-headers"][0]["values"],
            dict(VIX_INSTALLER_TRUST_HEX=trust.read_bytes().hex(), VIX_INSTALLER_SOURCE_HEX=source.read_bytes().hex()))
        for invalid in (("--documents", "--release-version=1.2"), ("--documents", "--installer-trust=" + str(trust)),
                        ("--documents", "--release-version="), ("--documents", "--release-version=1.2.3", "--release-version=1.2.4")):
            self.invoke(*invalid, expected=1)
        trust.write_bytes(b"x" * 65537)
        self.assertIn("64 KiB", self.invoke(*arguments, expected=1).stderr)


    def test_target_inventory_uses_configured_features_without_execution(self):
        member = self.root / "member/vix.toml"
        with member.open("a") as stream:
            stream.write('[[targets]]\nname="sample"\nkind="executable"\ndefault-build=false\nsources=["sample.cpp"]\n'
                         '[[tests]]\nname="sample-check"\ntarget="sample"\n')
        (member.parent / "sample.cpp").write_text("int main() {return 0;}\n")
        self.originals = {path: path.read_bytes() for path in self.root.rglob("*") if path.is_file()}
        value = json.loads(self.invoke("--target-inventory=member::", "--platform=x86_64-linux-gnu").stdout)
        self.assertEqual(value, dict(format=1, targets=[dict(name="member::sample", kind="executable",
                                                           test=True, sources=["sample.cpp"], features=[])]))
        self.invoke("--target-inventory=member::", "--test-inventory=member::", "--platform=x86_64-linux-gnu", expected=1)

    def test_host_prefix_is_literal_and_keeps_commands_and_compile_checks(self):
        member = self.root / "member/vix.toml"
        with member.open("a") as stream:
            stream.write('[[targets]]\nname="sample"\nkind="executable"\ndefault-build=false\nsources=["sample.cpp"]\n'
                         '[[tests]]\nname="run"\ntarget="sample"\n'
                         '[[tests]]\nname="compile"\ntarget="sample"\nkind="compile-pass"\n')
        self.originals = {path: path.read_bytes() for path in self.root.rglob("*") if path.is_file()}
        prefix = ["/tools with spaces/valgrind", "--error-exitcode=99", "literal $HOME"]
        value = json.loads(self.invoke("--documents", "--test-prefix=" + json.dumps(prefix)).stdout)
        model = tomllib.loads(next(item["manifest"] for item in value["documents"] if item["path"] == "member/vix.toml"))
        tests = {test["name"]: test for test in model["tests"]}
        self.assertEqual(tests["run"]["runner"], prefix)
        self.assertNotIn("runner", tests["host-check"])
        self.assertNotIn("runner", tests["compile"])
        for invalid in ('[]', '[4]', '["x", ""]', '{}', '["x\\u0000y"]'):
            self.invoke("--documents", "--test-prefix=" + invalid, expected=1)
        self.invoke("member=", "--test-prefix=" + json.dumps(prefix), expected=1)
        with member.open("a") as stream:
            stream.write('[[tests]]\nname="already-prefixed"\ntarget="sample"\nrunner=' + json.dumps(prefix) + '\n')
        self.originals = {path: path.read_bytes() for path in self.root.rglob("*") if path.is_file()}
        repeated = json.loads(self.invoke("--documents", "--test-prefix=" + json.dumps(prefix)).stdout)
        model = tomllib.loads(next(item["manifest"] for item in repeated["documents"] if item["path"] == "member/vix.toml"))
        self.assertEqual(next(test for test in model["tests"] if test["name"] == "already-prefixed")["runner"], prefix)
        with member.open("a") as stream:
            stream.write('[[tests]]\nname="foreign"\ntarget="sample"\nrunner=["declared-runner"]\n')
        self.originals = {path: path.read_bytes() for path in self.root.rglob("*") if path.is_file()}
        self.assertIn("declared target runner", self.invoke("--documents", "--test-prefix=" + json.dumps(prefix), expected=1).stderr)


if __name__ == "__main__":
    unittest.main(argv=[__file__, *remaining])
