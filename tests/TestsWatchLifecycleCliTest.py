import pathlib, subprocess, time, signal, sys, tempfile

workspace = tempfile.TemporaryDirectory(prefix="vix-tests-watch-")
r = pathlib.Path(workspace.name)
p = r / "project"
p.mkdir()
exe = pathlib.Path(sys.argv[1]).resolve()
manifest = 'format = 1\n[project]\nname = "tests"\n[[targets]]\nname = "app"\nkind = "executable"\nsources = ["main.cpp"]\n[[tests]]\nname = "literal.a"\ntarget = "app"\n'
(p / "vix.toml").write_text(manifest)
(p / "main.cpp").write_text("int main(){return 0;}\n")
rows = []
out = r / "watch.stdout"
err = r / "watch.stderr"
f = out.open("w")
g = err.open("w")
child = subprocess.Popen(
    [str(exe), "test", "--dir", str(p), "--watch", "--diagnostics=off"],
    stdout=f,
    stderr=g,
)


def wait(pred):
    t = time.monotonic()
    while time.monotonic() - t < 20:
        assert child.poll() is None
        if pred():
            return
        time.sleep(0.05)
    raise AssertionError((out.read_text(), err.read_text()))


try:
    wait(lambda: "100% tests passed" in out.read_text())
    before = out.read_text().count("100% tests passed")
    (p / "vix.toml").write_text(manifest.replace("literal.a", "renamed.a"))
    wait(lambda: "renamed.a" in out.read_text())
    (p / "main.cpp").write_text("#error controlled_failure\n")
    wait(lambda: "controlled_failure" in err.read_text())
    (p / "main.cpp").write_text("int main(){return 0;}\n")
    wait(lambda: out.read_text().count("100% tests passed") > before + 1)
    text = out.read_bytes()
    (p / ".vix/generated.hpp").write_text("noise")
    time.sleep(0.7)
    assert out.read_bytes() == text
    child.send_signal(signal.SIGINT)
    status = child.wait(timeout=5)
    rows.append(
        dict(
            watch_status=status,
            manifest_change=True,
            recovery=True,
            generated_ignored=True,
        )
    )
finally:
    if child.poll() is None:
        child.terminate()
        child.wait(timeout=5)
    f.close()
    g.close()

# Cancel the CLI alone, not its shell's entire process group. A stopped CTest
# must not leave the test executable running with inherited output descriptors.
ready = p / "ready"
retired = p / "retired"
(p / "main.cpp").write_text(
    "#include <csignal>\n#include <fcntl.h>\n#include <unistd.h>\n"
    'int fd;\nint main(){fd=open("' + str(retired) + '",O_WRONLY|O_CREAT|O_TRUNC,0600);'
    "std::signal(SIGTERM,[](int){const char b=1;(void)write(fd,&b,1);_exit(0);});"
    'int r=open("' + str(ready) + '",O_WRONLY|O_CREAT,0600);close(r);'
    "for(;;)pause();}\n"
)
f = (r / "cancel.stdout").open("w")
g = (r / "cancel.stderr").open("w")
child = subprocess.Popen(
    [str(exe), "test", "--dir", str(p), "--diagnostics=off"], stdout=f, stderr=g
)
try:
    wait(lambda: ready.exists())
    child.send_signal(signal.SIGINT)
    assert child.wait(timeout=5) != 0, "interruption must not become success"
    assert retired.exists() and retired.stat().st_size == 1, "test child did not retire"
finally:
    if child.poll() is None:
        child.terminate()
        child.wait(timeout=5)
    f.close()
    g.close()
