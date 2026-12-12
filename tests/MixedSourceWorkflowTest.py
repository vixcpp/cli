#!/usr/bin/env python3
"""Disposable signed Registry and local Git graph through the ordinary CLI."""

import argparse
import base64
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import tomllib

sys.dont_write_bytecode = True
from RegistryReferenceAuthority import ReferenceAuthority, sha256


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--signer", type=Path, required=True)
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--trace", action="store_true")
    args = parser.parse_args()
    temporary = None
    if args.artifacts:
        root = args.artifacts.resolve()
        root.mkdir(parents=True, exist_ok=False)
    else:
        temporary = tempfile.TemporaryDirectory(prefix="vix-mixed-packages-")
        root = Path(temporary.name)
    observations = []
    try:
        signer = args.signer.resolve()
        key, public = root / "key.pem", root / "key.pub"
        subprocess.run([str(signer), "--generate", str(key), str(public)], check=True)
        authority = ReferenceAuthority(root / "site", "corp", "corp-root", "test-key",
                                       key, signer, {"acme": "fixture-token"})
        config = root / "registries.toml"
        config.write_text(
            f'format=1\n[[registry]]\nid="corp"\nauthority-id="corp-root"\n'
            f'locations=["{authority.root.as_uri()}"]\n'
            f'[[trusted-key]]\nauthority-id="corp-root"\nkey-id="test-key"\n'
            f'algorithm="ed25519"\npublic-key="{public.read_bytes().hex()}"\n')
        env = dict(os.environ, HOME=str(root / "home"),
                   XDG_CONFIG_HOME=str(root / "config"), XDG_CACHE_HOME=str(root / "cache"),
                   XDG_STATE_HOME=str(root / "state"), VIX_REGISTRY_CONFIG=str(config),
                   GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="Fixture",
                   GIT_AUTHOR_EMAIL="fixture@example.invalid", GIT_COMMITTER_NAME="Fixture",
                   GIT_COMMITTER_EMAIL="fixture@example.invalid", NO_COLOR="1")
        Path(env["HOME"]).mkdir()

        def git(repo, *argv):
            return subprocess.check_output(["git", "-C", str(repo), *argv], env=env).decode().strip()

        def git_requirement(alias, repo):
            return (f'\n[[packages]]\nalias="{alias}"\nsource="git"\n'
                    f'repository="{repo.as_uri()}"\nrevision={{branch="trunk"}}\n')

        def registry_requirement(alias, name, requirement="compatible", version="1.0.0"):
            return (f'\n[[packages]]\nalias="{alias}"\nsource="registry"\nregistry="corp"\n'
                    f'publisher="acme"\nname="{name}"\n'
                    f'requirement={{{requirement}="{version}"}}\n')

        def package_files(name, value, deps):
            project = (f'format=1\n[project]\nname="{name}"\n[[targets]]\nname="core"\n'
                       'kind="static"\nsources=["src/value.cpp"]\n'
                       '[targets.includes]\npublic=["include"]\n')
            includes = f'#include <{name}.hpp>\n'
            expression = str(value)
            for alias, target in deps:
                project += (f'[[targets.package-uses]]\npackage="{alias}"\n'
                            f'target="{target}"\nvisibility="public"\n')
                includes += f'#include <{alias}.hpp>\n'
                expression += f'+{alias}()'
            return {
                "vix.toml": project,
                f"include/{name}.hpp": f"#pragma once\nint {name}();\n",
                "src/value.cpp": includes + f'int {name}() {{return {expression};}}\n',
            }

        def create_git(name, value, dependencies=(), deps=()):
            repo = root / "repos" / name
            (repo / "include").mkdir(parents=True)
            (repo / "src").mkdir()
            git(repo, "init", "-qb", "trunk")
            contract = ('format=1\n[package]\nsource="git"\n[integration]\n'
                        'type="native-vix"\ninclude-roots=["include"]\n'
                        '[[exports]]\nname="api"\nproject-target="core"\n')
            for requirement in dependencies:
                contract += requirement
            files = package_files(name, value, deps)
            files["vix.toml"] += "".join(dependencies)
            files["vix.package.toml"] = contract
            for path, content in files.items():
                destination = repo / path
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_text(content)
            git(repo, "add", ".")
            git(repo, "commit", "-qm", "fixture revision")
            return repo

        def seed_registry(name, version, value, dependencies=(), deps=()):
            contract = (f'format=1\n[package]\nsource="registry"\nregistry="corp"\n'
                        f'publisher="acme"\nname="{name}"\nversion="{version}"\n'
                        '[integration]\ntype="native-vix"\ninclude-roots=["include"]\n'
                        f'[[exports]]\nname="core"\nproject-target="core"\n')
            for requirement in dependencies:
                contract += requirement
            files = package_files(name, value, deps)
            files["vix.toml"] += "".join(dependencies)
            files["vix.package.toml"] = contract
            payload = f'VIX-PACKAGE-CONTENT-v1\nentry-count={len(files)}\n'.encode()
            for path, content in sorted(files.items()):
                data = content.encode()
                payload += (f'entry\npath={len(path)}:{path}\ntype=4:file\n'
                            f'executable=1:0\ncontent={len(data)}:').encode() + data + b'\n'
            status, response = authority.submit("fixture-token", {
                "protocol": "vix-package-publication-v1", "registry": "corp",
                "publisher": "acme", "package": name, "version": version,
                "contract_toml": contract, "content_id": sha256(payload),
                "content_p10o_base64": base64.b64encode(payload).decode(),
            })
            assert status in (200, 201), (name, status, response)

        seed_registry("r", "1.0.0", 5)
        g = create_git("g", 3)
        dependencies = (git_requirement("g", g), registry_requirement("r", "r"))
        a = create_git("a", 10, dependencies, (("g", "api"), ("r", "core")))
        seed_registry("b", "1.0.0", 20, dependencies,
                      (("g", "api"), ("r", "core")))

        project = root / "consumer"
        (project / "include").mkdir(parents=True)
        (project / "include/bridge.hpp").write_text("#pragma once\nint bridge();\n")
        (project / "bridge.cpp").write_text(
            '#include <bridge.hpp>\n#include <a.hpp>\n#include <b.hpp>\n'
            'int bridge(){return a()+b();}\n')
        (project / "main.cpp").write_text(
            '#include <bridge.hpp>\n#include <cstdio>\n'
            'int main(){std::printf("%d\\n",bridge());}\n')
        manifest = ('format=1\n[project]\nname="mixed"\n'
                    '[[targets]]\nname="bridge"\nkind="static"\nsources=["bridge.cpp"]\n'
                    '[targets.includes]\npublic=["include"]\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    '[targets.uses]\nprivate=["bridge"]\n')
        (project / "vix.toml").write_text(manifest)

        def run(label, *argv, ok=True, environment=None):
            command = [str(args.cli.resolve()), *argv]
            if args.trace and label == "build-mixed-diamond":
                tracer = shutil.which("strace")
                assert tracer, "installed trace requires strace"
                command = [tracer, "-f", "-s", "4096", "-e", "trace=execve",
                           "-o", str(root / "build.execve"), *command]
            result = subprocess.run(command, cwd=project,
                                    env=environment or env, capture_output=True, timeout=90)
            observations.append({"case": label, "status": result.returncode})
            (root / f'{len(observations):02d}-{label}.stdout').write_bytes(result.stdout)
            (root / f'{len(observations):02d}-{label}.stderr').write_bytes(result.stderr)
            assert (result.returncode == 0) == ok, (label, result.returncode,
                                                     result.stdout, result.stderr)
            return result

        run("add-git", "add", a.as_uri(), "--branch", "trunk")
        run("add-registry", "add", "acme/b", "--registry", "corp",
            "--version", "compatible=1.0.0")
        lock_path = project / "vix.lock"
        lock = tomllib.loads(lock_path.read_text())
        assert len(lock["nodes"]) == 4, lock
        assert {node["source"] for node in lock["nodes"]} == {"git", "registry"}
        manifest_text = (project / "vix.toml").read_text()
        second_target = manifest_text.index("[[targets]]", manifest_text.index("[[targets]]") + 1)
        uses = ('[[targets.package-uses]]\npackage="git-a"\ntarget="api"\nvisibility="public"\n'
                '[[targets.package-uses]]\npackage="b"\ntarget="core"\nvisibility="public"\n')
        (project / "vix.toml").write_text(manifest_text[:second_target] + uses +
                                            manifest_text[second_target:])
        run("install-cold", "install")
        run("build-mixed-diamond", "build", "app")
        assert b"46" in run("run-mixed-diamond", "run", "app", "--diagnostics=off").stdout.splitlines()
        backend = list((project / ".vix/build").glob("*/backend/app"))
        assert len(backend) == 1 and backend[0].is_file(), backend
        assert not list((project / ".vix").rglob("CMakeCache.txt"))
        assert not list((project / ".vix").rglob("build.ninja"))
        if args.trace:
            trace = (root / "build.execve").read_text()
            executables = [Path(line.split('execve("', 1)[1].split('"', 1)[0]).name
                           for line in trace.splitlines() if 'execve("' in line]
            assert not {"cmake", "ninja"}.intersection(executables), executables
            assert {"g++", "c++", "clang++"}.intersection(executables), executables

        seed_registry("r", "2.0.0", 99)
        seed_registry("conflict", "1.0.0", 0,
                      (registry_requirement("r", "r", "exact", "2.0.0"),),
                      (("r", "core"),))
        prior_lock = lock_path.read_bytes()
        prior_manifest = (project / "vix.toml").read_bytes()
        run("version-conflict", "add", "acme/conflict", "--registry", "corp",
            "--version", "exact=1.0.0", ok=False)
        assert lock_path.read_bytes() == prior_lock
        assert (project / "vix.toml").read_bytes() == prior_manifest

        cycle = create_git("cycle", 0, (registry_requirement("cycle-reg", "cycle-reg", "exact"),),
                           (("cycle-reg", "core"),))
        seed_registry("cycle-reg", "1.0.0", 0, (git_requirement("cycle", cycle),),
                      (("cycle", "api"),))
        run("mixed-cycle", "add", cycle.as_uri(), "--branch", "trunk", ok=False)
        assert lock_path.read_bytes() == prior_lock
        assert (project / "vix.toml").read_bytes() == prior_manifest

        seed_registry("r", "1.2.0", 6)
        (g / "src/value.cpp").write_text('#include <g.hpp>\nint g() {return 4;}\n')
        git(g, "add", ".")
        git(g, "commit", "-qm", "updated leaf")
        run("update-mixed", "update")
        assert lock_path.read_bytes() != prior_lock
        run("install-updated", "install")
        run("build-updated", "build", "app")
        assert b"50" in run("run-updated", "run", "app", "--diagnostics=off").stdout.splitlines()

        offline = dict(env, VIX_REGISTRY_CONFIG=str(root / "broken-registry.toml"))
        (root / "broken-registry.toml").write_text("invalid Registry config [")
        authority.root.rename(root / "unavailable-site")
        (root / "repos").rename(root / "unavailable-repos")
        run("offline-reuse", "install", "--offline", environment=offline)
        valid_lock = lock_path.read_bytes()
        for source in ("registry", "git"):
            node = next(node for node in tomllib.loads(lock_path.read_text())["nodes"]
                        if node["source"] == source)
            digest = node["digest"][7:]
            object_path = root / "cache/vix/package-content/objects/sha256" / digest[:2] / digest[2:]
            original = object_path.read_bytes()
            object_path.write_bytes(b"corrupted content")
            run(f"offline-{source}-integrity", "install", "--offline", ok=False,
                environment=offline)
            assert lock_path.read_bytes() == valid_lock
            object_path.write_bytes(original)
        run("offline-restored", "install", "--offline", environment=offline)
        run("offline-build", "build", "app", environment=offline)
        assert b"50" in run("offline-run", "run", "app", "--diagnostics=off",
                            environment=offline).stdout.splitlines()
        before_remove = tomllib.loads(lock_path.read_text())
        retained = {node["id"]: node for node in before_remove["nodes"]
                    if node["id"] != next(root_node["node"] for root_node in before_remove["roots"]
                                           if root_node["alias"] == "b")}
        run("remove-registry-without-network", "remove", "acme/b", "--registry", "corp",
            environment=offline)
        after_remove = tomllib.loads(lock_path.read_text())
        assert {root_node["alias"] for root_node in after_remove["roots"]} == {"git-a"}
        assert {node["id"]: node for node in after_remove["nodes"]} == retained
        run("install-after-offline-removal", "install", "--offline", environment=offline)
        (root / "observations.json").write_text(json.dumps(observations, indent=2))
    finally:
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    main()
