#!/usr/bin/env python3
"""Local signed dependency graph: actual add/install/update/remove/build/run, no publication CLI."""
import argparse
import base64
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from RegistryReferenceAuthority import ReferenceAuthority, sha256


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=pathlib.Path, required=True)
    parser.add_argument("--signer", type=pathlib.Path, required=True)
    parser.add_argument("--artifacts", type=pathlib.Path)
    parser.add_argument("--trace", action="store_true")
    args = parser.parse_args()
    cli, signer = args.cli.resolve(), args.signer.resolve()
    temporary = None
    if args.artifacts:
        root = args.artifacts.resolve()
        root.mkdir(parents=True, exist_ok=False)
    else:
        temporary = tempfile.TemporaryDirectory(prefix="vix-dependency-workflow-")
        root = pathlib.Path(temporary.name)
    samples = []
    try:
        key, public = root / "key.pem", root / "key.pub"
        subprocess.run([str(signer), "--generate", str(key), str(public)], check=True)
        authority = ReferenceAuthority(
            root / "site",
            "corp",
            "corp-root",
            "test-key",
            key,
            signer,
            {"acme": "fixture-token"},
        )
        dependency = (
            '\n[[packages]]\nalias="leaf"\nsource="registry"\nregistry="corp"\n'
            'publisher="acme"\nname="leaf"\nrequirement={compatible="1.0.0"}\n'
        )

        def seed(name, version, value, transitive=False):
            contract = (
                f'format=1\n[package]\nsource="registry"\nregistry="corp"\npublisher="acme"\n'
                f'name="{name}"\nversion="{version}"\n[integration]\ntype="native-vix"\n'
                f'include-roots=["include"]\n[[exports]]\nname="core"\nproject-target="{name}_core"\n'
            )
            manifest = (
                f'format=1\n[project]\nname="{name}"\n[[targets]]\nname="{name}_core"\nkind="static"\n'
                'sources=["src/value.cpp"]\n[targets.includes]\npublic=["include"]\n'
            )
            source = f"#include <{name}.hpp>\nint {name}() {{ return {value}; }}\n"
            if transitive:
                contract += dependency
                manifest += (
                    '[[targets.package-uses]]\npackage="leaf"\ntarget="core"\nvisibility="public"\n'
                    + dependency
                )
                source = "#include <wrapper.hpp>\n#include <leaf.hpp>\nint wrapper() { return leaf(); }\n"
            files = {
                "vix.package.toml": contract,
                "vix.toml": manifest,
                f"include/{name}.hpp": f"#pragma once\nint {name}();\n",
                "src/value.cpp": source,
            }
            content = f"VIX-PACKAGE-CONTENT-v1\nentry-count={len(files)}\n".encode()
            for path, text in sorted(files.items()):
                payload = text.encode()
                content += (
                    f"entry\npath={len(path)}:{path}\ntype=4:file\nexecutable=1:0\ncontent={len(payload)}:".encode()
                    + payload
                    + b"\n"
                )
            status, response = authority.submit(
                "fixture-token",
                {
                    "protocol": "vix-package-publication-v1",
                    "registry": "corp",
                    "publisher": "acme",
                    "package": name,
                    "version": version,
                    "contract_toml": contract,
                    "content_id": sha256(content),
                    "content_p10o_base64": base64.b64encode(content).decode(),
                },
            )
            assert status in (200, 201), (status, response)

        seed("leaf", "1.0.0", 10)
        seed("wrapper", "1.0.0", 0, True)
        seed("wrapper", "2.0.0-beta", 0, True)
        project = root / "consumer with spaces"
        project.mkdir()
        base_manifest = (
            'format=1\n[project]\nname="consumer"\n[[targets]]\nname="app"\nkind="executable"\n'
            'sources=["main.cpp"]\n'
        )
        (project / "vix.toml").write_text(base_manifest)
        (project / "main.cpp").write_text(
            '#include <wrapper.hpp>\n#include <cstdio>\nint main(){std::printf("%d\\n",wrapper());}\n'
        )
        config = root / "registries.toml"
        config.write_text(
            f'format=1\n[[registry]]\nid="corp"\nauthority-id="corp-root"\nlocations=["{authority.root.as_uri()}"]\n'
            f'[[trusted-key]]\nauthority-id="corp-root"\nkey-id="test-key"\nalgorithm="ed25519"\npublic-key="{public.read_bytes().hex()}"\n'
        )
        env = os.environ.copy()
        env.update(
            HOME=str(root / "home"),
            XDG_CONFIG_HOME=str(root / "config"),
            XDG_CACHE_HOME=str(root / "cache"),
            XDG_STATE_HOME=str(root / "state"),
            VIX_REGISTRY_CONFIG=str(config),
            NO_COLOR="1",
        )
        pathlib.Path(env["HOME"]).mkdir()
        if os.environ.get("VIX_TEST_SDK_PREFIX"):
            env["CMAKE_PREFIX_PATH"] = os.environ["VIX_TEST_SDK_PREFIX"]

        def run(label, *command, ok=True, environment=None):
            start = time.perf_counter()
            result = subprocess.run(
                [str(cli), *command],
                cwd=project,
                env=environment or env,
                capture_output=True,
                timeout=90,
            )
            samples.append(
                {
                    "case": label,
                    "seconds": time.perf_counter() - start,
                    "status": result.returncode,
                }
            )
            (root / f"{len(samples):02d}-{label}.stdout").write_bytes(result.stdout)
            (root / f"{len(samples):02d}-{label}.stderr").write_bytes(result.stderr)
            assert (result.returncode == 0) == ok, (
                label,
                result.returncode,
                result.stdout,
                result.stderr,
            )
            return result

        run("add-wrapper", "add", "acme/wrapper", "--registry", "corp")
        run(
            "add-shared-leaf",
            "add",
            "acme/leaf",
            "--registry",
            "corp",
            "--version",
            "compatible=1.0.0",
        )
        import tomllib

        locked = tomllib.loads((project / "vix.lock").read_text())
        assert len(locked["nodes"]) == 2, locked
        run("install-cold", "install")
        assert not run("install-quiet", "--quiet", "install").stdout
        for index in range(3):
            run(f"install-warm-{index}", "install")
        # Append a use to the final executable target in the serialized manifest.
        manifest = (project / "vix.toml").read_text()
        manifest += '\n[[targets.package-uses]]\npackage="wrapper"\ntarget="core"\nvisibility="private"\n'
        (project / "vix.toml").write_text(manifest)
        run("build-initial", "build", "app")
        assert (
            b"10"
            in run("run-initial", "run", "app", "--diagnostics=off").stdout.splitlines()
        )
        seed("leaf", "1.2.0", 12)
        seed("leaf", "1.3.0-beta", 13)
        seed("leaf", "2.0.0", 20)
        before = (project / "vix.lock").read_bytes()
        run("update-compatible", "update")
        assert before != (project / "vix.lock").read_bytes()
        run("install-updated", "install")
        run("build-updated", "build", "app")
        assert (
            b"12"
            in run("run-updated", "run", "app", "--diagnostics=off").stdout.splitlines()
        )
        run("remove-shared-root", "remove", "acme/leaf", "--registry", "corp")
        locked = tomllib.loads((project / "vix.lock").read_text())
        assert len(locked["nodes"]) == 2 and len(locked["roots"]) == 1, locked
        run("build-remaining", "build", "app")
        # Offline must not load configuration or contact the removed local authority.
        authority.root.rename(root / "unavailable-site")
        good_config = config.read_bytes()
        config.write_text("invalid registry config [")
        blocked = root / "blocked-bin"
        blocked.mkdir()
        git_log = root / "unexpected-git"
        (blocked / "git").write_text(
            f'#!/bin/sh\necho invoked >> "{git_log}"\nexit 99\n'
        )
        (blocked / "git").chmod(0o755)
        offline = dict(env, PATH=str(blocked) + os.pathsep + env["PATH"])
        for index in range(3):
            run(f"offline-{index}", "install", "--offline", environment=offline)
        assert not git_log.exists(), "offline invoked Git"
        if args.trace:
            trace = root / "offline.strace"
            observed = subprocess.run(
                [
                    "strace",
                    "-f",
                    "-e",
                    "trace=network,process,openat",
                    "-o",
                    str(trace),
                    str(cli),
                    "install",
                    "--offline",
                ],
                cwd=project,
                env=offline,
                capture_output=True,
                timeout=30,
            )
            assert observed.returncode == 0, observed.stderr
            evidence = trace.read_text()
            assert "connect(" not in evidence and "AF_INET" not in evidence
            assert str(config) not in evidence and str(root / "site") not in evidence
            assert evidence.count("execve(") == 1, "offline launched a subprocess"

        # Existing local objects are reverified, not trusted merely because the path exists.
        digest = tomllib.loads((project / "vix.lock").read_text())["nodes"][0][
            "digest"
        ][7:]
        object_path = (
            pathlib.Path(env["XDG_CACHE_HOME"])
            / "vix/package-content/objects/sha256"
            / digest[:2]
            / digest[2:]
        )
        original_object = object_path.read_bytes()
        object_path.write_bytes(b"corrupted content")
        run(
            "corrupt-offline-content",
            "install",
            "--offline",
            ok=False,
            environment=offline,
        )
        object_path.write_bytes(original_object)
        current_manifest = (project / "vix.toml").read_text()
        stale_manifest = current_manifest.replace(
            "compatible = '1.0.0'", "exact = '1.0.0'", 1
        )
        assert stale_manifest != current_manifest
        (project / "vix.toml").write_text(stale_manifest)
        run("stale-lock", "install", "--offline", ok=False, environment=offline)
        (project / "vix.toml").write_text(current_manifest)
        # Corrupt graph is rejected without changing it or resolving new metadata.
        lock_path = project / "vix.lock"
        valid_lock = lock_path.read_bytes()
        lock_path.write_text("corrupted lock [")
        run("corrupt-lock", "install", "--offline", ok=False, environment=offline)
        assert lock_path.read_text() == "corrupted lock ["
        lock_path.write_bytes(valid_lock)
        # Remove the shared content store, keeping the exact lock and no reachable authority.
        cache = pathlib.Path(env["XDG_CACHE_HOME"])
        if cache.exists():
            cache.rename(root / "saved-cache")
        run(
            "missing-offline-content",
            "install",
            "--offline",
            ok=False,
            environment=offline,
        )
        assert lock_path.read_bytes() == valid_lock and not git_log.exists()
        if cache.exists():
            cache.rename(root / "missing-cache-created")
        (root / "saved-cache").rename(cache)
        # Preserve shared cached content on root removal; dangling target uses are rejected.
        config.write_bytes(good_config)
        (root / "unavailable-site").rename(authority.root)
        run(
            "remove-used-root", "remove", "acme/wrapper", "--registry", "corp", ok=False
        )
        assert lock_path.read_bytes() == valid_lock
        text = (project / "vix.toml").read_text()
        start = text.index("[[targets.package-uses]]")
        (project / "vix.toml").write_text(text[:start])
        (project / "main.cpp").write_text("int main() { return 0; }\n")
        run("remove-final-root", "remove", "acme/wrapper", "--registry", "corp")
        assert not lock_path.exists()
        run("install-empty", "install", "--offline")
        # Actual command lock conflict and replay of an interrupted publication journal.
        import fcntl

        manifest_path = project / "vix.toml"
        saved_manifest = manifest_path.read_bytes()
        with (project / ".vix/locks/project-mutation.lock").open("a") as held:
            fcntl.flock(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
            run("competing-update", "update", ok=False)
            assert manifest_path.read_bytes() == saved_manifest
        journal = project / ".vix/transactions/fixture-interrupted"
        journal.mkdir()
        (journal / "state").write_text("publishing\n")
        (journal / "meta").write_text('W 1 0 "vix.toml"\n')
        (journal / "original-0").write_bytes(saved_manifest)
        (journal / "candidate-0").write_bytes(b"incomplete replacement")
        manifest_path.write_bytes(b"incomplete replacement")
        run("recover-before-parse", "install", "--offline")
        assert manifest_path.read_bytes() == saved_manifest and not journal.exists()

        run("build-empty", "build", "app")
        clean_manifest = (project / "vix.toml").read_bytes()
        (project / "vix.toml").write_bytes(
            clean_manifest
            + b'\n[[packages]]\nalias="secret"\nsource="git"\nrepository="https://user:fixture-secret@example.invalid/a.git"\nrevision={branch="main"}\n'
        )
        rejected = run("credential-manifest", "update", ok=False)
        assert b"fixture-secret" not in rejected.stdout + rejected.stderr
        (project / "vix.toml").write_bytes(clean_manifest)

        assert any(cache.rglob("*")), "remove deleted shared cache"

        # Independent local Git package, exercising immutable commit installation.
        repo = root / "git-leaf"
        (repo / "include").mkdir(parents=True)
        (repo / "include/git_leaf.hpp").write_text(
            "#pragma once\ninline int git_leaf() { return 7; }\n"
        )
        (repo / "vix.package.toml").write_text(
            'format=1\n[package]\nsource="git"\n[integration]\ntype="native-vix"\ninclude-roots=["include"]\n[[exports]]\nname="core"\nproject-target="git_leaf_core"\n'
        )
        (repo / "vix.toml").write_text(
            'format=1\n[project]\nname="git-leaf"\n[[targets]]\nname="git_leaf_core"\nkind="interface"\n[targets.includes]\ninterface=["include"]\n'
        )
        git_env = dict(
            env,
            GIT_CONFIG_NOSYSTEM="1",
            GIT_AUTHOR_NAME="Fixture",
            GIT_AUTHOR_EMAIL="fixture@example.invalid",
            GIT_COMMITTER_NAME="Fixture",
            GIT_COMMITTER_EMAIL="fixture@example.invalid",
        )

        def git(*command):
            return (
                subprocess.check_output(
                    ["git", "-C", str(repo), *command],
                    env=git_env,
                    stderr=subprocess.PIPE,
                )
                .decode()
                .strip()
            )

        git("init", "-b", "main")
        git("add", ".")
        git("commit", "-m", "local fixture")
        commit = git("rev-parse", "HEAD")
        git("tag", "v1")
        for selector in (["--branch", "main"], ["--tag", "v1"], ["--commit", commit]):
            run(
                "git-add-" + selector[0][2:],
                "add",
                repo.as_uri(),
                *selector,
            )
            assert commit in lock_path.read_text()
            run("git-install-" + selector[0][2:], "install")
            run(
                "git-offline-" + selector[0][2:],
                "install",
                "--offline",
                environment=offline,
            )
            run(
                "git-remove-" + selector[0][2:],
                "remove",
                repo.as_uri(),
            )
        assert not git_log.exists()

        (root / "measurements.json").write_text(json.dumps(samples, indent=2))
        print(json.dumps(samples, indent=2))
    except Exception:
        print("Dependency fixture artifacts:", root, flush=True)
        raise
    finally:
        (root / "measurements.json").write_text(json.dumps(samples, indent=2))
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    main()
