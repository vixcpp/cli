"""Preserve diagnostic presentation and catalog contracts without CMake."""

import argparse
import json
from pathlib import Path
import re


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def read(path):
    return path.read_text(encoding="utf-8")


def presentation_boundary(cli, engine):
    sources = [*sorted((cli / "src/errors/rules").glob("*.cpp")),
               *sorted((cli / "src/errors/template").glob("*.cpp")),
               *(engine / ("src/diagnostics/" + name) for name in
                 ("SanitizerDiagnostic.cpp", "CompilerAnalysis.cpp", "LinkerAnalysis.cpp", "RuntimeAnalysis.cpp"))]
    for source in sources:
        # Literal compiler evidence such as "sprintf(" is not an output call.
        contents = re.sub(r'"(?:[^"\\]|\\.)*"', '"literal"', read(source))
        require(not re.search(r"std::(?:cerr|cout)\s*<<|printCodeFrame\(|fprintf\(|printf\(|puts\(|present_diagnostic\(", contents),
                "Migrated interpreter bypasses the diagnostic boundary: " + str(source))
    cmake = read(cli / "src/errors/build/CMakeBuildErrors.cpp")
    require(not re.search(r"std::(?:cerr|cout)\s*<<|print_build_diagnostic|vix/cli/Style.hpp|vix/cli/build/BuildStyle.hpp", cmake),
            "CMake classifiers regained independent presentation")
    require(len(re.findall(r"present_diagnostic\(", cmake)) == 1, "CMake diagnostic boundary must present exactly once")
    require(not re.search(r"std::cerr\s*<<|util::(?:err_line|tip_line)\(", read(cli / "src/CLI.cpp")),
            "Top-level CLI validation regained independent presentation")
    runtime = read(cli / "src/commands/run/RunProcess.cpp")
    require(not re.search(r"CreatePipe\(|CreateProcess[AW]\(|ReadFile\(", runtime),
            "CLI runtime regained an independent Windows capture provider")
    require("process::observe(" in runtime, "Windows runtime must use Engine observation")
    for relative in ("src/main.cpp", "src/commands/NewCommand.cpp", "src/commands/DevCommand.cpp",
                     "src/commands/UpgradeCommand.cpp", "src/project/native/PackageCommandRuntime.cpp",
                     "src/project/native/PackagePublication.cpp", "tools/vix-installer/main.cpp"):
        require(not re.search(r"std::cerr\s*<<", read(cli / relative)),
                "Migrated operational route regained direct rendering: " + relative)
    require("present_diagnostic(" in read(cli / "include/vix/cli/Style.hpp"),
            "Style error compatibility must delegate to the semantic presenter")
    for source in sorted((cli / "src").rglob("*.cpp")):
        if source.relative_to(cli).as_posix() != "src/errors/CodeFrame.cpp":
            require("printCodeFrame(" not in read(source), "Retired code-frame renderer regained a caller: " + str(source))
    allowed_hints = re.compile(r"Program interrupted by user|Program exited successfully|Press Ctrl.C|Tests are routed through|Runnable executables found:|Next page:|Graph target executor fallback:|Waiting for changes")
    for source in sorted((cli / "src/commands").rglob("*.cpp")):
        for line in read(source).splitlines():
            require("hint(" not in line or allowed_hints.search(line),
                    "Unaudited standalone diagnostic hint: " + str(source) + ": " + line)
    for relative in ("src/commands/run/RunScript.cpp", "src/commands/run/RunProcess.cpp"):
        require(not re.search(r'perror\(|std::cerr\s*<<\s*"\[vix\].*(?:chdir|setenv|exec|gate)', read(cli / relative)),
                "Child-side setup renderer returned: " + relative)
    capture = read(cli / "src/cmake/CMakeBuild.cpp")
    marker = capture.find("#else // _WIN32")
    require(marker >= 0, "Windows capture branch is missing; review the diagnostic boundary")
    require(not re.search(r"std::system\(|read_text_file_or_empty\(|_putenv\(", capture[marker:]),
            "Windows backend capture regained shell/replay or parent environment mutation")


def catalog_coverage(cli, engine):
    inventory_path = cli / "tests/fixtures/diagnostics/rule-inventory.md"
    inventory = read(inventory_path)
    catalog = read(engine / "include/vix/diagnostics/Catalog.hpp")
    identities = re.compile(r'identity\s*=\s*"((?:compiler|linker|runtime|build|manifest|package|registry|toolchain|arguments)\.[a-z_0-9]+)"')
    producers = [*sorted((cli / "src").rglob("*.cpp")), *sorted((engine / "src/diagnostics").glob("*.cpp"))]
    for producer in producers:
        for identity in identities.findall(read(producer)):
            require('"' + identity + '"' in catalog,
                    "Diagnostic identity used without catalog entry: " + identity + " in " + str(producer))
    count = 0
    for kind in ("rules", "template", "runtime"):
        for source in sorted((cli / ("src/errors/" + kind)).glob("*Rule.cpp")):
            require("| `" + source.stem + "` |" in inventory,
                    "Interpreter missing from proposed catalog inventory: " + source.stem)
            count += 1
    classifiers = read(cli / "src/errors/build/CMakeBuildErrors.cpp")
    for handler in re.findall(r"bool\s+(handle[A-Za-z_0-9]+)\s*\(", classifiers):
        if handler == "handleCMakeBuildError":
            continue
        require("| `" + handler + "` |" in inventory,
                "CMake classifier missing from proposed catalog inventory: " + handler)
        count += 1
    # Retired text heuristics remain untrusted-output fixtures, not available
    # runtime interpreters. Preserve the reviewed historical cardinalities.
    retired = json.loads(read(cli / "tests/fixtures/diagnostics/runtime-untrusted-output.json"))
    require(len(retired) == 39, "Retired runtime provenance fixtures changed; review coverage")
    require(count == 90, "Interpreter inventory changed (" + str(count) + "); review catalog coverage")
    for link in re.findall(r"\]\(([^)]+)\)", inventory):
        if not link.startswith(("http://", "https://", "#")):
            require((inventory_path.parent / link).exists(), "Broken internal diagnostic inventory link: " + link)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--section", choices=("boundary", "catalog", "all"), default="all")
    parser.add_argument("--cli-source", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--engine-source", type=Path)
    options = parser.parse_args()
    cli = options.cli_source.resolve(strict=True)
    engine = (options.engine_source or cli.parent / "engine").resolve(strict=True)
    if options.section in ("boundary", "all"):
        presentation_boundary(cli, engine)
        print("Diagnostic presentation boundary PASS")
    if options.section in ("catalog", "all"):
        catalog_coverage(cli, engine)
        print("Diagnostic catalog coverage PASS: 90 interpreters/classifiers, 39 untrusted runtime fixtures")


if __name__ == "__main__":
    main()
