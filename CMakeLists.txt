cmake_minimum_required(VERSION 3.25)

project(safe_sentinel
  VERSION 0.1.0
  DESCRIPTION "Safe Sentinel - CCTV anomaly detection node (wrong time, wrong place, wrong moment)"
  LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

option(SENTINEL_BUILD_TESTS "Build the GoogleTest unit test suites" ON)
option(SENTINEL_BUILD_DESKTOP "Build the native desktop shell (WebView2 on Windows, WebKitGTK on Linux)" ON)
option(SENTINEL_SANITIZE_ADDRESS "Enable AddressSanitizer (GCC/Clang/MSVC)" OFF)
option(SENTINEL_SANITIZE_UNDEFINED "Enable UndefinedBehaviorSanitizer (GCC/Clang)" OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerWarnings)
include(Sanitizers)

if(WIN32)
  # Windows 10+ target: WinHTTP automatic proxy selection and cpp-httplib's
  # CreateFile2 usage require the Windows 10 API level.
  add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00)
  # Resource compiler for the desktop shell icon and application manifest.
  enable_language(RC)
endif()

# ---------------------------------------------------------------------------
# Version embedding: project version + git SHA (SYSTEM_ARCHITECTURE_AND_PLAN 14.2)
# ---------------------------------------------------------------------------
set(SENTINEL_GIT_SHA "unknown")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
  find_package(Git QUIET)
  if(GIT_FOUND)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
      OUTPUT_VARIABLE _sentinel_git_sha
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
      RESULT_VARIABLE _sentinel_git_result
    )
    if(_sentinel_git_result EQUAL 0 AND NOT _sentinel_git_sha STREQUAL "")
      set(SENTINEL_GIT_SHA "${_sentinel_git_sha}")
      execute_process(
        COMMAND "${GIT_EXECUTABLE}" status --porcelain --untracked-files=no
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE _sentinel_git_dirty
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
      )
      if(NOT _sentinel_git_dirty STREQUAL "")
        string(APPEND SENTINEL_GIT_SHA "-dirty")
      endif()
    endif()
  endif()
endif()

if(CMAKE_BUILD_TYPE)
  set(SENTINEL_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
else()
  set(SENTINEL_BUILD_TYPE "multi-config")
endif()

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.hpp.in"
  "${CMAKE_BINARY_DIR}/generated/core/version_generated.hpp"
  @ONLY
)

# ---------------------------------------------------------------------------
# Site configuration schema (Section 7.2): embedded draft-07 schema text
# ---------------------------------------------------------------------------
set(SENTINEL_SITE_CONFIG_SCHEMA_PATH "${CMAKE_CURRENT_SOURCE_DIR}/configs/schemas/site-config.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SENTINEL_SITE_CONFIG_SCHEMA_PATH}")
file(READ "${SENTINEL_SITE_CONFIG_SCHEMA_PATH}" SENTINEL_SITE_CONFIG_SCHEMA_JSON)
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/site_config_schema.hpp.in"
  "${CMAKE_BINARY_DIR}/generated/config/site_config_schema_generated.hpp"
  @ONLY
)

# ---------------------------------------------------------------------------
# Dependencies (pinned, see cmake/Dependencies.cmake)
# ---------------------------------------------------------------------------
include(Dependencies)

# ---------------------------------------------------------------------------
# Project targets
# ---------------------------------------------------------------------------
add_subdirectory(src)

if(SENTINEL_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
