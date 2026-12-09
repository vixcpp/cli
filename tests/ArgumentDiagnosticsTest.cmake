set(ENV{NO_COLOR} 1)
set(ENV{VIX_LOG_LEVEL} info)
string(ASCII 27 escape)

function(check_failure expected_status expected_text)
  execute_process(COMMAND "${VIX_BIN}" ${ARGN}
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
  if(NOT "${status}" STREQUAL "${expected_status}")
    message(FATAL_ERROR "Unexpected exit ${status}: ${error}")
  endif()
  if(NOT output STREQUAL "")
    message(FATAL_ERROR "CLI diagnostic leaked to stdout: ${output}")
  endif()
  string(FIND "${error}" "${expected_text}" found)
  string(FIND "${error}" "${escape}" ansi)
  string(REGEX MATCHALL "error\\[A0000\\]" headings "${error}")
  list(LENGTH headings count)
  if(found LESS 0 OR NOT ansi EQUAL -1 OR NOT count EQUAL 1)
    message(FATAL_ERROR "Missing, duplicated or unsafe semantic diagnostic: ${error}")
  endif()
endfunction()

check_failure(2 "cannot be used together" --verbose --quiet)
check_failure(2 "cannot be used together" --verbose build --quiet)
# Direct .cpp execution is a supported command form. A missing source is a
# source-path failure, rather than an unrecognized-subcommand argument.
execute_process(COMMAND "${VIX_BIN}" unavailable.cpp
  RESULT_VARIABLE source_status OUTPUT_VARIABLE source_output ERROR_VARIABLE source_error)
if(NOT "${source_status}" STREQUAL "1" OR NOT source_output STREQUAL "" OR
   NOT source_error MATCHES "error\\[R0000\\]: C\\+\\+ file not found:")
  message(FATAL_ERROR "Missing direct source diagnostic changed: ${source_status}: ${source_error}")
endif()
check_failure(1 "A similar command exists: \"build\"" buid)
check_failure(1 "A similar command exists: \"build\"" buid --help)
check_failure(1 "unknown help topic" help completely-unknown-command)
check_failure(1 "\\x1b[31m" "unknown${escape}[31m")

check_failure(2 "= help: Use: vix run --help" run --unknown-fixture-option)
check_failure(2 "= help: Use: vix build --help" build --unknown-fixture-option)
check_failure(2 "= help: Use: vix test --help" test --unknown-fixture-option)
check_failure(2 "Usage: vix new" new)
check_failure(2 "usage: vix add" add)

# Preserve the existing policy: an invalid environment log level is reported,
# but does not prevent a successful help request.
set(ENV{VIX_LOG_LEVEL} "bad${escape}[31m")
execute_process(COMMAND "${VIX_BIN}" --help
  RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
string(FIND "${error}" "value: bad\\x1b[31m" escaped_value)
string(FIND "${error}" "error[A0000]: Invalid log level" heading)
string(FIND "${error}" "${escape}" ansi)
if(NOT status EQUAL 0 OR NOT output MATCHES "Usage:" OR
   escaped_value LESS 0 OR heading LESS 0 OR NOT ansi EQUAL -1)
  message(FATAL_ERROR "Invalid environment diagnostic contract: ${status}: ${error}")
endif()
