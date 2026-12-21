include_guard(GLOBAL)

# Pinned third-party dependencies for the Phase 0 foundation.
#
# Locked decision (SYSTEM_ARCHITECTURE_AND_PLAN.md 14.2): dependencies are pinned
# by exact commit / content hash. This file is the FetchContent fallback that
# works with MinGW-w64 locally and any CMake 3.25+ toolchain; vcpkg.json carries
# the same pins for manifest-mode builds in CI.
#
# Phase 1/2 dependencies (OpenCV, FFmpeg libav, ONNX Runtime, OpenH264) are
# added here when those phases begin; they are intentionally absent from the
# Phase 0 build so foundation tests stay fast and hermetic.

include(FetchContent)

# Project dependencies are distributed static by default (single-binary
# packaging, see 13.2). Individual projects may override via their own options.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build third-party libraries statically" FORCE)

# ---------------------------------------------------------------------------
# nlohmann/json 3.12.0
# ---------------------------------------------------------------------------
FetchContent_Declare(nlohmann_json
  URL https://github.com/nlohmann/json/archive/55f93686c01528224f448c19128836e7df245f72.tar.gz
  URL_HASH SHA256=67f4cdd9ca930c9c1e130af4a437c7fc98fab77a2846fc2d2a14b4943831f8ef
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(nlohmann_json)
set_target_properties(nlohmann_json PROPERTIES SYSTEM TRUE)

# ---------------------------------------------------------------------------
# pboettch/json-schema-validator 2.4.1 (JSON Schema draft-7 validator on nlohmann::json)
# ---------------------------------------------------------------------------
FetchContent_Declare(nlohmann_json_schema_validator
  URL https://github.com/pboettch/json-schema-validator/archive/9abddfa905bb4889cc4ae55f87adcaa71dd3bc23.tar.gz
  URL_HASH SHA256=bbdd12b7bb6a37d02eca0e231d0939f478138d0879cd036649ecde177427d120
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(JSON_VALIDATOR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_INSTALL OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_TEST_COVERAGE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(nlohmann_json_schema_validator)
set_target_properties(nlohmann_json_schema_validator PROPERTIES SYSTEM TRUE)

# ---------------------------------------------------------------------------
# spdlog 1.16.0 (bundled fmt)
# ---------------------------------------------------------------------------
FetchContent_Declare(spdlog
  URL https://github.com/gabime/spdlog/archive/486b55554f11c9cccc913e11a87085b2a91f706f.tar.gz
  URL_HASH SHA256=d2fef585c9879dd239dc498e2e8a1e22982b3ed67b2d14e78622b7ef25bdfdfa
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
set(SPDLOG_FMT_EXTERNAL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(spdlog)
set_target_properties(spdlog PROPERTIES SYSTEM TRUE)

# ---------------------------------------------------------------------------
# libsodium 1.0.22 (Argon2id, AES-256-GCM, random, SHA-256, HMAC-SHA256)
#
# Upstream ships no CMake build. Windows links the official, hash-pinned
# prebuilt static archive (MinGW-w64 / MSVC v143 x64); Linux and macOS link
# the system libsodium (Debian/Ubuntu: libsodium-dev).
# ---------------------------------------------------------------------------
if(WIN32)
  if(MINGW)
    FetchContent_Declare(libsodium_prebuilt
      URL https://github.com/jedisct1/libsodium/releases/download/1.0.22-RELEASE/libsodium-1.0.22-mingw.tar.gz
      URL_HASH SHA256=1d99e0afaf27bce664249232e9dc628ae6bb7b49f0ab53ad6db372b028a35d9d
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(libsodium_prebuilt)
    add_library(sodium STATIC IMPORTED GLOBAL)
    set_target_properties(sodium PROPERTIES
      IMPORTED_LOCATION "${libsodium_prebuilt_SOURCE_DIR}/libsodium-win64/lib/libsodium.a"
      INTERFACE_INCLUDE_DIRECTORIES "${libsodium_prebuilt_SOURCE_DIR}/libsodium-win64/include"
      INTERFACE_COMPILE_DEFINITIONS "SODIUM_STATIC"
    )
  else()
    FetchContent_Declare(libsodium_prebuilt
      URL https://github.com/jedisct1/libsodium/releases/download/1.0.22-RELEASE/libsodium-1.0.22-msvc.zip
      URL_HASH SHA256=3e03a726fac4bc09cb61d8f29d658ef7a5eca0811de59082130414f7ca2e4279
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(libsodium_prebuilt)
    # FetchContent strips the archive's single top-level "libsodium/" folder,
    # so include/ and x64/ sit directly in the source directory.
    add_library(sodium STATIC IMPORTED GLOBAL)
    set_target_properties(sodium PROPERTIES
      IMPORTED_LOCATION "${libsodium_prebuilt_SOURCE_DIR}/x64/Release/v143/static/libsodium.lib"
      INTERFACE_INCLUDE_DIRECTORIES "${libsodium_prebuilt_SOURCE_DIR}/include"
      INTERFACE_COMPILE_DEFINITIONS "SODIUM_STATIC"
    )
  endif()
else()
  find_path(SODIUM_INCLUDE_DIR NAMES sodium.h PATH_SUFFIXES sodium)
  find_library(SODIUM_LIBRARY NAMES sodium)
  if(NOT SODIUM_INCLUDE_DIR OR NOT SODIUM_LIBRARY)
    message(FATAL_ERROR
      "libsodium not found. Install the development package "
      "(Debian/Ubuntu: sudo apt-get install libsodium-dev).")
  endif()
  add_library(sodium UNKNOWN IMPORTED GLOBAL)
  set_target_properties(sodium PROPERTIES
    IMPORTED_LOCATION "${SODIUM_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${SODIUM_INCLUDE_DIR}"
  )
endif()
if(TARGET sodium)
  set_target_properties(sodium PROPERTIES SYSTEM TRUE)
endif()

# ---------------------------------------------------------------------------
# SQLite 3.55.0 amalgamation (public domain)
# ---------------------------------------------------------------------------
FetchContent_Declare(sqlite3_amalgamation
  URL https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
  URL_HASH SHA256=c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(sqlite3_amalgamation)

add_library(sqlite3 STATIC "${sqlite3_amalgamation_SOURCE_DIR}/sqlite3.c")
add_library(SQLite::SQLite3 ALIAS sqlite3)
target_include_directories(sqlite3 SYSTEM PUBLIC "${sqlite3_amalgamation_SOURCE_DIR}")
target_compile_definitions(sqlite3 PRIVATE
  SQLITE_THREADSAFE=1   # serialized mode: safe for multi-connection use
  SQLITE_DQS=0          # reject double-quoted string literals (real SQL bug catcher)
  SQLITE_OMIT_LOAD_EXTENSION=1  # no dynamic extension loading in the edge appliance
  SQLITE_DEFAULT_FOREIGN_KEYS=1
)
set_target_properties(sqlite3 PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
  target_compile_options(sqlite3 PRIVATE /w)
else()
  target_compile_options(sqlite3 PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# GoogleTest 1.17.0 (tests only, never shipped)
# ---------------------------------------------------------------------------
if(SENTINEL_BUILD_TESTS)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/52eb8108c5bdec04579160ae17225d66034bd723.tar.gz
    URL_HASH SHA256=745c55415660044610f7fcd3af7a6420d5de16a7dbb9ebfe2e131275676232be
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  set_target_properties(gtest gtest_main PROPERTIES SYSTEM TRUE)
endif()
