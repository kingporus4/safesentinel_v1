include(GoogleTest)

# Adds a GoogleTest executable and registers each test case with CTest.
#   sentinel_add_unit_test(<target> SOURCES <files...> LIBRARIES <libs...>)
function(sentinel_add_unit_test target)
  cmake_parse_arguments(ARG "" "" "SOURCES;LIBRARIES" ${ARGN})
  add_executable(${target} ${ARG_SOURCES})
  target_link_libraries(${target} PRIVATE GTest::gtest_main ${ARG_LIBRARIES})
  target_compile_definitions(${target} PRIVATE SENTINEL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  sentinel_apply_strict_warnings(${target})
  sentinel_apply_sanitizers(${target})
  gtest_discover_tests(${target}
    DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 120
  )
endfunction()

sentinel_add_unit_test(core_result_test
  SOURCES unit/core/result_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_time_test
  SOURCES unit/core/time_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_id_test
  SOURCES unit/core/id_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_crypto_test
  SOURCES unit/core/crypto_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_bounded_queue_test
  SOURCES unit/core/bounded_queue_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_metrics_test
  SOURCES unit/core/metrics_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_redact_test
  SOURCES unit/core/redact_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_logging_test
  SOURCES unit/core/logging_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_config_test
  SOURCES unit/core/config_test.cpp
  LIBRARIES sentinel::core nlohmann_json_schema_validator::validator
)
sentinel_add_unit_test(core_env_test
  SOURCES unit/core/env_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(store_sqlite_test
  SOURCES unit/store/sqlite_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(store_migrations_test
  SOURCES unit/store/migrations_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(store_health_repo_test
  SOURCES unit/store/health_repo_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(app_cli_test
  SOURCES unit/app/cli_test.cpp
  LIBRARIES sentinel::app
)
sentinel_add_unit_test(app_stream_health_test
  SOURCES unit/app/stream_health_test.cpp
  LIBRARIES sentinel::app
)
sentinel_add_unit_test(app_runtime_config_test
  SOURCES unit/app/runtime_config_test.cpp
  LIBRARIES sentinel::app
)
sentinel_add_unit_test(app_process_signals_test
  SOURCES unit/app/process_signals_test.cpp
  LIBRARIES sentinel::app
)
sentinel_add_unit_test(app_camera_runner_test
  SOURCES unit/app/camera_runner_test.cpp
  LIBRARIES sentinel::app
)
target_compile_definitions(app_camera_runner_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(app_camera_runner_test sentinel-media-child)
sentinel_add_unit_test(app_runtime_test
  SOURCES unit/app/runtime_test.cpp
  LIBRARIES sentinel::app
)
target_compile_definitions(app_runtime_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(app_runtime_test sentinel-media-child)
sentinel_add_unit_test(app_simulate_video_test
  SOURCES unit/app/simulate_video_test.cpp
  LIBRARIES sentinel::app
)
target_compile_definitions(app_simulate_video_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(app_simulate_video_test sentinel-media-child)
sentinel_add_unit_test(contracts_interface_headers_test
  SOURCES unit/contracts/interface_headers_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(media_foundation_test
  SOURCES
    unit/media/wire_format_test.cpp
    unit/media/error_classifier_test.cpp
    unit/media/frame_sampler_test.cpp
    unit/media/test_video_source_test.cpp
  LIBRARIES sentinel::media
)

# Test-only helper executable standing in for the media child in supervisor tests.
add_executable(sentinel_child_test_helper tools/child_test_helper.cpp)
sentinel_apply_strict_warnings(sentinel_child_test_helper)
sentinel_apply_sanitizers(sentinel_child_test_helper)

sentinel_add_unit_test(media_child_process_test
  SOURCES unit/media/child_process_test.cpp
  LIBRARIES sentinel::media
)
target_compile_definitions(media_child_process_test PRIVATE
  SENTINEL_CHILD_TEST_HELPER="$<TARGET_FILE:sentinel_child_test_helper>"
)
add_dependencies(media_child_process_test sentinel_child_test_helper)

sentinel_add_unit_test(media_process_ffmpeg_source_test
  SOURCES unit/media/process_ffmpeg_source_test.cpp
  LIBRARIES sentinel::media
)
target_compile_definitions(media_process_ffmpeg_source_test PRIVATE
  SENTINEL_CHILD_TEST_HELPER="$<TARGET_FILE:sentinel_child_test_helper>"
)
add_dependencies(media_process_ffmpeg_source_test sentinel_child_test_helper)

# End-to-end tests spawning the real sentinel-media-child executable.
sentinel_add_unit_test(media_pipeline_integration_test
  SOURCES integration/media_pipeline_test.cpp
  LIBRARIES sentinel::media
)
target_compile_definitions(media_pipeline_integration_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(media_pipeline_integration_test sentinel-media-child)

# Manual RTSP loop-rig probe (used by scripts/rtsp_rig.*; never shipped).
add_executable(sentinel-rig-probe tools/media_rig_probe.cpp)
set_target_properties(sentinel-rig-probe PROPERTIES OUTPUT_NAME "sentinel-rig-probe")
target_link_libraries(sentinel-rig-probe PRIVATE sentinel::media)
sentinel_apply_strict_warnings(sentinel-rig-probe)
sentinel_apply_sanitizers(sentinel-rig-probe)

# RTSP rig integration tests: skipped unless the rig environment variables
# SENTINEL_RTSP_TEST_URL / SENTINEL_RTSP_BAD_AUTH_URL are set.
sentinel_add_unit_test(media_rtsp_rig_test
  SOURCES integration/media_rtsp_rig_test.cpp
  LIBRARIES sentinel::media
)
add_dependencies(media_rtsp_rig_test sentinel-media-child)
