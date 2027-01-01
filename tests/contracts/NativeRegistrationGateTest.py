"""Registration means exact executable-test membership, never a pass claim."""

from pathlib import Path
import tempfile
import unittest

from NativeRegistrationGate import registered


class RegistrationContract(unittest.TestCase):
    def test_targets_and_partial_names_do_not_certify_test_registration(self):
        with tempfile.TemporaryDirectory(prefix="native test inventory Ω ") as temporary:
            manifest = Path(temporary) / "vix.toml"
            manifest.write_text('format=2\n[[targets]]\nname="target-only"\nkind="executable"\n'
                                '[[tests]]\nname="contract-case"\ntarget="target-only"\n')
            self.assertTrue(registered("cli::contract-case", manifest))
            for name in ("cli::contract", "cli::target-only", "contract-case", "engine::contract-case"):
                self.assertFalse(registered(name, manifest))
            with manifest.open("a") as stream:
                stream.write('[[tests]]\nname="contract-case"\ntarget="target-only"\n')
            with self.assertRaisesRegex(ValueError, "duplicate"):
                registered("cli::contract-case", manifest)


if __name__ == "__main__":
    unittest.main()
