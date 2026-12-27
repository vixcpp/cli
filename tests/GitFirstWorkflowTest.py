#!/usr/bin/env python3
"""Controlled Git-only ecosystem; no Registry, no third-party source execution."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import tempfile
import time
import tomllib


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--trace", action="store_true")
    args = parser.parse_args()
    cli = args.cli.resolve()
    temporary = None
    if args.artifacts:
        root = args.artifacts.resolve()
        root.mkdir(parents=True, exist_ok=False)
    else:
        temporary = tempfile.TemporaryDirectory(prefix="vix-git-first-")
        root = Path(temporary.name)
    env = dict(
        os.environ,
        HOME=str(root / "home"),
        XDG_CONFIG_HOME=str(root / "config"),
        XDG_CACHE_HOME=str(root / "cache"),
        XDG_STATE_HOME=str(root / "state"),
        VIX_REGISTRY_CONFIG=str(root / "broken-registry.toml"),
        GIT_CONFIG_NOSYSTEM="1",
        GIT_AUTHOR_NAME="Fixture",
        GIT_AUTHOR_EMAIL="fixture@example.invalid",
        GIT_COMMITTER_NAME="Fixture",
        GIT_COMMITTER_EMAIL="fixture@example.invalid",
        NO_COLOR="1",
        VIX_NATIVE_ENGINE_PLANNER="0",
    )
    Path(env["HOME"]).mkdir()
    (root / "broken-registry.toml").write_text(
        "deliberately invalid Registry configuration ["
    )
    if os.environ.get("VIX_TEST_SDK_PREFIX"):
        env["CMAKE_PREFIX_PATH"] = os.environ["VIX_TEST_SDK_PREFIX"]
    engine_env = dict(env)
    engine_env.pop("VIX_NATIVE_ENGINE_PLANNER")
    samples = []

    def git(repo, *command):
        return (
            subprocess.check_output(
                ["git", "-C", str(repo), *command], env=env, stderr=subprocess.PIPE
            )
            .decode()
            .strip()
        )

    def commit(repo):
        git(repo, "add", ".")
        git(repo, "commit", "-qm", "fixture revision")
        return git(repo, "rev-parse", "HEAD")

    def requirement(alias, repo, kind="branch", revision="trunk"):
        return f'\n[[packages]]\nalias="{alias}"\nsource="git"\nrepository="{repo.as_uri()}"\nrevision={{{kind}="{revision}"}}\n'

    def create(repo, symbol, value=1, deps=(), shared=False):
        (repo / "include").mkdir(parents=True)
        (repo / "src").mkdir()
        git(repo, "init", "-qb", "trunk")
        contract = (
            'format=1\n[package]\nsource="git"\n[integration]\ntype="native-vix"\n'
            'include-roots=["include"]\n[[exports]]\nname="api"\nproject-target="core"\n'
        )
        project = (
            f'format=1\n[project]\nname="{symbol}"\n[[targets]]\nname="helper"\nkind="static"\n'
            'sources=["src/helper.cpp"]\n[[targets]]\nname="core"\n'
            f'kind="{"shared" if shared else "static"}"\nsources=["src/core.cpp"]\n'
            '[targets.includes]\npublic=["include"]\n[targets.uses]\nprivate=["helper"]\n'
        )
        headers = f"#include <{symbol}.hpp>\n"
        expression = f"{symbol}_helper()"
        for alias, dep, kind, rev in deps:
            contract += requirement(alias, dep, kind, rev)
            project += f'[[targets.package-uses]]\npackage="{alias}"\ntarget="api"\nvisibility="public"\n'
            headers += f"#include <{alias}.hpp>\n"
            expression += f"+{alias}()"
        for alias, dep, kind, rev in deps:
            project += requirement(alias, dep, kind, rev)
        (repo / "vix.package.toml").write_text(contract)
        (repo / "vix.toml").write_text(project)
        (repo / f"include/{symbol}.hpp").write_text(f"#pragma once\nint {symbol}();\n")
        (repo / "src/helper.cpp").write_text(
            f"int {symbol}_helper() {{ return {value}; }}\n"
        )
        (repo / "src/core.cpp").write_text(
            headers
            + f"int {symbol}_helper();\nint {symbol}() {{return {expression};}}\n"
        )
        return commit(repo)

    project = root / "consumer"

    def run(label, *command, ok=True, cwd=None, environment=None):
        start = time.perf_counter()
        argv = [str(cli), *command]
        if label in ("sdk-package-build", "tls-shared-package-build") and args.trace:
            tracer = shutil.which("strace")
            assert tracer, "installed trace requires strace"
            argv = [tracer, "-f", "-s", "4096", "-e", "trace=execve",
                    "-o", str(root / f"{label}.execve"), *argv]
        result = subprocess.run(
            argv,
            cwd=cwd or project,
            env=environment or env,
            capture_output=True,
            timeout=90,
        )
        samples.append(
            dict(
                case=label,
                seconds=time.perf_counter() - start,
                status=result.returncode,
            )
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

    try:
        leaf = root / "repos/leaf"
        a = root / "repos/a"
        b = root / "repos/b"
        c = root / "repos/c"
        initial = create(leaf, "leaf")
        git(leaf, "tag", "not-a-semver")
        create(a, "a", 10, [("leaf", leaf, "branch", "trunk")])
        (a / "src/unrelated.cpp").write_text("int main(){return 0;}\n")
        with (a / "vix.toml").open("a") as package_manifest:
            package_manifest.write('[[targets]]\nname="unrelated"\nkind="executable"\nsources=["src/unrelated.cpp"]\n')
        commit(a)
        bcommit = create(b, "b", 20, [("leaf", leaf, "branch", "trunk")], True)
        git(b, "tag", "-a", "release-name", "-m", "annotated")
        create(c, "c", 30, [("leaf", leaf, "tag", "not-a-semver")])
        multi = root / "repos/multi"
        create(multi, "multi")
        (multi / "vix.package.toml").write_text(
            (multi / "vix.package.toml").read_text()
            + '[[exports]]\nname="helper"\nproject-target="helper"\n'
        )
        commit(multi)
        ambiguous_exports = root / "ambiguous-exports"
        run("ambiguous-exports-new", "new", str(ambiguous_exports), cwd=root)
        many = run("ambiguous-exports-add", "add", multi.as_uri(), cwd=ambiguous_exports)
        assert b"Exports api, helper" in many.stdout
        assert "[[targets.package-uses]]" not in (ambiguous_exports / "vix.toml").read_text()
        ambiguous_targets = root / "ambiguous-targets"
        run("ambiguous-targets-new", "new", str(ambiguous_targets), cwd=root)
        (ambiguous_targets / "src/extra.cpp").write_text("int extra(){return 1;}\n")
        with (ambiguous_targets / "vix.toml").open("a") as manifest_file:
            manifest_file.write('[[targets]]\nname="extra"\nkind="static"\nsources=["src/extra.cpp"]\n')
        run("ambiguous-targets-add", "add", leaf.as_uri(), cwd=ambiguous_targets)
        assert "[[targets.package-uses]]" not in (ambiguous_targets / "vix.toml").read_text()
        run("new", "new", str(project), cwd=root)
        export_repo = root / "repos/export-validation"
        create(export_repo, "export_validation")
        package_manifest = export_repo / "vix.package.toml"
        package_project = export_repo / "vix.toml"
        package_project.write_text(
            package_project.read_text().replace('name="core"', 'name="gtest_main"')
        )
        valid_contract = package_manifest.read_text().replace(
            'project-target="core"', 'project-target="gtest_main"'
        )
        validation_project = root / "export-validation-consumer"
        run("export-validation-new", "new", str(validation_project), cwd=root)
        original_manifest = (validation_project / "vix.toml").read_bytes()
        for label, contract, expected in (
            ("invalid-export-name", valid_contract.replace('name="api"', 'name="gtest_main"'),
             (b"exports[0].name", b"gtest_main", b"lowercase ASCII")),
            ("invalid-export-type", valid_contract.replace('name="api"', 'name=42'),
             (b"exports[0].name", b"string")),
            ("invalid-export-syntax", valid_contract.replace('name="api"', 'name='),
             (b"M1001", b"Git vix.package.toml:8")),
            ("invalid-export-target", valid_contract.replace('gtest_main"', 'missing"'),
             (b"exports.project-target", b"missing", b"unknown native project target")),
        ):
            package_manifest.write_text(contract)
            revision = commit(export_repo)
            result = run(label, "add", export_repo.as_uri(), "--commit", revision,
                         cwd=validation_project, ok=False)
            assert result.returncode == 1, (label, result.returncode)
            assert all(fragment in result.stderr for fragment in expected), result.stderr
            assert (validation_project / "vix.toml").read_bytes() == original_manifest
            assert not (validation_project / "vix.lock").exists()
        package_manifest.write_text(valid_contract.replace('name="api"', 'name="gtest-main"'))
        revision = commit(export_repo)
        accepted = run("valid-export-name", "add", export_repo.as_uri(), "--commit", revision,
                       cwd=validation_project)
        assert b"gtest-main" in accepted.stdout
        run("valid-export-install", "install", cwd=validation_project)
        assert (validation_project / "vix.lock").is_file()
        # Generated target name is consumer; use a plain C++ consumer for package behavior.
        (project / "src/main.cpp").write_text(
            '#include <a.hpp>\n#include <b.hpp>\n#include <cstdio>\nint main(){std::printf("%d\\n",a()+b());}\n'
        )
        added = run("default-add", "add", a.as_uri())
        assert b"Added a@" in added.stdout and b"Exports api" in added.stdout
        assert b"Using api in consumer" in added.stdout
        manifest_before_repeat = (project / "vix.toml").read_bytes()
        lock_before_repeat = (project / "vix.lock").read_bytes()
        repeated = run("default-add-repeated", "add", a.as_uri())
        assert b"Already added a@" in repeated.stdout
        assert (project / "vix.toml").read_bytes() == manifest_before_repeat
        assert (project / "vix.lock").read_bytes() == lock_before_repeat
        run("annotated-tag-add", "add", b.as_uri(), "--tag", "release-name")
        run("same-commit-ref", "add", c.as_uri(), "--branch", "trunk")
        lock = project / "vix.lock"
        assert len(tomllib.loads(lock.read_text())["nodes"]) == 4
        run("same-ref-remove", "remove", c.as_uri())
        before = lock.read_bytes()
        unchanged = run("deterministic-update", "update")
        assert b"Up to date 0 changed" in unchanged.stdout
        assert lock.read_bytes() == before
        manifest = project / "vix.toml"
        assert manifest.read_text().count("[[targets.package-uses]]") == 2
        assert "package = 'git-a'" in manifest.read_text()
        assert "package = 'git-b'" in manifest.read_text()
        assert manifest.read_text().endswith("\n")
        installed = run("install-cold", "install")
        assert b"Installed " in installed.stdout and b"packages (" in installed.stdout
        run("build-diamond", "build")
        assert b"32" in run(
            "production-run-diamond", "run", "--diagnostics=off"
        ).stdout.splitlines()
        compiler_tools = root / "compiler-tools"
        compiler_tools.mkdir()
        for name in ("as", "ld"):
            source = shutil.which(name)
            assert source, name
            (compiler_tools / name).symlink_to(source)
        native_engine = dict(
            engine_env,
            CXX=shutil.which("g++"),
            AR=shutil.which("ar"),
            PATH=str(compiler_tools),
        )
        engine_build = run("engine-build-diamond", "build", environment=native_engine)
        assert b"vix_pkg_" not in engine_build.stdout + engine_build.stderr
        assert re.search(rb"Compiling a@[0-9a-f]{8}/core", engine_build.stdout + engine_build.stderr)
        assert b"unrelated" not in engine_build.stdout + engine_build.stderr
        assert not list((project / ".vix/build").rglob("unrelated"))
        assert b"32" in run(
            "engine-run-diamond", "run", "--diagnostics=off", environment=native_engine
        ).stdout.splitlines()
        engine_artifacts = [
            path for path in (project / ".vix/build").rglob("consumer")
            if path.is_file() and path.parent.name == "backend"
            and not (path.parent / "CMakeCache.txt").exists()
        ]
        assert len(engine_artifacts) == 1, engine_artifacts
        engine_artifact = engine_artifacts[0]
        unchanged_identity = (
            engine_artifact.stat().st_ino,
            engine_artifact.stat().st_size,
            engine_artifact.stat().st_mtime_ns,
        )
        run("engine-warm-diamond", "build", environment=native_engine)
        assert unchanged_identity == (
            engine_artifact.stat().st_ino,
            engine_artifact.stat().st_size,
            engine_artifact.stat().st_mtime_ns,
        )
        shared_libraries = list(engine_artifact.parent.glob("*.so"))
        assert len(shared_libraries) == 1, shared_libraries
        dynamic = subprocess.check_output(["readelf", "-d", str(engine_artifact)],
                                          env=env)
        assert shared_libraries[0].name.encode() in dynamic and b"$ORIGIN" in dynamic
        shared_deployment = root / "shared package deployment with spaces"
        shared_deployment.mkdir()
        deployed_engine = shared_deployment / "consumer"
        shutil.copy2(engine_artifact, deployed_engine)
        shutil.copy2(shared_libraries[0], shared_deployment / shared_libraries[0].name)
        started = time.perf_counter()
        shared_direct = subprocess.run(
            [str(deployed_engine)], cwd=shared_deployment,
            env={"HOME": str(root / "home"), "PATH": "/nonexistent"},
            capture_output=True, timeout=20,
        )
        samples.append(dict(case="engine-shared-package-deployed",
                            seconds=time.perf_counter() - started,
                            status=shared_direct.returncode))
        (root / f"{len(samples):02d}-engine-shared-package-deployed.stdout").write_bytes(shared_direct.stdout)
        (root / f"{len(samples):02d}-engine-shared-package-deployed.stderr").write_bytes(shared_direct.stderr)
        assert shared_direct.returncode == 0 and shared_direct.stdout.strip() == b"32", shared_direct.stderr
        if os.environ.get("VIX_TEST_SDK_PREFIX"):
            sdk_prefix = Path(os.environ["VIX_TEST_SDK_PREFIX"]).resolve(strict=True)
            sdk_repo = root / "repos/sdkdep"
            create(sdk_repo, "sdkdep")
            (sdk_repo / "vix.toml").write_text(
                (sdk_repo / "vix.toml").read_text()
                + '[targets.sdk]\npublic=["Network"]\nprivate=["Files"]\n'
            )
            (sdk_repo / "src/core.cpp").write_text(
                '#include <sdkdep.hpp>\n#include <vix/files/Files.hpp>\n'
                'int sdkdep_helper();\n'
                'int sdkdep() {\n'
                '  auto path = vix::files::Path::from_utf8("sdk-package-file.txt");\n'
                '  if (!path || !vix::files::write_utf8(path.value(), "works", '
                'vix::files::WriteOptions::create_or_replace()) ||\n'
                '      !vix::files::remove_file(path.value())) return -1;\n'
                '  return sdkdep_helper();\n}\n'
            )
            commit(sdk_repo)
            sdk_project = root / "sdkapp"
            run("sdk-package-new", "new", str(sdk_project), cwd=root)
            (sdk_project / "src/main.cpp").write_text(
                '#include <sdkdep.hpp>\n#include <vix/network/Address.hpp>\n'
                '#include <cstdio>\n'
                'int main() {\n'
                '  auto address = vix::network::Address::parse("127.0.0.1");\n'
                '  if (!address) return 2;\n'
                '  std::printf("%d\\n", sdkdep() + 32);\n}\n'
            )
            run("sdk-package-add", "add", sdk_repo.as_uri(), cwd=sdk_project)
            sdk_manifest = sdk_project / "vix.toml"
            assert "package = 'git-sdkdep'" in sdk_manifest.read_text()
            run("sdk-package-install", "install", cwd=sdk_project)
            run("sdk-package-production-build", "build", cwd=sdk_project)
            production_sdk_output = run(
                "sdk-package-production-run", "run", "--diagnostics=off",
                cwd=sdk_project,
            )
            assert b"33" in production_sdk_output.stdout.splitlines()
            sdk_native = dict(native_engine, VIX_SELECTED_SDK_PREFIX=str(sdk_prefix))
            run("sdk-package-build", "build", cwd=sdk_project,
                environment=sdk_native)
            if args.trace:
                execution = (root / "sdk-package-build.execve").read_text()
                assert re.search(r'execve\("[^"]*/(?:cmake|ninja)"', execution) is None
                assert 'g++' in execution and '/ld"' in execution
                assert 'libvix_files.a' in execution and 'libvix_network.a' in execution
                assert 'libssl' not in execution and 'libcrypto' not in execution
            sdk_output = run("sdk-package-run", "run", "--diagnostics=off",
                             cwd=sdk_project, environment=sdk_native)
            assert b"33" in sdk_output.stdout.splitlines(), sdk_output.stdout
            assert not (sdk_project / "sdk-package-file.txt").exists()
            sdk_artifacts = [
                path for path in (sdk_project / ".vix/build").rglob("sdkapp")
                if path.is_file() and path.parent.name == "backend"
                and not (path.parent / "CMakeCache.txt").exists()
            ]
            assert len(sdk_artifacts) == 1, sdk_artifacts
            needed = subprocess.check_output(["readelf", "-d", str(sdk_artifacts[0])],
                                             env=env)
            assert b"libssl" not in needed and b"libcrypto" not in needed
            deployment = root / "sdk package deployment with spaces"
            deployment.mkdir()
            deployed = deployment / "sdkapp"
            shutil.copy2(sdk_artifacts[0], deployed)
            started = time.perf_counter()
            direct = subprocess.run(
                [str(deployed)], cwd=deployment,
                env={"HOME": str(root / "home"), "PATH": "/nonexistent"},
                capture_output=True, timeout=20,
            )
            samples.append(dict(case="sdk-package-deployed",
                                seconds=time.perf_counter() - started,
                                status=direct.returncode))
            (root / f"{len(samples):02d}-sdk-package-deployed.stdout").write_bytes(direct.stdout)
            (root / f"{len(samples):02d}-sdk-package-deployed.stderr").write_bytes(direct.stderr)
            assert direct.returncode == 0 and direct.stdout.strip() == b"33", direct.stderr
            tls_repo = root / "repos/tlsshared"
            create(tls_repo, "tlsshared", shared=True)
            (tls_repo / "vix.toml").write_text(
                (tls_repo / "vix.toml").read_text()
                + '[targets.sdk]\nprivate=["TLS"]\n'
            )
            (tls_repo / "src/core.cpp").write_text(
                '#include <tlsshared.hpp>\n#include <vix/tls/TlsConfig.hpp>\n'
                '#include <utility>\nint tlsshared_helper();\n'
                'int tlsshared() {\n'
                '  vix::tls::TlsClientOptions options;\n'
                '  options.expected_peer = {vix::tls::PeerIdentityKind::dns_name, "localhost"};\n'
                '  auto config = vix::tls::TlsClientConfig::create(std::move(options));\n'
                '  return config ? tlsshared_helper() + 76 : 0;\n}\n'
            )
            commit(tls_repo)
            tls_project = root / "tlspkgconsumer"
            run("tls-shared-package-new", "new", str(tls_project), cwd=root)
            run("tls-shared-package-add", "add", tls_repo.as_uri(), cwd=tls_project)
            tls_manifest = tls_project / "vix.toml"
            assert "package = 'git-tlsshared'" in tls_manifest.read_text()
            (tls_project / "src/main.cpp").write_text(
                '#include <tlsshared.hpp>\n#include <cstdio>\n'
                'int main() { if (tlsshared() != 77) return 2; '
                'std::puts("TLS_PACKAGE_OK"); }\n'
            )
            run("tls-shared-package-install", "install", cwd=tls_project)
            run("tls-shared-package-production-build", "build", cwd=tls_project)
            production_tls_output = run(
                "tls-shared-package-production-run", "run", "--diagnostics=off",
                cwd=tls_project,
            )
            assert production_tls_output.stdout.strip() == b"TLS_PACKAGE_OK"
            run("tls-shared-package-build", "build", cwd=tls_project,
                environment=sdk_native)
            if args.trace:
                execution = (root / "tls-shared-package-build.execve").read_text()
                assert re.search(r'execve\("[^"]*/(?:cmake|ninja)"', execution) is None
            tls_output = run("tls-shared-package-run", "run", "--diagnostics=off",
                             cwd=tls_project, environment=sdk_native)
            assert tls_output.stdout.strip() == b"TLS_PACKAGE_OK", tls_output.stdout
            tls_artifacts = [
                path for path in (tls_project / ".vix/build").rglob("tlspkgconsumer")
                if path.is_file() and path.parent.name == "backend"
                and not (path.parent / "CMakeCache.txt").exists()
            ]
            assert len(tls_artifacts) == 1, tls_artifacts
            tls_backend = tls_artifacts[0].parent
            tls_libraries = list(tls_backend.glob("*.so"))
            assert len(tls_libraries) == 1, tls_libraries
            dynamic = subprocess.check_output(["readelf", "-d", str(tls_libraries[0])], env=env)
            assert b"libssl.so.3" in dynamic and b"libcrypto.so.3" in dynamic
            assert b"$ORIGIN/.vix-runtime/" in dynamic
            tls_deployment = root / "TLS shared package deployment with spaces"
            tls_deployment.mkdir()
            deployed_tls = tls_deployment / "tlspkgconsumer"
            shutil.copy2(tls_artifacts[0], deployed_tls)
            deployed_library = tls_deployment / tls_libraries[0].name
            shutil.copy2(tls_libraries[0], deployed_library)
            shutil.copytree(tls_backend / ".vix-runtime", tls_deployment / ".vix-runtime")
            started = time.perf_counter()
            deployed_result = subprocess.run(
                [str(deployed_tls)], cwd=tls_deployment,
                env={"HOME": str(root / "home"), "PATH": "/nonexistent"},
                capture_output=True, timeout=20,
            )
            samples.append(dict(case="tls-shared-package-deployed",
                                seconds=time.perf_counter() - started,
                                status=deployed_result.returncode))
            (root / f"{len(samples):02d}-tls-shared-package-deployed.stdout").write_bytes(deployed_result.stdout)
            (root / f"{len(samples):02d}-tls-shared-package-deployed.stderr").write_bytes(deployed_result.stderr)
            assert deployed_result.returncode == 0 and deployed_result.stdout.strip() == b"TLS_PACKAGE_OK", deployed_result.stderr
            loaded = subprocess.check_output(["ldd", str(deployed_library)], env=env)
            for library in (b"libssl.so.3", b"libcrypto.so.3"):
                matches = [line for line in loaded.splitlines() if library in line]
                assert len(matches) == 1 and str(tls_deployment).encode() in matches[0], matches
        for i in range(3):
            run(f"warm-{i}", "install")
        # Prove reproduction from manifest/lock in a separate consumer, not a Vix checkout.
        replica = root / "reproduced"
        replica.mkdir()
        (replica / "src").mkdir()
        for name in ("vix.toml", "vix.lock", "src/main.cpp"):
            shutil.copy2(project / name, replica / name)
        run("replica-install", "install", cwd=replica)
        run("replica-build", "build", cwd=replica)
        assert (
            b"32"
            in run(
                "replica-run", "run", "--diagnostics=off", cwd=replica
            ).stdout.splitlines()
        )
        # Remote unavailable; exact installation still uses verified objects.
        repos = root / "repos"
        repos.rename(root / "offline-repos")
        sentinel = root / "blocked"
        sentinel.mkdir()
        (sentinel / "git").write_text("#!/bin/sh\necho UNEXPECTED_GIT >&2\nexit 99\n")
        (sentinel / "git").chmod(0o755)
        offline = dict(env, PATH=str(sentinel) + os.pathsep + env["PATH"])
        for i in range(3):
            offline_result = run(f"offline-{i}", "install", "--offline", environment=offline)
            assert b"Up to date " in offline_result.stdout and b"(offline)" in offline_result.stdout
        run("production-cached-offline", "build", environment=offline)
        run("engine-cached-offline", "build", environment=native_engine)
        if args.trace:
            trace = root / "offline.strace"
            result = subprocess.run(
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
            assert result.returncode == 0, result.stderr
            text = trace.read_text()
            assert (
                text.count("execve(") == 1
                and "connect(" not in text
                and "AF_INET" not in text
            )
            assert env["VIX_REGISTRY_CONFIG"] not in text
        missing = dict(offline, XDG_CACHE_HOME=str(root / "missing-cache"))
        run("missing-offline", "install", "--offline", ok=False, environment=missing)
        (root / "offline-repos").rename(repos)
        # Updating follows branch intent, while install never substitutes commits.
        (leaf / "src/helper.cpp").write_text("int leaf_helper() { return 3; }\n")
        advanced = commit(leaf)
        run("locked-after-advance", "install")
        assert lock.read_bytes() == before
        changed = run("update-branch", "update")
        assert b"Updated git-leaf" in changed.stdout and initial.encode() in changed.stdout
        assert advanced.encode() in changed.stdout
        assert advanced in lock.read_text() and initial not in lock.read_text()
        run("install-advanced", "install")
        run("build-advanced", "build")
        verbose_engine = run("engine-build-advanced", "build", "--verbose", environment=native_engine)
        verbose_output = verbose_engine.stdout + verbose_engine.stderr
        assert re.search(rb"Compiling a@[0-9a-f]{8}/core", verbose_output)
        assert b"Compiling vix_pkg_" not in verbose_output
        assert b"36" in run(
            "engine-run-advanced", "run", "--diagnostics=off", environment=native_engine
        ).stdout.splitlines()
        assert (
            b"36" in run("run-advanced", "run", "--diagnostics=off").stdout.splitlines()
        )
        stable = lock.read_bytes()
        stable_manifest = manifest.read_bytes()
        run("incompatible-ref", "add", c.as_uri(), "--branch", "trunk", ok=False)
        assert lock.read_bytes() == stable and manifest.read_bytes() == stable_manifest
        # Force moving a branch is explicit Update intent, including a backwards move.
        git(leaf, "update-ref", "refs/heads/trunk", initial)
        run("update-force-move", "update")
        assert initial in lock.read_text()
        git(leaf, "update-ref", "refs/heads/trunk", advanced)
        # Moving/deleting the selected annotated tag changes Update, never Install.
        (b / "src/helper.cpp").write_text("int b_helper() { return 21; }\n")
        newer = commit(b)
        git(b, "tag", "-f", "release-name", newer)
        locked_before = lock.read_bytes()
        run("install-moved-tag", "install")
        assert lock.read_bytes() == locked_before
        run("update-moved-tag", "update")
        assert newer in lock.read_text()
        git(b, "tag", "-d", "release-name")
        locked_before = lock.read_bytes()
        run("update-deleted-tag", "update", ok=False)
        assert lock.read_bytes() == locked_before
        run("install-deleted-tag", "install")
        assert lock.read_bytes() == locked_before
        git(b, "tag", "release-name", newer)
        # The simple executable retains b when a is removed.
        (project / "src/main.cpp").write_text(
            '#include <b.hpp>\n#include <cstdio>\nint main(){std::printf("%d\\n",b());}\n'
        )
        removed = run("remove-a", "remove", a.as_uri())
        assert b"Removed a" in removed.stdout
        assert "package = 'git-a'" not in manifest.read_text()
        assert "package = 'git-b'" in manifest.read_text()
        run("install-remaining", "install")
        run("build-remaining", "build")
        assert (
            b"24"
            in run("run-remaining", "run", "--diagnostics=off").stdout.splitlines()
        )
        # A chain and cycle exercise the same graph resolver, not a second package system.
        previous = leaf
        symbol = "leaf"
        for i in range(6):
            repo = root / f"repos/chain{i}"
            name = f"chain{i}"
            create(repo, name, i, [(symbol, previous, "branch", "trunk")])
            previous, symbol = repo, name
        run("deep-chain", "add", previous.as_uri(), "--branch", "trunk")
        assert len(tomllib.loads(lock.read_text())["nodes"]) == 8
        x = root / "repos/x"
        y = root / "repos/y"
        create(x, "x", 1, [("y", y, "branch", "trunk")])
        create(y, "y", 1, [("x", x, "branch", "trunk")])
        unchanged = lock.read_bytes()
        run("cycle", "add", x.as_uri(), "--branch", "trunk", ok=False)
        assert lock.read_bytes() == unchanged
        # Same basenames remain distinct repository identities through package-local aliases.
        left = root / "repos/left/shared"
        right = root / "repos/right/shared"
        create(left, "left")
        create(right, "right")
        pair = root / "repos/pair"
        create(
            pair,
            "pair",
            0,
            [("left", left, "branch", "trunk"), ("right", right, "branch", "trunk")],
        )
        run("similar-repository-names", "add", pair.as_uri())
        identities = [
            n.get("repository") for n in tomllib.loads(lock.read_text())["nodes"]
        ]
        assert left.as_uri() in identities and right.as_uri() in identities
        run("build-similar-names", "build")
        run("remove-pair", "remove", pair.as_uri())
        # Changing the remote repository cannot substitute a new commit for the lock.
        lost = root / "repos/lost"
        lost_commit = create(lost, "lost")
        run("immutable-add", "add", lost.as_uri(), "--commit", lost_commit)
        run("immutable-install", "install")
        locked = lock.read_bytes()
        lost.rename(root / "old-lost")
        create(lost, "replacement", 99)
        fresh = dict(env, XDG_CACHE_HOME=str(root / "fresh-missing-commit"))
        run("missing-locked-commit", "install", environment=fresh, ok=False)
        assert lock.read_bytes() == locked
        run("cached-locked-commit", "install")
        run("remove-missing-commit-root", "remove", lost.as_uri())
        # Interrupt before publication: a marker establishes that fetch was entered.
        blocker = root / "blocking-bin"
        blocker.mkdir()
        marker = root / "fetch-entered"
        real_git = shutil.which("git")
        (blocker / "git").write_text(
            "#!/usr/bin/python3\nimport os,sys,time\nfrom pathlib import Path\n"
            + "if 'fetch' in sys.argv:\n Path("
            + repr(str(marker))
            + ").write_text('entered')\n while True: time.sleep(1)\n"
            + "os.execv("
            + repr(real_git)
            + ", ["
            + repr(real_git)
            + "]+sys.argv[1:])\n"
        )
        (blocker / "git").chmod(0o755)
        before_manifest, before_lock = manifest.read_bytes(), lock.read_bytes()
        interrupted_env = dict(env, PATH=str(blocker) + os.pathsep + env["PATH"])
        child = subprocess.Popen(
            [str(cli), "add", left.as_uri()],
            cwd=project,
            env=interrupted_env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            start_new_session=True,
        )
        try:
            until = time.monotonic() + 10
            while (
                not marker.exists()
                and child.poll() is None
                and time.monotonic() < until
            ):
                time.sleep(0.01)
            assert marker.exists(), "fetch was not reached"
            os.killpg(child.pid, signal.SIGINT)
            output, error = child.communicate(timeout=10)
            assert child.returncode != 0
            (root / "interrupted.stdout").write_bytes(output)
            (root / "interrupted.stderr").write_bytes(error)
        finally:
            if child.poll() is None:
                os.killpg(child.pid, signal.SIGKILL)
                child.wait()
        assert (
            manifest.read_bytes() == before_manifest
            and lock.read_bytes() == before_lock
        )
        run("after-interruption", "update")
        # Existing explicit CMake-config contract: metadata never executes its script.
        configured = root / "repos/configured"
        (configured / "include").mkdir(parents=True)
        git(configured, "init", "-qb", "trunk")
        (configured / "include/configured.hpp").write_text(
            "#pragma once\ninline int configured() { return 11; }\n"
        )
        (configured / "vix.package.toml").write_text(
            'format=1\n[package]\nsource="git"\n[integration]\ntype="cmake-config"\nconfig-name="Fixture"\n[[exports]]\nname="api"\ncmake-target="Fixture::core"\n'
        )
        marker_config = root / "config-executed"
        (configured / "FixtureConfig.cmake").write_text(
            'file(WRITE "'
            + str(marker_config)
            + '" "executed")\nadd_library(Fixture::core INTERFACE IMPORTED)\nset_target_properties(Fixture::core PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/include")\n'
        )
        commit(configured)
        configured_consumer = root / "configured-consumer"
        run("config-new", "new", str(configured_consumer), cwd=root)
        run("config-add", "add", configured.as_uri(), cwd=configured_consumer)
        assert not marker_config.exists()
        run("config-install", "install", cwd=configured_consumer)
        assert not marker_config.exists()
        run("config-unused-private-engine-build", "build", cwd=configured_consumer,
            environment=native_engine)
        assert not list((configured_consumer / ".vix/build").rglob("CMakeCache.txt")), \
            "unused CMake-config package unexpectedly selected CMake"
        cfg_manifest = configured_consumer / "vix.toml"
        cfg_manifest.write_text(
            cfg_manifest.read_text()
            + '\n[[targets.package-uses]]\npackage="git-configured"\ntarget="api"\nvisibility="private"\n'
        )
        (configured_consumer / "src/main.cpp").write_text(
            "#include <configured.hpp>\nint main() { return configured()==11 ? 0 : 1; }\n"
        )
        run("config-build", "build", cwd=configured_consumer)
        assert marker_config.exists()
        run("config-run", "run", "--diagnostics=off", cwd=configured_consumer)
        (configured / "include/configured.hpp").write_text(
            "#pragma once\ninline int configured() { return 13; }\n"
        )
        commit(configured)
        run("config-update", "update", cwd=configured_consumer)
        run("config-install-updated", "install", cwd=configured_consumer)
        (configured_consumer / "src/main.cpp").write_text(
            "#include <configured.hpp>\nint main() { return configured()==13 ? 0 : 1; }\n"
        )
        run("config-build-updated", "build", cwd=configured_consumer)
        run("config-run-updated", "run", "--diagnostics=off", cwd=configured_consumer)
        marker_config.unlink()
        private_result = run(
            "config-private-compatibility-build", "build",
            cwd=configured_consumer,
            environment=engine_env,
        )
        assert b"Using CMake compatibility for external CMake-config package Fixture" in private_result.stdout + private_result.stderr
        assert list((configured_consumer / ".vix/build").rglob("CMakeCache.txt")), \
            "explicit CMake-config package has no compatibility build state"
        run("config-private-compatibility-run", "run", "--diagnostics=off",
            cwd=configured_consumer,
            environment=engine_env)
        missing_tools = run("config-private-missing-cmake", "build", ok=False,
            cwd=configured_consumer, environment=native_engine)
        assert missing_tools.returncode == 2
        assert b"cmake is required by external CMake-config package Fixture" in missing_tools.stderr
        assert b"Fixture::core" in missing_tools.stderr
        cmake_only = root / "cmake-only-tools"
        cmake_only.mkdir()
        for tool in ("as", "ld", "cmake"):
            (cmake_only / tool).symlink_to(shutil.which(tool))
        missing_ninja = run("config-private-missing-ninja", "build", ok=False,
            cwd=configured_consumer,
            environment=dict(native_engine, PATH=str(cmake_only)))
        assert missing_ninja.returncode == 2
        assert b"ninja is required by external CMake-config package Fixture" in missing_ninja.stderr
        run("config-compatibility-after-private", "run", "--diagnostics=off",
            cwd=configured_consumer)
        engine_failure = root / "engine-failure"
        engine_failure.mkdir()
        (engine_failure / "vix.toml").write_text(
            'format=1\n[project]\nname="engine-failure"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
        )
        (engine_failure / "main.cpp").write_text('#error EXPECTED_ENGINE_FAILURE\n')
        failed_engine = run("engine-failure-no-cmake-fallback", "build", ok=False,
            cwd=engine_failure, environment=native_engine)
        assert b"EXPECTED_ENGINE_FAILURE" in failed_engine.stdout + failed_engine.stderr
        assert b"cmake is required" not in failed_engine.stdout + failed_engine.stderr
        assert not list((engine_failure / ".vix/build").rglob("CMakeCache.txt"))
        # Special content must not become a successful incomplete package.
        lfs = root / "repos/lfs"
        create(lfs, "lfs")
        (lfs / "large.bin").write_text(
            "version https://git-lfs.github.com/spec/v1\noid sha256:"
            + "a" * 64
            + "\nsize 1000\n"
        )
        commit(lfs)
        run("lfs-rejected", "add", lfs.as_uri(), "--branch", "trunk", ok=False)
        sub = root / "repos/submodule"
        create(sub, "submodule")
        git(sub, "update-index", "--add", "--cacheinfo", "160000", initial, "nested")
        git(sub, "commit", "-qm", "gitlink")
        run("gitlink-rejected", "add", sub.as_uri(), "--branch", "trunk", ok=False)
        plain = root / "repos/plain"
        plain.mkdir()
        git(plain, "init", "-qb", "trunk")
        (plain / "header.hpp").write_text("// no package contract\n")
        commit(plain)
        run("no-manifest", "add", plain.as_uri(), "--branch", "trunk", ok=False)
        run(
            "credential-rejected",
            "add",
            "https://user:fixture-secret@example.invalid/repo.git",
            ok=False,
        )
        assert all(
            b"fixture-secret" not in p.read_bytes() for p in root.glob("*.stderr")
        )
        print(json.dumps(samples, indent=2))
    finally:
        (root / "measurements.json").write_text(json.dumps(samples, indent=2))
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    main()
