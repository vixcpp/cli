# Migrated interpreters construct data or delegate to the compatibility adapter.
# They must not regain independent terminal formatting.
file(GLOB rule_sources
  "${CLI_SOURCE_DIR}/src/errors/rules/*.cpp"
  "${CLI_SOURCE_DIR}/src/errors/template/*.cpp"
  "${CLI_SOURCE_DIR}/src/errors/runtime/*Rule.cpp")
list(APPEND rule_sources
  "${ENGINE_SOURCE_DIR}/src/diagnostics/SanitizerDiagnostic.cpp"
  "${ENGINE_SOURCE_DIR}/src/diagnostics/CompilerAnalysis.cpp"
  "${ENGINE_SOURCE_DIR}/src/diagnostics/LinkerAnalysis.cpp"
  "${ENGINE_SOURCE_DIR}/src/diagnostics/RuntimeAnalysis.cpp"
  "${CLI_SOURCE_DIR}/src/errors/runtime/RuntimeRuleUtils.cpp")
foreach(source IN LISTS rule_sources)
  file(READ "${source}" contents)
  # Classifiers contain literal source patterns such as "sprintf(". Those
  # are evidence, not calls. Remove literals before inspecting code tokens.
  string(REGEX REPLACE "\"([^\"\\\\]|\\\\.)*\"" "\"literal\"" contents "${contents}")
  if(contents MATCHES "std::(cerr|cout)[ \t\r\n]*<<|printCodeFrame\\(|fprintf\\(|printf\\(|puts\\(|present_diagnostic\\(")
    message(FATAL_ERROR "Migrated interpreter bypasses the diagnostic boundary: ${source}")
  endif()
endforeach()

# The CMake compatibility entry point may render once; specialized classifiers
# must only construct semantic data, without Style or BuildStyle rendering.
file(READ "${CLI_SOURCE_DIR}/src/errors/build/CMakeBuildErrors.cpp" cmake_errors)
if(cmake_errors MATCHES "std::(cerr|cout)[ \t\r\n]*<<|print_build_diagnostic|vix/cli/Style.hpp|vix/cli/build/BuildStyle.hpp")
  message(FATAL_ERROR "CMake classifiers regained independent presentation")
endif()
string(REGEX MATCHALL "present_diagnostic[(]" cmake_presentations "${cmake_errors}")
list(LENGTH cmake_presentations cmake_presentation_count)
if(NOT cmake_presentation_count EQUAL 1)
  message(FATAL_ERROR "CMake diagnostic boundary must present exactly once")
endif()

# The Windows runtime adapter delegates process/pipe ownership to Engine.
file(READ "${CLI_SOURCE_DIR}/src/CLI.cpp" cli_entry)
if(cli_entry MATCHES "std::cerr[ \t\r\n]*<<|util::(err_line|tip_line)[(]")
  message(FATAL_ERROR "Top-level CLI validation regained independent presentation")
endif()

file(READ "${CLI_SOURCE_DIR}/src/commands/run/RunProcess.cpp" runtime_process)
if(runtime_process MATCHES "CreatePipe[(]|CreateProcess[AW][(]|ReadFile[(]")
  message(FATAL_ERROR "CLI runtime regained an independent Windows capture provider")
endif()
if(NOT runtime_process MATCHES "process::observe[(]")
  message(FATAL_ERROR "Windows runtime must use Engine observation")
endif()

# Operational compatibility helpers must delegate to the same presenter.
foreach(relative IN ITEMS src/main.cpp src/commands/NewCommand.cpp
    src/commands/DevCommand.cpp src/commands/UpgradeCommand.cpp
    src/project/native/PackageCommandRuntime.cpp
    src/project/native/PackagePublication.cpp tools/vix-installer/main.cpp)
  file(READ "${CLI_SOURCE_DIR}/${relative}" contents)
  if(contents MATCHES "std::cerr[ \t\r\n]*<<")
    message(FATAL_ERROR "Migrated operational route regained direct rendering: ${relative}")
  endif()
endforeach()
file(READ "${CLI_SOURCE_DIR}/include/vix/cli/Style.hpp" style)
if(NOT style MATCHES "present_diagnostic[(]")
  message(FATAL_ERROR "Style error compatibility must delegate to the semantic presenter")
endif()
# The old code-frame function has no production consumers. Keep its historical
# focused test, but reject its resurrection as an independent command renderer.
file(GLOB_RECURSE production_sources "${CLI_SOURCE_DIR}/src/*.cpp")
foreach(source IN LISTS production_sources)
  if(NOT source MATCHES "/errors/CodeFrame.cpp$")
    file(READ "${source}" contents)
    if(contents MATCHES "printCodeFrame[(]")
      message(FATAL_ERROR "Retired code-frame renderer regained a caller: ${source}")
    endif()
  endif()
endforeach()

# Only the audited ordinary navigation/progress/status hint call sites remain.
file(GLOB_RECURSE command_sources "${CLI_SOURCE_DIR}/src/commands/*.cpp")
foreach(source IN LISTS command_sources)
  file(STRINGS "${source}" lines ENCODING UTF-8)
  foreach(line IN LISTS lines)
    if(line MATCHES "hint[(]" AND NOT line MATCHES "Program interrupted by user|Program exited successfully|Press Ctrl.C|Tests are routed through|Runnable executables found:|Next page:|Graph target executor fallback:|Waiting for changes")
      message(FATAL_ERROR "Unaudited standalone diagnostic hint: ${source}: ${line}")
    endif()
  endforeach()
endforeach()
foreach(relative IN ITEMS src/commands/run/RunScript.cpp src/commands/run/RunProcess.cpp)
  file(READ "${CLI_SOURCE_DIR}/${relative}" contents)
  if(contents MATCHES "perror[(]|std::cerr[ \\t\\r\\n]*<<[ \\t\\r\\n]*\"\\[vix\\].*(chdir|setenv|exec|gate)")
    message(FATAL_ERROR "Child-side setup renderer returned: ${relative}")
  endif()
endforeach()
file(READ "${CLI_SOURCE_DIR}/src/cmake/CMakeBuild.cpp" build_capture)
string(FIND "${build_capture}" "#else // _WIN32" windows_start)
string(SUBSTRING "${build_capture}" ${windows_start} -1 windows_capture)
if(windows_capture MATCHES "std::system[(]|read_text_file_or_empty[(]|_putenv[(]")
  message(FATAL_ERROR "Windows backend capture regained shell/full-file replay or parent environment mutation")
endif()
