#!/usr/bin/env python3
"""Compare installed Linux native backends on one equivalent project graph.

This workflow records presentation and ELF differences without treating the
private planner as the production default. Run it against a complete installed
CLI with --cli; --artifacts retains the transcripts for migration review.
"""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time


MANIFEST = '''format = 1
[project]
name = "equivalence"
[[targets]]
name = "base"
kind = "static"
sources = ["base.cpp"]
[targets.includes]
public = ["include"]
[targets.definitions]
public = ["VALUE=41"]
[[targets]]
name = "api"
kind = "interface"
[targets.includes]
interface = ["include"]
[[targets]]
name = "shared"
kind = "shared"
sources = ["shared.cpp"]
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
[targets.uses]
private = ["base", "api", "shared"]
[[tests]]
name = "smoke"
target = "app"
'''


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(records, backend, label, argv, cwd, environment, expected=None,
        success=True):
    started = time.perf_counter()
    observed = subprocess.run(argv, cwd=cwd, env=environment, text=True,
                              capture_output=True, timeout=120)
    item = dict(backend=backend, case=label, argv=argv[1:],
                exit=observed.returncode,
                wall_seconds=round(time.perf_counter() - started, 4),
                stdout=observed.stdout, stderr=observed.stderr)
    records.append(item)
    require((observed.returncode == 0) == success,
            f"{backend} {label} returned unexpected status {observed.returncode}: "
            f"{observed.stdout}{observed.stderr}")
    if expected is not None:
        require(expected in observed.stdout + observed.stderr,
                f"{backend} {label} did not show {expected!r}")
    return item


def write_project(project):
    (project / 'include').mkdir(parents=True)
    (project / 'vix.toml').write_text(MANIFEST)
    (project / 'include/value.hpp').write_text(
        '#pragma once\n#if VALUE != 41\n#error public definition missing\n'
        '#endif\ninline int value() { return VALUE; }\n')
    (project / 'base.cpp').write_text(
        '#include "value.hpp"\nint base_value() { return value(); }\n')
    (project / 'shared.cpp').write_text('int shared_value() { return 1; }\n')
    (project / 'main.cpp').write_text(
        '#include <iostream>\n#include "value.hpp"\n'
        'int base_value(); int shared_value();\n'
        'int main() { std::cout << "EQUIV=" << base_value()+shared_value() << "\\n"; }\n')


def inspect_artifacts(project, backend, records, environment):
    artifacts = []
    for executable in sorted((project / '.vix/build').rglob('app')):
        if not executable.is_file() or not os.access(executable, os.X_OK):
            continue
        shared = executable.with_name('libshared.so')
        require(shared.is_file(), f"{backend}: shared sibling missing for {executable}")
        dynamic = subprocess.run(['readelf', '-d', str(executable)],
                                 text=True, capture_output=True, check=True).stdout
        require('Shared library: [libshared.so]' in dynamic,
                f"{backend}: executable has no shared-library dependency")
        direct = run(records, backend, 'direct_' + str(len(artifacts)),
                     [str(executable)], project, environment, 'EQUIV=46')
        relocated = project.parent / ('relocated-' + str(len(artifacts)))
        relocated.mkdir()
        shutil.copy2(executable, relocated / 'app')
        shutil.copy2(shared, relocated / 'libshared.so')
        hidden = executable.parent.with_name(executable.parent.name + '.hidden')
        require(not hidden.exists(), f"{backend}: temporary backend hide path exists")
        executable.parent.rename(hidden)
        try:
            moved = subprocess.run([str(relocated / 'app')], cwd=relocated,
                                   env={'PATH': '/nonexistent'}, text=True,
                                   capture_output=True, timeout=30)
        finally:
            hidden.rename(executable.parent)
        require(moved.returncode == 0 and 'EQUIV=46' in moved.stdout,
                f"{backend}: relocated executable failed: {moved.stderr}")
        require('$ORIGIN' in dynamic and str(project) not in dynamic,
                f"{backend}: executable retained an absolute development runpath")
        artifacts.append(dict(executable=str(executable), size=executable.stat().st_size,
                              shared=str(shared), runpath=next(
                                  (line.strip() for line in dynamic.splitlines()
                                   if 'RUNPATH' in line or 'RPATH' in line), ''),
                              direct_exit=direct['exit'], relocation=dict(
                                  exit=moved.returncode, stdout=moved.stdout,
                                  stderr=moved.stderr)))
    require(len(artifacts) == 2, f"{backend}: expected Debug and Release artifacts")
    return artifacts


def qualify(cli, root):
    records = []
    binaries = {}
    test_working_directories = {}
    sanitized_artifacts = {}
    for backend in ('production', 'private'):
        project = root / backend / 'project with spaces'
        write_project(project)
        home = root / backend / 'home'
        home.mkdir()
        environment = dict(os.environ, HOME=str(home), NO_COLOR='1',
                           XDG_CACHE_HOME=str(root / backend / 'cache'),
                           XDG_CONFIG_HOME=str(root / backend / 'config'),
                           XDG_STATE_HOME=str(root / backend / 'state'))
        environment.pop('VIX_NATIVE_ENGINE_PLANNER', None)
        if backend == 'private':
            environment['VIX_NATIVE_ENGINE_PLANNER'] = '1'

        def command(label, arguments, expected=None, success=True):
            return run(records, backend, label, [str(cli), *arguments],
                       project, environment, expected, success)

        command('cold_build', ['build', 'app'], 'Finished debug build')
        command('warm_build', ['build', 'app'], 'Up to date app')
        command('run', ['run', 'app', '--diagnostics=off'], 'EQUIV=42')
        command('test_list', ['test', '--list', '--diagnostics=off'], 'smoke')
        filtered = command('test_filter_list',
                           ['test', 'mok', '--list', '--diagnostics=off'], 'smoke')
        require(filtered['stdout'].strip() == 'smoke',
                f'{backend}: literal Test filter selected unexpected registrations')
        command('test', ['test', 'smoke', '--diagnostics=off'])
        command('jobs_build', ['build', 'app', '-j', '2'], 'Up to date app')
        all_targets = command('all_targets', ['build'], 'Up to date')
        require(all_targets['stdout'].strip() == 'Up to date',
                f'{backend}: warm all-target Build named an unrequested target')

        (project / 'include/value.hpp').write_text(
            '#pragma once\n#if VALUE != 41\n#error public definition missing\n'
            '#endif\ninline int value() { return VALUE+2; }\n')
        command('header_build', ['build', 'app'], 'Compiling')
        command('header_run', ['run', 'app', '--diagnostics=off'], 'EQUIV=44')
        (project / 'shared.cpp').write_text('int shared_value() { return 3; }\n')
        command('source_build', ['build', 'app'], 'Compiling shared')
        command('source_run', ['run', 'app', '--diagnostics=off'], 'EQUIV=46')
        command('release_build', ['build', 'app', '-r'], 'Finished release build')
        command('release_run', ['run', 'app', '-r', '--diagnostics=off'], 'EQUIV=46')
        with (project / 'vix.toml').open('a') as manifest:
            manifest.write('[[targets]]\nname="failing"\nkind="executable"\n'
                           'sources=["failing.cpp"]\n[[tests]]\n'
                           'name="known-failure"\ntarget="failing"\n')
        (project / 'failing.cpp').write_text(
            '#include <cstdio>\nint main() { std::puts("EXPECTED_STDOUT"); '
            'std::fputs("EXPECTED_STDERR\\n", stderr); return 7; }\n')
        failed = command('failed_test',
                         ['test', 'known-failure', '--diagnostics=off'],
                         'EXPECTED_STDOUT', success=False)
        require('EXPECTED_STDERR' in failed['stdout'] + failed['stderr'],
                f"{backend}: failed test lost application stderr")
        require(failed['exit'] == 1,
                f'{backend}: native test failure status was not normalized')
        require('known-failure ... FAILED (exit 7)' in failed['stdout'],
                f'{backend}: failed native test lost its detailed exit status')
        with (project / 'vix.toml').open('a') as manifest:
            manifest.write('[[targets]]\nname="cwd_probe"\nkind="executable"\n'
                           'sources=["cwd_probe.cpp"]\n[[tests]]\n'
                           'name="cwd-test"\ntarget="cwd_probe"\n')
        (project / 'cwd_probe.cpp').write_text(
            '#include <fstream>\nint main() { std::ofstream("cwd-marker.txt") << "CWD_OK"; }\n')
        command('test_working_directory',
                ['test', 'cwd-test', '--diagnostics=off'])
        markers = list(project.rglob('cwd-marker.txt'))
        require(len(markers) == 1, f"{backend}: test marker location is ambiguous")
        test_working_directories[backend] = str(markers[0].relative_to(project))
        require(test_working_directories[backend] == 'cwd-marker.txt',
                f'{backend}: native Test did not execute from the project root')
        nested = project / 'nested invocation'
        nested.mkdir()
        run(records, backend, 'test_from_nested_directory',
            [str(cli), 'test', '--dir', str(project), 'cwd-test', '--diagnostics=off'],
            nested, environment, 'cwd-test ... ok')
        require(not (nested / 'cwd-marker.txt').exists(),
                f'{backend}: invocation directory changed native Test working directory')
        with (project / 'vix.toml').open('a') as manifest:
            manifest.write('[[targets]]\nname="late_probe"\nkind="executable"\n'
                           'sources=["late_probe.cpp"]\n[[tests]]\n'
                           'name="late-test"\ntarget="late_probe"\n')
        (project / 'late_probe.cpp').write_text(
            '#include <fstream>\nint main() { '
            'std::ofstream("late-marker.txt") << "RAN"; }\n')
        command('fail_fast_test',
                ['test', '--fail-fast', '--diagnostics=off'], success=False)
        require(not list(project.rglob('late-marker.txt')),
                f'{backend}: --fail-fast ran a test after the first failure')
        command('ordinary_failure_continues',
                ['test', '--diagnostics=off'], success=False)
        require(len(list(project.rglob('late-marker.txt'))) == 1,
                f'{backend}: ordinary Test did not continue after a failure')
        binaries[backend] = inspect_artifacts(project, backend, records, environment)
        command('automatic_sanitizer_run', ['run', 'app'], 'EQUIV=46')
        warm = command('automatic_sanitizer_warm_run', ['run', 'app'], 'EQUIV=46')
        require('Compiling ' not in warm['stderr'] and 'Linking ' not in warm['stderr'],
                f'{backend}: warm sanitizer Run rebuilt an unchanged target')
        command('automatic_sanitizer_test', ['test', 'smoke'])
        after_test = command('automatic_sanitizer_run_after_test',
                             ['run', 'app'], 'EQUIV=46')
        require('Compiling ' not in after_test['stderr'] and
                'Linking ' not in after_test['stderr'],
                f'{backend}: Test invalidated an unchanged sanitized Run artifact')
        instrumented = []
        for executable in (project / '.vix/build').rglob('app'):
            if not executable.is_file() or not os.access(executable, os.X_OK):
                continue
            dynamic = subprocess.run(['readelf', '-d', str(executable)],
                                     text=True, capture_output=True, check=True).stdout
            if 'libasan.so' in dynamic and 'libubsan.so' in dynamic:
                instrumented.append(str(executable))
        require(len(instrumented) == 1,
                f'{backend}: automatic ASan+UBSan artifact is missing or ambiguous')
        sanitized_artifacts[backend] = instrumented[0]
        for mode, library in (('--asan', 'libasan.so'), ('--ubsan', 'libubsan.so')):
            label = mode[2:]
            command(label + '_build', ['build', 'app', mode], 'Finished debug build')
            command(label + '_run', ['run', 'app', mode], 'EQUIV=46')
            matching = []
            for executable in (project / '.vix/build').rglob('app'):
                if not executable.is_file() or not os.access(executable, os.X_OK):
                    continue
                dynamic = subprocess.run(['readelf', '-d', str(executable)],
                                         text=True, capture_output=True, check=True).stdout
                if library in dynamic and not all(
                        other in dynamic for other in ('libasan.so', 'libubsan.so')):
                    matching.append(str(executable))
            require(len(matching) == 1,
                    f'{backend}: explicit {label} artifact is missing or ambiguous')

    (root / 'observations.json').write_text(json.dumps(
        dict(cli=str(cli), commands=records, artifacts=binaries,
             test_working_directories=test_working_directories,
             sanitized_artifacts=sanitized_artifacts), indent=2))
    print(json.dumps(dict(result='PASS', commands=len(records),
                          backends=list(binaries), evidence=str(root / 'observations.json'))))


def qualify_sdk(cli, sdk, root):
    require(cli.parent.parent == sdk, 'installed CLI and adjacent SDK must match')
    require((sdk / 'share/vix/native-sdk-usage.json').is_file(),
            'installed native SDK metadata is missing')
    fixture = Path(__file__).with_name('fixtures') / 'native_sdk'
    repository = Path(__file__).resolve().parents[3]
    http_source = Path(__file__).resolve().parents[3] / 'tests/sdk_http_consumer/main.cpp'
    manifest = '''format = 1
[project]
name = "sdk-equivalence"
[[targets]]
name="standard"
kind="executable"
sources=["standard.cpp"]
[targets.sdk]
private=["Standard"]
[[targets]]
name="files"
kind="executable"
sources=["files.cpp"]
[targets.sdk]
private=["Files"]
[[targets]]
name="process"
kind="executable"
sources=["process.cpp"]
[targets.sdk]
private=["Process"]
[[targets]]
name="network"
kind="executable"
sources=["network.cpp"]
[targets.sdk]
private=["Network"]
[[targets]]
name="combined"
kind="executable"
sources=["combined.cpp"]
[targets.sdk]
private=["Files", "Network"]
[[targets]]
name="concurrency"
kind="executable"
sources=["concurrency.cpp"]
[targets.sdk]
private=["Concurrency"]
[[targets]]
name="http"
kind="executable"
sources=["http.cpp"]
[targets.sdk]
private=["HTTP"]
[[targets]]
name="https"
kind="executable"
sources=["src/http/tests/https_public_api_test.cpp"]
[targets.sdk]
private=["HTTPS"]
[[targets]]
name="tls_shared"
kind="shared"
sources=["shared_tls.cpp"]
[targets.sdk]
private=["TLS"]
[[targets]]
name="tls_shared_app"
kind="executable"
sources=["shared_tls_main.cpp"]
[targets.uses]
private=["tls_shared"]
'''
    records = []
    dependencies = {}
    for backend in ('production', 'private'):
        project = root / ('sdk-' + backend) / 'project with spaces'
        project.mkdir(parents=True)
        (project / 'vix.toml').write_text(manifest)
        for name in ('standard', 'files', 'process', 'network', 'concurrency',
                     'shared_tls', 'shared_tls_main'):
            shutil.copy2(fixture / (name + '.cpp'), project / (name + '.cpp'))
        shutil.copy2(http_source, project / 'http.cpp')
        (project / 'combined.cpp').write_text(
            '#include <vix/files/Files.hpp>\n'
            '#include <vix/network/Address.hpp>\n'
            '#include <iostream>\n'
            'int main() {\n'
            '  auto path = vix::files::Path::from_utf8("combined.txt");\n'
            '  if (!path || !vix::files::write_utf8(path.value(), "ok", '
            'vix::files::WriteOptions::create_or_replace())) return 1;\n'
            '  auto address = vix::network::Address::parse("127.0.0.1");\n'
            '  if (!address || !vix::files::remove_file(path.value())) return 2;\n'
            '  std::cout << "COMBINED_OK\\n";\n}\n')
        https_path = project / 'src/http/tests/https_public_api_test.cpp'
        https_path.parent.mkdir(parents=True)
        shutil.copy2(repository / 'domains/http/tests/https_public_api_test.cpp',
                     https_path)
        support_path = project / 'tests/support/TemporaryFile.hpp'
        support_path.parent.mkdir(parents=True)
        shutil.copy2(repository / 'tests/support/TemporaryFile.hpp', support_path)
        home = root / ('sdk-' + backend) / 'home'
        home.mkdir()
        environment = dict(os.environ, HOME=str(home), NO_COLOR='1')
        for name in ('VIX_NATIVE_ENGINE_PLANNER', 'VIX_SELECTED_SDK_PREFIX',
                     'CMAKE_PREFIX_PATH'):
            environment.pop(name, None)
        if backend == 'private':
            environment['VIX_NATIVE_ENGINE_PLANNER'] = '1'
        for target, marker in (('standard', 'STANDARD_OK'),
                               ('files', 'FILES_OK'),
                               ('process', 'PROCESS_OK'),
                               ('network', 'NETWORK_OK'),
                               ('combined', 'COMBINED_OK'),
                               ('concurrency', 'CONCURRENCY_OK'),
                               ('http', None),
                               ('https', None),
                               ('tls_shared_app', 'TLS_SHARED_OK')):
            run(records, backend, 'build_' + target, [str(cli), 'build', target],
                project, environment, 'Finished debug build')
            run(records, backend, 'run_' + target,
                [str(cli), 'run', target, '--diagnostics=off'],
                project, environment, marker)

        observed = {}
        for target in ('standard', 'files', 'process', 'network', 'combined',
                       'concurrency', 'http', 'https', 'libtls_shared.so'):
            paths = [path for path in (project / '.vix/build').rglob(target)
                     if path.is_file()]
            require(len(paths) == 1, f'{backend}: expected one {target} artifact')
            dynamic = subprocess.run(['readelf', '-d', str(paths[0])],
                                     text=True, capture_output=True, check=True).stdout
            needed = [line.strip() for line in dynamic.splitlines() if 'NEEDED' in line]
            if target not in ('https', 'libtls_shared.so'):
                require(not any('libssl.so' in line or 'libcrypto.so' in line
                                for line in needed),
                        f'{backend}: {target} acquired unrelated OpenSSL dependencies')
            else:
                require(any('libssl.so.3' in line for line in needed) and
                        any('libcrypto.so.3' in line for line in needed),
                        f'{backend}: {target} lost managed OpenSSL dependencies')
            observed[target] = dict(path=str(paths[0]), needed=needed,
                                    runpath=next((line.strip() for line in dynamic.splitlines()
                                                  if 'RUNPATH' in line or 'RPATH' in line), ''))
        dependencies[backend] = observed
    output = root / 'sdk_observations.json'
    output.write_text(json.dumps(dict(commands=records, artifacts=dependencies), indent=2))
    print(json.dumps(dict(result='PASS', sdk_commands=len(records),
                          evidence=str(output))))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cli', type=Path, required=True)
    parser.add_argument('--artifacts', type=Path)
    parser.add_argument('--sdk', type=Path,
                        help='compare target-scoped SDK consumers using the adjacent installed SDK')
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)
    require(shutil.which('readelf') is not None, 'readelf is required')
    if args.artifacts:
        root = args.artifacts.resolve()
        root.mkdir(parents=True, exist_ok=False)
        qualify(cli, root)
        if args.sdk:
            qualify_sdk(cli, args.sdk.resolve(strict=True), root)
    else:
        with tempfile.TemporaryDirectory(prefix='vix-native-equivalence-') as path:
            root = Path(path)
            qualify(cli, root)
            if args.sdk:
                qualify_sdk(cli, args.sdk.resolve(strict=True), root)


if __name__ == '__main__':
    main()
