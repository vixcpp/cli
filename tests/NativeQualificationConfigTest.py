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


if __name__ == "__main__":
    unittest.main(argv=[__file__, *remaining])
