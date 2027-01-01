# Current CLI capability coverage

These rows describe supported current-Vix execution surfaces. `REGISTERED`
means a test is wired into the native manifest, not that it passed during static review.
Historical script/container/URI execution and managed SDK profiles are not
current CLI capabilities.

| Capability | Current contract | Test | Status |
| --- | --- | --- | --- |
| `standalone-cpp` | Explicit `.cpp` input to build/run | `cli::run-core-contract` | REGISTERED |
| `external-cmake` | ProjectDiscovery + File API target artifact | `cli::external-cmake-build-state` | REGISTERED |
| `native-project` | `vix.toml` authority and context-local build | `cli::native-run-fast-path-compatibility` | REGISTERED |
| `target-artifact` | Run executes discovered artifact, not guessed path | `cli::build-execution-paths-contract` | REGISTERED |
| `runtime-arguments` | `--` tail is forwarded to program | `cli::run-core-contract` | REGISTERED |
| `test-filter` | Case-sensitive literal substring | `cli::tests-command-contract` | REGISTERED |
| `ctest-escape-hatch` | Terminal external-CMake forwarding | `cli::tests-command-contract` | REGISTERED |
| `offline-install` | Exact locked local content only | `cli::install-reconciliation-contract` | REGISTERED |
| `native-dev-lifecycle` | Watch/rebuild/restart on supported POSIX hosts | `cli::native-dev-lifecycle` | REGISTERED |
| `distribution-upgrade` | UpgradeRuntime boundary | `cli::distribution-runtime-tests` | REGISTERED |
