#  @file CMakeLists.txt
#  @author Gaspard Kirira
#
#  Copyright 2025, Gaspard Kirira.
#  All rights reserved.
#  https://github.com/vixcpp/vix
#
#  Use of this source code is governed by a MIT license
#  that can be found in the License file.

link_libraries(vix::diagnostics)

add_executable(vix_cli_cmake_build_errors_tests
  CMakeBuildErrorsTests.cpp
  ../src/diagnostics/Presentation.cpp
  ../src/errors/build/CMakeBuildErrors.cpp
  ../src/build/BuildStyle.cpp
)

target_include_directories(vix_cli_cmake_build_errors_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

if (TARGET vix::core)
  target_link_libraries(vix_cli_cmake_build_errors_tests PRIVATE vix::core)
endif()

if (TARGET vix::json)
  target_link_libraries(vix_cli_cmake_build_errors_tests PRIVATE vix::json)
endif()

if (TARGET vix_warnings)
  target_link_libraries(vix_cli_cmake_build_errors_tests PRIVATE vix_warnings)
endif()

if (COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli_cmake_build_errors_tests)
elseif (VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli_cmake_build_errors_tests PRIVATE vix_sanitizers)
endif()

add_test(
  NAME vix_cli_cmake_build_errors_tests
  COMMAND vix_cli_cmake_build_errors_tests
)

add_executable(vix_cli_code_frame_style_tests
  CodeFrameStyleTests.cpp
  ../src/errors/CodeFrame.cpp
)
target_include_directories(vix_cli_code_frame_style_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_code_frame_style_tests COMMAND vix_cli_code_frame_style_tests)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_library(vix_cli_elf_soname_fixture SHARED ElfSonameFixture.cpp)
  set_target_properties(vix_cli_elf_soname_fixture PROPERTIES VERSION 3.0.0 SOVERSION 3)
  add_executable(vix_cli_elf_dynamic_info_tests
    ElfDynamicInfoTests.cpp ../src/build/ElfDynamicInfo.cpp)
  target_include_directories(vix_cli_elf_dynamic_info_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include)
  add_test(NAME vix_cli_elf_dynamic_info_tests
    COMMAND vix_cli_elf_dynamic_info_tests
      $<TARGET_FILE:vix_cli_elf_soname_fixture>)
endif()

add_executable(vix_cli_style_windows_macro_compile_test StyleWindowsMacroCompileTest.cpp)
target_include_directories(vix_cli_style_windows_macro_compile_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_style_windows_macro_compile_test
  COMMAND vix_cli_style_windows_macro_compile_test
)

add_executable(vix_cli_operation_progress_tests OperationProgressTests.cpp)
target_include_directories(vix_cli_operation_progress_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_operation_progress_tests PRIVATE vix::engine)
add_test(NAME vix_cli_operation_progress_tests COMMAND vix_cli_operation_progress_tests)
if(UNIX AND Python3_EXECUTABLE)
  add_executable(vix_cli_progress_history_fixture ProgressHistoryFixture.cpp)
  target_include_directories(vix_cli_progress_history_fixture PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
  target_link_libraries(vix_cli_progress_history_fixture PRIVATE vix::engine)
  add_test(NAME vix_cli_progress_history_pty
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ProgressHistoryPtyTest.py
      $<TARGET_FILE:vix_cli_progress_history_fixture>)
  set_tests_properties(vix_cli_progress_history_pty PROPERTIES TIMEOUT 30)
  add_test(NAME vix_cli_progress_resize_pty
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ProgressResizePtyTest.py
      $<TARGET_FILE:vix_cli_progress_history_fixture>)
  set_tests_properties(vix_cli_progress_resize_pty PROPERTIES TIMEOUT 30)
endif()

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_EXECUTABLE)
  add_test(NAME vix_cli_native_sdk_preparation_workflow
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/NativeSdkPreparationTest.py
      --tool $<TARGET_FILE:vix_release_tool> --compiler ${CMAKE_CXX_COMPILER})
  set_tests_properties(vix_cli_native_sdk_preparation_workflow PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
  add_test(NAME vix_cli_compiler_warnings_workflow
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CompilerWarningsCliTest.py
      --cli $<TARGET_FILE:vix_cli>)
  set_tests_properties(vix_cli_compiler_warnings_workflow PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME vix_cli_compiler_diagnostic_matrix
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CompilerDiagnosticMatrixCliTest.py
        --cli $<TARGET_FILE:vix_cli>)
    set_tests_properties(vix_cli_compiler_diagnostic_matrix PROPERTIES TIMEOUT 180)
    add_test(NAME vix_cli_compiler_warning_policy
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CompilerWarningPolicyCliTest.py
        --cli $<TARGET_FILE:vix_cli>)
    set_tests_properties(vix_cli_compiler_warning_policy PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)
    find_program(VIX_CLI_WARNING_CLANGXX NAMES clang++)
    if(VIX_CLI_WARNING_CLANGXX)
      add_test(NAME vix_cli_compiler_diagnostic_matrix_clang
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CompilerDiagnosticMatrixCliTest.py
          --cli $<TARGET_FILE:vix_cli> --compiler ${VIX_CLI_WARNING_CLANGXX})
      set_tests_properties(vix_cli_compiler_diagnostic_matrix_clang PROPERTIES TIMEOUT 180)
      add_test(NAME vix_cli_compiler_warning_policy_clang
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CompilerWarningPolicyCliTest.py
          --cli $<TARGET_FILE:vix_cli> --compiler ${VIX_CLI_WARNING_CLANGXX})
      set_tests_properties(vix_cli_compiler_warning_policy_clang PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)
    endif()
  endif()
  if(MSVC)
    add_test(NAME vix_cli_compiler_diagnostic_matrix_msvc
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CompilerDiagnosticMsvcCliTest.py
        --cli $<TARGET_FILE:vix_cli>)
    set_tests_properties(vix_cli_compiler_diagnostic_matrix_msvc PROPERTIES TIMEOUT 300)
    add_test(NAME vix_cli_compiler_warning_policy_msvc
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CompilerWarningPolicyMsvcCliTest.py
        --cli $<TARGET_FILE:vix_cli>)
    set_tests_properties(vix_cli_compiler_warning_policy_msvc PROPERTIES TIMEOUT 180)
  endif()
  add_test(NAME vix_cli_compiler_callsite_workflow
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CompilerCallsiteCliTest.py
      $<TARGET_FILE:vix_cli>)
  set_tests_properties(vix_cli_compiler_callsite_workflow PROPERTIES TIMEOUT 120)
  add_test(NAME vix_cli_global_options_workflow
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/GlobalOptionsCliTest.py
      --cli $<TARGET_FILE:vix_cli>)
  set_tests_properties(vix_cli_global_options_workflow PROPERTIES TIMEOUT 90)
  if(UNIX)
    add_test(NAME vix_cli_interactive_progress
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ProgressInteractiveCliTest.py
        --cli $<TARGET_FILE:vix_cli>)
    set_tests_properties(vix_cli_interactive_progress PROPERTIES TIMEOUT 30)
  endif()
endif()

add_executable(vix_cli_clang_gcc_parser_tests
  ClangGccParserTests.cpp
)
target_include_directories(vix_cli_clang_gcc_parser_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_clang_gcc_parser_tests COMMAND vix_cli_clang_gcc_parser_tests)

add_executable(vix_cli_diagnostic_foundations_tests
  DiagnosticFoundationsTests.cpp
  ../src/diagnostics/CompilerRulePresentation.cpp
  ../src/diagnostics/Presentation.cpp
)
target_include_directories(vix_cli_diagnostic_foundations_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
if (TARGET vix_warnings)
  target_link_libraries(vix_cli_diagnostic_foundations_tests PRIVATE vix_warnings)
endif()
if (COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli_diagnostic_foundations_tests)
elseif (VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli_diagnostic_foundations_tests PRIVATE vix_sanitizers)
endif()
add_test(NAME vix_cli_diagnostic_foundations_tests
  COMMAND vix_cli_diagnostic_foundations_tests)
if (UNIX)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if (Python3_Interpreter_FOUND)
    add_test(NAME vix_cli_diagnostic_semantic_terminal
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/DiagnosticSemanticTerminalTest.py
        $<TARGET_FILE:vix_cli>)
    set_tests_properties(vix_cli_diagnostic_semantic_terminal PROPERTIES TIMEOUT 120)
  endif()
endif()

add_executable(vix_cli_sanitizer_evidence_tests
  SanitizerEvidenceTests.cpp
  ../src/diagnostics/SanitizerEvidence.cpp
)
target_include_directories(vix_cli_sanitizer_evidence_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_sanitizer_evidence_tests PRIVATE vix::engine)
if (TARGET vix_warnings)
  target_link_libraries(vix_cli_sanitizer_evidence_tests PRIVATE vix_warnings)
endif()
if (COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli_sanitizer_evidence_tests)
elseif (VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli_sanitizer_evidence_tests PRIVATE vix_sanitizers)
endif()
add_test(NAME vix_cli_sanitizer_evidence_tests
  COMMAND vix_cli_sanitizer_evidence_tests)

add_executable(vix_cli_compiler_diagnostic_presentation_tests
  CompilerDiagnosticPresentationTests.cpp
)
target_include_directories(vix_cli_compiler_diagnostic_presentation_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(
  NAME vix_cli_compiler_diagnostic_presentation_tests
  COMMAND vix_cli_compiler_diagnostic_presentation_tests
)

add_executable(vix_cli_git_progress_parser_tests GitProgressParserTests.cpp)
target_include_directories(vix_cli_git_progress_parser_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
add_test(NAME vix_cli_git_progress_parser_tests COMMAND vix_cli_git_progress_parser_tests)

add_executable(vix_cli_project_mutation_tests ProjectMutationTests.cpp ../src/util/ProjectMutation.cpp)
target_include_directories(vix_cli_project_mutation_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
add_test(NAME vix_cli_project_mutation_tests COMMAND vix_cli_project_mutation_tests)

add_executable(vix_cli_project_discovery_tests
  ProjectDiscoveryTests.cpp
  ../src/project/ProjectDiscovery.cpp
)
target_include_directories(vix_cli_project_discovery_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_project_discovery_tests COMMAND vix_cli_project_discovery_tests)

add_executable(vix_cli_native_new_project_tests
  ../src/diagnostics/Presentation.cpp
  NativeNewProjectTests.cpp
  ../src/commands/NewCommand.cpp
  ../src/commands/InitCommand.cpp
  ../src/commands/new/NewGenerator.cpp
  ../src/commands/new/Creation.cpp
  ../src/project/ProjectDiscovery.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_new_project_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_new_project_tests COMMAND vix_cli_native_new_project_tests)

add_executable(vix_cli_target_selection_tests
  TargetSelectionTests.cpp
  ../src/project/TargetSelection.cpp
)
target_include_directories(vix_cli_target_selection_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_target_selection_tests COMMAND vix_cli_target_selection_tests)

add_executable(vix_cli_cmake_file_api_tests
  CMakeFileApiTests.cpp
  ../src/project/cmake/CMakeFileApi.cpp
  ../src/project/cmake/CTestDiscovery.cpp
  ../src/project/cmake/CMakeProjectAdapter.cpp
  ../src/project/TargetSelection.cpp
)
target_include_directories(vix_cli_cmake_file_api_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_compile_definitions(vix_cli_cmake_file_api_tests PRIVATE
  VIX_P3_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/project_file_api"
  VIX_P3_CMAKE_COMMAND="${CMAKE_COMMAND}"
)
if (TARGET vix::engine)
  target_link_libraries(vix_cli_cmake_file_api_tests PRIVATE vix::engine)
endif()
add_test(NAME vix_cli_cmake_file_api_tests COMMAND vix_cli_cmake_file_api_tests)
add_executable(vix_cli_cmake_toolchain_metadata_tests
  CMakeToolchainMetadataTests.cpp ../src/project/cmake/CMakeFileApi.cpp)
target_include_directories(vix_cli_cmake_toolchain_metadata_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_cmake_toolchain_metadata_tests PRIVATE vix::json)
add_test(NAME vix_cli_cmake_toolchain_metadata_tests COMMAND vix_cli_cmake_toolchain_metadata_tests)

add_executable(vix_cli_ctest_discovery_tests
  CTestDiscoveryTests.cpp
  ../src/project/cmake/CTestDiscovery.cpp
)
target_include_directories(vix_cli_ctest_discovery_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
if (TARGET vix::engine)
  target_link_libraries(vix_cli_ctest_discovery_tests PRIVATE vix::engine)
endif()
add_test(NAME vix_cli_ctest_discovery_tests COMMAND vix_cli_ctest_discovery_tests)

add_executable(vix_cli_test_selection_tests
  TestSelectionTests.cpp
  ../src/project/TestSelection.cpp
)
target_include_directories(vix_cli_test_selection_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_test_selection_tests COMMAND vix_cli_test_selection_tests)

add_executable(vix_cli_native_semantic_model_tests
  NativeSemanticModelTests.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_semantic_model_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_semantic_model_tests COMMAND vix_cli_native_semantic_model_tests)

add_executable(vix_cli_native_toml_parser_tests
  NativeTomlParserTests.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_toml_parser_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_toml_parser_tests COMMAND vix_cli_native_toml_parser_tests)

add_executable(vix_cli_native_canonical_hash_tests
  NativeCanonicalHashTests.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_canonical_hash_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_canonical_hash_tests COMMAND vix_cli_native_canonical_hash_tests)

add_executable(vix_cli_native_lockfile_tests
  NativeLockfileTests.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_lockfile_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_lockfile_tests COMMAND vix_cli_native_lockfile_tests)

add_executable(vix_cli_native_project_lock_state_tests
  NativeProjectLockStateTests.cpp
  ../src/project/native/ProjectLockState.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/Validation.cpp
  ../src/util/Semver.cpp
)
target_include_directories(vix_cli_native_project_lock_state_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_project_lock_state_tests COMMAND vix_cli_native_project_lock_state_tests)

add_executable(vix_cli_native_resolver_tests
  NativeResolverTests.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_resolver_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_resolver_tests COMMAND vix_cli_native_resolver_tests)

add_executable(vix_cli_native_resolution_catalog_tests
  NativeResolutionCatalogTests.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_resolution_catalog_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_resolution_catalog_tests COMMAND vix_cli_native_resolution_catalog_tests)

add_executable(vix_cli_native_metadata_acquisition_tests
  NativeMetadataAcquisitionTests.cpp
  ../src/project/native/NativeDependencyMutation.cpp
  ../src/project/native/ProjectLockState.cpp
  ../src/util/ProjectMutation.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_metadata_acquisition_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_metadata_acquisition_tests COMMAND vix_cli_native_metadata_acquisition_tests)

add_executable(vix_cli_package_user_storage_tests PackageUserStorageTests.cpp)
target_link_libraries(vix_cli_package_user_storage_tests PRIVATE vix::env)
if (TARGET vix_warnings)
  target_link_libraries(vix_cli_package_user_storage_tests PRIVATE vix_warnings)
endif()
add_test(NAME vix_cli_package_user_storage_tests COMMAND vix_cli_package_user_storage_tests)

add_executable(vix_cli_native_package_command_runtime_tests
  NativePackageCommandRuntimeTests.cpp
  ../src/diagnostics/IssueAdapters.cpp
  ../src/diagnostics/Presentation.cpp
  ../src/project/native/PackageCommandRuntime.cpp
  ../src/project/native/NativeDependencyMutation.cpp
  ../src/project/native/ProjectLockState.cpp
  ../src/util/ProjectMutation.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
  ../src/project/native/RegistryMetadataSource.cpp
  ../src/project/native/RegistrySnapshotState.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/MetadataStorage.cpp
  ../src/project/native/FilesystemMetadataStorage.cpp
  ../src/project/native/GitPackageMetadataSource.cpp
  ../src/project/native/GitPackageContentSource.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/RegistryContentTransport.cpp
)
target_link_libraries(vix_cli_native_package_command_runtime_tests PRIVATE vix::engine)

target_include_directories(vix_cli_native_package_command_runtime_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
if (TARGET vix::crypto)
  target_link_libraries(vix_cli_native_package_command_runtime_tests PRIVATE vix::crypto)
endif()
if (TARGET vix::requests)
  target_link_libraries(vix_cli_native_package_command_runtime_tests PRIVATE vix::requests)
endif()
if (TARGET vix::env)
  target_link_libraries(vix_cli_native_package_command_runtime_tests PRIVATE vix::env)
elseif (TARGET vix_env)
  target_link_libraries(vix_cli_native_package_command_runtime_tests PRIVATE vix_env)
endif()
find_package(Threads REQUIRED)
target_link_libraries(vix_cli_native_package_command_runtime_tests PRIVATE Threads::Threads vix::engine)
if (TARGET vix_warnings)
  target_link_libraries(vix_cli_native_package_command_runtime_tests PRIVATE vix_warnings)
endif()
add_test(NAME vix_cli_native_package_command_runtime_tests
  COMMAND vix_cli_native_package_command_runtime_tests)

add_executable(vix_cli_native_registry_directory_tests
  NativeRegistryDirectoryTests.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_registry_directory_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_registry_directory_tests COMMAND vix_cli_native_registry_directory_tests)

add_executable(vix_cli_native_registry_authority_tests
  NativeRegistryAuthorityTests.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_registry_authority_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_registry_authority_tests COMMAND vix_cli_native_registry_authority_tests)

add_executable(vix_cli_native_registry_snapshot_state_tests
  NativeRegistrySnapshotStateTests.cpp
  ../src/project/native/RegistrySnapshotState.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_registry_snapshot_state_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_registry_snapshot_state_tests
  COMMAND vix_cli_native_registry_snapshot_state_tests)

add_executable(vix_cli_native_registry_offline_metadata_tests
  NativeRegistryOfflineMetadataTests.cpp
  ../src/project/native/MetadataStorage.cpp
  ../src/project/native/RegistrySnapshotState.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_registry_offline_metadata_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_registry_offline_metadata_tests PRIVATE vix::env)
add_test(NAME vix_cli_native_registry_offline_metadata_tests
  COMMAND vix_cli_native_registry_offline_metadata_tests)

add_executable(vix_cli_native_registry_metadata_source_tests
  NativeRegistryMetadataSourceTests.cpp
  ../src/project/native/RegistryMetadataSource.cpp
  ../src/project/native/RegistrySnapshotState.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/MetadataStorage.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_registry_metadata_source_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_registry_metadata_source_tests PRIVATE vix::env)
if (TARGET vix::crypto)
  target_link_libraries(vix_cli_native_registry_metadata_source_tests PRIVATE vix::crypto)
endif()
if (TARGET vix::requests)
  target_link_libraries(vix_cli_native_registry_metadata_source_tests PRIVATE vix::requests)
endif()
add_test(NAME vix_cli_native_registry_metadata_source_tests
  COMMAND vix_cli_native_registry_metadata_source_tests)

add_executable(vix_cli_native_filesystem_metadata_storage_tests
  NativeFilesystemMetadataStorageTests.cpp
  ../src/project/native/FilesystemMetadataStorage.cpp
  ../src/project/native/MetadataStorage.cpp
  ../src/project/native/RegistrySnapshotState.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_filesystem_metadata_storage_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_filesystem_metadata_storage_tests PRIVATE vix::env)
add_test(NAME vix_cli_native_filesystem_metadata_storage_tests
  COMMAND vix_cli_native_filesystem_metadata_storage_tests)

add_executable(vix_cli_native_package_content_store_tests
  NativePackageContentStoreTests.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/MetadataStorage.cpp
  ../src/project/native/RegistrySnapshotState.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_package_content_store_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_package_content_store_tests PRIVATE vix::env)
add_test(NAME vix_cli_native_package_content_store_tests
  COMMAND vix_cli_native_package_content_store_tests)

add_executable(vix_cli_native_package_content_digest_tests
  NativePackageContentDigestTests.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_package_content_digest_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_native_package_content_digest_tests
  COMMAND vix_cli_native_package_content_digest_tests)

add_executable(vix_cli_native_filesystem_package_content_store_tests
  NativeFilesystemPackageContentStoreTests.cpp
  ../src/project/native/FilesystemPackageContentStore.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_filesystem_package_content_store_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_filesystem_package_content_store_tests PRIVATE Threads::Threads)
add_test(NAME vix_cli_native_filesystem_package_content_store_tests
  COMMAND vix_cli_native_filesystem_package_content_store_tests)

add_executable(vix_cli_native_package_materialization_tests
  NativePackageMaterializationTests.cpp
  ../src/project/native/PackageMaterialization.cpp
  ../src/project/native/FilesystemPackageContentStore.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_package_materialization_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_package_materialization_tests PRIVATE Threads::Threads)
add_test(NAME vix_cli_native_package_materialization_tests
  COMMAND vix_cli_native_package_materialization_tests)

add_executable(vix_cli_native_package_install_tests
  NativePackageInstallTests.cpp
  ../src/project/native/NativePackageInstall.cpp
  ../src/project/native/MetadataStorage.cpp
  ../src/project/native/FilesystemMetadataStorage.cpp
  ../src/project/native/RegistrySnapshotState.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/PackageContentAcquisition.cpp
  ../src/project/native/PackageMaterialization.cpp
  ../src/project/native/FilesystemPackageContentStore.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/ProjectLockState.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_package_install_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_package_install_tests PRIVATE vix::env)
add_test(NAME vix_cli_native_package_install_tests
  COMMAND vix_cli_native_package_install_tests)

add_executable(vix_cli_native_package_build_graph_tests
  NativePackageBuildGraphTests.cpp
  ../src/project/native/PackageBuildGraph.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/ProjectLockState.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_package_build_graph_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
if (TARGET vix::engine)
  target_link_libraries(vix_cli_native_package_build_graph_tests PRIVATE vix::engine)
endif()
target_compile_definitions(vix_cli_native_package_build_graph_tests PRIVATE
  VIX_PACKAGE_BUILD_CMAKE_COMMAND="${CMAKE_COMMAND}"
  VIX_PACKAGE_BUILD_CTEST_COMMAND="${CMAKE_CTEST_COMMAND}"
  VIX_PACKAGE_BUILD_TEST_ARGUMENTS_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/native/TestArguments.cpp"
)
add_test(NAME vix_cli_native_package_build_graph_tests
  COMMAND vix_cli_native_package_build_graph_tests)

add_executable(vix_cli_native_package_platform_context_tests
  NativePackagePlatformContextTests.cpp
  ../src/project/native/PackageBuildGraph.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/ProjectLockState.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_package_platform_context_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_native_package_platform_context_tests PRIVATE vix::engine)
add_test(NAME vix_cli_native_package_platform_context_tests COMMAND vix_cli_native_package_platform_context_tests)
set_tests_properties(vix_cli_native_package_platform_context_tests PROPERTIES TIMEOUT 30)

add_executable(vix_cli_native_package_content_acquisition_tests
  NativePackageContentAcquisitionTests.cpp
  ../src/project/native/PackageContentAcquisition.cpp
  ../src/project/native/RegistryContentTransport.cpp
  ../src/project/native/FilesystemPackageContentStore.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_package_content_acquisition_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
if (TARGET vix::requests)
  target_link_libraries(vix_cli_native_package_content_acquisition_tests PRIVATE vix::requests)
endif()
add_test(NAME vix_cli_native_package_content_acquisition_tests
  COMMAND vix_cli_native_package_content_acquisition_tests)

add_executable(vix_cli_native_development_runtime_tests
  NativeDevelopmentRuntimeTests.cpp
  NativeSharedPackageBuildTests.cpp
  NativePackageSourceProjectionTests.cpp
  ../tools/vix-package-source/NativePackageSourceProjection.cpp
  ../src/diagnostics/IssueAdapters.cpp
  ../src/diagnostics/Presentation.cpp
  ../src/project/ProjectDiscovery.cpp
  ../src/project/TargetSelection.cpp
  ../src/project/TestSelection.cpp
  ../src/project/cmake/CMakeFileApi.cpp
  ../src/project/cmake/CMakeProjectAdapter.cpp
  ../src/project/cmake/CTestDiscovery.cpp
  ../src/project/cmake/CTestExecution.cpp
  ../src/project/native/NativeDevelopmentRuntime.cpp
  ../src/project/native/NativeBuildPlanner.cpp
  ../src/build/ElfDynamicInfo.cpp
  ../src/build/StandaloneArtifactPublication.cpp
  ../src/util/Hash.cpp
  ../src/util/Fs.cpp
  ../src/project/native/SdkUsage.cpp
  ../src/project/native/NativeBuildState.cpp
  ../src/util/ProjectMutation.cpp
  ../src/project/native/NativePackageInstallCommand.cpp
  ../src/project/native/NativePackageInstall.cpp
  ../src/project/native/PackageCommandRuntime.cpp
  ../src/project/native/NativeDependencyMutation.cpp
  ../src/util/ProjectMutation.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/Resolver.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
  ../src/project/native/RegistryMetadataSource.cpp
  ../src/project/native/RegistrySnapshotState.cpp
  ../src/project/native/RegistryAuthority.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/MetadataStorage.cpp
  ../src/project/native/FilesystemMetadataStorage.cpp
  ../src/project/native/GitPackageMetadataSource.cpp
  ../src/project/native/GitPackageContentSource.cpp
  ../src/project/native/PackageContentAcquisition.cpp
  ../src/project/native/RegistryContentTransport.cpp
  ../src/project/native/PackageMaterialization.cpp
  ../src/project/native/FilesystemPackageContentStore.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/ProjectLockState.cpp
  ../src/project/native/PackageBuildGraph.cpp
)
target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE vix::engine)

target_include_directories(vix_cli_native_development_runtime_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
if (TARGET vix::engine)
  target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE vix::engine)
endif()
if (TARGET vix::json)
  target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE vix::json)
endif()
if (TARGET vix::crypto)
  target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE vix::crypto)
endif()
if (TARGET vix::requests)
  target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE vix::requests)
endif()
if (TARGET vix::env)
  target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE vix::env)
elseif (TARGET vix_env)
  target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE vix_env)
endif()
if (TARGET vix_warnings)
  target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE vix_warnings)
endif()
find_package(Threads REQUIRED)
target_link_libraries(vix_cli_native_development_runtime_tests PRIVATE Threads::Threads)

if(MSVC)
  set(VIX_CLI_PACKAGE_TEST_C_COMPILER "${CMAKE_CXX_COMPILER}")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  find_program(VIX_CLI_PACKAGE_TEST_C_COMPILER NAMES gcc cc REQUIRED)
else()
  find_program(VIX_CLI_PACKAGE_TEST_C_COMPILER NAMES clang cc REQUIRED)
endif()
target_compile_definitions(vix_cli_native_development_runtime_tests PRIVATE
  VIX_ENGINE_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
  VIX_ENGINE_TEST_C_COMPILER="${VIX_CLI_PACKAGE_TEST_C_COMPILER}")
add_test(NAME vix_cli_native_shared_package_build_tests
  COMMAND vix_cli_native_development_runtime_tests --shared-package-cache)
set_tests_properties(vix_cli_native_shared_package_build_tests PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
add_test(NAME vix_cli_native_package_source_projection_tests
  COMMAND vix_cli_native_development_runtime_tests --package-source-projection)
set_tests_properties(vix_cli_native_package_source_projection_tests PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
add_dependencies(vix_cli_native_development_runtime_tests vix_package_source_tool)
set_source_files_properties(NativePackageSourceProjectionTests.cpp PROPERTIES
  COMPILE_DEFINITIONS "VIX_PACKAGE_SOURCE_TOOL=\"$<TARGET_FILE:vix_package_source_tool>\"")
get_filename_component(_vix_integration_source "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
if(EXISTS "${_vix_integration_source}/tests/native_package_preparation.py")
  find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)
  add_test(NAME vix_cli_native_package_source_preparation_test
    COMMAND "${Python3_EXECUTABLE}" -B "${_vix_integration_source}/tests/native_package_preparation.py"
      --tool "$<TARGET_FILE:vix_package_source_tool>")
  add_test(NAME vix_cli_source_snapshot_preparation_test
    COMMAND "${Python3_EXECUTABLE}" -B "${_vix_integration_source}/tests/bootstrap_source_preparation.py")
  set_tests_properties(vix_cli_native_package_source_preparation_test vix_cli_source_snapshot_preparation_test
    PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()


add_test(NAME vix_cli_native_development_runtime_tests
  COMMAND vix_cli_native_development_runtime_tests)
set_tests_properties(vix_cli_native_development_runtime_tests PROPERTIES
  ENVIRONMENT "VIX_NATIVE_ENGINE_PLANNER=0")
add_test(NAME vix_cli_native_build_state_clean
  COMMAND ${CMAKE_COMMAND} -E env VIX_NATIVE_ENGINE_PLANNER=0
    bash ${CMAKE_CURRENT_SOURCE_DIR}/NativeBuildStateCleanCliTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_native_run_fast_path
  COMMAND ${CMAKE_COMMAND} -E env VIX_NATIVE_ENGINE_PLANNER=0
    bash ${CMAKE_CURRENT_SOURCE_DIR}/NativeRunFastPathCliTest.sh ${CMAKE_BINARY_DIR}/vix)
if (UNIX AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME vix_cli_native_engine_planner
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/NativeEnginePlannerCliTest.sh ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_engine_planner PROPERTIES TIMEOUT 120)
  add_test(NAME vix_cli_native_engine_concurrent_build
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeEngineConcurrentBuildCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_engine_concurrent_build PROPERTIES TIMEOUT 90)
  # Independent publication contracts retain individual timeout and failure
  # reporting. Every case owns its own temporary project and package state.
  foreach(link_identity_case IN ITEMS
      test_archive_members_are_stable_across_cold_builds_and_restoration
      test_artifacts_cannot_overwrite_another_targets_receipt
      test_c_sources_use_the_selected_c_driver_and_restore_linked_inputs
      test_compile_failure_then_cached_restore_relinks
      test_compiler_probe_interruption_reaps_children
      test_conflicting_target_artifacts_are_rejected_before_execution
      test_executable_restores_headers_sources_and_publication_evidence
      test_failed_archive_after_restore_requires_retry
      test_failed_link_after_restore_requires_retry_in_new_process
      test_format_two_requires_the_native_backend
      test_interface_requirements_do_not_apply_to_their_owner
      test_interrupted_link_does_not_certify_old_artifact
      test_legacy_link_receipt_is_requalified_without_compilation
      test_link_input_changed_after_planning_is_rejected
      test_link_staging_cannot_alias_a_declared_artifact
      test_lock_created_during_compilation_rejects_publication
      test_manifest_changed_during_compilation_rejects_publication
      test_private_shared_inputs_survive_independent_dependency_builds
      test_pure_c_does_not_require_an_unused_cxx_compiler
      test_relative_archiver_selection_matches_execution
      test_relative_compiler_selection_matches_execution
      test_static_shared_and_transitive_consumers_follow_restored_bytes
  )
    add_test(NAME vix_cli_native_linked_artifact_identity.${link_identity_case}
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeLinkedArtifactIdentityCliTest.py
        ${CMAKE_BINARY_DIR}/vix NativeLinkedArtifactIdentity.${link_identity_case} -v)
    set_tests_properties(vix_cli_native_linked_artifact_identity.${link_identity_case} PROPERTIES TIMEOUT 180)
  endforeach()
  add_test(NAME vix_cli_native_project_authority
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeProjectAuthorityCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_project_authority PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
  add_test(NAME vix_cli_native_workspace
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeWorkspaceCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_workspace PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_dependency_paths
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeDependencyPathsCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_dependency_paths PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_test_properties
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeTestPropertiesCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_test_properties PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_system_requirements
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeSystemRequirementsCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_system_requirements PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_link_options
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeLinkOptionsCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_link_options PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_language_requirements
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeLanguageRequirementsCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_language_requirements PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_features
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeFeaturesCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_features PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_source_groups
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeSourceGroupsCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_source_groups PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_configured_headers
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeConfiguredHeadersCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_configured_headers PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_ipo
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeInterproceduralOptimizationCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_ipo PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_generator_stdout
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeGeneratorStdoutCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_generator_stdout PROPERTIES TIMEOUT 120)
  add_test(NAME vix_cli_native_artifact_emission
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeArtifactEmissionCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_artifact_emission PROPERTIES TIMEOUT 120)
  add_test(NAME vix_cli_native_sdk_project
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeSdkProjectCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_sdk_project PROPERTIES TIMEOUT 120)
  add_executable(vix_cli_compiler_relay_fixture fixtures/CompilerRelay.cpp)
  target_link_libraries(vix_cli_compiler_relay_fixture PRIVATE vix::engine vix::env)
  target_compile_definitions(vix_cli_compiler_relay_fixture PRIVATE VIX_TEST_RELAY_COMPILER="${CMAKE_CXX_COMPILER}")
  add_test(NAME vix_cli_direct_script_toolchain
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/DirectScriptToolchainCliTest.py ${CMAKE_BINARY_DIR}/vix $<TARGET_FILE:vix_cli_compiler_relay_fixture>)
  set_tests_properties(vix_cli_direct_script_toolchain PROPERTIES TIMEOUT 120)
  find_program(VIX_CLI_TEST_FOREIGN_CLANG NAMES clang++-19 clang++-18 clang++-17 clang++)
  if(VIX_CLI_TEST_FOREIGN_CLANG)
    add_executable(vix_cli_clang_relay_fixture fixtures/CompilerRelay.cpp)
    target_link_libraries(vix_cli_clang_relay_fixture PRIVATE vix::engine vix::env)
    target_compile_definitions(vix_cli_clang_relay_fixture PRIVATE VIX_TEST_RELAY_COMPILER="${VIX_CLI_TEST_FOREIGN_CLANG}")
    add_test(NAME vix_cli_direct_script_toolchain_clang
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/DirectScriptToolchainCliTest.py ${CMAKE_BINARY_DIR}/vix $<TARGET_FILE:vix_cli_clang_relay_fixture>)
    set_tests_properties(vix_cli_direct_script_toolchain_clang PROPERTIES TIMEOUT 120)
    add_test(NAME vix_cli_native_foreign_emission
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeForeignEmissionCliTest.py ${CMAKE_BINARY_DIR}/vix ${VIX_CLI_TEST_FOREIGN_CLANG})
    set_tests_properties(vix_cli_native_foreign_emission PROPERTIES TIMEOUT 180)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      find_program(VIX_CLI_TEST_APPLE_LINKER NAMES ld64.lld lld lld-19 lld-18)
      find_program(VIX_CLI_TEST_APPLE_ARCHIVER NAMES llvm-ar llvm-ar-19 llvm-ar-18)
      if(VIX_CLI_TEST_APPLE_LINKER AND VIX_CLI_TEST_APPLE_ARCHIVER)
        add_test(NAME vix_cli_native_apple_toolchain
          COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeAppleToolchainCliTest.py
            $<TARGET_FILE:vix_cli> ${VIX_CLI_TEST_FOREIGN_CLANG} ${VIX_CLI_TEST_APPLE_LINKER} ${VIX_CLI_TEST_APPLE_ARCHIVER})
        set_tests_properties(vix_cli_native_apple_toolchain PROPERTIES TIMEOUT 90)
      endif()
    endif()
    find_program(VIX_CLI_TEST_WASM_LINKER NAMES wasm-ld wasm-ld-19 wasm-ld-18)
    find_program(VIX_CLI_TEST_WASI_ARCHIVER NAMES llvm-ar llvm-ar-19 llvm-ar-18)
    if(VIX_CLI_TEST_WASM_LINKER AND VIX_CLI_TEST_WASI_ARCHIVER)
      add_test(NAME vix_cli_native_wasi_toolchain
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeWasiToolchainCliTest.py
          --cli $<TARGET_FILE:vix_cli> --compiler ${VIX_CLI_TEST_FOREIGN_CLANG}
          --linker ${VIX_CLI_TEST_WASM_LINKER} --archiver ${VIX_CLI_TEST_WASI_ARCHIVER})
      set_tests_properties(vix_cli_native_wasi_toolchain PROPERTIES TIMEOUT 120)
    endif()
  endif()

  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    find_program(VIX_CLI_TEST_CROSS_CXX NAMES aarch64-linux-gnu-g++)
    find_program(VIX_CLI_TEST_CROSS_C NAMES aarch64-linux-gnu-gcc)
    find_program(VIX_CLI_TEST_CROSS_AR NAMES aarch64-linux-gnu-ar)
    if(VIX_CLI_TEST_CROSS_CXX AND VIX_CLI_TEST_CROSS_C AND VIX_CLI_TEST_CROSS_AR)
      add_test(NAME vix_cli_native_cross_target
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeCrossTargetCliTest.py ${CMAKE_BINARY_DIR}/vix
          ${VIX_CLI_TEST_CROSS_CXX} ${VIX_CLI_TEST_CROSS_C} ${VIX_CLI_TEST_CROSS_AR} ${CMAKE_CXX_COMPILER})
      set_tests_properties(vix_cli_native_cross_target PROPERTIES TIMEOUT 120)
    endif()
  endif()
  add_test(NAME vix_cli_native_compile_fail
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeCompileFailCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_compile_fail PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_compile_requirements
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeCompileRequirementsCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_compile_requirements PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_native_imported_library
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeImportedLibraryCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_imported_library PROPERTIES TIMEOUT 240)
  add_test(NAME vix_cli_native_engine_system_header
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeEngineSystemHeaderCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_engine_system_header PROPERTIES TIMEOUT 60)
  add_test(NAME vix_cli_native_default_interactive
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeDefaultInteractiveCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_default_interactive PROPERTIES TIMEOUT 60)
endif()
if (UNIX)
  add_test(NAME vix_cli_native_dev_lifecycle
    COMMAND ${CMAKE_COMMAND} -E env VIX_NATIVE_ENGINE_PLANNER=0
      bash ${CMAKE_CURRENT_SOURCE_DIR}/NativeDevLifecycleCliTest.sh ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_dev_lifecycle PROPERTIES TIMEOUT 120)
  add_test(NAME vix_cli_native_engine_dev_lifecycle
    COMMAND ${CMAKE_COMMAND} -E env VIX_NATIVE_ENGINE_PLANNER=1
      bash ${CMAKE_CURRENT_SOURCE_DIR}/NativeDevLifecycleCliTest.sh ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_native_engine_dev_lifecycle PROPERTIES TIMEOUT 120)
endif()
add_test(NAME vix_cli_run_advanced_options_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/run/RunAdvancedOptionsContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_executable(vix_cli_advanced_argument_groups_tests AdvancedArgumentGroupsTests.cpp)
add_test(NAME vix_cli_advanced_argument_groups_tests
  COMMAND vix_cli_advanced_argument_groups_tests)
add_test(NAME vix_cli_external_cmake_build_state
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/ExternalCMakeBuildStateCliTest.sh ${CMAKE_BINARY_DIR}/vix)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME vix_cli_external_cmake_presets
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ExternalCMakePresetsCliTest.py ${CMAKE_BINARY_DIR}/vix)
set_tests_properties(vix_cli_external_cmake_presets PROPERTIES TIMEOUT 600)
if(UNIX)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME vix_cli_tests_watch_lifecycle
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/TestsWatchLifecycleCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_tests_watch_lifecycle PROPERTIES TIMEOUT 90)
endif()

add_test(NAME vix_cli_tests_command_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/TestsCommandContractCliTest.sh ${CMAKE_BINARY_DIR}/vix)

add_executable(vix_cli_native_git_package_content_source_tests
  NativeGitPackageContentSourceTests.cpp
  ../src/project/native/PackageContentAcquisition.cpp
  ../src/project/native/FilesystemPackageContentStore.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/GitPackageContentSource.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/RegistryDirectory.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_link_libraries(vix_cli_native_git_package_content_source_tests PRIVATE vix::engine)

target_include_directories(vix_cli_native_git_package_content_source_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
find_package(Threads REQUIRED)
target_link_libraries(vix_cli_native_git_package_content_source_tests PRIVATE Threads::Threads)
add_test(NAME vix_cli_native_git_package_content_source_tests
  COMMAND vix_cli_native_git_package_content_source_tests)

add_executable(vix_cli_native_git_package_metadata_source_tests
  NativeGitPackageMetadataSourceTests.cpp
  ../src/project/native/GitPackageMetadataSource.cpp
  ../src/project/native/GitPackageContentSource.cpp
  ../src/project/native/MetadataAcquisition.cpp
  ../src/project/native/ResolutionCatalog.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_link_libraries(vix_cli_native_git_package_metadata_source_tests PRIVATE vix::engine)

target_include_directories(vix_cli_native_git_package_metadata_source_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_git_package_metadata_source_tests PRIVATE Threads::Threads)
add_test(NAME vix_cli_native_git_package_metadata_source_tests
  COMMAND vix_cli_native_git_package_metadata_source_tests)

add_executable(vix_cli_ctest_execution_tests
  CTestExecutionTests.cpp
  ../src/project/cmake/CTestExecution.cpp
)
target_include_directories(vix_cli_ctest_execution_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_ctest_execution_tests COMMAND vix_cli_ctest_execution_tests)

add_test(
  NAME vix_cli_tests_target_migration_tests
  COMMAND ${CMAKE_COMMAND}
    -DVIX_CLI_EXECUTABLE=$<TARGET_FILE:vix_cli>
    -DVIX_P7_FIXTURE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/project_ctest_execution
    -DVIX_P7_FAILURE_FIXTURE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/project_ctest_failure
    -P ${CMAKE_CURRENT_SOURCE_DIR}/TestsTargetMigrationTest.cmake
)

add_executable(vix_cli_dev_command_forwarding_tests
  ../src/diagnostics/Presentation.cpp
  DevCommandForwardingTests.cpp
  ../src/commands/DevCommand.cpp
)
target_include_directories(vix_cli_dev_command_forwarding_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME vix_cli_dev_command_forwarding_tests COMMAND vix_cli_dev_command_forwarding_tests)

add_test(
  NAME vix_cli_build_target_migration_tests
  COMMAND ${CMAKE_COMMAND}
    -DVIX_CLI_EXECUTABLE=$<TARGET_FILE:vix_cli>
    -DVIX_P5_FIXTURE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/project_file_api
    -P ${CMAKE_CURRENT_SOURCE_DIR}/BuildTargetMigrationTest.cmake
)

add_test(
  NAME vix_cli_run_target_migration_tests
  COMMAND ${CMAKE_COMMAND}
    -DVIX_CLI_EXECUTABLE=$<TARGET_FILE:vix_cli>
    -DVIX_P6_FIXTURE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/project_file_api
    -P ${CMAKE_CURRENT_SOURCE_DIR}/RunTargetMigrationTest.cmake
)

file(GLOB VIX_COMPILER_DIAGNOSTIC_RULE_SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/errors/rules/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/errors/template/*.cpp"
)

add_executable(vix_cli_runtime_diagnostics_tests
  RuntimeDiagnosticsTests.cpp
  ../src/diagnostics/CompilerRulePresentation.cpp
  ../src/diagnostics/Presentation.cpp
  ../src/errors/RawLogDetectors.cpp
  ../src/errors/ErrorPipeline.cpp
  ../src/errors/CodeFrame.cpp
  ${VIX_COMPILER_DIAGNOSTIC_RULE_SOURCES}
)

target_include_directories(vix_cli_runtime_diagnostics_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

if (TARGET vix::env)
  target_link_libraries(vix_cli_runtime_diagnostics_tests PRIVATE vix::env)
elseif (TARGET vix_env)
  target_link_libraries(vix_cli_runtime_diagnostics_tests PRIVATE vix_env)
endif()

if (TARGET vix_warnings)
  target_link_libraries(vix_cli_runtime_diagnostics_tests PRIVATE vix_warnings)
endif()

add_test(
  NAME vix_cli_runtime_diagnostics_tests
  COMMAND vix_cli_runtime_diagnostics_tests
)

find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)
add_test(NAME vix_cli_argument_diagnostics
  COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/ArgumentDiagnosticsTest.py
    $<TARGET_FILE:vix_cli>)

add_executable(vix_cli_package_hash_tests
  PackageHashTests.cpp
  ../src/util/Hash.cpp
  ../src/util/Fs.cpp
)

target_include_directories(vix_cli_package_hash_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

if (TARGET vix::crypto)
  target_link_libraries(vix_cli_package_hash_tests PRIVATE vix::crypto)
endif()

if (TARGET vix::env)
  target_link_libraries(vix_cli_package_hash_tests PRIVATE vix::env)
elseif (TARGET vix_env)
  target_link_libraries(vix_cli_package_hash_tests PRIVATE vix_env)
endif()

if (TARGET vix_warnings)
  target_link_libraries(vix_cli_package_hash_tests PRIVATE vix_warnings)
endif()

if (COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli_package_hash_tests)
elseif (VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli_package_hash_tests PRIVATE vix_sanitizers)
endif()

add_test(
  NAME vix_cli_package_hash_tests
  COMMAND vix_cli_package_hash_tests
)

add_executable(vix_cli_build_task_process_executor_tests
  BuildTaskProcessExecutorTests.cpp
  ../src/build/BuildTaskProcessExecutor.cpp
)

target_include_directories(vix_cli_build_task_process_executor_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

if (TARGET vix::engine)
  target_link_libraries(vix_cli_build_task_process_executor_tests PRIVATE vix::engine)
endif()

if (TARGET vix_warnings)
  target_link_libraries(vix_cli_build_task_process_executor_tests PRIVATE vix_warnings)
endif()

if (COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli_build_task_process_executor_tests)
elseif (VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli_build_task_process_executor_tests PRIVATE vix_sanitizers)
endif()

add_test(
  NAME vix_cli_build_task_process_executor_tests
  COMMAND vix_cli_build_task_process_executor_tests
)

add_executable(vix_cli_build_context_compat_tests
  BuildContextCompatTests.cpp
)

target_include_directories(vix_cli_build_context_compat_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

if (TARGET vix::engine)
  target_link_libraries(vix_cli_build_context_compat_tests PRIVATE vix::engine)
endif()

if (TARGET vix_warnings)
  target_link_libraries(vix_cli_build_context_compat_tests PRIVATE vix_warnings)
endif()

if (COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli_build_context_compat_tests)
elseif (VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli_build_context_compat_tests PRIVATE vix_sanitizers)
endif()

add_test(
  NAME vix_cli_build_context_compat_tests
  COMMAND vix_cli_build_context_compat_tests
)

add_executable(vix_cli_build_tool_args_tests
  BuildToolArgsTests.cpp
)

target_include_directories(vix_cli_build_tool_args_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

if (TARGET vix::engine)
  target_link_libraries(vix_cli_build_tool_args_tests PRIVATE vix::engine)
endif()

if (TARGET vix_warnings)
  target_link_libraries(vix_cli_build_tool_args_tests PRIVATE vix_warnings)
endif()

if (COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli_build_tool_args_tests)
elseif (VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli_build_tool_args_tests PRIVATE vix_sanitizers)
endif()

add_test(
  NAME vix_cli_build_tool_args_tests
  COMMAND vix_cli_build_tool_args_tests
)

add_executable(vix_cli_tool_identity_tests
  ToolIdentityTests.cpp
  ../src/util/Fs.cpp
)
target_include_directories(vix_cli_tool_identity_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_tool_identity_tests PRIVATE vix::engine vix::env)
add_test(NAME vix_cli_tool_identity_tests COMMAND vix_cli_tool_identity_tests)

add_test(
  NAME vix_cli_build_tool_cli_compat
  COMMAND
    bash
    ${CMAKE_CURRENT_SOURCE_DIR}/BuildToolCliCompatTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_build_planning_compat
  COMMAND
    bash
    ${CMAKE_CURRENT_SOURCE_DIR}/BuildPlanningCompatTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_retired_build_watch_options
  COMMAND
    bash
    ${CMAKE_CURRENT_SOURCE_DIR}/BuildWatchCliTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_build_progress
  COMMAND
    bash
    ${CMAKE_CURRENT_SOURCE_DIR}/BuildProgressCliTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_install_rejects_package_selector
  COMMAND
    ${CMAKE_CURRENT_SOURCE_DIR}/GlobalInstallOviTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_git_dependency_legacy_syntax_rejected
  COMMAND
    ${CMAKE_CURRENT_SOURCE_DIR}/GitDependenciesTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_mutation_command_contracts
  COMMAND
    bash
    ${CMAKE_CURRENT_SOURCE_DIR}/MutationCommandContractsTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_run_script_dependency_path
  COMMAND
    ${CMAKE_CURRENT_SOURCE_DIR}/RunScriptDependencyPathTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_run_single_cpp_cache
  COMMAND
    bash
    ${CMAKE_CURRENT_SOURCE_DIR}/RunSingleCppCacheCliTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_run_sanitized_output
  COMMAND
    bash
    ${CMAKE_CURRENT_SOURCE_DIR}/RunSanitizedOutputCliTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_executable(vix_cli_native_package_publication_tests
  ../src/diagnostics/Presentation.cpp
  NativePackagePublicationTests.cpp
  ../src/project/native/PackagePublication.cpp
  ../src/project/native/PackageContentDigest.cpp
  ../src/project/native/PackageContentStore.cpp
  ../src/project/native/Lockfile.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/TomlParser.cpp
  ../src/project/native/Validation.cpp
)
target_include_directories(vix_cli_native_package_publication_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_native_package_publication_tests PRIVATE vix::engine)
if (TARGET vix::requests)
  target_link_libraries(vix_cli_native_package_publication_tests PRIVATE vix::requests)
endif()
if (TARGET vix::json)
  target_link_libraries(vix_cli_native_package_publication_tests PRIVATE vix::json)
endif()
if (TARGET vix::env)
  target_link_libraries(vix_cli_native_package_publication_tests PRIVATE vix::env)
elseif (TARGET vix_env)
  target_link_libraries(vix_cli_native_package_publication_tests PRIVATE vix_env)
endif()
if (TARGET vix_warnings)
  target_link_libraries(vix_cli_native_package_publication_tests PRIVATE vix_warnings)
endif()
add_test(NAME vix_cli_native_package_publication_tests
  COMMAND vix_cli_native_package_publication_tests)

# The protocol reference is deliberately a Linux-only test fixture. It uses a
# disposable HTTPS authority and the actual vix CLI executable; it is not a
# production Registry service or runtime dependency.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)
  find_program(VIX_REGISTRY_REFERENCE_OPENSSL openssl REQUIRED)
  add_executable(vix_cli_registry_reference_signer RegistryReferenceSigner.cpp)
  target_link_libraries(vix_cli_registry_reference_signer PRIVATE vix::crypto)
  if (COMMAND vix_enable_cli_warnings)
    vix_enable_cli_warnings(vix_cli_registry_reference_signer)
  elseif (TARGET vix_warnings)
    target_link_libraries(vix_cli_registry_reference_signer PRIVATE vix_warnings)
  endif()
  set(VIX_CLI_TEST_ANDROID_TOOLCHAIN "" CACHE PATH "Installed Android NDK prebuilt toolchain for targeted CLI tests")
  if(VIX_CLI_TEST_ANDROID_TOOLCHAIN)
    add_test(NAME vix_cli_external_android_toolchain
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ExternalAndroidToolchainCliTest.py
        --cli $<TARGET_FILE:vix_cli> --toolchain "${VIX_CLI_TEST_ANDROID_TOOLCHAIN}")
    set_tests_properties(vix_cli_external_android_toolchain PROPERTIES TIMEOUT 180)
    add_test(NAME vix_cli_native_android_toolchain
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeAndroidToolchainCliTest.py
        --cli $<TARGET_FILE:vix_cli> --signer $<TARGET_FILE:vix_cli_registry_reference_signer>
        --toolchain "${VIX_CLI_TEST_ANDROID_TOOLCHAIN}")
    set_tests_properties(vix_cli_native_android_toolchain PROPERTIES TIMEOUT 180)
    add_test(NAME vix_cli_native_android_ipo_toolchain
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeAndroidToolchainCliTest.py
        --cli $<TARGET_FILE:vix_cli> --signer $<TARGET_FILE:vix_cli_registry_reference_signer>
        --toolchain "${VIX_CLI_TEST_ANDROID_TOOLCHAIN}" --ipo)
    set_tests_properties(vix_cli_native_android_ipo_toolchain PROPERTIES TIMEOUT 180)
    add_test(NAME vix_cli_native_android_sanitizer_toolchain
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NativeAndroidToolchainCliTest.py
        --cli $<TARGET_FILE:vix_cli> --signer $<TARGET_FILE:vix_cli_registry_reference_signer>
        --toolchain "${VIX_CLI_TEST_ANDROID_TOOLCHAIN}" --sanitizers)
    set_tests_properties(vix_cli_native_android_sanitizer_toolchain PROPERTIES TIMEOUT 120)
  endif()
  add_test(NAME vix_cli_registry_reference_authority_tests
    COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/RegistryReferenceAuthority.py
      --unit-only --signer $<TARGET_FILE:vix_cli_registry_reference_signer>)
  add_test(NAME vix_cli_registry_publish_consume_e2e
    COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/RegistryReferenceAuthority.py
      --cli $<TARGET_FILE:vix_cli>
      --signer $<TARGET_FILE:vix_cli_registry_reference_signer>
      --openssl ${VIX_REGISTRY_REFERENCE_OPENSSL})
  set_tests_properties(vix_cli_registry_publish_consume_e2e PROPERTIES TIMEOUT 240)
  add_test(NAME vix_cli_dependency_workflow
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/DependencyWorkflowTest.py
      --cli $<TARGET_FILE:vix_cli>
      --signer $<TARGET_FILE:vix_cli_registry_reference_signer>)
  set_tests_properties(vix_cli_dependency_workflow PROPERTIES TIMEOUT 240)
  add_test(NAME vix_cli_mixed_source_workflow
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/MixedSourceWorkflowTest.py
      --cli $<TARGET_FILE:vix_cli>
      --signer $<TARGET_FILE:vix_cli_registry_reference_signer>)
  set_tests_properties(vix_cli_mixed_source_workflow PROPERTIES TIMEOUT 240)
  add_test(NAME vix_cli_git_first_workflow
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/GitFirstWorkflowTest.py
      --cli $<TARGET_FILE:vix_cli>)
  set_tests_properties(vix_cli_git_first_workflow PROPERTIES TIMEOUT 240)


endif()

add_executable(vix_cli_distribution_foundation_tests
  DistributionTests.cpp
  ../src/distribution/Distribution.cpp
  ../src/distribution/Runtime.cpp
  ../src/distribution/Archive.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/Validation.cpp
  ../src/util/Semver.cpp
)
target_include_directories(vix_cli_distribution_foundation_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
if (TARGET vix::crypto)
  target_link_libraries(vix_cli_distribution_foundation_tests PRIVATE vix::crypto)
endif()
if (TARGET vix::requests)
  target_link_libraries(vix_cli_distribution_foundation_tests PRIVATE vix::requests)
endif()
target_link_libraries(vix_cli_distribution_foundation_tests PRIVATE vix::engine vix::env ZLIB::ZLIB)
if (TARGET vix_warnings)
  target_link_libraries(vix_cli_distribution_foundation_tests PRIVATE vix_warnings)
endif()
if(WIN32)
  target_link_libraries(vix_cli_distribution_foundation_tests PRIVATE advapi32)
endif()
add_test(NAME vix_cli_distribution_foundation_tests
  COMMAND vix_cli_distribution_foundation_tests)

add_executable(vix_cli_distribution_archive_tests
  DistributionArchiveTests.cpp
  ../src/distribution/Archive.cpp
)
target_include_directories(vix_cli_distribution_archive_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_distribution_archive_tests PRIVATE vix::engine ZLIB::ZLIB)
if(MINGW)
  target_link_options(vix_cli_distribution_archive_tests PRIVATE -municode)
endif()
if(TARGET vix_warnings)
  target_link_libraries(vix_cli_distribution_archive_tests PRIVATE vix_warnings)
endif()
add_test(NAME vix_cli_distribution_archive_tests COMMAND vix_cli_distribution_archive_tests)
add_executable(vix_cli_distribution_activation_tests DistributionActivationTests.cpp)
target_include_directories(vix_cli_distribution_activation_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_distribution_activation_tests PRIVATE vix::engine)
if(TARGET vix_warnings)
  target_link_libraries(vix_cli_distribution_activation_tests PRIVATE vix_warnings)
endif()
add_test(NAME vix_cli_distribution_activation_tests COMMAND vix_cli_distribution_activation_tests)
add_executable(vix_cli_distribution_version_reuse_tests DistributionVersionReuseTests.cpp)
target_include_directories(vix_cli_distribution_version_reuse_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_distribution_version_reuse_tests PRIVATE vix::engine)
if(TARGET vix_warnings)
  target_link_libraries(vix_cli_distribution_version_reuse_tests PRIVATE vix_warnings)
endif()
add_test(NAME vix_cli_distribution_version_reuse_tests COMMAND vix_cli_distribution_version_reuse_tests)
if(Python3_Interpreter_FOUND AND
    EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/build_complete_host.py")
  add_test(NAME vix_cli_distribution_native_sdk_payload_tests
    COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/native_sdk_payload.py"
      --tool $<TARGET_FILE:vix_release_tool>)
  set_tests_properties(vix_cli_distribution_native_sdk_payload_tests PROPERTIES
    TIMEOUT 180 RUN_SERIAL TRUE ENVIRONMENT "PYTHONOPTIMIZE=0")
  add_test(NAME vix_cli_distribution_archive_writer_tests
    COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/distribution_archive_contract.py"
      --reader $<TARGET_FILE:vix_cli_distribution_archive_tests>)
  set_tests_properties(vix_cli_distribution_archive_writer_tests PROPERTIES
    TIMEOUT 90 ENVIRONMENT "PYTHONOPTIMIZE=0")
endif()

add_executable(vix_cli_distribution_runtime_tests
  DistributionRuntimeTests.cpp
  ../src/distribution/Distribution.cpp
  ../src/distribution/Runtime.cpp
  ../src/distribution/Archive.cpp
  ../src/project/native/CanonicalHash.cpp
  ../src/project/native/Validation.cpp
  ../src/util/Semver.cpp
)
target_include_directories(vix_cli_distribution_runtime_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(vix_cli_distribution_runtime_tests PRIVATE vix::engine vix::env ZLIB::ZLIB)
if(WIN32)
  target_link_libraries(vix_cli_distribution_runtime_tests PRIVATE advapi32)
endif()
if (TARGET vix::crypto)
  target_link_libraries(vix_cli_distribution_runtime_tests PRIVATE vix::crypto)
endif()
if (TARGET vix::requests)
  target_link_libraries(vix_cli_distribution_runtime_tests PRIVATE vix::requests)
endif()
if (TARGET vix_warnings)
  target_link_libraries(vix_cli_distribution_runtime_tests PRIVATE vix_warnings)
endif()
add_test(NAME vix_cli_distribution_runtime_tests
  COMMAND vix_cli_distribution_runtime_tests)
add_test(NAME vix_cli_distribution_verified_archive_input_tests
  COMMAND vix_cli_distribution_runtime_tests --verified-byte-input)
add_test(NAME vix_cli_distribution_ownership_tests
  COMMAND vix_cli_distribution_runtime_tests --ownership)
set_tests_properties(vix_cli_distribution_ownership_tests PROPERTIES TIMEOUT 30)
if(Python3_Interpreter_FOUND)
  add_test(NAME vix_cli_distribution_installation_path_tests
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/DistributionInstallationPathsTest.py"
      --runtime $<TARGET_FILE:vix_cli_distribution_runtime_tests>)
  set_tests_properties(vix_cli_distribution_installation_path_tests PROPERTIES
    TIMEOUT 90 ENVIRONMENT "PYTHONOPTIMIZE=0")
endif()
if(UNIX)
  add_test(NAME vix_cli_distribution_managed_uninstall_tests
    COMMAND vix_cli_distribution_runtime_tests --managed-uninstall)
  set_tests_properties(vix_cli_distribution_managed_uninstall_tests PROPERTIES TIMEOUT 90)
  add_test(NAME vix_cli_distribution_unmanaged_exposure_tests
    COMMAND vix_cli_distribution_runtime_tests --unmanaged-exposure)
  set_tests_properties(vix_cli_distribution_unmanaged_exposure_tests PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
  add_test(NAME vix_cli_distribution_installer_transaction_tests
    COMMAND vix_cli_distribution_runtime_tests --installer-transactions)
  set_tests_properties(vix_cli_distribution_installer_transaction_tests PROPERTIES TIMEOUT 90)
  if(Python3_Interpreter_FOUND)
    add_test(NAME vix_cli_distribution_installation_interruption_tests
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/DistributionInstallationInterruptionTest.py"
        --runtime $<TARGET_FILE:vix_cli_distribution_runtime_tests>)
    set_tests_properties(vix_cli_distribution_installation_interruption_tests PROPERTIES
      TIMEOUT 240 ENVIRONMENT "PYTHONOPTIMIZE=0")
  endif()
endif()

# Full local distribution integration is available when the canonical SDK build
# tree exists beside the source checkout. The test uses a private signing key and
# a loopback TLS endpoint; it never contacts the production release service.
if (UNIX AND TARGET vix_cli AND TARGET vix_cli_distribution_runtime_tests AND TARGET vix_release_tool)
  get_filename_component(_vix_canonical_source_root
    "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
  set(_vix_distribution_sdk_build_dir "")
  if (VIX_DISTRIBUTION_SDK_BUILD_DIR AND
      EXISTS "${VIX_DISTRIBUTION_SDK_BUILD_DIR}/VixConfig.cmake")
    set(_vix_distribution_sdk_build_dir "${VIX_DISTRIBUTION_SDK_BUILD_DIR}")
  else()
    foreach(_candidate build-ninja build build-release)
      if (EXISTS "${_vix_canonical_source_root}/${_candidate}/VixConfig.cmake" AND
          EXISTS "${_vix_canonical_source_root}/${_candidate}/cmake_install.cmake")
        set(_vix_distribution_sdk_build_dir "${_vix_canonical_source_root}/${_candidate}")
        break()
      endif()
    endforeach()
  endif()
  find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
  find_program(VIX_DISTRIBUTION_TEST_OPENSSL openssl)
  if (_vix_distribution_sdk_build_dir AND Python3_Interpreter_FOUND AND
      VIX_DISTRIBUTION_TEST_OPENSSL)
    add_test(NAME vix_cli_managed_distribution_plugin_upgrade
      COMMAND ${CMAKE_COMMAND} -E env VIX_NATIVE_ENGINE_PLANNER=0
        ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/ManagedDistributionPluginUpgrade.py
        $<TARGET_FILE:vix_cli>
        $<TARGET_FILE:vix_cli_distribution_runtime_tests>
        $<TARGET_FILE:vix_release_tool>
        "${_vix_distribution_sdk_build_dir}")
    set_tests_properties(vix_cli_managed_distribution_plugin_upgrade PROPERTIES TIMEOUT 420)
  endif()
endif()

if (TARGET vix_release_tool)
  add_test(NAME vix_cli_release_spec_signing_tests
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/ReleaseSpecSigningTest.py
      $<TARGET_FILE:vix_release_tool>)
endif()

add_test(
  NAME vix_cli_retired_sdk_profile_options
  COMMAND
    ${CMAKE_CURRENT_SOURCE_DIR}/SdkProfileCompositionTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_native_cmake_discovery
  COMMAND
    bash
    ${CMAKE_CURRENT_SOURCE_DIR}/BuildNativeCMakeDiscoveryTest.sh
    ${CMAKE_BINARY_DIR}/vix
)

add_test(
  NAME vix_cli_legacy_cmake_install_selector_rejected
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/CMakeVixDependencyManifestTest.sh ${CMAKE_BINARY_DIR}/vix
)

# Contract tests consume the built CLI, tying help text, parser, and observable
# execution behavior to the same artifact.
add_test(NAME vix_cli_public_option_coverage
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/PublicOptionCoverageTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_capability_coverage
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/CapabilityCoverageGateTest.sh)
add_test(NAME vix_cli_command_coverage
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/CommandCoverageGateTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_global_option_coverage
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/GlobalOptionCoverageGateTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_global_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/GlobalCliContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_all_contracts
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/AllCliContractsTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_run_core_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/run/RunCoreContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_run_cache_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/run/RunCacheContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_build_core_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/build/BuildCoreContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_build_passthrough_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/build/BuildPassthroughContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_build_execution_paths_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/build/BuildExecutionPathsContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_build_diagnostic_parity_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/build/BuildDiagnosticParityContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_build_ninja_incrementality_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/build/BuildNinjaIncrementalityContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_install_reconciliation_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/install/InstallReconciliationContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_legacy_project_authority_rejected
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/run/RunVixAppContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_run_execution_paths_contract
  COMMAND ${CMAKE_COMMAND} -E env VIX_NATIVE_ENGINE_PLANNER=0
    bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/run/RunExecutionPathsContractTest.sh ${CMAKE_BINARY_DIR}/vix)
add_test(NAME vix_cli_run_compiled_dependency_contract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/contracts/run/RunCompiledDependencyContractTest.sh ${CMAKE_BINARY_DIR}/vix)
set_tests_properties(vix_cli_run_cache_contract vix_cli_build_passthrough_contract PROPERTIES LABELS "contract")

# All C++ executables defined by this test directory are Vix-owned contract or
# unit tests. Apply the same strict diagnostics as the CLI and release tools.


add_test(NAME vix_cli_diagnostic_presentation_boundary
  COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/DiagnosticArchitectureTest.py
    --section boundary --cli-source ${CMAKE_CURRENT_SOURCE_DIR}/..
    --engine-source ${CMAKE_CURRENT_SOURCE_DIR}/../../engine)

if(WIN32)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME vix_cli_windows_runtime_observation
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/WindowsRuntimeObservation.py $<TARGET_FILE:vix_cli>)
  set_tests_properties(vix_cli_windows_runtime_observation PROPERTIES TIMEOUT 240)
endif()

if(NOT WIN32)
  add_executable(vix_cli_child_setup_tests ChildSetupTests.cpp)
  target_include_directories(vix_cli_child_setup_tests PRIVATE ../include)
  target_compile_features(vix_cli_child_setup_tests PRIVATE cxx_std_20)
  if(TARGET vix_warnings)
    target_link_libraries(vix_cli_child_setup_tests PRIVATE vix_warnings)
  endif()
  add_test(NAME vix_cli_child_setup_tests COMMAND vix_cli_child_setup_tests)
endif()

if(WIN32)
  add_executable(vix_cli_windows_runtime_control_tests
    WindowsRuntimeControlTests.cpp ../src/commands/run/RunProcess.cpp
    ../src/diagnostics/Presentation.cpp)
  target_include_directories(vix_cli_windows_runtime_control_tests PRIVATE ../include)
  target_compile_features(vix_cli_windows_runtime_control_tests PRIVATE cxx_std_20)
  target_link_libraries(vix_cli_windows_runtime_control_tests PRIVATE vix::engine vix::env)
  if(TARGET vix_warnings)
    target_link_libraries(vix_cli_windows_runtime_control_tests PRIVATE vix_warnings)
  endif()
  add_test(NAME vix_cli_windows_runtime_control_tests COMMAND vix_cli_windows_runtime_control_tests)
  set_tests_properties(vix_cli_windows_runtime_control_tests PROPERTIES TIMEOUT 30)
endif()

add_executable(vix_cli_backend_capture_tests BackendCaptureTests.cpp
  ../src/cmake/CMakeBuild.cpp ../src/process/Process_posix.cpp ../src/process/Process_win.cpp
  ../src/diagnostics/Presentation.cpp)
target_include_directories(vix_cli_backend_capture_tests PRIVATE ../include)
target_compile_features(vix_cli_backend_capture_tests PRIVATE cxx_std_20)
target_link_libraries(vix_cli_backend_capture_tests PRIVATE vix::engine vix::env)
if(TARGET vix_warnings)
  target_link_libraries(vix_cli_backend_capture_tests PRIVATE vix_warnings)
endif()
add_test(NAME vix_cli_backend_capture_tests COMMAND vix_cli_backend_capture_tests)
set_tests_properties(vix_cli_backend_capture_tests PROPERTIES TIMEOUT 30)

add_executable(vix_cli_diagnostic_catalog_examples_tests DiagnosticCatalogExamplesTests.cpp
  ../src/diagnostics/Presentation.cpp)
target_include_directories(vix_cli_diagnostic_catalog_examples_tests PRIVATE ../include)
target_compile_features(vix_cli_diagnostic_catalog_examples_tests PRIVATE cxx_std_20)
add_test(NAME vix_cli_diagnostic_catalog_examples_tests COMMAND vix_cli_diagnostic_catalog_examples_tests)
add_test(NAME vix_cli_diagnostic_catalog_coverage
  COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/DiagnosticArchitectureTest.py
    --section catalog --cli-source ${CMAKE_CURRENT_SOURCE_DIR}/..
    --engine-source ${CMAKE_CURRENT_SOURCE_DIR}/../../engine)

add_executable(vix_cli_toolchain_provider_tests ToolchainProviderTests.cpp
  ../src/distribution/ToolchainProvider.cpp ../src/distribution/Distribution.cpp
  ../src/project/native/CanonicalHash.cpp ../src/project/native/Validation.cpp ../src/util/Semver.cpp)
target_include_directories(vix_cli_toolchain_provider_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_toolchain_provider_tests PRIVATE vix::engine vix::crypto)
add_test(NAME vix_cli_toolchain_provider_tests COMMAND vix_cli_toolchain_provider_tests)
set_tests_properties(vix_cli_toolchain_provider_tests PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)

add_executable(vix_cli_development_readiness_tests DevelopmentReadinessTests.cpp ../src/distribution/DevelopmentReadiness.cpp)
target_include_directories(vix_cli_development_readiness_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_development_readiness_tests PRIVATE vix::engine)
target_compile_definitions(vix_cli_development_readiness_tests PRIVATE
  VIX_CLI_TEST_COMPILER="${CMAKE_CXX_COMPILER}" VIX_CLI_TEST_C_COMPILER="${CMAKE_C_COMPILER}")
add_test(NAME vix_cli_development_readiness_tests COMMAND vix_cli_development_readiness_tests)
add_test(NAME vix_cli_development_readiness_concurrency_tests COMMAND vix_cli_development_readiness_tests --concurrent)
set_tests_properties(vix_cli_development_readiness_tests vix_cli_development_readiness_concurrency_tests PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
  ENVIRONMENT "CXXFLAGS=;CFLAGS=;CPPFLAGS=;LDFLAGS=;CPATH=;C_INCLUDE_PATH=;CPLUS_INCLUDE_PATH=")

add_executable(vix_cli_installer_provisioning_header_tests InstallerProvisioningHeaderTests.cpp)
target_include_directories(vix_cli_installer_provisioning_header_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_installer_provisioning_header_tests PRIVATE vix::engine)
target_compile_definitions(vix_cli_installer_provisioning_header_tests PRIVATE
  VIX_CLI_TEST_COMPILER="${CMAKE_CXX_COMPILER}" VIX_CLI_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME vix_cli_installer_provisioning_header_tests COMMAND vix_cli_installer_provisioning_header_tests)
set_tests_properties(vix_cli_installer_provisioning_header_tests PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
  ENVIRONMENT "CXXFLAGS=;CFLAGS=;CPPFLAGS=;LDFLAGS=;CPATH=;C_INCLUDE_PATH=;CPLUS_INCLUDE_PATH=")

add_executable(vix_cli_native_sdk_target_metadata_tests
  NativeSdkTargetMetadataTests.cpp ../src/project/native/SdkUsage.cpp ../src/project/native/CanonicalHash.cpp)
target_include_directories(vix_cli_native_sdk_target_metadata_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_native_sdk_target_metadata_tests PRIVATE vix::engine vix::json)
target_compile_definitions(vix_cli_native_sdk_target_metadata_tests PRIVATE VIX_CLI_TEST_COMPILER="${CMAKE_CXX_COMPILER}")
add_test(NAME vix_cli_native_sdk_target_metadata_tests COMMAND vix_cli_native_sdk_target_metadata_tests)
set_tests_properties(vix_cli_native_sdk_target_metadata_tests PROPERTIES TIMEOUT 30)

add_executable(vix_cli_native_sdk_export_tests
  NativeSdkExportTests.cpp ../src/distribution/NativeSdkExport.cpp ../src/distribution/NativeSdkAssembly.cpp
  ../src/distribution/NativeSdkCmake.cpp
  ../src/project/native/TomlParser.cpp ../src/project/native/Validation.cpp
  ../src/project/native/SdkUsage.cpp ../src/project/native/CanonicalHash.cpp)
target_include_directories(vix_cli_native_sdk_export_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_link_libraries(vix_cli_native_sdk_export_tests PRIVATE vix::engine vix::json ${CMAKE_DL_LIBS})
target_compile_definitions(vix_cli_native_sdk_export_tests PRIVATE
  VIX_CLI_TEST_COMPILER="${CMAKE_CXX_COMPILER}" VIX_CLI_TEST_C_COMPILER="${CMAKE_C_COMPILER}")
add_test(NAME vix_cli_native_sdk_export_tests COMMAND vix_cli_native_sdk_export_tests)
set_tests_properties(vix_cli_native_sdk_export_tests PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
  ENVIRONMENT "CXXFLAGS=;CFLAGS=;CPPFLAGS=;LDFLAGS=;CPATH=;C_INCLUDE_PATH=;CPLUS_INCLUDE_PATH=")

# Assertions in test translation units must execute in Release as well as Debug.
# Keep production NDEBUG policy unchanged; never suppress unused-code warnings
# caused by compiling the test's checks away.
get_property(_vix_cli_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_vix_cli_test_target IN LISTS _vix_cli_test_targets)
  if (_vix_cli_test_target MATCHES "^vix_cli_")
    get_target_property(_vix_cli_test_sources "${_vix_cli_test_target}" SOURCES)
    if("${_vix_cli_test_sources}" MATCHES "(CanonicalHash|NativeBuildState|Validation|TomlParser|NativeBuildPlanner|Fs|ElfDynamicInfo|StandaloneArtifactPublication)[.]cpp")
      target_link_libraries("${_vix_cli_test_target}" PRIVATE vix::engine)
    endif()
    vix_enable_cli_warnings("${_vix_cli_test_target}")
    if(MSVC)
      target_compile_options("${_vix_cli_test_target}" PRIVATE
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/AssertionsEnabled.hpp")
    else()
      target_compile_options("${_vix_cli_test_target}" PRIVATE -UNDEBUG)
    endif()
  endif()
endforeach()

add_executable(vix_cli_format_replacements_tests
  FormatReplacementsTests.cpp ../src/commands/fmt/FormatReplacements.cpp)
target_include_directories(vix_cli_format_replacements_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
if(TARGET vix_warnings)
  target_link_libraries(vix_cli_format_replacements_tests PRIVATE vix_warnings)
endif()
if(COMMAND vix_enable_sanitizers)
  vix_enable_sanitizers(vix_cli_format_replacements_tests)
elseif(VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
  target_link_libraries(vix_cli_format_replacements_tests PRIVATE vix_sanitizers)
endif()
add_test(NAME vix_cli_format_replacements COMMAND vix_cli_format_replacements_tests)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME vix_cli_toolchain_consistency
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ToolchainConsistencyCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_toolchain_consistency PROPERTIES TIMEOUT 300)
  add_test(NAME vix_cli_format_command
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/FormattingCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_format_command PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77)
  add_test(NAME vix_cli_cancellation_command
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/CancellationCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_cancellation_command PROPERTIES TIMEOUT 90)
  add_test(NAME vix_cli_standalone_publication
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/StandalonePublicationCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_standalone_publication PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_owner_diagnostic_examples
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/OwnerDiagnosticExamplesTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_owner_diagnostic_examples PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_owner_runtime_diagnostic_examples
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/OwnerRuntimeDiagnosticExamplesTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_owner_runtime_diagnostic_examples PROPERTIES TIMEOUT 180)
  add_test(NAME vix_cli_runtime_sanitizer_matrix
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/RuntimeSanitizerMatrixTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_runtime_sanitizer_matrix PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
  find_program(VIX_CLI_CLANG_SANITIZER_COMPILER clang++)
  if(VIX_CLI_CLANG_SANITIZER_COMPILER)
    add_test(NAME vix_cli_runtime_sanitizer_matrix_clang
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/RuntimeSanitizerMatrixTest.py
        ${CMAKE_BINARY_DIR}/vix ${VIX_CLI_CLANG_SANITIZER_COMPILER})
    set_tests_properties(vix_cli_runtime_sanitizer_matrix_clang PROPERTIES TIMEOUT 900 SKIP_RETURN_CODE 77)
  endif()
  add_test(NAME vix_cli_script_configure_output
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ScriptConfigureOutputCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_script_configure_output PROPERTIES TIMEOUT 90)
endif()

if(WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(vix_cli_format_storage_tests
    FormatStorageTests.cpp ../src/commands/fmt/FormatStorage.cpp)
  target_include_directories(vix_cli_format_storage_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
  if(WIN32)
    target_link_libraries(vix_cli_format_storage_tests PRIVATE advapi32)
  endif()
  if(TARGET vix_warnings)
    target_link_libraries(vix_cli_format_storage_tests PRIVATE vix_warnings)
  endif()
  if(COMMAND vix_enable_sanitizers)
    vix_enable_sanitizers(vix_cli_format_storage_tests)
  elseif(VIX_ENABLE_SANITIZERS AND TARGET vix_sanitizers)
    target_link_libraries(vix_cli_format_storage_tests PRIVATE vix_sanitizers)
  endif()
  add_test(NAME vix_cli_format_storage
    COMMAND vix_cli_format_storage_tests ${CMAKE_CURRENT_BINARY_DIR})
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME vix_cli_new_init_command
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/NewInitCliTest.py ${CMAKE_BINARY_DIR}/vix)
  set_tests_properties(vix_cli_new_init_command PROPERTIES TIMEOUT 120)
endif()

find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)
add_executable(vix_cli_plugin_activation_fixture PluginActivationFixture.cpp ../src/util/ProjectMutation.cpp)
target_include_directories(vix_cli_plugin_activation_fixture PRIVATE ../include)
add_test(NAME vix_cli_managed_plugins
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ManagedPluginsTest.py
    $<TARGET_FILE:vix_cli> ${CMAKE_CURRENT_BINARY_DIR} $<TARGET_FILE:vix_cli_plugin_activation_fixture>)
set_tests_properties(vix_cli_managed_plugins PROPERTIES TIMEOUT 180)
add_test(NAME vix_cli_upgrade_command_ownership
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/UpgradeCommandOwnershipTest.py
    $<TARGET_FILE:vix_cli>)
add_test(NAME vix_cli_upgrade_sdk_discovery
  COMMAND ${CMAKE_COMMAND} -E env VIX_NATIVE_ENGINE_PLANNER=0
    ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/UpgradeSdkDiscoveryTest.py
    $<TARGET_FILE:vix_cli>)
set_tests_properties(vix_cli_upgrade_sdk_discovery PROPERTIES TIMEOUT 300)

add_executable(vix_cli_windows_user_path_tests WindowsUserPathTests.cpp)
target_include_directories(vix_cli_windows_user_path_tests PRIVATE ../include)
target_link_libraries(vix_cli_windows_user_path_tests PRIVATE vix::engine)
add_test(NAME vix_cli_windows_user_path_tests COMMAND vix_cli_windows_user_path_tests)
set_tests_properties(vix_cli_windows_user_path_tests PROPERTIES TIMEOUT 30)

add_executable(vix_cli_distribution_tree_observation_tests DistributionTreeObservationTests.cpp)
target_include_directories(vix_cli_distribution_tree_observation_tests PRIVATE ../include)
target_link_libraries(vix_cli_distribution_tree_observation_tests PRIVATE vix::engine)
add_test(NAME vix_cli_distribution_tree_observation_tests COMMAND vix_cli_distribution_tree_observation_tests)
set_tests_properties(vix_cli_distribution_tree_observation_tests PROPERTIES TIMEOUT 30)
