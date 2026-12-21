include_guard(GLOBAL)

# Pinned third-party dependencies.
#
# Locked decision (SYSTEM_ARCHITECTURE_AND_PLAN.md 14.2): dependencies are pinned
# by exact commit / content hash. This file is the FetchContent fallback that
# works with MinGW-w64 locally and any CMake 3.25+ toolchain; vcpkg.json carries
# the same pins for manifest-mode builds in CI.
#
# Phase 0 foundation deps: nlohmann/json, json-schema-validator, spdlog,
# libsodium, SQLite, GoogleTest.
# Phase 1 media deps: OpenCV (minimal modules) and FFmpeg libav (LGPL shared).
# Phase 2 deps (ONNX Runtime, OpenH264) are added here when those phases begin.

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
# OpenCV 4.14.0 (Apache-2.0), minimal modules only:
#   core, imgproc, imgcodecs (Section 18.1 / Phase 1+)
#
# Built statically from the pinned release tarball so MinGW local builds and
# MSVC/Linux CI use the same version. Optional third-party downloads (IPP,
# OpenCL, Quirc, ADE, G-API) are disabled; imgcodecs keeps bundled zlib/libpng/
# libjpeg-turbo for snapshot JPEG encoding in later phases.
# ---------------------------------------------------------------------------
FetchContent_Declare(opencv
  URL https://github.com/opencv/opencv/archive/refs/tags/4.14.0.tar.gz
  URL_HASH SHA256=ee8fb9b30eb60850431b4656447080e3737b56e45719c92b67f245950609f86e
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(BUILD_LIST "core,imgproc,imgcodecs" CACHE STRING "" FORCE)
set(BUILD_WITH_STATIC_CRT OFF CACHE BOOL "" FORCE)
set(BUILD_opencv_world OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_PERF_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_opencv_apps OFF CACHE BOOL "" FORCE)
set(BUILD_opencv_python2 OFF CACHE BOOL "" FORCE)
set(BUILD_opencv_python3 OFF CACHE BOOL "" FORCE)
set(BUILD_opencv_js OFF CACHE BOOL "" FORCE)
set(BUILD_JAVA OFF CACHE BOOL "" FORCE)
set(BUILD_OBJC OFF CACHE BOOL "" FORCE)
set(BUILD_ANDROID_PROJECTS OFF CACHE BOOL "" FORCE)
set(BUILD_ZLIB ON CACHE BOOL "" FORCE)
set(BUILD_PNG ON CACHE BOOL "" FORCE)
set(BUILD_JPEG ON CACHE BOOL "" FORCE)
set(WITH_JPEG ON CACHE BOOL "" FORCE)
set(WITH_PNG ON CACHE BOOL "" FORCE)
set(WITH_TIFF OFF CACHE BOOL "" FORCE)
set(WITH_WEBP OFF CACHE BOOL "" FORCE)
set(WITH_OPENEXR OFF CACHE BOOL "" FORCE)
set(WITH_JASPER OFF CACHE BOOL "" FORCE)
set(WITH_OPENJPEG OFF CACHE BOOL "" FORCE)
set(WITH_IPP OFF CACHE BOOL "" FORCE)
set(WITH_OPENCL OFF CACHE BOOL "" FORCE)
set(WITH_OPENCLAMDBLAS OFF CACHE BOOL "" FORCE)
set(WITH_OPENCLAMDFFT OFF CACHE BOOL "" FORCE)
set(WITH_OPENCL_SVM OFF CACHE BOOL "" FORCE)
set(WITH_ADE OFF CACHE BOOL "" FORCE)
set(WITH_QUIRC OFF CACHE BOOL "" FORCE)
set(WITH_TBB OFF CACHE BOOL "" FORCE)
set(WITH_OPENMP OFF CACHE BOOL "" FORCE)
set(WITH_PTHREADS_PF OFF CACHE BOOL "" FORCE)
set(WITH_GTK OFF CACHE BOOL "" FORCE)
set(WITH_QT OFF CACHE BOOL "" FORCE)
set(WITH_VTK OFF CACHE BOOL "" FORCE)
set(WITH_EIGEN OFF CACHE BOOL "" FORCE)
set(WITH_LAPACK OFF CACHE BOOL "" FORCE)
set(WITH_FFMPEG OFF CACHE BOOL "" FORCE)
set(WITH_GSTREAMER OFF CACHE BOOL "" FORCE)
set(WITH_V4L OFF CACHE BOOL "" FORCE)
set(WITH_1394 OFF CACHE BOOL "" FORCE)
set(WITH_PROTOBUF OFF CACHE BOOL "" FORCE)
set(WITH_CUDA OFF CACHE BOOL "" FORCE)
set(WITH_OPENVX OFF CACHE BOOL "" FORCE)
set(WITH_ITT OFF CACHE BOOL "" FORCE)
set(WITH_VA OFF CACHE BOOL "" FORCE)
set(WITH_VA_INTEL OFF CACHE BOOL "" FORCE)
set(WITH_MSMF OFF CACHE BOOL "" FORCE)
set(WITH_DIRECTX OFF CACHE BOOL "" FORCE)
set(WITH_DIRECTML OFF CACHE BOOL "" FORCE)
set(WITH_NVCUVID OFF CACHE BOOL "" FORCE)
set(WITH_NVCUVENC OFF CACHE BOOL "" FORCE)
set(WITH_OBSENSOR OFF CACHE BOOL "" FORCE)
set(OPENCV_ENABLE_ALLOCATOR_STATS OFF CACHE BOOL "" FORCE)
set(OPENCV_GENERATE_SETUPVARS OFF CACHE BOOL "" FORCE)
set(OPENCV_GENERATE_PKGCONFIG OFF CACHE BOOL "" FORCE)
set(OPENCV_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_CONFIG_VERIFICATION OFF CACHE BOOL "" FORCE)
set(ENABLE_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(opencv)
foreach(_sentinel_opencv_target IN ITEMS opencv_core opencv_imgproc opencv_imgcodecs)
  if(TARGET ${_sentinel_opencv_target})
    set_target_properties(${_sentinel_opencv_target} PROPERTIES SYSTEM TRUE)
  endif()
endforeach()
if(TARGET opencv_core)
  target_include_directories(opencv_core SYSTEM INTERFACE
    "$<BUILD_INTERFACE:${opencv_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${opencv_SOURCE_DIR}/modules/core/include>"
    "$<BUILD_INTERFACE:${opencv_BINARY_DIR}>"
    "$<BUILD_INTERFACE:${OPENCV_CONFIG_FILE_INCLUDE_DIR}>"
  )
endif()
if(TARGET opencv_imgproc)
  target_include_directories(opencv_imgproc SYSTEM INTERFACE
    "$<BUILD_INTERFACE:${opencv_SOURCE_DIR}/modules/imgproc/include>"
  )
endif()
if(TARGET opencv_imgcodecs)
  target_include_directories(opencv_imgcodecs SYSTEM INTERFACE
    "$<BUILD_INTERFACE:${opencv_SOURCE_DIR}/modules/imgcodecs/include>"
  )
endif()

# ---------------------------------------------------------------------------
# FFmpeg libav (LGPL-2.1+, dynamically linked; ADR-001 / Section 18.5)
#
# Windows: hash-pinned BtbN FFmpeg-Builds LGPL shared archive (built without
# --enable-gpl/--enable-nonfree). It ships both MinGW (.dll.a) and MSVC (.lib)
# import libraries so local MinGW and CI MSVC share one artifact.
# Linux: system libav*-dev packages (LGPL shared libraries).
#
# Targets: FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil FFmpeg::swscale
# ---------------------------------------------------------------------------
if(WIN32)
  FetchContent_Declare(ffmpeg_prebuilt
    URL https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-12-20-12-53/ffmpeg-n8.1.4-43-gfc652537fd-win64-lgpl-shared-8.1.zip
    URL_HASH SHA256=3fb0f39d042aa5ad724ec7b32286dc25154c1b7843fa973cc46458648cdc022f
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(ffmpeg_prebuilt)
  # FetchContent strips the archive's single top-level directory, so include/,
  # lib/ and bin/ sit directly in the fetched source directory.
  if(MINGW)
    set(_sentinel_ffmpeg_suffix ".dll.a")
    set(_sentinel_ffmpeg_prefix "lib")
  else()
    set(_sentinel_ffmpeg_suffix ".lib")
    set(_sentinel_ffmpeg_prefix "")
  endif()
  set(_sentinel_ffmpeg_dlls
    avformat   "${ffmpeg_prebuilt_SOURCE_DIR}/bin/avformat-62.dll"
    avcodec    "${ffmpeg_prebuilt_SOURCE_DIR}/bin/avcodec-62.dll"
    avutil     "${ffmpeg_prebuilt_SOURCE_DIR}/bin/avutil-60.dll"
    swscale    "${ffmpeg_prebuilt_SOURCE_DIR}/bin/swscale-9.dll"
    swresample "${ffmpeg_prebuilt_SOURCE_DIR}/bin/swresample-6.dll"
  )
  list(LENGTH _sentinel_ffmpeg_dlls _sentinel_ffmpeg_dlls_len)
  math(EXPR _sentinel_ffmpeg_last "${_sentinel_ffmpeg_dlls_len} - 1")
  foreach(_i RANGE 0 ${_sentinel_ffmpeg_last} 2)
    math(EXPR _j "${_i} + 1")
    list(GET _sentinel_ffmpeg_dlls ${_i} _name)
    list(GET _sentinel_ffmpeg_dlls ${_j} _dll)
    add_library(FFmpeg::${_name} SHARED IMPORTED GLOBAL)
    set_target_properties(FFmpeg::${_name} PROPERTIES
      IMPORTED_IMPLIB "${ffmpeg_prebuilt_SOURCE_DIR}/lib/${_sentinel_ffmpeg_prefix}${_name}${_sentinel_ffmpeg_suffix}"
      IMPORTED_LOCATION "${_dll}"
      INTERFACE_INCLUDE_DIRECTORIES "${ffmpeg_prebuilt_SOURCE_DIR}/include"
      SYSTEM TRUE
    )
  endforeach()
  # Put the shared LGPL FFmpeg runtime next to every executables output.
  add_custom_target(sentinel_ffmpeg_runtime ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${ffmpeg_prebuilt_SOURCE_DIR}/bin/avformat-62.dll"
      "${ffmpeg_prebuilt_SOURCE_DIR}/bin/avcodec-62.dll"
      "${ffmpeg_prebuilt_SOURCE_DIR}/bin/avutil-60.dll"
      "${ffmpeg_prebuilt_SOURCE_DIR}/bin/swscale-9.dll"
      "${ffmpeg_prebuilt_SOURCE_DIR}/bin/swresample-6.dll"
      "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
    COMMENT "Copying FFmpeg LGPL runtime DLLs"
    VERBATIM
  )
else()
  find_path(FFMPEG_INCLUDE_DIR NAMES libavformat/avformat.h)
  find_library(FFMPEG_AVFORMAT_LIBRARY NAMES avformat)
  find_library(FFMPEG_AVCODEC_LIBRARY NAMES avcodec)
  find_library(FFMPEG_AVUTIL_LIBRARY NAMES avutil)
  find_library(FFMPEG_SWSCALE_LIBRARY NAMES swscale)
  if(NOT FFMPEG_INCLUDE_DIR OR NOT FFMPEG_AVFORMAT_LIBRARY OR NOT FFMPEG_AVCODEC_LIBRARY
     OR NOT FFMPEG_AVUTIL_LIBRARY OR NOT FFMPEG_SWSCALE_LIBRARY)
    message(FATAL_ERROR
      "FFmpeg libav development libraries not found. Install the runtime and "
      "development packages (Debian/Ubuntu: sudo apt-get install ffmpeg "
      "libavformat-dev libavcodec-dev libavutil-dev libswscale-dev).")
  endif()
  foreach(_pair
      "avformat;${FFMPEG_AVFORMAT_LIBRARY}"
      "avcodec;${FFMPEG_AVCODEC_LIBRARY}"
      "avutil;${FFMPEG_AVUTIL_LIBRARY}"
      "swscale;${FFMPEG_SWSCALE_LIBRARY}")
    list(GET _pair 0 _name)
    list(GET _pair 1 _library)
    add_library(FFmpeg::${_name} UNKNOWN IMPORTED GLOBAL)
    set_target_properties(FFmpeg::${_name} PROPERTIES
      IMPORTED_LOCATION "${_library}"
      INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
      SYSTEM TRUE
    )
  endforeach()
endif()

# ---------------------------------------------------------------------------
# ONNX Runtime 1.32.0 (MIT), CPU execution provider, prebuilt shared library.
#
# Windows: official onnxruntime-win-x64 archive (include/, lib/onnxruntime.dll
# and lib/onnxruntime.lib; the MSVC import library also links from MinGW-w64).
# Linux: official onnxruntime-linux-x64 archive (include/ and lib/libonnxruntime.so*).
# Target: onnxruntime
# ---------------------------------------------------------------------------
if(WIN32)
  FetchContent_Declare(onnxruntime_prebuilt
    URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-win-x64-1.32.0.zip
    URL_HASH SHA256=aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(onnxruntime_prebuilt)
  # FetchContent strips the archive's single top-level directory, so include/
  # and lib/ sit directly in the fetched source directory.
  add_library(onnxruntime SHARED IMPORTED GLOBAL)
  set_target_properties(onnxruntime PROPERTIES
    IMPORTED_IMPLIB "${onnxruntime_prebuilt_SOURCE_DIR}/lib/onnxruntime.lib"
    IMPORTED_LOCATION "${onnxruntime_prebuilt_SOURCE_DIR}/lib/onnxruntime.dll"
    INTERFACE_INCLUDE_DIRECTORIES "${onnxruntime_prebuilt_SOURCE_DIR}/include"
    SYSTEM TRUE
  )
  # Put the ONNX Runtime runtime next to every executable output.
  add_custom_target(sentinel_onnxruntime_runtime ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${onnxruntime_prebuilt_SOURCE_DIR}/lib/onnxruntime.dll"
      "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
    COMMENT "Copying ONNX Runtime runtime DLL"
    VERBATIM
  )
else()
  FetchContent_Declare(onnxruntime_prebuilt
    URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-linux-x64-1.32.0.tgz
    URL_HASH SHA256=bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(onnxruntime_prebuilt)
  add_library(onnxruntime SHARED IMPORTED GLOBAL)
  set_target_properties(onnxruntime PROPERTIES
    IMPORTED_LOCATION "${onnxruntime_prebuilt_SOURCE_DIR}/lib/libonnxruntime.so"
    INTERFACE_INCLUDE_DIRECTORIES "${onnxruntime_prebuilt_SOURCE_DIR}/include"
    SYSTEM TRUE
  )
endif()

# ---------------------------------------------------------------------------
# cpp-httplib v0.72.0 (MIT): header-only HTTP server/client. Used for the mock
# alert servers in tests and the embedded API server (Phase 5). TLS is not
# enabled for this target; alert delivery uses the platform HTTP client
# (WinHTTP / libcurl).
# ---------------------------------------------------------------------------
FetchContent_Declare(cpp_httplib
  URL https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.72.0.tar.gz
  URL_HASH SHA256=9de44ef21c61ed0ab09d2f3d3ee31fb3d51b7c2926c6da4623f409df8ba2f510
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(HTTPLIB_COMPILE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_INSTALL OFF CACHE BOOL "" FORCE)
set(HTTPLIB_TEST OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_WOLFSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_MBEDTLS_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(cpp_httplib)
if(TARGET httplib::httplib)
  set_target_properties(httplib::httplib PROPERTIES SYSTEM TRUE)
endif()

# ---------------------------------------------------------------------------
# Platform HTTP client runtime for alert delivery: WinHTTP on Windows,
# libcurl (OpenSSL) on POSIX.
# ---------------------------------------------------------------------------
if(NOT WIN32)
  find_package(CURL REQUIRED)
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
