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
