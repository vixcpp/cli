# Vix.cpp CLI

The Vix command-line interface creates, builds, runs, tests, and manages dependencies for native C++ projects.

## Quick start

```sh
vix new hello
cd hello
vix build
vix run
```

For an existing C++ project, initialize Vix in its current directory:

```sh
vix init
```

`init` preserves existing files and creates a neutral manifest with a commented
target example and a documentation link. Declare the targets and their source
files explicitly before building; Vix does not infer them from the directory.
For an occupied destination, use `init` inside that directory rather than `new`.

```sh
vix build
vix run
```

## Commands

The Vix 3 command surface is intentionally small:

| Command | Purpose |
| --- | --- |
| `vix new <path>` | Create a minimal native Vix project. |
| `vix init` | Initialize the current directory as a Vix project. |
| `vix build [target-or-source.cpp]` | Build the project, target, or one C++ source file. |
| `vix run [target-or-source.cpp]` | Build and run a project target or one C++ source file. |
| `vix dev` | Run the project while watching for changes. |
| `vix test` | Run registered project tests. |
| `vix add <publisher>/<package>` | Add a Registry dependency. |
| `vix remove <publisher>/<package>` | Remove a root dependency. |
| `vix update` | Update dependencies and the lockfile. |
| `vix install` | Materialize dependencies already recorded in `vix.lock`. |
| `vix publish` | Submit the current package to its configured Registry. |
| `vix upgrade` | Experimentally upgrade a managed Vix installation. |

Use `vix help <command>` for command-specific usage, or `vix --help` for the command list. Global options are `--help`, `--version`, `--verbose`, and `--quiet`.

Standalone GNU-compatible builds record compiler-observed dependencies,
including system headers, and validate their contents before reusing an
executable. Dependency paths preserve symbolic-link lookup semantics. Missing
or unreadable headers invalidate reuse, including previously empty headers.
Direct-script cache format 8 requires a first rebuild of older cached scripts;
existing cache contents are not deleted.
On GNU-compatible POSIX toolchains, standalone cache identities also use
Engine's observed compiler predefines. Script wrappers are freshly observed;
ordinary compiler probe records are reused when their validated context matches.
Probe metadata stays in the script cache and does not create build files beside
the source. This observation does not establish a hermetic closure of arbitrary
files or services used by a wrapper.

## Native manifests

Package mutations retain existing manifest comments while applying canonical
formatting. Inline comments may move before their field; comments belonging to
removed fields remain at the end. Commented examples remain comments.

Project discovery rejects a directory containing both `vix.toml` and
`CMakeLists.txt` unless the build authority is selected explicitly:

```sh
vix build app --backend native
vix run app --backend native
vix test --backend native
vix build app --backend cmake
```

`build`, `run`, `test` and `dev` accept `--backend native|cmake` and
`--backend=native|cmake`. The requested description must exist in the nearest
project; selection never skips an incompatible child project to find an
ancestor. Identical repeated choices are accepted, conflicting choices fail.
This option selects project authority and does not apply to standalone sources
or executables. Native builds use Engine; external CMake projects retain their
own configuration, source selection and toolchain authority.

Existing `vix.toml` format-1 projects retain their C++ declaration contract.
Format 2 adds C99, C11 and C17 and mixed C/C++ targets in the Linux GCC/Clang
native Engine backend. Set `c-standard` in `[project]` or `[[targets]]`; its
default is `"c17"`. A `.c` source selects C, and other sources select C++.
An optional target `language = "c"` or `language = "c++"` overrides inference.
C and C++ standard selections remain independent.

`CC` selects the C compiler and `CXX` the C++ compiler. A pure-C selected target
closure does not require a C++ compiler. C++ object or library inputs select
the C++ linker driver. C compilations omit C++-only warning options. Nonempty
`CFLAGS` fail explicitly until their effects can be represented by native
manifest policy. Unknown versions, fields, types and language values are
rejected. Format 2 cannot use the legacy native-to-CMake bridge; external
CMake projects keep their own existing configuration contract.

Native `vix build` accepts `-p/--platform <triple>` as an assertion about
preconfigured GNU-compatible drivers. Linux final artifacts use GCC/Clang.
Set `CC`, `CXX` and `AR` explicitly;
Vix does not install or silently substitute a cross compiler. Each selected
language driver must report the exact requested triple. For example:

```sh
CC=aarch64-linux-gnu-gcc CXX=aarch64-linux-gnu-g++ AR=aarch64-linux-gnu-ar \
  vix build app -p aarch64-linux-gnu -e object
```

Standalone cross builds require explicit `-p/--platform` and `-e/--emit`.
The legacy standalone path rejects an observed compiler OS/architecture that
differs from the host before compilation or cache reuse; host SDK libraries
cannot supply its target dependencies. Target artifacts are never automatically
executed. Workspace source conditions use target facts;
generators declared as host tools use a separate host context (`HOST_CXX`,
`HOST_CC`, `HOST_AR`). `build --sysroot PATH` forwards a structured GNU-compatible
SDK selection to Engine; relative paths belong to the caller's working directory.
Standalone sysroot use requires `--emit`. Engine rejects missing roots and
compilers that ignore the override. Target roots are not inherited by host tools.
Cross-target Vix SDK usage and non-Android shared imports still require further
backend support.
External CMake projects retain their own toolchain configuration; use their
toolchain or `-m -DCMAKE_SYSROOT=PATH` rather than native `--sysroot`.

WASI core-module targets can publish `.wasm` artifacts using an installed,
compatible driver/linker and explicit target configuration. The native graph
supports C/C++ static dependencies, profiles, warm reuse, link maps and standalone
emission. `-l -nostdlib` (or inherited `LDFLAGS`) explicitly suppresses the driver's
default libraries; the sources and declared dependencies must then supply the
entry point and every required symbol. This is not an SDK or runtime substitute.
For example, preconfigured `wasm32-wasi-clang`/`wasm32-wasi-clang++` drivers can use:

```sh
vix build app -p wasm32-unknown-wasi -l -nostdlib -fuse-ld=/path/to/wasm-ld -e artifact,link-map
```

No WASI program runs automatically. Shared libraries, unqualified thread or
exception runtimes, and Preview2 components remain explicitly unsupported by this
core-module backend; emitting an object or core module does not qualify them.

Non-Linux triples support `preprocessed`, `assembly`, `object` and `dependencies`
emission with GNU-compatible drivers. macOS, Android and WASI static targets
also support archive publication (`artifact` and `all`). Explicit `AR` wins;
otherwise these archives require `llvm-ar` beside the configured compiler or on
its selected `PATH`.
Linux-hosted Clang tests cover COFF, Mach-O, Android ELF and WebAssembly outputs.
The compiler must already select the declared target (for example through its
configured target-prefixed executable name). Standard-library identity is
left unknown for compiler-only operations. A coherent Android SDK locator can
be observed without claiming final-link support. Vix does not provision SDKs.
An installed Android NDK-compatible Clang driver can also produce executable and
shared ELF artifacts, with observed target headers, CRT and runtime library inputs.
Native Registry dependencies are rebuilt in that target context. For example:

```sh
CC=aarch64-linux-android21-clang CXX=aarch64-linux-android21-clang++ \
  vix build app -p aarch64-unknown-linux-android21
```

The selected driver must report that exact triple. A host Vix SDK is never a
fallback for an Android target; runtime deployment and target execution are not
performed by this build operation. Android shared imports use explicit runtime
loader names and transitive imported providers; `libc++_shared.so` is not an OS
library. Competing providers with the target driver's SONAME require identical
contents. Runtime deployment, including loader search behavior on the selected
Android API level, remains the caller's responsibility.
Android IPO/LTO uses the observed NDK backend and archiver through the common
native graph, including locked package consumers. Bitcode archives alone do not
establish their final machine ABI; linked ELF artifacts retain target validation.
macOS executable/shared-library links, WASI shared libraries/components,
Windows final artifacts, cross-target sanitizers and non-Android cross IPO still
require backend support. Android link maps come from the actual successful link
operation. Cross disassembly uses compatible `llvm-objdump` for
objects, archives, static imports and supported Linux cross-linked artifacts.
These cross builds do not qualify native MSVC, Apple Clang, Android or WASI execution.

Format 2 also supports flat local workspaces through `[[workspace.members]]`
with `name` and relative `path`, and cross-member `[[targets.local-uses]]` with
`member`, `target` and `visibility`. Each member owns its manifest and standards.
Use `member::target` with build or run; an unselected build includes all compiled
members. Registered member tests appear as `member::test-name` and run from
that member's directory. `vix test --list` reads registration without probing
compilers or acquiring packages. Selected tests are built together by the common
native graph. Manifests are revalidated before artifact publication.

Native tests accept the build options `-p/--platform <triple>` and
`--sysroot <path>`. SDK paths are relative to the invocation directory, including
when a workspace member owns the test. The selected compiler must report the
requested target. Test `when` conditions use that explicit target platform;
without a cross target they use the host. Compile-pass and compile-fail checks
observe compiler results without executing foreign objects. Run registrations for an explicit foreign target require a
declared host runner or a host command with artifact arguments; Vix does not
execute target binaries directly or add target libraries to the host loader
environment. Automatic sanitizer instrumentation is disabled for those runners;
explicit unsupported instrumentation is rejected. Use `--platform native` for
direct host tests. Host-only commands reject target/SDK selections they cannot
consume. External CMake projects retain their own toolchain and runner authority.

The current workspace loader supports local, package-free members contained
physically in the root. It rejects nested workspaces, unresolved package uses,
cycles and unknown references. Non-workspace package projects retain their
existing acquisition and lock policy. Workspace target and test names cannot
contain `::`.

Maintainer qualification copies can select existing member features with the
private `cli::qualification-config` target. Its `vix-qualification-config`
executable prints a manifest using the common parser, validation and serializer:
`vix-qualification-config WORKSPACE network=wasi-tests files=wasi-tests`.
Bindings replace only the named members' feature selections; `member=` disables
them, and `.=` selects root features. Write that output only to an isolated
qualification copy. This tool does not modify sources, build, acquire packages
or install a toolchain, and is not part of the installed CLI command set.

## Packages

Add a package by its publisher and package name, then install the resolved lockfile:

```sh
vix add softadastra/json
vix install
```

`vix install` installs the exact dependency set in `vix.lock`; it does not search for or update packages. Use `vix update` when you want to resolve newer compatible versions.

Package content, trusted metadata state and Registry configuration preserve the
existing `XDG_CACHE_HOME`, `XDG_STATE_HOME`, `XDG_CONFIG_HOME` and `HOME` layouts.
When these are absent on Windows, content uses `LOCALAPPDATA/vix/package-content`,
state uses `LOCALAPPDATA/vix/state/metadata`, and configuration uses
`APPDATA/vix/registries.toml`. Native user-profile paths provide the fallback when
the application-data variables are absent. Path lookup preserves the operating
system's native encoding; it does not create storage in the current project when
no user location can be determined.

## Distribution ownership

Native SDK metadata format 3 references an ordinary imported/interface
`vix.toml` project and binds its document and library content with SHA-256.
Engine applies its normal dependency visibility, ordered linkage and runtime
publication rules. Native targets and standalone C++ files can consume this
format without invoking CMake. Existing format-2 SDK metadata remains readable.
These provider metadata formats describe SDK contents; they do not authenticate
an installation or certify binary compatibility by themselves.

Native SDK preparation preserves retained compiler ABI/runtime settings rather
than assuming the compiler probe's defaults. A compiled closure with conflicting
or unknown libstdc++ ABI settings is rejected. Consumers still require a
compatible observed toolchain; source-level macro behavior and universal C++ ABI
compatibility are not certified by this metadata.

Native SDK preparation derives optional CMake compatibility targets from the
same verified native graph and explicit file inventory. The versioned assembly
API includes those files in its immutable publication transaction, without
executing CMake. External consumers retain the canonical SDK target names and
use `find_package(Vix CONFIG REQUIRED)`. The generated package checks inventory
content, target platform and requested components. MSVC consumers must select
the SDK's compatible CRT; opaque CRT expressions are rejected. Numeric version
requests cannot select an unpublished prerelease candidate.
System provider headers retain a separate SDK include root. Ordinary SDK headers
keep their declared warning classification in both native and CMake consumers.

Maintainers can prepare that SDK with the existing release utility:
`vix-release-tool --sdk-spec sdk-preparation.toml`. This unsigned operation
uses Engine directly and does not read release signing credentials. Run this
source-executing operation in an environment without those credentials. The strict
format-1 preparation specification requires `project-root`, `state-directory`,
`output-prefix`, `target`, `profile` (`debug` or `release`), `version`, an exact
lowercase source `revision`, and a `[components]` table mapping official SDK
component names to native workspace target names. Optional fields are `compiler`,
`c-compiler`, `sysroot`, `target-triple`, and positive integer `jobs` (default 2).
Paths and explicit relative compiler locators are relative to the specification;
bare compiler names use Engine's normal tool lookup. The output parent must
already exist outside the source workspace. Preparation executes an explicit
native build, retains its input evidence, and publishes the versioned SDK through
the existing immutable transaction. It neither authenticates the source revision
assertion nor supplies missing dependencies, licenses, release signatures or a
complete user distribution; those remain release preparation responsibilities.
The resulting `share/vix/native-sdk-build.json` records the finite payload file
inventory with sizes and SHA-256 identities. It excludes its own digest; the
outer authenticated release inventory covers that provenance file as well.
Within the complete source workspace, `scripts/build_complete_host.py` consumes
that inventory for format-3 SDKs, including the native compatibility metadata;
it does not discover their libraries through CMake exports. Current distribution
preparation rejects legacy SDK producers and the obsolete `--sdk-build` argument.
Existing format-2 SDK consumption remains separate. Source preparation,
signing and final distribution qualification remain separate operations.

The complete native distribution format contains the CLI, its matching native SDK, and the bundled target SDKs. Extract such an archive to a directory you control and run `bin/vix` (or `bin/vix.exe` on Windows) directly. A managed installation receipt, automatic PATH change, and a second Vix component download are not required. A compatible C++ compiler and the platform development tools remain external prerequisites. Target SDKs are isolated under `target-sdks/<target>`; cross-compilation must select that target prefix explicitly instead of the native prefix. Consult the official Downloads catalog for the archives that have actually been published; the initial 3.0.0 publication predates this complete format.

`vix upgrade` is experimental and applies only to an installation that Vix itself manages. It does not adopt a manually extracted archive. Update such an archive by replacing it through your chosen installation method; use the owning package manager for externally managed installations. Unsupported managed-upgrade environments return an error before changing the active distribution.

Development Run, Dev and Test enable supported sanitizers automatically on Linux and macOS. Automatic sanitizers remain off for MSVC. Explicit native MSVC AddressSanitizer requests require a supported compiler, architecture and observed runtime configuration. Every explicit request is checked against the selected backend's capabilities; unsupported combinations fail before compilation. External CMake projects retain their own instrumentation configuration.

For Vix-owned GCC and Clang builds, Debug defaults to `-O0 -g` and Release defaults to `-O3 -DNDEBUG`. Debug ThreadSanitizer uses `-O1`; an explicit sanitizer in Release keeps Release optimization and adds debug information for symbolization. Supported explicit compiler options can override profile defaults. External CMake projects retain their own compiler flags, sanitizer settings, and linker selection. For external CMake builds, Vix uses the compiler's default linker unless `vix build --linker-mode=mold` or `--linker-mode=lld` explicitly selects one. The `--linker` argument group remains available for raw linker arguments in single-source builds.

External CMake projects can keep their configuration in `CMakePresets.json` or `CMakeUserPresets.json`. `vix build`, `vix run`, and `vix test` use the project's `Debug` configure preset by default when present; `--release` selects `Release`. Use `--preset <name>` with any of these commands to select another configure preset. Vix keeps its backend directory separate from the preset's `binaryDir`, while preserving the preset's generator, toolchain, environment, and cache variables. Explicit `--cmake` arguments on build and run can override compatible preset cache values; CMake retains authority over its `toolchainFile` field. Projects without matching presets retain the existing Vix configuration defaults.

For external CMake builds, `--platform` is also a target assertion: Vix checks
CMake's configured C/C++ toolchains and inspects the produced machine artifacts.
A project preset, explicit toolchain/compiler setting or `CC`/`CXX` selection
retains authority; an NDK project does not require unrelated triplet GNU tools.
Without such a selection the existing generated GNU cross-toolchain remains the
fallback. Configuration-input metadata is labeled separately from the actual
compiler facts in CMake's `toolchains-v1` reply under the selected backend.
Unavailable target facts and demonstrated target contradictions fail explicitly.
Only conventional vendor spelling differences are normalized; architecture,
Android API, ABI and WASI environment differences remain significant. These
checks do not establish complete ABI compatibility or execution on the target.

```sh
vix build --platform aarch64-none-linux-android21 \
  -m -DCMAKE_TOOLCHAIN_FILE=/path/to/ndk/build/cmake/android.toolchain.cmake \
     -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-21
```

Standalone run-cache identities include the selected compiler's bytes, even when
its size and modification time are unchanged. GNU-compatible driver queries also
identify the actual selected linker. Tool observations are checked before reuse
and after compilation; a tool changed during preparation or compilation cannot
publish or run that candidate. Returning to previously verified compiler content
can reuse its compatible cache entry. Failed compilations remain retryable.
Metadata queries use empty input, bounded capture and cancellation without
forwarding their output to the terminal. This does not certify a complete SDK or
all runtime dependencies of the compiler.

`vix test --ctest` forwards subsequent CTest options to the external test runner. Vix diagnostic mode options, including `--diagnostics=off`, cannot be combined with terminal `--ctest`; configure instrumentation through the external CMake project instead.

Vix-owned GCC and Clang compilations enable `-Wall -Wextra -Wno-unused-parameter -Woverloaded-virtual -Wformat-security -Wimplicit-fallthrough` by default. Vix-owned MSVC targets use `/W4` while leaving unused-parameter warning C4100 optional. Warnings remain non-fatal. For a single source file, pass compiler options after the defaults: `vix build main.cpp -c=-Wconversion` opts into stricter conversion checks, `-c=-Wno-unused-variable` suppresses a selected warning, and `-c=-Werror` explicitly treats warnings as errors. Compiler versions differ in which constructs they diagnose. External CMake projects keep their own warning policy.

Publishing requires a valid `vix.package.toml`, Registry publishing configuration, and credentials supplied through the configured environment variable. A successful command reports that the Registry accepted the submission; that message does not by itself guarantee public indexing or website discoverability.

## Documentation

- CLI documentation: <https://vixcpp.com/docs/toolchain/>
- Vix documentation: <https://vixcpp.com/docs/>
- Source: <https://github.com/vixcpp/vix>

## Build the CLI from source

Build from the root Vix workspace, whose `vix.toml` declares the CLI and its
dependencies. A prepared source distribution includes the generated Stage 0
entrypoint and recipes used to build a local Seed with the system toolchain;
see the root contribution instructions for the supported reference profiles.
No installed Vix, CMake or Ninja is required for that bootstrap path.

Use that locally built Seed and an explicitly prepared OpenSSL prefix at
`third_party/openssl/local`. Its headers and static libraries must match the
target platform and the provider declared in `third_party/openssl/vix.toml`;
the manifest does not acquire or build OpenSSL automatically:

```sh
vix-seed . --profile release --jobs 2 --target cli::cli
vix-seed . --profile release --jobs 2 --target cli::installer
vix-seed . --profile release --jobs 2 --target cli::release-tool
```

These targets build the checkout's declared libraries and share distribution
sources. On Linux, the CLI's UBSan report hook is built beside the executable
without being linked into it. The source-build installer is deliberately
unprovisioned: `--validate-provisioning` reports its missing release authority
and source configuration. Preparing a provisioned distribution remains a
separate release operation. Native development builds report the CLI's `dev`
version fallback. CMake remains available for external projects and SDK
consumers; it does not configure the internal Vix source build.

After a managed installation, the installer checks the native environment
through `inspect_development_readiness` and Engine. It compiles C and C++, creates static
libraries, inspects the resulting host artifacts and executes a bounded native
probe. A provider-verified SDK additionally checks the public Standard and
Files APIs; without that input the result explicitly remains SDK-unverified.
The probe owns only its temporary child directory and neither installs tools
nor certifies an environment permanently. A failed validation leaves the
installed distribution available and reports the environment as not ready;
an interrupted validation returns status 130. Ordinary builds do not invoke it.
Failed compiler lookups record C and C++ availability independently through
Engine observations, preserving unavailable explicit selections. An incomplete
SDK or runtime observation alone does not establish that a compiler is missing.

Installation code can prepare data-only toolchain provider plans for supported
Linux package-manager families, Microsoft Build Tools and Apple Command Line
Tools. The caller supplies observed missing components; compiler availability,
standard libraries and the host OS SDK are distinct inputs. Plans preserve
literal arguments and explicit child environments, and identify required
privileges or vendor interaction. Planning does not execute an installer,
grant consent or prove development readiness. Microsoft plans request individual
components from the [Build Tools catalog](https://learn.microsoft.com/en-us/visualstudio/install/workload-component-id-vs-build-tools?view=vs-2022)
without selecting recommended CMake or full IDE workloads.
Explicit provider execution revalidates the plan and requires approval;
Linux elevation additionally requires approval and uses noninteractive sudo.
The returned process observation preserves failure, cancellation and timeout.
It never certifies readiness or promises rollback of a vendor transaction;
the environment must be validated again afterwards.
After installation, positively observed missing tools can offer that provider
in an interactive terminal, while unavailable explicit compiler selections
remain untouched. Linux provider selection reads bounded `ID`/`ID_LIKE` data
from the standard OS release files; unknown or ambiguous families are rejected.
The installer asks separately for installation and administrator approval,
then runs a fresh Engine/SDK probe. Noninteractive installation grants no
provider approval and leaves toolchain preparation deferred. This path never
runs during an ordinary build. Provider cancellation preserves the installed
Vix distribution; external vendor transaction recovery remains vendor-owned.

The POSIX installer can replace an explicitly approved, user-owned unmanaged
PATH entry. It observes the exact content and symbolic target without executing
it, rejects managed/external ownership receipts and changed approvals, and
preserves the original at the adjacent `vix.before-vix-managed` path before atomic
replacement. Existing unrelated backups are never overwritten. Noninteractive
installation refuses that replacement. The old distribution's files, SDK,
projects, lockfiles and caches remain untouched; `vix upgrade` is not used.
Windows installation separately registers the already published managed `bin`
directory in the current user's registry `PATH`. It retains existing order and
`REG_SZ`/`REG_EXPAND_SZ` policy, records recovery intent before writing, and
serializes Vix registrations across roots for that user. It neither edits the
machine `PATH` nor replaces an unrelated installed executable. External registry
writers do not share Vix's lock; changed observations are rejected before
publication. The frontend notifies the shell after releasing locks and reports
when the current terminal still selects another entry. New terminals may be
required. A registration failure leaves installed files available by absolute
path. Actual registry/platform execution requires Windows qualification.

`vix-installer --uninstall` removes an installation owned by the official
installer without contacting a release service or requiring a compiler.
Authenticated installations record bounded version inventories separately from
the active receipt. Removal verifies their current content first, refuses
modified or additional files, and preserves older versions without reliable
ownership metadata. It removes the owned executable exposure and, on Windows,
the owned user-PATH entry while retaining unrelated environment edits.
Ambiguous PATH ownership is rejected. Projects, configuration, shared package
caches and system toolchains are never removed. Adjacent unmanaged executable
backups remain available for explicit recovery; they are not automatically
restored. Remaining metadata and unowned version entries may retain the managed
root directory. Interrupted removal keeps a persistent intent; repeat the same
operation to resume it before reinstalling. Close programs using installed
files when the operating system prevents their removal, and run the standalone
installer from outside the installed version being removed.

Native qualification registrations preserve the existing compiler, package,
publication and frontend fixtures. Python runners require Python 3.11 or newer
selected on `PATH`; they run serially with assertions enabled. During the
transition, use a prepared native workspace or explicit native APIs: ordinary
CLI discovery continues to reject competing root CMake/native authorities.

Foreign-tool fixtures retain their explicit command arguments. When those
arguments are omitted, the test-only environment can supply the required
paths:

| Fixture input | Environment value |
| --- | --- |
| Cross-capable Clang | `VIX_CLI_TEST_FOREIGN_CLANG` |
| Apple linker / archiver | `VIX_CLI_TEST_APPLE_LINKER`, `VIX_CLI_TEST_APPLE_ARCHIVER` |
| WASI linker / archiver | `VIX_CLI_TEST_WASM_LINKER`, `VIX_CLI_TEST_WASI_ARCHIVER` |
| Cross C++, C, archiver, host C++ | `VIX_CLI_TEST_CROSS_CXX`, `VIX_CLI_TEST_CROSS_C`, `VIX_CLI_TEST_CROSS_AR`, `VIX_CLI_TEST_HOST_CXX` |
| NDK prebuilt toolchain directory | `VIX_CLI_TEST_ANDROID_TOOLCHAIN` |

The GCC-style compiler, warning-policy and runtime matrices also accept
`VIX_CLI_TEST_COMPILER` as their default compiler selection; an existing explicit
compiler argument takes precedence. Native Clang registrations set that value
without rewriting the individual diagnostic or sanitizer cases.

Missing configuration returns 77, meaning **not run**, rather than qualifying
a backend. Explicit arguments take precedence and still undergo the original
fixture and Engine validation. Configuration presence is not evidence of tool
compatibility. These bindings do not discover, install or download tools, and
cross-compiled artifacts do not establish execution on the target platform.

## License

MIT. See [`LICENSE`](../../LICENSE).
