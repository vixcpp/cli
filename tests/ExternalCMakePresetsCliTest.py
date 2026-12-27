"""Exercise shared project CMake presets across build, run, and test."""

import json
import os
import pathlib
import subprocess
import sys
import tempfile


cli = pathlib.Path(sys.argv[1]).resolve(strict=True)


def execute(project, environment, *arguments, expected=0):
    result = subprocess.run((str(cli), arguments[0], '--dir', str(project),
                             *arguments[1:]),
                            env=environment, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=120, check=False)
    assert result.returncode == expected, (
        arguments, result.returncode, result.stdout, result.stderr)
    return result


def contexts(project):
    return sorted(path for path in (project / '.vix/build').glob('*/backend')
                  if (path / 'CMakeCache.txt').is_file())


with tempfile.TemporaryDirectory(prefix='vix-external-presets-') as temporary:
    root = pathlib.Path(temporary)
    project = root / 'project'
    project.mkdir()
    environment = os.environ.copy()
    environment.update(HOME=str(root / 'home'), XDG_CACHE_HOME=str(root / 'cache'),
                       XDG_CONFIG_HOME=str(root / 'config'),
                       VIX_PRESET_VALUE='7', CCACHE_DISABLE='1')
    for name in ('home', 'cache', 'config'):
        (root / name).mkdir()
    (project / 'CMakeLists.txt').write_text(
        'cmake_minimum_required(VERSION 3.23)\n'
        'project(vix_external_presets LANGUAGES CXX)\n'
        'include(CTest)\n'
        'add_executable(app main.cpp)\n'
        'target_compile_definitions(app PRIVATE VALUE=${VALUE} '
        'TOOL=${VIX_TOOLCHAIN_MARKER})\n'
        'add_test(NAME configured COMMAND app)\n')
    (project / 'main.cpp').write_text(
        '#include <cstdio>\nint main(){std::printf("VALUE=%d TOOL=%d\\n", '
        'VALUE, TOOL); return 0;}\n')
    preset_directory = project / 'presets'
    preset_directory.mkdir()
    toolchain = project / 'toolchain.cmake'
    toolchain.write_text('set(VIX_TOOLCHAIN_MARKER 1 CACHE STRING "")\n')
    generator = 'Ninja' if os.name == 'nt' else 'Unix Makefiles'
    (preset_directory / 'shared.json').write_text(json.dumps({
        'version': 6,
        'configurePresets': [{
            'name': 'shared', 'hidden': True, 'generator': generator,
            'binaryDir': '${sourceDir}/user-owned-build',
            'toolchainFile': '${sourceDir}/toolchain.cmake',
            'cacheVariables': {
                'VALUE': '$env{VIX_PRESET_VALUE}', 'BUILD_TESTING': 'ON'
            }
        }]
    }))
    (project / 'CMakePresets.json').write_text(json.dumps({
        'version': 6, 'include': ['presets/shared.json'],
        'configurePresets': [
            {'name': 'Debug', 'inherits': 'shared',
             'cacheVariables': {'CMAKE_BUILD_TYPE': 'Debug'}},
            {'name': 'Release', 'inherits': 'shared',
             'cacheVariables': {'CMAKE_BUILD_TYPE': 'Release'}},
            {'name': 'Custom', 'inherits': 'shared',
             'cacheVariables': {'CMAKE_BUILD_TYPE': 'Debug'}},
            {'name': 'MultiRelease', 'inherits': 'shared',
             'generator': 'Ninja Multi-Config',
             'cacheVariables': {'CMAKE_BUILD_TYPE': 'Release'}},
            {'name': 'EnvToolchain', 'inherits': 'shared',
             'environment': {'VIX_TOOLCHAIN_ROOT': '${sourceDir}'},
             'toolchainFile': '$env{VIX_TOOLCHAIN_ROOT}/toolchain.cmake'}
        ]
    }))

    execute(project, environment, 'build')
    (debug_backend,) = contexts(project)
    debug_artifact = debug_backend / ('app.exe' if os.name == 'nt' else 'app')
    debug_mtime = debug_artifact.stat().st_mtime_ns
    verbose = execute(project, environment, 'build', '--verbose')
    assert b'CMake preset: Debug' in verbose.stdout
    assert str(debug_backend).encode() in verbose.stdout
    assert debug_artifact.stat().st_mtime_ns == debug_mtime
    assert b'VALUE=7 TOOL=1' in execute(project, environment, 'run', 'app').stdout
    execute(project, environment, 'test')
    assert debug_artifact.stat().st_mtime_ns == debug_mtime
    debug_contexts = contexts(project)
    assert len(debug_contexts) == 1, debug_contexts
    debug_cache = (debug_contexts[0] / 'CMakeCache.txt').read_text()
    assert 'CMAKE_BUILD_TYPE:STRING=Debug' in debug_cache
    assert 'VIX_TOOLCHAIN_MARKER:STRING=1' in debug_cache
    assert 'CMAKE_GENERATOR:INTERNAL=' + generator in debug_cache
    assert not (project / 'user-owned-build').exists()

    execute(project, environment, 'build', '-r')
    release_backends = set(contexts(project)) - {debug_backend}
    (release_backend,) = release_backends
    release_artifact = release_backend / ('app.exe' if os.name == 'nt' else 'app')
    release_mtime = release_artifact.stat().st_mtime_ns
    assert b'VALUE=7 TOOL=1' in execute(project, environment, 'run', 'app', '-r').stdout
    execute(project, environment, 'test', '-r')
    assert release_artifact.stat().st_mtime_ns == release_mtime
    assert len(contexts(project)) == 2
    assert b'VALUE=7 TOOL=1' in execute(project, environment, 'run', 'app').stdout
    assert len(contexts(project)) == 2

    toolchain.write_text('set(VIX_TOOLCHAIN_MARKER 2 CACHE STRING "")\n')
    assert b'VALUE=7 TOOL=2' in execute(project, environment, 'run', 'app').stdout
    assert len(contexts(project)) == 3
    changed_environment = dict(environment, VIX_PRESET_VALUE='8')
    assert b'VALUE=8 TOOL=2' in execute(project, changed_environment,
                                       'run', 'app').stdout
    assert len(contexts(project)) == 4
    assert b'VALUE=9 TOOL=2' in execute(
        project, changed_environment, 'run', 'app', '--cmake=-DVALUE=9').stdout
    assert len(contexts(project)) == 5
    execute(project, environment, 'build', '--preset', 'Custom')
    assert b'VALUE=7 TOOL=2' in execute(
        project, environment, 'run', 'app', '--preset', 'Custom').stdout
    execute(project, environment, 'test', '--preset', 'Custom')
    assert len(contexts(project)) == 6
    execute(project, environment, 'build', '--preset', 'MultiRelease')
    assert b'VALUE=7 TOOL=2' in execute(
        project, environment, 'run', 'app', '--preset', 'MultiRelease').stdout
    execute(project, environment, 'test', '--preset', 'MultiRelease')
    assert len(contexts(project)) == 7
    assert b'VALUE=7 TOOL=2' in execute(
        project, environment, 'run', 'app', '--preset', 'EnvToolchain').stdout
    assert len(contexts(project)) == 8
    for command, extra in (('build', ()), ('run', ('app',)), ('test', ())):
        execute(project, environment, command, *extra, '-r', '--preset', 'Debug',
                expected=2)
    execute(project, environment, 'build', '--preset', 'missing', expected=1)
    execute(project, environment, 'test', '--san', '--ctest', '-N', expected=2)
    execute(project, environment, 'test', '--diagnostics=off', '--ctest', '-N',
            expected=2)
    ctest = execute(project, environment, 'test', '--ctest', '-N')
    assert b'configured' in ctest.stdout
    assert len(contexts(project)) == 8

    presets = project / 'CMakePresets.json'
    changed = json.loads(presets.read_text())
    changed['configurePresets'][1]['cacheVariables']['CMAKE_BUILD_TYPE'] = 'Debug'
    presets.write_text(json.dumps(changed))
    previous_contexts = set(contexts(project))
    execute(project, environment, 'build', '-r')
    assert len(contexts(project)) == 9
    (release_cache,) = set(contexts(project)) - previous_contexts
    assert 'CMAKE_BUILD_TYPE:STRING=Release' in (
        release_cache / 'CMakeCache.txt').read_text()

    environment_project = root / 'environment-project'
    environment_project.mkdir()
    (environment_project / 'CMakeLists.txt').write_text(
        'cmake_minimum_required(VERSION 3.23)\n'
        'project(environment_generator LANGUAGES CXX)\n'
        'add_executable(app main.cpp)\n')
    (environment_project / 'main.cpp').write_text('int main(){return 0;}\n')
    execute(environment_project, dict(environment, CMAKE_GENERATOR=generator), 'build')
    (first_backend,) = contexts(environment_project)
    assert 'CMAKE_GENERATOR:INTERNAL=' + generator in (
        first_backend / 'CMakeCache.txt').read_text()
    other_generator = 'Ninja Multi-Config' if os.name == 'nt' else 'Ninja'
    execute(environment_project, dict(environment, CMAKE_GENERATOR=other_generator),
            'build')
    assert len(contexts(environment_project)) == 2

print('external CMake presets: shared build/run/test contexts and invalidation passed')
