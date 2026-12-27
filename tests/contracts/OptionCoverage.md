# Public command option inventory

This inventory mirrors the long options printed by the canonical command help.
`PublicOptionCoverageTest.sh` requires every visible option to have an entry;
it does not claim runtime test results. Retired historical options are not
listed as supported syntax.

| Command | Visible option |
| ------- | -------------- |
| run | `--dir` |
| run | `--release` |
| run | `--preset` |
| run | `--cwd` |
| run | `--env` |
| run | `--cmake` |
| run | `--compiler` |
| run | `--linker` |
| run | `--san` |
| run | `--asan` |
| run | `--ubsan` |
| run | `--tsan` |
| run | `--diagnostics=off` |
| run | `--verbose` |
| run | `--quiet` |
| run | `--help` |
| build | `--dir` |
| build | `--jobs` |
| build | `--clean` |
| build | `--platform` |
| build | `--out` |
| build | `--release` |
| build | `--preset` |
| build | `--verbose` |
| build | `--quiet` |
| build | `--cmake` |
| build | `--compiler` |
| build | `--linker` |
| build | `--linker-mode` |
| build | `--san` |
| build | `--asan` |
| build | `--ubsan` |
| build | `--tsan` |
| build | `--help` |
| dev | `--dir` |
| dev | `--release` |
| dev | `--cwd` |
| dev | `--env` |
| dev | `--verbose` |
| dev | `--quiet` |
| dev | `--cmake` |
| dev | `--san` |
| dev | `--asan` |
| dev | `--ubsan` |
| dev | `--tsan` |
| dev | `--diagnostics=off` |
| test | `--dir` |
| test | `--release` |
| test | `--preset` |
| test | `--list` |
| test | `--watch` |
| test | `--fail-fast` |
| test | `--verbose` |
| test | `--quiet` |
| test | `--san` |
| test | `--asan` |
| test | `--ubsan` |
| test | `--tsan` |
| test | `--diagnostics=off` |
| test | `--ctest` |
| test | `--help` |

| dev | `--help` | PublicOptionCoverageTest.sh invokes dev --help; help text excludes program-tail examples from option enumeration. |
