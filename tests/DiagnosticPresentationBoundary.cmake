# Migrated interpreters construct data or delegate to the compatibility adapter.
# They must not regain independent terminal formatting.
file(GLOB rule_sources
  "${CLI_SOURCE_DIR}/src/errors/rules/*.cpp"
  "${CLI_SOURCE_DIR}/src/errors/template/*.cpp")
list(APPEND rule_sources "${CLI_SOURCE_DIR}/src/diagnostics/SanitizerDiagnostic.cpp")
foreach(source IN LISTS rule_sources)
  file(READ "${source}" contents)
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
