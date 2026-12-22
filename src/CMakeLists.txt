# ---------------------------------------------------------------------------
# sentinel_core: pure-C++20 foundations (Phase 0)
# ---------------------------------------------------------------------------
add_library(sentinel_core STATIC
  core/result.cpp
  core/version.cpp
  core/time.cpp
  core/id.cpp
  core/crypto.cpp
  core/metrics.cpp
  core/redact.cpp
  core/logging.cpp
  core/env.cpp
  core/config.cpp
  core/secrets.cpp
  core/system_stats.cpp
)
add_library(sentinel::core ALIAS sentinel_core)
target_include_directories(sentinel_core
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_BINARY_DIR}/generated"
)
target_link_libraries(sentinel_core
  PUBLIC
    nlohmann_json::nlohmann_json
  PRIVATE
    spdlog::spdlog
    sodium
    nlohmann_json_schema_validator::validator
)
if(WIN32)
  target_link_libraries(sentinel_core PRIVATE psapi)
endif()
sentinel_apply_strict_warnings(sentinel_core)
sentinel_apply_sanitizers(sentinel_core)

# ---------------------------------------------------------------------------
# sentinel_track: Kalman filter, Hungarian assignment and the multi-object
# tracker with kinematics and zone dwell (Phase 2)
# ---------------------------------------------------------------------------
add_library(sentinel_track STATIC
  track/kalman.cpp
  track/hungarian.cpp
  track/tracker.cpp
)
add_library(sentinel::track ALIAS sentinel_track)
target_link_libraries(sentinel_track
  PUBLIC
    sentinel::core
    sentinel::geom
)
sentinel_apply_strict_warnings(sentinel_track)
sentinel_apply_sanitizers(sentinel_track)

# ---------------------------------------------------------------------------
# sentinel_rules: rule definitions, evaluators R1-R8, instance state machine
# and event lifecycle (Phase 3)
# ---------------------------------------------------------------------------
add_library(sentinel_rules STATIC
  rules/rule_types.cpp
  rules/rule_config.cpp
  rules/stationary_memory.cpp
  rules/scoring.cpp
  rules/evaluators.cpp
  rules/rule_engine.cpp
)
add_library(sentinel::rules ALIAS sentinel_rules)
target_link_libraries(sentinel_rules
  PUBLIC
    sentinel::core
    sentinel::geom
    sentinel::track
)
sentinel_apply_strict_warnings(sentinel_rules)
sentinel_apply_sanitizers(sentinel_rules)

# ---------------------------------------------------------------------------
# sentinel_media_protocol: pipe wire protocol shared by the supervisor and
# the isolated media child (no OpenCV or core dependency)
# ---------------------------------------------------------------------------
add_library(sentinel_media_protocol STATIC
  media/wire_format.cpp
)
add_library(sentinel::media_protocol ALIAS sentinel_media_protocol)
target_include_directories(sentinel_media_protocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
sentinel_apply_strict_warnings(sentinel_media_protocol)
sentinel_apply_sanitizers(sentinel_media_protocol)

# ---------------------------------------------------------------------------
# sentinel_media: source-neutral frame model + ingest adapters (Phase 1)
# ---------------------------------------------------------------------------
add_library(sentinel_media STATIC
  media/error_classifier.cpp
  media/frame_sampler.cpp
  media/child_process.cpp
  media/process_ffmpeg_source.cpp
  media/file_source.cpp
  media/test_video_source.cpp
)
add_library(sentinel::media ALIAS sentinel_media)
target_include_directories(sentinel_media PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sentinel_media
  PUBLIC
    sentinel::core
    sentinel::media_protocol
    opencv_core
)
sentinel_apply_strict_warnings(sentinel_media)
sentinel_apply_sanitizers(sentinel_media)

# ---------------------------------------------------------------------------
# sentinel_geom: geometric primitives (Phase 2 minimal subset: polygon tests
# and rasterization; expanded in Phase 3)
# ---------------------------------------------------------------------------
add_library(sentinel_geom STATIC
  geom/polygon.cpp
  geom/geometry.cpp
  geom/homography.cpp
  geom/schedule.cpp
)
add_library(sentinel::geom ALIAS sentinel_geom)
target_include_directories(sentinel_geom PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sentinel_geom
  PUBLIC
    sentinel::core
    opencv_core
    opencv_imgproc
)
sentinel_apply_strict_warnings(sentinel_geom)
sentinel_apply_sanitizers(sentinel_geom)

# ---------------------------------------------------------------------------
# sentinel_vision: preprocessing, model adapters, ONNX Runtime backend,
# motion gate, privacy masks and the shared inference scheduler (Phase 2)
# ---------------------------------------------------------------------------
add_library(sentinel_vision STATIC
  vision/preprocess.cpp
  vision/model_adapters.cpp
  vision/detector_model.cpp
  vision/onnx_runtime_backend.cpp
  vision/privacy_mask.cpp
  vision/motion_gate.cpp
  vision/inference.cpp
)
add_library(sentinel::vision ALIAS sentinel_vision)
target_link_libraries(sentinel_vision
  PUBLIC
    sentinel::core
    sentinel::geom
    onnxruntime
    opencv_core
    opencv_imgproc
)
sentinel_apply_strict_warnings(sentinel_vision)
sentinel_apply_sanitizers(sentinel_vision)

# ---------------------------------------------------------------------------
# sentinel-media-child: isolated FFmpeg libav decode child (ADR-001)
#
# One process per camera; decodes untrusted bitstreams outside the engine
# address space and streams BGR24 frames over stdout. Links only the dynamic
# LGPL FFmpeg libraries (never GPL components).
# ---------------------------------------------------------------------------
add_executable(sentinel-media-child
  media_child/main.cpp
)
set_target_properties(sentinel-media-child PROPERTIES OUTPUT_NAME "sentinel-media-child")
target_link_libraries(sentinel-media-child
  PRIVATE
    sentinel::media_protocol
    FFmpeg::avformat
    FFmpeg::avcodec
    FFmpeg::avutil
    FFmpeg::swscale
)
sentinel_apply_strict_warnings(sentinel-media-child)
sentinel_apply_sanitizers(sentinel-media-child)

# ---------------------------------------------------------------------------
# sentinel_store: SQLite wrapper + forward-only migrations (Phase 0)
# ---------------------------------------------------------------------------
add_library(sentinel_store STATIC
  store/sqlite.cpp
  store/migrations.cpp
  store/health_repo.cpp
  store/event_repo.cpp
  store/system_event_repo.cpp
  store/alert_repo.cpp
  store/auth_repo.cpp
  store/config_repo.cpp
)
add_library(sentinel::store ALIAS sentinel_store)
target_link_libraries(sentinel_store
  PUBLIC
    sentinel::core
  PRIVATE
    sqlite3
)
sentinel_apply_strict_warnings(sentinel_store)
sentinel_apply_sanitizers(sentinel_store)

# ---------------------------------------------------------------------------
# sentinel_evidence: evidence pre-roll ring buffer, overlay/JPEG rendering,
# atomic evidence file finalization, FFmpeg libav clip encoding and the
# EvidenceService (Phase 4)
# ---------------------------------------------------------------------------
add_library(sentinel_evidence STATIC
  evidence/atomic_file.cpp
  evidence/overlay.cpp
  evidence/ring_buffer.cpp
  evidence/ffmpeg_clip_encoder.cpp
  evidence/evidence_service.cpp
)
add_library(sentinel::evidence ALIAS sentinel_evidence)
target_include_directories(sentinel_evidence PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sentinel_evidence
  PUBLIC
    sentinel::core
    sentinel::track
    sentinel::vision
    sentinel::store
    opencv_core
    opencv_imgproc
    opencv_imgcodecs
    FFmpeg::avformat
    FFmpeg::avcodec
    FFmpeg::avutil
    FFmpeg::swscale
)
sentinel_apply_strict_warnings(sentinel_evidence)
sentinel_apply_sanitizers(sentinel_evidence)

# ---------------------------------------------------------------------------
# sentinel_alert: alert outbox dispatcher, Telegram/webhook channels, HMAC
# payload signing and alert channel configuration (Phase 4)
# ---------------------------------------------------------------------------
add_library(sentinel_alert STATIC
  alert/alert_types.cpp
  alert/alert_config.cpp
  alert/alert_payload.cpp
  alert/alert_channel.cpp
  alert/http_client.cpp
  alert/alert_dispatcher.cpp
)
add_library(sentinel::alert ALIAS sentinel_alert)
target_include_directories(sentinel_alert PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sentinel_alert
  PUBLIC
    sentinel::core
    sentinel::geom
    sentinel::store
)
if(WIN32)
  target_link_libraries(sentinel_alert PRIVATE winhttp)
else()
  target_link_libraries(sentinel_alert PRIVATE CURL::libcurl)
endif()
sentinel_apply_strict_warnings(sentinel_alert)
sentinel_apply_sanitizers(sentinel_alert)

# ---------------------------------------------------------------------------
# sentinel_baseline: Welford statistics repository, window aggregation,
# warm-up/scoring, EWMA drift adaptation and reset (Phase 6, Sections 6.9/8.9)
# ---------------------------------------------------------------------------
add_library(sentinel_baseline STATIC
  baseline/baseline_math.cpp
  baseline/baseline_config.cpp
  baseline/baseline_repo.cpp
  baseline/baseline_aggregator.cpp
  baseline/baseline_service.cpp
)
add_library(sentinel::baseline ALIAS sentinel_baseline)
target_include_directories(sentinel_baseline PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sentinel_baseline
  PUBLIC
    sentinel::core
    sentinel::geom
    sentinel::rules
    sentinel::store
    sentinel::track
)
sentinel_apply_strict_warnings(sentinel_baseline)
sentinel_apply_sanitizers(sentinel_baseline)

# ---------------------------------------------------------------------------
# sentinel_verify: optional VLM verification hook (Phase 6, Section 6.10)
# ---------------------------------------------------------------------------
add_library(sentinel_verify STATIC
  verify/verification_config.cpp
  verify/http_verifier.cpp
  verify/verification_service.cpp
)
add_library(sentinel::verify ALIAS sentinel_verify)
target_include_directories(sentinel_verify PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sentinel_verify
  PUBLIC
    sentinel::core
    sentinel::store
  PRIVATE
    sentinel::alert
)
sentinel_apply_strict_warnings(sentinel_verify)
sentinel_apply_sanitizers(sentinel_verify)

# ---------------------------------------------------------------------------
# sentinel_api: embedded HTTP server, authentication/RBAC, configuration
# lifecycle service, REST/media routes and diagnostics (Phase 5)
# ---------------------------------------------------------------------------
add_library(sentinel_api STATIC
  api/auth_service.cpp
  api/config_service.cpp
  api/zip_archive.cpp
  api/preview_hub.cpp
  api/guard_presenter.cpp
  api/camera_capture.cpp
  api/http_server.cpp
  api/routes.cpp
)
add_library(sentinel::api ALIAS sentinel_api)
target_include_directories(sentinel_api PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sentinel_api
  PUBLIC
    sentinel::core
    sentinel::store
    sentinel::track
    opencv_core
  PRIVATE
    sentinel::alert
    sentinel::baseline
    sentinel::evidence
    sentinel::media
    sentinel::verify
    opencv_imgproc
    opencv_imgcodecs
    httplib::httplib
)
sentinel_apply_strict_warnings(sentinel_api)
sentinel_apply_sanitizers(sentinel_api)

# ---------------------------------------------------------------------------
# sentinel_app: CLI parsing + validate-config command (Phase 0) and the
# stream health observability bridge (Phase 1)
# ---------------------------------------------------------------------------
add_library(sentinel_app STATIC
  app/cli.cpp
  app/camera_pipeline.cpp
  app/camera_runner.cpp
  app/evidence_config.cpp
  app/process_signals.cpp
  app/runtime.cpp
  app/runtime_config.cpp
  app/simulate_video.cpp
  app/stream_health.cpp
  app/vision_config.cpp
)
add_library(sentinel::app ALIAS sentinel_app)
target_link_libraries(sentinel_app
  PUBLIC
    sentinel::core
    sentinel::api
    sentinel::baseline
    sentinel::verify
    sentinel::evidence
    sentinel::media
    sentinel::store
    sentinel::track
    sentinel::vision
    sentinel::rules
    sentinel::alert
)
target_compile_definitions(sentinel_app PRIVATE SENTINEL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
sentinel_apply_strict_warnings(sentinel_app)
sentinel_apply_sanitizers(sentinel_app)

add_executable(safe_sentinel
  main.cpp
)
set_target_properties(safe_sentinel PROPERTIES OUTPUT_NAME "safe-sentinel")
target_link_libraries(safe_sentinel
  PRIVATE
    sentinel::app
)
sentinel_apply_strict_warnings(safe_sentinel)
sentinel_apply_sanitizers(safe_sentinel)

# ---------------------------------------------------------------------------
# safe-sentinel-desktop: native desktop shell.
#   Windows: Win32 + WebView2, WebView2Loader.dll staged next to the exe.
#   Linux: GTK3 + WebKit2GTK 4.1 (system libraries).
# Embeds the runtime on a loopback ephemeral port, or attaches to an existing
# server with --attach.
# ---------------------------------------------------------------------------
if(SENTINEL_BUILD_DESKTOP AND WIN32)
  set(SENTINEL_DESKTOP_ICON "${CMAKE_SOURCE_DIR}/assets/safe-sentinel.ico")
  set(SENTINEL_DESKTOP_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/desktop/desktop.manifest")
  configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/desktop/resource.rc.in"
    "${CMAKE_BINARY_DIR}/generated/desktop/resource.rc"
    @ONLY
  )
  set(SENTINEL_DESKTOP_WEBVIEW2_DIR "${CMAKE_SOURCE_DIR}/third_party/webview2")
  # windres cannot handle space-separated include paths propagated from the
  # linked libraries, and the resource script has no #include dependencies, so
  # compile it as a standalone object instead of as a target source.
  if(MINGW)
    set(SENTINEL_DESKTOP_RC "${CMAKE_BINARY_DIR}/generated/desktop/resource.rc")
    set(SENTINEL_DESKTOP_RC_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/safe-sentinel-desktop-resource.obj")
    add_custom_command(
      OUTPUT "${SENTINEL_DESKTOP_RC_OBJECT}"
      COMMAND "${CMAKE_RC_COMPILER}" -O coff "${SENTINEL_DESKTOP_RC}"
              "${SENTINEL_DESKTOP_RC_OBJECT}"
      DEPENDS "${SENTINEL_DESKTOP_RC}" "${SENTINEL_DESKTOP_ICON}"
              "${SENTINEL_DESKTOP_MANIFEST}"
      COMMENT "Compiling Safe Sentinel desktop resources"
      VERBATIM
    )
    set(SENTINEL_DESKTOP_RESOURCE_SOURCE "${SENTINEL_DESKTOP_RC_OBJECT}")
  else()
    set(SENTINEL_DESKTOP_RESOURCE_SOURCE "${CMAKE_BINARY_DIR}/generated/desktop/resource.rc")
  endif()

  add_executable(safe_sentinel_desktop WIN32
    desktop/main.cpp
    desktop/desktop_shell.cpp
    desktop/webview_host.cpp
    desktop/tray.cpp
    desktop/desktop_util.cpp
    "${SENTINEL_DESKTOP_RESOURCE_SOURCE}"
  )
  set_target_properties(safe_sentinel_desktop PROPERTIES OUTPUT_NAME "safe-sentinel-desktop")
  target_include_directories(safe_sentinel_desktop
    PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_include_directories(safe_sentinel_desktop
    SYSTEM PRIVATE
      "${SENTINEL_DESKTOP_WEBVIEW2_DIR}/include"
  )
  target_compile_definitions(safe_sentinel_desktop
    PRIVATE
      NOMINMAX
      WIN32_LEAN_AND_MEAN
      UNICODE
      _UNICODE
      SENTINEL_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
  )
  target_link_libraries(safe_sentinel_desktop
    PRIVATE
      sentinel::app
      user32
      gdi32
      shell32
      ole32
      oleaut32
      dwmapi
  )
  if(MSVC)
    target_link_options(safe_sentinel_desktop PRIVATE /MANIFEST:NO)
  elseif(MINGW)
    # GNU ld merges the toolchain's default-manifest.o with the manifest
    # resource compiled from our .rc and fails ("multiple non-default
    # manifests"). Override the GCC endfile spec to drop default-manifest.o
    # for this target only.
    execute_process(
      COMMAND "${CMAKE_CXX_COMPILER}" -dumpspecs
      OUTPUT_VARIABLE _sentinel_gcc_specs
      OUTPUT_STRIP_TRAILING_WHITESPACE
      RESULT_VARIABLE _sentinel_gcc_specs_result
    )
    if(_sentinel_gcc_specs_result EQUAL 0)
      string(REPLACE "%:if-exists(default-manifest.o%s)" ""
             _sentinel_gcc_specs "${_sentinel_gcc_specs}")
      set(_sentinel_desktop_specs
          "${CMAKE_BINARY_DIR}/generated/desktop/mingw-no-default-manifest.specs")
      file(WRITE "${_sentinel_desktop_specs}" "${_sentinel_gcc_specs}\n")
      target_link_options(safe_sentinel_desktop PRIVATE "-specs=${_sentinel_desktop_specs}")
    endif()
  endif()
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_custom_command(TARGET safe_sentinel_desktop POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${SENTINEL_DESKTOP_WEBVIEW2_DIR}/x64/WebView2Loader.dll"
        "$<TARGET_FILE_DIR:safe_sentinel_desktop>/WebView2Loader.dll"
      COMMENT "Staging WebView2Loader.dll next to safe-sentinel-desktop.exe"
      VERBATIM
    )
  endif()
  sentinel_apply_strict_warnings(safe_sentinel_desktop)
  sentinel_apply_sanitizers(safe_sentinel_desktop)
elseif(SENTINEL_BUILD_DESKTOP AND UNIX AND NOT APPLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
  pkg_check_modules(WEBKIT2GTK REQUIRED IMPORTED_TARGET webkit2gtk-4.1 javascriptcoregtk-4.1)
  add_executable(safe_sentinel_desktop
    desktop/main_linux.cpp
    desktop/desktop_shell_linux.cpp
  )
  set_target_properties(safe_sentinel_desktop PROPERTIES OUTPUT_NAME "safe-sentinel-desktop")
  target_include_directories(safe_sentinel_desktop
    PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_compile_definitions(safe_sentinel_desktop
    PRIVATE
      SENTINEL_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
  )
  target_link_libraries(safe_sentinel_desktop
    PRIVATE
      sentinel::app
      PkgConfig::GTK3
      PkgConfig::WEBKIT2GTK
  )
  sentinel_apply_strict_warnings(safe_sentinel_desktop)
  sentinel_apply_sanitizers(safe_sentinel_desktop)
endif()
