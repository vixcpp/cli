"""Actual-command managed plugin regression. No production Registry or credentials."""
import argparse
import concurrent.futures
import hashlib
import json
import os
import re
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import tomllib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("cli", type=Path)
parser.add_argument("legacy_parent", nargs="?", type=Path)
parser.add_argument("legacy_fixture", nargs="?", type=Path)
parser.add_argument("--fixture", type=Path)
arguments = parser.parse_args()
if arguments.fixture is not None and arguments.legacy_fixture is not None:
    parser.error("select either the legacy fixture argument or --fixture")
activation_fixture = arguments.fixture if arguments.fixture is not None else arguments.legacy_fixture
cli = str(arguments.cli.resolve())
base = Path(tempfile.mkdtemp(prefix="managed-plugins-", dir=arguments.legacy_parent)).resolve()
env = dict(os.environ, HOME=str(base / "home"), XDG_DATA_HOME=str(base / "data"),
           XDG_CACHE_HOME=str(base / "cache"), XDG_STATE_HOME=str(base / "state"),
           XDG_CONFIG_HOME=str(base / "config"), LOCALAPPDATA=str(base / "data"),
           VIX_REGISTRY_CONFIG=str(base / "invalid-registry"), NO_COLOR="1",
           GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="Fixture", GIT_COMMITTER_NAME="Fixture",
           GIT_AUTHOR_EMAIL="fixture@example.invalid", GIT_COMMITTER_EMAIL="fixture@example.invalid")
(base / "invalid-registry").write_text("invalid registry configuration [")
(base / "home").mkdir()
log = open(base / "commands.log", "w")


def run(*args, status=0, **kw):
    start = time.perf_counter()
    result = subprocess.run([cli, *args], env=env, cwd=base, capture_output=True,
                            timeout=120, **kw)
    log.write(repr(args) + f" status={result.returncode} seconds={time.perf_counter()-start}\n")
    log.write(repr(result.stdout) + "\n" + repr(result.stderr) + "\n")
    log.flush()
    assert result.returncode == status, (args, result.returncode, result.stdout, result.stderr, base)
    return result


def git(repo, *args):
    return subprocess.check_output(["git", "-C", str(repo), *args], env=env).decode().strip()


def commit(repo):
    git(repo, "add", ".")
    git(repo, "commit", "-qm", "fixture")
    return git(repo, "rev-parse", "HEAD")


def library(name, value, dependency=None):
    repo = base / name
    (repo / "include").mkdir(parents=True)
    package = ""
    extra = ""
    if dependency:
        package = ('\n[[packages]]\nalias="dep"\nsource="git"\nrepository=' + json.dumps(dependency[0].as_uri()) +
                   '\nrevision={commit="' + dependency[1] + '"}\n')
        extra = '\n[[targets.package-uses]]\npackage="dep"\ntarget="api"\nvisibility="interface"\n'
    (repo / "include" / (name + ".hpp")).write_text(value)
    (repo / "vix.toml").write_text('format=1\n[project]\nname="' + name +
        '"\n[[targets]]\nname="core"\nkind="interface"\n[targets.includes]\ninterface=["include"]\n' + extra + package)
    (repo / "vix.package.toml").write_text('format=1\n[package]\nsource="git"\n[integration]\ntype="native-vix"\ninclude-roots=["include"]\n[[exports]]\nname="api"\nproject-target="core"\n' + package)
    (repo / "vix.plugin.toml").write_text('format=1\nname="unactivated"\ntarget="core"\n')
    git(repo, "init", "-qb", "main")
    return repo, commit(repo)


leaf = library("leaf", "#pragma once\ninline int leaf(){return 41;}\n")
mid = library("middle", "#pragma once\n#include <leaf.hpp>\ninline int middle(){return leaf()+1;}\n", leaf)
# Exercise a managed static library and its transitive interface dependency.
(mid[0] / "src").mkdir()
(mid[0] / "include/middle.hpp").write_text("#pragma once\nint middle();\n")
(mid[0] / "src/middle.cpp").write_text("#include <leaf.hpp>\nint middle(){return leaf()+1;}\n")
manifest = (mid[0] / "vix.toml").read_text().replace('kind="interface"', 'kind="static"\nsources=["src/middle.cpp"]')
manifest = manifest.replace('interface=["include"]', 'public=["include"]').replace('visibility="interface"', 'visibility="public"')
(mid[0] / "vix.toml").write_text(manifest)
mid = mid[0], commit(mid[0])
repo = base / "atlas-source"
(repo / "src").mkdir(parents=True)
(repo / "vix.plugin.toml").write_text('format=1\nname="atlas"\ntarget="atlas_cli"\n')
(repo / "vix.toml").write_text('format=1\n[project]\nname="atlas"\n[[targets]]\nname="atlas_cli"\nkind="executable"\nsources=["src/main.cpp"]\n[[targets.package-uses]]\npackage="dep"\ntarget="api"\nvisibility="private"\n[[packages]]\nalias="dep"\nsource="git"\nrepository=' + json.dumps(mid[0].as_uri()) + '\nrevision={commit="' + mid[1] + '"}\n')
source = r'''#include <middle.hpp>
#include <iostream>
#include <string>
#include <filesystem>
#include <cstdlib>
#include <thread>
#include <chrono>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif
int main(int argc, char **argv) {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY); _setmode(_fileno(stdout), _O_BINARY); _setmode(_fileno(stderr), _O_BINARY);
#endif
  std::string mode=argc>1?argv[1]:"";
#ifndef _WIN32
  if(mode=="tty") { std::cout<<isatty(0)<<isatty(1)<<"\n"<<std::flush; std::string line; std::getline(std::cin,line); std::cout<<line<<"\n"; return 0; }
#endif
  if(mode=="status") return std::stoi(argv[2]);
  if(mode=="wait") { std::cout<<"ready\n"<<std::flush; for(;;) std::this_thread::sleep_for(std::chrono::seconds(1)); }
  if(mode=="probe") {
    for(int i=2;i<argc;++i) std::cout<<std::string(argv[i]).size()<<":"<<argv[i]<<"\n";
    std::cout<<std::filesystem::current_path().string()<<"\n";
    std::cout<<(std::getenv("PLUGIN_VALUE")?std::getenv("PLUGIN_VALUE"):"")<<"\n";
    char c; while(std::cin.get(c))std::cout.put(c);
    std::cerr.write("err\0x",5); return 23;
  }
  if(mode=="--help") { std::cout<<"plugin help\n"; return 17; }
  std::cout<<"v1:"<<middle()<<"\n";
}
'''
(repo / "src/main.cpp").write_text(source)
git(repo, "init", "-qb", "main")
first = commit(repo)
run("plugin", "install", repo.as_uri())
assert run("atlas").stdout == b"v1:42\n"
run("unactivated", status=1)
managed = base / "data/vix/plugins"
record_path = managed / "records/atlas.toml"
record_bytes = record_path.read_bytes()
receipt = tomllib.loads(record_bytes.decode())
assert receipt["commit"] == first and receipt["selector"] == "--branch" and receipt["reference"] == "main"
assert len(tomllib.loads(receipt["dependency_lock"])["nodes"]) == 2
assert run("atlas", "--help", status=17).stdout == b"plugin help\n"
assert b"Installed plugin: atlas" in run("help", "atlas").stdout
run("atlas", "status", "37", status=37)
env["PLUGIN_VALUE"] = "literal value"
probe = run("--quiet", "atlas", "probe", "--verbose", "--", "a b", "", "$(touch SHOULD_NOT_EXIST)",
            input=b"hello\0world", status=23)
assert probe.stderr == b"err\0x" and probe.stdout.endswith(b"hello\0world") and b"0:\n" in probe.stdout
assert not (base / "SHOULD_NOT_EXIST").exists()
exe = managed / "generations" / receipt["generation"] / ("executable.exe" if os.name == "nt" else "executable")
backup = exe.with_name("saved-executable")
exe.rename(backup)
run("atlas", status=2)
assert b"Installed plugin" in run("help", "atlas").stdout
backup.rename(exe)
if os.name != "nt":
    backup.hardlink_to(exe)
    run("atlas", status=2)
    backup.unlink()
    exe.rename(backup)
    exe.symlink_to(backup.name)
    run("atlas", status=2)
    exe.unlink()
    backup.rename(exe)
original = exe.read_bytes()
exe.write_bytes(original + b"corrupt")
run("atlas", status=2)
assert b"atlas" in run("plugin", "list").stdout
assert b"Installed plugin" in run("help", "atlas").stdout
exe.write_bytes(original)
(repo / "src/main.cpp").write_text("broken C++")
commit(repo)
run("plugin", "update", "atlas", status=2)
assert record_path.read_bytes() == record_bytes and run("atlas").stdout == b"v1:42\n"
(repo / "src/main.cpp").write_text(source.replace("v1:", "v2:"))
second = commit(repo)
run("plugin", "update", "atlas")
assert run("atlas").stdout == b"v2:42\n"
assert not exe.exists(), "obsolete unleased generation was not retired"
git(repo, "tag", "-a", "release-name", "-m", "fixture")
run("plugin", "install", repo.as_uri(), "--tag", "release-name")
run("plugin", "install", repo.as_uri(), "--commit", first)
assert run("atlas").stdout == b"v1:42\n"
# Update remains pinned even though main advanced.
run("plugin", "update", "atlas")
assert run("atlas").stdout == b"v1:42\n"
receipt = tomllib.loads(record_path.read_text())
exe = managed / "generations" / receipt["generation"] / ("executable.exe" if os.name == "nt" else "executable")
process = subprocess.Popen([cli, "atlas", "wait"], env=env, cwd=base, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, start_new_session=(os.name != "nt"),
                           creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0)
assert process.stdout.readline() == b"ready\n"
run("plugin", "remove", "atlas")
assert exe.exists() and process.poll() is None
run("atlas", status=1)
if os.name != "nt":
    os.killpg(process.pid, signal.SIGINT)
else:
    process.send_signal(signal.CTRL_BREAK_EVENT)
process.communicate(timeout=10)
run("plugin", "list")
assert not exe.exists(), "retired generation still leased after process exit"

# Shell-free discovery never executes project-local or ambient PATH candidates.
(base / "vix-absent").write_text("must not execute")
env["PATH"] = str(base) + os.pathsep + env["PATH"]
run("absent", status=1)
# Concurrent callers share expected-state publication; both snapshots are taken
# before the final compiler invocation is released by the fixture barrier.
run("plugin", "install", repo.as_uri(), "--branch", "main")
if os.name != "nt":
    import pty
    import select
    master, slave = pty.openpty()
    terminal = subprocess.Popen([cli, "atlas", "tty"], env=env, cwd=base,
                                stdin=slave, stdout=slave, stderr=slave)
    os.close(slave)
    assert select.select([master], [], [], 10)[0]
    assert b"11" in os.read(master, 4096)
    os.write(master, b"interactive line\n")
    assert terminal.wait(timeout=10) == 0
    os.close(master)
    # Signal sent to Vix alone must retire its supervised child, not orphan it.
    direct_signal = subprocess.Popen([cli, "atlas", "wait"], env=env, cwd=base,
                                    stdout=subprocess.PIPE, start_new_session=True)
    assert direct_signal.stdout.readline() == b"ready\n"
    os.kill(direct_signal.pid, signal.SIGINT)
    assert direct_signal.wait(timeout=10) == 130

    if activation_fixture is not None:
        previous = record_path.read_bytes()
        subprocess.run([str(activation_fixture.resolve()), str(managed)], check=True)
        assert record_path.read_bytes() != previous
        assert b"Installed plugin" in run("help", "atlas").stdout
        assert record_path.read_bytes() == previous
        assert not (managed / "fixture-never-published").exists()

    # Deterministic competing builds: both take their activation snapshot before
    # compilation reaches the barrier. No timeout widening or production hooks.
    import shutil
    gate = base / "compile-gate"
    gate.mkdir()
    compiler = shutil.which("c++")
    wrapper = base / "cxx-wrapper"
    wrapper.write_text("#!" + sys.executable + "\n" +
        "import os,sys,time\nfrom pathlib import Path\n" +
        "gate=Path(" + repr(str(gate)) + ")\n" +
        "if '-c' in sys.argv and any(a.endswith('src/main.cpp') for a in sys.argv):\n" +
        " (gate/str(os.getpid())).write_text('ready')\n" +
        " end=time.monotonic()+45\n" +
        " while not (gate/'go').exists():\n" +
        "  if time.monotonic()>end: sys.exit(89)\n" +
        "  time.sleep(0.01)\n" +
        "os.execv(" + repr(compiler) + ", [" + repr(compiler) + "]+sys.argv[1:])\n")
    wrapper.chmod(0o700)
    contenders = []
    for count in (1, 2):
        contenders.append(subprocess.Popen([cli, "plugin", "update", "atlas"], env=dict(env, CXX=str(wrapper)),
                          cwd=base, stdout=subprocess.PIPE, stderr=subprocess.PIPE))
        deadline = time.monotonic() + 40
        while len(list(gate.iterdir())) < count and time.monotonic() < deadline:
            assert all(p.poll() is None for p in contenders), [p.communicate() for p in contenders if p.poll() is not None]
            time.sleep(0.01)
    assert len(list(gate.iterdir())) == 2, base
    (gate / "go").touch()
    results = [p.communicate(timeout=20) for p in contenders]
    assert sorted(p.returncode for p in contenders) == [0, 2], results
    assert any(b"changed concurrently" in err or b"catalog is busy" in err for _, err in results)
    assert run("atlas").stdout == b"v2:42\n"

    # Cancel a third build after its real compiler reaches the same barrier.
    (gate / "go").unlink()
    for marker in gate.iterdir(): marker.unlink()
    saved_activation = record_path.read_bytes()
    interrupted = subprocess.Popen([cli, "plugin", "update", "atlas"], env=dict(env, CXX=str(wrapper)),
                                   cwd=base, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   start_new_session=True)
    deadline = time.monotonic() + 40
    while not list(gate.iterdir()) and time.monotonic() < deadline:
        assert interrupted.poll() is None
        time.sleep(0.01)
    assert list(gate.iterdir()), base
    compiler_pid = int(next(gate.iterdir()).name)
    os.kill(interrupted.pid, signal.SIGINT)
    out, err = interrupted.communicate(timeout=10)
    assert interrupted.returncode == 2, (out, err)
    assert record_path.read_bytes() == saved_activation
    try:
        os.kill(compiler_pid, 0)
    except ProcessLookupError:
        pass
    else:
        raise AssertionError("interrupted compiler was not retired")
    assert run("atlas").stdout == b"v2:42\n"

    # An independently implemented executable reaches the identical internal
    # dispatch boundary. This fixture seeds a receipt, not a public import mode.
    import shutil
    independent_id = hashlib.sha256(b"independent-python-fixture").hexdigest()
    independent = managed / "generations" / independent_id
    independent.mkdir()
    shutil.copyfile(sys.executable, independent / "executable")
    (independent / "executable").chmod(0o700)
    (independent / ".lease").touch(mode=0o600)
    receipt_bytes = re.sub(r"(?m)^name = .*?$", 'name = "orbit"', record_path.read_text())
    prior = tomllib.loads(receipt_bytes)
    receipt_bytes = receipt_bytes.replace(prior["generation"], independent_id)
    receipt_bytes = receipt_bytes.replace(prior["executable_digest"], "sha256:" + hashlib.sha256((independent / "executable").read_bytes()).hexdigest())
    (managed / "records/orbit.toml").write_text(receipt_bytes)
    assert run("orbit", "-c", "import sys; print(sys.argv[1:]); sys.exit(41)", "a b", "", status=41).stdout == b"['a b', '']\n"
    run("plugin", "remove", "orbit")

# Advance a dependency branch between resolution and exact content acquisition.
# The installed binary must still use the single resolved graph, never re-resolve.
if os.name != "nt":
    real_git = shutil.which("git")
    old_middle = mid[1]
    (mid[0] / "src/middle.cpp").write_text("#include <leaf.hpp>\nint middle(){return leaf()+43;}\n")
    new_middle = commit(mid[0])
    git(mid[0], "update-ref", "refs/heads/main", old_middle)
    manifest = (repo / "vix.toml").read_text().replace('revision={commit="' + old_middle + '"}', 'revision={branch="main"}')
    (repo / "vix.toml").write_text(manifest)
    commit(repo)
    shim_dir = base / "git-shim"
    shim_dir.mkdir()
    advanced = base / "advanced"
    git_log = base / "git-calls.jsonl"
    shim = shim_dir / "git"
    shim.write_text("#!" + sys.executable + "\n" +
        "import os,sys,json,subprocess\nfrom pathlib import Path\n" +
        "with open(" + repr(str(git_log)) + ", 'a') as f: f.write(json.dumps(sys.argv[1:])+'\\n')\n" +
        "if 'fetch' in sys.argv and " + repr(mid[0].as_uri()) + " in sys.argv and " + repr(old_middle) + " in sys.argv:\n" +
        " subprocess.run([" + repr(real_git) + ",' -C'.strip()," + repr(str(mid[0])) + ",'update-ref','refs/heads/main'," + repr(new_middle) + "], check=True)\n" +
        " Path(" + repr(str(advanced)) + ").write_text('advanced')\n" +
        "os.execv(" + repr(real_git) + ", [" + repr(real_git) + "]+sys.argv[1:])\n")
    shim.chmod(0o700)
    old_path = env["PATH"]
    old_cache = env["XDG_CACHE_HOME"]
    env["PATH"] = str(shim_dir) + os.pathsep + old_path
    env["XDG_CACHE_HOME"] = str(base / "fresh-moving-cache")
    run("plugin", "install", repo.as_uri(), "--branch", "main")
    env["PATH"] = old_path
    env["XDG_CACHE_HOME"] = old_cache
    assert advanced.exists(), "fixture did not advance the dependency during acquisition"
    assert run("atlas").stdout == b"v2:42\n"
    locked = tomllib.loads(tomllib.loads(record_path.read_text())["dependency_lock"])
    assert old_middle in [node["commit"] for node in locked["nodes"]]
    calls = [json.loads(line) for line in git_log.read_text().splitlines()]
    assert sum(mid[0].as_uri() in call and "+refs/heads/main:refs/vix-metadata/heads/main" in call for call in calls) == 1
    run("plugin", "update", "atlas")
    assert run("atlas").stdout == b"v2:84\n"

# Unobserved link flags, an actual non-system dynamic dependency, and a
# declared shared target must fail before activation, preserving the record.
if os.name == "posix" and sys.platform.startswith("linux"):
    saved_record = record_path.read_bytes()
    selected_commit = tomllib.loads(saved_record.decode())["commit"]
    custom_library = base / "libplugin_fixture.so"
    subprocess.run(["c++", "-shared", "-fPIC", "-x", "c++", "-", "-o", str(custom_library)],
                   input=b'int plugin_fixture(){return 1;}\n', check=True)
    env["LDFLAGS"] = "-L" + str(base) + " -Wl,-rpath," + str(base) + " -Wl,--no-as-needed -lplugin_fixture"
    rejected = run("plugin", "install", repo.as_uri(), "--commit", selected_commit, status=2)
    env.pop("LDFLAGS")
    assert b"LDFLAGS: unsupported or untracked native link option" in rejected.stderr
    assert record_path.read_bytes() == saved_record

    # A compiler can supply its own runtime (for example through its specs).
    # Inspect the produced executable independently of raw-option validation.
    real_compiler = shutil.which("c++")
    assert real_compiler
    runtime_compiler = base / "runtime-compiler"
    runtime_compiler.write_text("#!" + sys.executable + "\n" +
        "import os,sys\nargs=sys.argv[1:]\n" +
        "if '-o' in args and '-c' not in args:\n" +
        " args += " + repr(["-L" + str(base), "-Wl,-rpath," + str(base), "-Wl,--no-as-needed", "-lplugin_fixture"]) + "\n" +
        "os.execv(" + repr(real_compiler) + ",[" + repr(real_compiler) + "]+args)\n")
    runtime_compiler.chmod(0o700)
    previous_compiler = env.get("CXX")
    env["CXX"] = str(runtime_compiler)
    try:
        rejected = run("plugin", "install", repo.as_uri(), "--commit", selected_commit, status=2)
    finally:
        if previous_compiler is None:
            env.pop("CXX")
        else:
            env["CXX"] = previous_compiler
    assert b"non-system shared library" in rejected.stderr, rejected.stderr
    assert record_path.read_bytes() == saved_record

saved_manifest = (repo / "vix.toml").read_text()
(repo / "vix.toml").write_text(saved_manifest + '\n[[targets]]\nname="unmanaged"\nkind="shared"\nsources=["src/main.cpp"]\n')
commit(repo)
rejected = run("plugin", "install", repo.as_uri(), status=2)
assert b"shared-library runtime deployment" in rejected.stderr
(repo / "vix.toml").write_text(saved_manifest)
commit(repo)

# Wrong metadata cannot create built-in activation; credentials never enter output.
(repo / "vix.plugin.toml").write_text('format=1\nname="build"\ntarget="atlas_cli"\n')
commit(repo)
run("plugin", "install", repo.as_uri(), status=2)
secret = "fixture-secret-never-print"
result = run("plugin", "install", "https://user:" + secret + "@example.invalid/a", status=2)
assert secret.encode() not in result.stdout + result.stderr
run("plugin", "install", repo.as_uri(), "--branch", "main", "--tag", "release-name", status=2)
# Lack of a user data directory must not replace ordinary unknown-command errors.
no_home = dict(env)
for key in ("HOME", "XDG_DATA_HOME", "LOCALAPPDATA"):
    no_home.pop(key, None)
unknown = subprocess.run([cli, "unknown-plugin-fixture"], env=no_home, cwd=base,
                         capture_output=True, timeout=10)
assert unknown.returncode == 1 and b'error[A0000]: unrecognized subcommand "unknown-plugin-fixture"' in unknown.stderr, unknown.stderr
print("Managed plugin command regression PASS; artifacts:", base)
