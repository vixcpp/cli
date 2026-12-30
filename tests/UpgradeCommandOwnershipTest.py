"""Actual-command ownership refusal for manual and externally managed installs."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="vix-upgrade-owner-test-") as temporary:
    root = Path(temporary).resolve()
    env = dict(os.environ, HOME=str(root / "home"), XDG_DATA_HOME=str(root / "data"),
               XDG_CONFIG_HOME=str(root / "config"), XDG_CACHE_HOME=str(root / "cache"), NO_COLOR="1")

    result = subprocess.run([str(source), "upgrade"], env=env, cwd=root,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
    assert result.returncode == 1, ("missing receipt", result.returncode, result.stdout, result.stderr)
    assert b"warning: vix upgrade is experimental" in result.stderr, result.stderr
    assert b"not managed" in result.stderr, result.stderr
    assert not result.stdout, result.stdout

    for kind, owner, expected in (("archive", None, b"not managed"),
                                  ("external", "fixture-manager", b"fixture-manager")):
        install = root / kind
        executable = install / "bin" / ("vix.exe" if os.name == "nt" else "vix")
        executable.parent.mkdir(parents=True)
        shutil.copy2(source, executable)
        executable.chmod(executable.stat().st_mode | 0o111)
        receipt = ('format = 1\ngeneration = "current"\nversion = "2.3.0"\n'
                   'host = "x86_64-linux-gnu"\nchannel = "stable"\n'
                   f'install-kind = "{kind}"\ninstallation-root = "{install.as_posix()}"\n')
        if owner:
            receipt += f'external-owner = "{owner}"\n'
        (install / "install.toml").write_text(receipt)
        result = subprocess.run([str(executable), "upgrade"], env=env, cwd=root,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        assert result.returncode == 1, (kind, result.returncode, result.stdout, result.stderr)
        assert expected in result.stderr, (kind, result.stderr)
        assert b"warning: vix upgrade is experimental" in result.stderr, (kind, result.stderr)
        assert not result.stdout, (kind, result.stdout)

    install = root / "old-generation"
    executable = install / "versions" / "vix2" / "bin" / ("vix.exe" if os.name == "nt" else "vix")
    executable.parent.mkdir(parents=True)
    shutil.copy2(source, executable)
    executable.chmod(executable.stat().st_mode | 0o111)
    receipt = ('format = 1\ngeneration = "vix2"\nversion = "2.3.0"\n'
               'host = "x86_64-linux-gnu"\nchannel = "stable"\n'
               f'install-kind = "managed"\ninstallation-root = "{install.as_posix()}"\n')
    (install / "install.toml").write_text(receipt)
    result = subprocess.run([str(executable), "upgrade"], env=env, cwd=root,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
    assert result.returncode == 1, ("old generation", result.returncode, result.stdout, result.stderr)
    assert b"generation" in result.stderr, result.stderr
    assert not result.stdout, result.stdout

    # The command remains option-free.
    result = subprocess.run([str(source), "upgrade", "--version"], env=env, cwd=root,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
    assert result.returncode == 2, (result.returncode, result.stdout, result.stderr)

    if os.name == "nt":
        install = root / "current-generation"
        executable = install / "versions" / "2.3.0" / "bin" / "vix.exe"
        executable.parent.mkdir(parents=True)
        shutil.copy2(source, executable)
        receipt = ('format = 1\ngeneration = "current"\nversion = "2.3.0"\n'
                   'host = "x86_64-windows-msvc"\nchannel = "stable"\n'
                   f'install-kind = "managed"\ninstallation-root = "{install.as_posix()}"\n')
        (install / "install.toml").write_text(receipt)
        result = subprocess.run([str(executable), "upgrade"], env=env, cwd=root,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        assert result.returncode == 1, (result.returncode, result.stdout, result.stderr)
        assert b"not supported on Windows" in result.stderr, result.stderr
        assert not result.stdout, result.stdout

print("Upgrade command ownership regression PASS")
