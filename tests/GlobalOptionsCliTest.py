#!/usr/bin/env python3
"""Built-in global placement must not consume program arguments."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    cli = parser.parse_args().cli
    with tempfile.TemporaryDirectory(prefix="vix-global-options-") as temp:
        root = Path(temp)
        env = dict(os.environ, NO_COLOR="1")

        def run(*args):
            return subprocess.run([str(cli), *args], cwd=root, env=env,
                                  capture_output=True, text=True, timeout=30)

        for args in (("--verbose", "publish"), ("publish", "--verbose"),
                     ("publish", "--quiet"), ("publish", "-q")):
            result = run(*args)
            assert result.returncode == 1, (args, result.stdout, result.stderr)
            assert "vix.package.toml" in result.stderr, (args, result.stderr)
            assert "usage: vix publish" not in result.stderr

        (root / "main.cpp").write_text(
            '#include <cstdio>\nint main(int argc,char** argv){'
            'for(int i=1;i<argc;++i) std::printf("ARG:%s\\n",argv[i]);}\n')
        forwarded = run("run", "main.cpp", "--", "--verbose", "-q")
        assert forwarded.returncode == 0, forwarded.stderr
        assert "ARG:--verbose\nARG:-q\n" in forwarded.stdout, forwarded.stdout
        assert "\x1b" not in forwarded.stdout + forwarded.stderr

        created = run("new", "app")
        assert created.returncode == 0, created.stderr

        def project_run(*args):
            return subprocess.run([str(cli), *args], cwd=root / "app", env=env,
                                  capture_output=True, text=True, timeout=30)

        cold = project_run("--verbose", "build")
        assert cold.returncode == 0 and "Compiling app" in cold.stdout, (cold.stdout, cold.stderr)
        warm_prefix = project_run("--verbose", "build")
        warm_suffix = project_run("build", "--verbose")
        assert warm_prefix.returncode == warm_suffix.returncode == 0
        assert warm_prefix.stdout == warm_suffix.stdout and "Up to date" in warm_prefix.stdout
        quiet_prefix = project_run("--quiet", "build")
        quiet_suffix = project_run("build", "--quiet")
        quiet_short = project_run("build", "-q")
        assert all(result.returncode == 0 and not result.stdout and not result.stderr
                   for result in (quiet_prefix, quiet_suffix, quiet_short))


if __name__ == "__main__":
    main()
