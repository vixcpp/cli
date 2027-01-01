# Current Vix command coverage

`REGISTERED` means an executable contract is registered in the native manifest; it does not
claim that the test passed in a particular build. `HELP_ONLY` means the command
has dispatch/help coverage but no dedicated operational contract yet. The
command gate also invokes `vix help <command>` for every canonical command.

| Command | Help | Dispatcher | Implementation | Aliases | Coverage | Contract |
| --- | --- | --- | --- | --- | --- | --- |
| `new` | main | yes | NewCommand | — | REGISTERED | cli::native-new-project-tests |
| `init` | main | yes | InitCommand | — | REGISTERED | cli::native-new-project-tests |
| `build` | main | yes | BuildCommand | — | REGISTERED | cli::build-core-contract |
| `run` | main | yes | RunCommand | — | REGISTERED | cli::run-core-contract |
| `dev` | main | yes | DevCommand | — | REGISTERED | cli::dev-command-forwarding-tests |
| `fmt` | main | yes | FmtCommand | — | REGISTERED | cli::format-command-workflow |
| `test` | main | yes | TestsCommand | — | REGISTERED | cli::tests-command-contract |
| `add` | main | yes | AddCommand | — | REGISTERED | cli::mutation-command-contracts |
| `remove` | main | yes | RemoveCommand | — | REGISTERED | cli::mutation-command-contracts |
| `update` | main | yes | UpdateCommand | — | REGISTERED | cli::mutation-command-contracts |
| `install` | main | yes | InstallCommand | — | REGISTERED | cli::install-reconciliation-contract |
| `publish` | main | yes | PublishCommand | — | REGISTERED | cli::native-package-publication-tests |
| `plugin` | main | yes | Managed plugins | — | REGISTERED | cli::managed-plugins-workflow |
| `upgrade` | main | yes | UpgradeCommand | — | REGISTERED | cli::distribution-runtime-tests |

`help` and `version` are CLI infrastructure routes, not public commands. No
other dispatcher route is part of this checkpoint. The historical `repl`
implementation is excluded from the Vix 3.0 public command surface and is not
part of this command-coverage manifest.

The mutation CLI contract currently exercises failure boundaries; successful
dependency mutation is covered by the native package command/runtime tests.
Publication is covered at the package runtime layer, not with a live remote
publication smoke. Remote publication remains an explicit human/release check.
