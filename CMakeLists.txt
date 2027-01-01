#  @file CMakeLists.txt
#  @author Gaspard Kirira
#
#  Copyright 2025, Gaspard Kirira.  All rights reserved.
#  https://github.com/vixcpp/vix
#  Use of this source code is governed by a MIT license
#  that can be found in the License file.
#
# ====================================================================
# Vix.cpp - CLI Module
# ====================================================================

cmake_minimum_required(VERSION 3.20)

# Let capable linkers resolve earlier archives without redundant link entries.
# Older CMake/linkers keep their required static-library repetition behavior.
if(POLICY CMP0156)
  cmake_policy(SET CMP0156 NEW)
endif()
if(POLICY CMP0179)
  cmake_policy(SET CMP0179 NEW)
endif()


# ----------------------------------------------------
# Standalone vs Umbrella
# - If this module is built alone: define a project()
# - If built from umbrella: DO NOT call project() here
# ----------------------------------------------------
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(vix_cli VERSION 3.0.2 LANGUAGES CXX)
endif()

include(GNUInstallDirs)
include(CheckCXXCompilerFlag)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(VIX_ENABLE_LTO "Enable LTO in Release builds" OFF)

# ----------------------------------------------------
# CLI test isolation
# ----------------------------------------------------
option(VIX_CLI_BUILD_TESTS "Build Vix CLI tests" OFF)

if (VIX_CLI_BUILD_TESTS)
  set(BUILD_TESTING OFF CACHE BOOL "" FORCE)

  set(ASYNC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(ASYNC_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

  set(TEMPLATE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(TEMPLATE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(TEMPLATE_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)

  set(VIX_JSON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(VIX_CORE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(VIX_CRYPTO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(VIX_SYNC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(VIX_CACHE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
endif()

file(GLOB_RECURSE CLI_SOURCES
  CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)
list(APPEND CLI_SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/src/commands/run/RunDetail.cpp"
)
list(REMOVE_DUPLICATES CLI_SOURCES)
list(FILTER CLI_SOURCES EXCLUDE REGEX "/UbsanReportHook\\.cpp$")
list(FILTER CLI_SOURCES EXCLUDE REGEX "/(Diagnostic|Catalog|SanitizerDiagnostic|ClangGccParser)\\.cpp$")

list(FILTER CLI_SOURCES EXCLUDE REGEX "/src/errors/(rules|template)/")
list(FILTER CLI_SOURCES EXCLUDE REGEX "/src/errors/ErrorPipeline")

add_executable(vix_cli ${CLI_SOURCES})
add_executable(vix::cli ALIAS vix_cli)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_library(vix_ubsan_report_hook SHARED src/diagnostics/UbsanReportHook.cpp)
  set_target_properties(vix_ubsan_report_hook PROPERTIES
    PREFIX "" OUTPUT_NAME "vix-ubsan-report-hook"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  )
  add_dependencies(vix_cli vix_ubsan_report_hook)
endif()
if(WIN32)
  target_link_libraries(vix_cli PRIVATE advapi32)
endif()

# First-install bootstrap, deliberately separate from the public vix command
# surface. It reuses the same distribution verification/runtime sources.
add_executable(vix_installer
  tools/vix-installer/main.cpp
  src/distribution/DevelopmentReadiness.cpp
  src/distribution/ToolchainProvider.cpp
  src/project/native/SdkUsage.cpp
  src/diagnostics/Presentation.cpp
  src/distribution/Distribution.cpp
  src/distribution/Runtime.cpp
  src/distribution/Archive.cpp
  src/project/native/CanonicalHash.cpp
  src/project/native/Validation.cpp
  src/util/Semver.cpp
)
set_target_properties(vix_installer PROPERTIES OUTPUT_NAME vix-installer)
if(WIN32)
  target_link_libraries(vix_installer PRIVATE advapi32 user32)
endif()
target_include_directories(vix_installer PRIVATE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

# Release-maintainer utility: creates and signs the already-frozen format-1
# manifest. The private signing key is read only from the invoking CI secret.
add_executable(vix_release_tool
  tools/vix-release/main.cpp
  tools/vix-release/SdkPreparation.cpp
  src/distribution/NativeSdkExport.cpp
  src/distribution/NativeSdkAssembly.cpp
  src/distribution/NativeSdkCmake.cpp
  src/project/native/SdkUsage.cpp
  src/project/native/TomlParser.cpp
  src/distribution/Distribution.cpp
  src/project/native/CanonicalHash.cpp
  src/project/native/Validation.cpp
  src/util/Semver.cpp
)
set_target_properties(vix_release_tool PROPERTIES OUTPUT_NAME vix-release-tool)
target_include_directories(vix_release_tool PRIVATE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
set(_vix_installer_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-installer")
file(MAKE_DIRECTORY "${_vix_installer_generated_dir}")
set(VIX_INSTALLER_TRUST_HEX "")
set(VIX_INSTALLER_SOURCE_HEX "")
if (DEFINED VIX_INSTALLER_TRUST_STORE_FILE OR DEFINED VIX_INSTALLER_SOURCE_CONFIG_FILE)
  if (NOT DEFINED VIX_INSTALLER_TRUST_STORE_FILE OR NOT EXISTS "${VIX_INSTALLER_TRUST_STORE_FILE}" OR
      NOT DEFINED VIX_INSTALLER_SOURCE_CONFIG_FILE OR NOT EXISTS "${VIX_INSTALLER_SOURCE_CONFIG_FILE}")
    message(FATAL_ERROR "Both installer public trust and source configuration files must exist when provisioning is requested")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${VIX_INSTALLER_TRUST_STORE_FILE}"
    "${VIX_INSTALLER_SOURCE_CONFIG_FILE}"
  )
  file(READ "${VIX_INSTALLER_TRUST_STORE_FILE}" VIX_INSTALLER_TRUST_HEX HEX)
  file(READ "${VIX_INSTALLER_SOURCE_CONFIG_FILE}" VIX_INSTALLER_SOURCE_HEX HEX)
  if (VIX_INSTALLER_TRUST_HEX STREQUAL "" OR VIX_INSTALLER_SOURCE_HEX STREQUAL "")
    message(FATAL_ERROR "Installer trust and source configuration inputs must not be empty")
  endif()
endif()
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/vix-installer/vix_installer_provisioned.hpp.in"
  "${_vix_installer_generated_dir}/vix_installer_provisioned.hpp"
  @ONLY
)
target_include_directories(vix_installer PRIVATE "${_vix_installer_generated_dir}")

# Release archives are verified and extracted in-process; no shell tools are
# invoked by the distribution runtime.
find_package(ZLIB REQUIRED)
target_link_libraries(vix_cli PRIVATE ZLIB::ZLIB)
target_link_libraries(vix_installer PRIVATE ZLIB::ZLIB)
target_link_libraries(vix_release_tool PRIVATE ZLIB::ZLIB)

target_include_directories(vix_cli PRIVATE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

function(vix_add_flag_if_supported tgt flag)
  string(REGEX REPLACE "[^A-Za-z0-9]" "_" flag_var "${flag}")
  set(test_var "HAVE_${flag_var}")
  check_cxx_compiler_flag("${flag}" ${test_var})
  if(${test_var})
    target_compile_options(${tgt} PRIVATE "${flag}")
  endif()
endfunction()

function(vix_enable_cli_warnings tgt)
  if (MSVC)
    foreach(_flag /W4 /WX /permissive-)
      vix_add_flag_if_supported("${tgt}" "${_flag}")
    endforeach()
  else()
    foreach(_flag -Wall -Wextra -Wshadow -Wconversion -Wformat=2 -Wpedantic -Werror)
      vix_add_flag_if_supported("${tgt}" "${_flag}")
    endforeach()
  endif()
endfunction()

vix_enable_cli_warnings(vix_cli)
vix_enable_cli_warnings(vix_installer)
vix_enable_cli_warnings(vix_release_tool)

# ----------------------------------------------------
# Dependency resolution helpers
# ----------------------------------------------------
set(_VIX_LOCAL_LINK_TARGETS "")
set(_VIX_LOCAL_INCLUDE_DIRS "")

function(vix_append_if_exists out_var path_value)
  if (EXISTS "${path_value}")
    set(${out_var} "${${out_var}};${path_value}" PARENT_SCOPE)
  endif()
endfunction()

# ----------------------------------------------------
# Resolve the execution engine before local/installed Core dependencies.
# ----------------------------------------------------
get_filename_component(_VIX_MODULES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

set(_VIX_ENGINE_DIR   "${_VIX_MODULES_DIR}/engine")
set(_VIX_REQUESTS_DIR "${_VIX_MODULES_DIR}/requests")

if (EXISTS "${_VIX_ENGINE_DIR}/CMakeLists.txt" AND NOT TARGET vix::engine)
  set(VIX_ENGINE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  add_subdirectory("${_VIX_ENGINE_DIR}" "${CMAKE_BINARY_DIR}/_vix_engine")
endif()

if (TARGET vix::engine)
  target_link_libraries(vix_cli PRIVATE vix::engine)
else()
  message(FATAL_ERROR
    "[cli] Build graph components require the vix::engine target"
  )
endif()
if (NOT TARGET vix::diagnostics)
  message(FATAL_ERROR "[cli] A Vix Engine revision with vix::diagnostics is required")
endif()
target_link_libraries(vix_cli PRIVATE vix::diagnostics)
target_link_libraries(vix_installer PRIVATE vix::diagnostics)
target_link_libraries(vix_installer PRIVATE vix::engine vix::env)
target_link_libraries(vix_release_tool PRIVATE vix::engine vix::env)

# Maintainer-only metadata preparation. This target is not installed with Vix.
add_executable(vix_package_source_tool EXCLUDE_FROM_ALL
  tools/vix-package-source/main.cpp
  tools/vix-package-source/NativePackageCmake.cpp
  tools/vix-package-source/NativePackageSourceProjection.cpp
  src/project/native/TomlParser.cpp
  src/project/native/Validation.cpp
  src/project/native/CanonicalHash.cpp
  src/project/native/ProjectLockState.cpp
  src/project/native/Lockfile.cpp
)
set_target_properties(vix_package_source_tool PROPERTIES OUTPUT_NAME vix-package-source)
target_include_directories(vix_package_source_tool PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(vix_package_source_tool PRIVATE vix::engine)
vix_enable_cli_warnings(vix_package_source_tool)
if(MINGW)
  target_link_options(vix_package_source_tool PRIVATE -municode)
endif()


# ----------------------------------------------------
# Link dependencies
# Priority:
# 1) umbrella targets already present
# 2) local sibling modules when building in repo layout
# 3) installed packages via find_package
# ----------------------------------------------------
if (TARGET vix::vix)
  message(STATUS "[cli] Using umbrella target vix::vix")
  target_link_libraries(vix_cli PRIVATE vix::vix)

elseif (TARGET vix::core)
  message(STATUS "[cli] Using umbrella target vix::core")
  target_link_libraries(vix_cli PRIVATE vix::core)

else()
  get_filename_component(_VIX_MODULES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

  set(_VIX_CORE_DIR     "${_VIX_MODULES_DIR}/core")
  set(_VIX_JSON_DIR     "${_VIX_MODULES_DIR}/json")
  set(_VIX_CRYPTO_DIR   "${_VIX_MODULES_DIR}/crypto")
  set(_VIX_REQUESTS_DIR  "${_VIX_MODULES_DIR}/requests")
  set(_VIX_ENGINE_DIR    "${_VIX_MODULES_DIR}/engine")

  set(_LOCAL_LAYOUT_OK FALSE)
  if (EXISTS "${_VIX_CORE_DIR}/CMakeLists.txt")
    set(_LOCAL_LAYOUT_OK TRUE)
  endif()

  if (_LOCAL_LAYOUT_OK)
    message(STATUS "[cli] Building inside Vix repo -> resolving local sibling modules")

    # Requests and Crypto must share one imported OpenSSL target identity.
    # Finding it independently in sibling scopes creates two targets for the
    # same archive, which linker-aware de-duplication cannot coalesce.
    find_package(OpenSSL REQUIRED)

    if (EXISTS "${_VIX_JSON_DIR}/CMakeLists.txt" AND NOT TARGET vix::json)
      add_subdirectory("${_VIX_JSON_DIR}" "${CMAKE_BINARY_DIR}/_vix_json")
    endif()

    if (EXISTS "${_VIX_CORE_DIR}/CMakeLists.txt" AND NOT TARGET vix::core)
      set(VIX_CORE_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)

      add_subdirectory(
        "${_VIX_CORE_DIR}"
        "${CMAKE_BINARY_DIR}/_vix_core"
      )
    endif()

    if (EXISTS "${_VIX_REQUESTS_DIR}/CMakeLists.txt" AND NOT TARGET vix::requests)
      set(VIX_REQUESTS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
      set(VIX_REQUESTS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
      set(VIX_REQUESTS_INSTALL OFF CACHE BOOL "" FORCE)
      add_subdirectory("${_VIX_REQUESTS_DIR}" "${CMAKE_BINARY_DIR}/_vix_requests")
    endif()

    if (EXISTS "${_VIX_CRYPTO_DIR}/CMakeLists.txt" AND NOT TARGET vix::crypto)
      set(VIX_CRYPTO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
      set(VIX_CRYPTO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
      add_subdirectory("${_VIX_CRYPTO_DIR}" "${CMAKE_BINARY_DIR}/_vix_crypto")
    endif()

    if (EXISTS "${_VIX_ENGINE_DIR}/CMakeLists.txt" AND NOT TARGET vix::engine)
      set(VIX_ENGINE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
      add_subdirectory("${_VIX_ENGINE_DIR}" "${CMAKE_BINARY_DIR}/_vix_engine")
    endif()

    if (TARGET vix::core)
      list(APPEND _VIX_LOCAL_LINK_TARGETS vix::core)
    endif()

    if (TARGET vix::requests)
      list(APPEND _VIX_LOCAL_LINK_TARGETS vix::requests)
    endif()

    if (TARGET vix::crypto)
      list(APPEND _VIX_LOCAL_LINK_TARGETS vix::crypto)
    endif()

    if (TARGET vix::engine)
      list(APPEND _VIX_LOCAL_LINK_TARGETS vix::engine)
    endif()

    # Fallback header visibility for modules that expose headers but not imported targets
    vix_append_if_exists(_VIX_LOCAL_INCLUDE_DIRS "${_VIX_CORE_DIR}/include")
    vix_append_if_exists(_VIX_LOCAL_INCLUDE_DIRS "${_VIX_REQUESTS_DIR}/include")
    vix_append_if_exists(_VIX_LOCAL_INCLUDE_DIRS "${_VIX_CRYPTO_DIR}/include")
    vix_append_if_exists(_VIX_LOCAL_INCLUDE_DIRS "${_VIX_ENGINE_DIR}/include")

    if (_VIX_LOCAL_LINK_TARGETS)
      list(REMOVE_DUPLICATES _VIX_LOCAL_LINK_TARGETS)
      message(STATUS "[cli] Linking local modules: ${_VIX_LOCAL_LINK_TARGETS}")
      target_link_libraries(vix_cli PRIVATE ${_VIX_LOCAL_LINK_TARGETS})
    else()
      message(FATAL_ERROR
        "[cli] Local Vix repository layout detected, but no usable module targets were created."
      )
    endif()

    if (_VIX_LOCAL_INCLUDE_DIRS)
      list(REMOVE_DUPLICATES _VIX_LOCAL_INCLUDE_DIRS)
      target_include_directories(vix_cli PRIVATE ${_VIX_LOCAL_INCLUDE_DIRS})
    endif()

  else()
    message(STATUS "[cli] Local sibling modules not found -> trying installed packages")

    find_package(Vix CONFIG QUIET)
    find_package(vixcrypto CONFIG QUIET)
    find_package(vix_requests CONFIG QUIET)
    find_package(vix_engine CONFIG QUIET)

    if (TARGET vix::vix)
      message(STATUS "[cli] Using installed package target vix::vix")
      target_link_libraries(vix_cli PRIVATE vix::vix)
    elseif (TARGET vix::core)
      message(STATUS "[cli] Using installed package target vix::core")
      target_link_libraries(vix_cli PRIVATE vix::core)

      if (TARGET vix::crypto)
        target_link_libraries(vix_cli PRIVATE vix::crypto)
      endif()

      if (TARGET vix::engine)
        target_link_libraries(vix_cli PRIVATE vix::engine)
      endif()
    else()
      message(FATAL_ERROR
        "Missing dependencies for vix_cli.\n"
        "Expected one of:\n"
        "  - umbrella targets vix::vix or vix::core\n"
        "  - local sibling modules in ../core, ../crypto, etc.\n"
        "  - installed packages providing vix::vix or vix::core"
      )
    endif()
  endif()
endif()

# ----------------------------------------------------
# Canonical environment dependency
# ----------------------------------------------------
if (NOT TARGET vix::env AND NOT TARGET vix_env)
  if (EXISTS "${_VIX_MODULES_DIR}/env/CMakeLists.txt")
    add_subdirectory("${_VIX_MODULES_DIR}/env" "${CMAKE_BINARY_DIR}/_vix_env")
  else()
    find_package(vix_env CONFIG REQUIRED)
  endif()
endif()

if (TARGET vix::env)
  target_link_libraries(vix_cli PRIVATE vix::env)
elseif (TARGET vix_env)
  target_link_libraries(vix_cli PRIVATE vix_env)
else()
  message(FATAL_ERROR "[cli] Canonical environment access requires vix::env")
endif()

# ----------------------------------------------------
# Canonical logging dependency
# ----------------------------------------------------
if (NOT TARGET vix::log AND NOT TARGET vix_log)
  if (EXISTS "${_VIX_MODULES_DIR}/log/CMakeLists.txt")
    add_subdirectory("${_VIX_MODULES_DIR}/log" "${CMAKE_BINARY_DIR}/_vix_log")
  else()
    find_package(vix_log CONFIG REQUIRED)
  endif()
endif()

if (TARGET vix::log)
  target_link_libraries(vix_cli PRIVATE vix::log)
elseif (TARGET vix_log)
  target_link_libraries(vix_cli PRIVATE vix_log)
else()
  message(FATAL_ERROR "[cli] Canonical logging requires vix::log")
endif()

# ----------------------------------------------------
# HTTPS Registry metadata, content, and publication transport
# ----------------------------------------------------
if (TARGET vix::requests)
  message(STATUS "[cli] Registry HTTPS transport enabled")
  target_link_libraries(vix_cli PRIVATE vix::requests)
  target_link_libraries(vix_installer PRIVATE vix::requests)
else()
  message(FATAL_ERROR "[cli] Registry HTTPS transport requires vix::requests")
endif()

# ----------------------------------------------------
# Registry signature verification
# ----------------------------------------------------
if (TARGET vix::crypto)
  message(STATUS "[cli] Registry signature verification enabled")
  target_link_libraries(vix_cli PRIVATE vix::crypto)
  target_link_libraries(vix_installer PRIVATE vix::crypto)
  target_link_libraries(vix_release_tool PRIVATE vix::crypto)
else()
  message(FATAL_ERROR "[cli] Registry signature verification requires vix::crypto")
endif()

target_link_libraries(vix_release_tool PRIVATE vix::json)
target_link_libraries(vix_installer PRIVATE vix::json)

# ----------------------------------------------------
if (TARGET vix_warnings)
  target_link_libraries(vix_cli PRIVATE vix_warnings)
  target_link_libraries(vix_installer PRIVATE vix_warnings)
  target_link_libraries(vix_release_tool PRIVATE vix_warnings)
endif()

if (COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli)
elseif (VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli PRIVATE vix_sanitizers)
endif()

# ----------------------------------------------------
# Version string
# ----------------------------------------------------
set(_VIX_CLI_VERSION "dev")

if (DEFINED VIX_CLI_VERSION AND NOT "${VIX_CLI_VERSION}" STREQUAL "")
  set(_VIX_CLI_VERSION "${VIX_CLI_VERSION}")

elseif (DEFINED ENV{VIX_CLI_VERSION} AND NOT "$ENV{VIX_CLI_VERSION}" STREQUAL "")
  set(_VIX_CLI_VERSION "$ENV{VIX_CLI_VERSION}")

elseif (DEFINED VIX_UMBRELLA_VERSION AND NOT "${VIX_UMBRELLA_VERSION}" STREQUAL "")
  set(_VIX_CLI_VERSION "${VIX_UMBRELLA_VERSION}")

else()
  find_package(Git QUIET)
  if (Git_FOUND)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" rev-parse --short=8 HEAD
      WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
      OUTPUT_VARIABLE _GIT_REVISION
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
    )
    if (_GIT_REVISION)
      set(_VIX_CLI_VERSION "${PROJECT_VERSION}-dev.${_GIT_REVISION}")
    endif()
  endif()

  if ("${_VIX_CLI_VERSION}" STREQUAL "dev" AND DEFINED PROJECT_VERSION AND NOT "${PROJECT_VERSION}" STREQUAL "")
    set(_VIX_CLI_VERSION "${PROJECT_VERSION}")
  endif()
endif()

message(STATUS "Vix CLI version: ${_VIX_CLI_VERSION}")
target_compile_definitions(vix_cli PRIVATE VIX_CLI_VERSION="${_VIX_CLI_VERSION}")

# ----------------------------------------------------
# LTO (Release only)
# ----------------------------------------------------
if (VIX_ENABLE_LTO AND CMAKE_BUILD_TYPE STREQUAL "Release")
  include(CheckIPOSupported)
  check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_msg)
  if (_ipo_ok)
    set_property(TARGET vix_cli PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  else()
    message(WARNING "[cli] IPO/LTO not supported: ${_ipo_msg}")
  endif()
endif()

# ----------------------------------------------------
# Output name + stable output directory for CI packaging
# ----------------------------------------------------
set_target_properties(vix_cli PROPERTIES
  OUTPUT_NAME vix
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}"
)

if(APPLE)
  set_target_properties(vix_cli PROPERTIES
    BUILD_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}"
    INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}"
    INSTALL_RPATH_USE_LINK_PATH TRUE
  )
elseif(UNIX)
  set_target_properties(vix_cli PROPERTIES
    BUILD_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}"
    INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR};$ORIGIN/../lib64"
    INSTALL_RPATH_USE_LINK_PATH FALSE
  )
endif()

# ----------------------------------------------------
# Install (standalone only)
# - Umbrella handles install itself
# ----------------------------------------------------
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  install(TARGETS vix_cli
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  )
  if(TARGET vix_ubsan_report_hook)
    install(TARGETS vix_ubsan_report_hook
      LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
  install(FILES
    share/completions/bash/vix
    DESTINATION share/completions/bash
  )
  install(FILES
    share/completions/zsh/_vix
    DESTINATION share/completions/zsh
  )
  install(FILES
    share/completions/fish/vix.fish
    DESTINATION share/completions/fish
  )
endif()

# ----------------------------------------------------
# Tests
# ----------------------------------------------------
if (VIX_CLI_BUILD_TESTS)
  set(BUILD_TESTING ON CACHE BOOL "" FORCE)
  enable_testing()
  add_subdirectory(tests)
endif()

message(STATUS "CLI module configured.")
message(STATUS "Executable will be: ${CMAKE_BINARY_DIR}/vix")
