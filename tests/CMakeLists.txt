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
sentinel_add_unit_test(core_secrets_test
  SOURCES unit/core/secrets_test.cpp
  LIBRARIES sentinel::core
)
sentinel_add_unit_test(core_system_stats_test
  SOURCES unit/core/system_stats_test.cpp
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
sentinel_add_unit_test(store_event_repo_test
  SOURCES unit/store/event_repo_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(store_system_event_repo_test
  SOURCES unit/store/system_event_repo_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(store_alert_repo_test
  SOURCES unit/store/alert_repo_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(store_auth_repo_test
  SOURCES unit/store/auth_repo_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(store_config_repo_test
  SOURCES unit/store/config_repo_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(api_auth_service_test
  SOURCES unit/api/auth_service_test.cpp
  LIBRARIES sentinel::api
)
sentinel_add_unit_test(api_config_service_test
  SOURCES unit/api/config_service_test.cpp
  LIBRARIES sentinel::api
)
sentinel_add_unit_test(api_guard_presenter_test
  SOURCES unit/api/guard_presenter_test.cpp
  LIBRARIES sentinel::api
)
sentinel_add_unit_test(api_zip_archive_test
  SOURCES unit/api/zip_archive_test.cpp
  LIBRARIES sentinel::api
)
sentinel_add_unit_test(app_cli_web_options_test
  SOURCES unit/app/cli_web_options_test.cpp
  LIBRARIES sentinel::app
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
sentinel_add_unit_test(app_camera_runner_subjects_test
  SOURCES unit/app/camera_runner_subjects_test.cpp
  LIBRARIES sentinel::app
)
sentinel_add_unit_test(app_runtime_test
  SOURCES unit/app/runtime_test.cpp
  LIBRARIES sentinel::app httplib::httplib
)
target_compile_definitions(app_runtime_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(app_runtime_test sentinel-media-child)
sentinel_add_unit_test(app_vision_config_test
  SOURCES unit/app/vision_config_test.cpp
  LIBRARIES sentinel::app
)
sentinel_add_unit_test(app_evidence_config_test
  SOURCES unit/app/evidence_config_test.cpp
  LIBRARIES sentinel::app
)
sentinel_add_unit_test(app_simulate_video_test
  SOURCES unit/app/simulate_video_test.cpp
  LIBRARIES sentinel::app
)
target_compile_definitions(app_simulate_video_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(app_simulate_video_test sentinel-media-child)
sentinel_add_unit_test(baseline_math_test
  SOURCES unit/baseline/baseline_math_test.cpp
  LIBRARIES sentinel::baseline
)
sentinel_add_unit_test(baseline_config_test
  SOURCES unit/baseline/baseline_config_test.cpp
  LIBRARIES sentinel::baseline
)
sentinel_add_unit_test(baseline_repo_test
  SOURCES unit/baseline/baseline_repo_test.cpp
  LIBRARIES sentinel::baseline
)
sentinel_add_unit_test(baseline_aggregator_test
  SOURCES unit/baseline/baseline_aggregator_test.cpp
  LIBRARIES sentinel::baseline
)
sentinel_add_unit_test(baseline_service_test
  SOURCES unit/baseline/baseline_service_test.cpp
  LIBRARIES sentinel::baseline
)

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

sentinel_add_unit_test(vision_preprocess_test
  SOURCES unit/vision/preprocess_test.cpp
  LIBRARIES sentinel::vision
)
sentinel_add_unit_test(vision_model_adapters_test
  SOURCES unit/vision/model_adapters_test.cpp
  LIBRARIES sentinel::vision
)
sentinel_add_unit_test(vision_onnx_backend_test
  SOURCES unit/vision/onnx_backend_test.cpp
  LIBRARIES sentinel::vision
)

sentinel_add_unit_test(geom_polygon_test
  SOURCES unit/geom/polygon_test.cpp
  LIBRARIES sentinel::geom
)
sentinel_add_unit_test(geom_geometry_test
  SOURCES unit/geom/geometry_test.cpp
  LIBRARIES sentinel::geom
)
sentinel_add_unit_test(geom_homography_test
  SOURCES unit/geom/homography_test.cpp
  LIBRARIES sentinel::geom
)
sentinel_add_unit_test(geom_schedule_test
  SOURCES unit/geom/schedule_test.cpp
  LIBRARIES sentinel::geom
)
sentinel_add_unit_test(vision_privacy_mask_test
  SOURCES unit/vision/privacy_mask_test.cpp
  LIBRARIES sentinel::vision
)
sentinel_add_unit_test(vision_motion_gate_test
  SOURCES unit/vision/motion_gate_test.cpp
  LIBRARIES sentinel::vision
)
sentinel_add_unit_test(vision_inference_test
  SOURCES unit/vision/inference_test.cpp
  LIBRARIES sentinel::vision
)

sentinel_add_unit_test(evidence_atomic_file_test
  SOURCES unit/evidence/atomic_file_test.cpp
  LIBRARIES sentinel::evidence
)
sentinel_add_unit_test(evidence_overlay_test
  SOURCES unit/evidence/overlay_test.cpp
  LIBRARIES sentinel::evidence
)
sentinel_add_unit_test(evidence_ring_buffer_test
  SOURCES unit/evidence/ring_buffer_test.cpp
  LIBRARIES sentinel::evidence
)
sentinel_add_unit_test(evidence_clip_encoder_test
  SOURCES unit/evidence/clip_encoder_test.cpp
  LIBRARIES sentinel::evidence
)
sentinel_add_unit_test(evidence_service_test
  SOURCES unit/evidence/evidence_service_test.cpp
  LIBRARIES sentinel::evidence
)
sentinel_add_unit_test(alert_config_test
  SOURCES unit/alert/alert_config_test.cpp
  LIBRARIES sentinel::alert
)
sentinel_add_unit_test(alert_payload_test
  SOURCES unit/alert/alert_payload_test.cpp
  LIBRARIES sentinel::alert
)
sentinel_add_unit_test(alert_channel_test
  SOURCES unit/alert/alert_channel_test.cpp
  LIBRARIES sentinel::alert
)
sentinel_add_unit_test(alert_dispatcher_test
  SOURCES unit/alert/alert_dispatcher_test.cpp
  LIBRARIES sentinel::alert
)
sentinel_add_unit_test(alert_http_integration_test
  SOURCES integration/alert_http_integration_test.cpp
  LIBRARIES sentinel::alert httplib::httplib
)
sentinel_add_unit_test(api_auth_config_test
  SOURCES integration/api_auth_config_test.cpp
  LIBRARIES sentinel::app httplib::httplib
)
target_compile_definitions(api_auth_config_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(api_auth_config_test sentinel-media-child)
sentinel_add_unit_test(api_media_system_test
  SOURCES integration/api_media_system_test.cpp
  LIBRARIES sentinel::app httplib::httplib
)
target_compile_definitions(api_media_system_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(api_media_system_test sentinel-media-child)
sentinel_add_unit_test(api_web_ui_test
  SOURCES integration/api_web_ui_test.cpp
  LIBRARIES sentinel::app httplib::httplib
)
target_compile_definitions(api_web_ui_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(api_web_ui_test sentinel-media-child)
sentinel_add_unit_test(api_red_team_test
  SOURCES integration/api_red_team_test.cpp
  LIBRARIES sentinel::app httplib::httplib
)
target_compile_definitions(api_red_team_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(api_red_team_test sentinel-media-child)
sentinel_add_unit_test(runtime_soak_chaos_test
  SOURCES integration/runtime_soak_chaos_test.cpp
  LIBRARIES sentinel::app httplib::httplib
)
target_compile_definitions(runtime_soak_chaos_test PRIVATE
  SENTINEL_MEDIA_CHILD_EXE="$<TARGET_FILE:sentinel-media-child>"
)
add_dependencies(runtime_soak_chaos_test sentinel-media-child)

sentinel_add_unit_test(track_kalman_test
  SOURCES unit/track/kalman_test.cpp
  LIBRARIES sentinel::track
)
sentinel_add_unit_test(track_hungarian_test
  SOURCES unit/track/hungarian_test.cpp
  LIBRARIES sentinel::track
)
sentinel_add_unit_test(track_tracker_test
  SOURCES unit/track/tracker_test.cpp
  LIBRARIES sentinel::track
)

sentinel_add_unit_test(rules_scoring_test
  SOURCES unit/rules/scoring_test.cpp
  LIBRARIES sentinel::rules
)
sentinel_add_unit_test(rules_stationary_memory_test
  SOURCES unit/rules/stationary_memory_test.cpp
  LIBRARIES sentinel::rules
)
sentinel_add_unit_test(rules_rule_config_test
  SOURCES unit/rules/rule_config_test.cpp
  LIBRARIES sentinel::rules
)
sentinel_add_unit_test(rules_evaluators_test
  SOURCES unit/rules/evaluators_test.cpp
  LIBRARIES sentinel::rules
)
sentinel_add_unit_test(rules_rule_engine_test
  SOURCES unit/rules/rule_engine_test.cpp
  LIBRARIES sentinel::rules
)
sentinel_add_unit_test(rules_rule_baseline_test
  SOURCES unit/rules/rule_baseline_test.cpp
  LIBRARIES sentinel::rules
)
sentinel_add_unit_test(rules_metric_world_test
  SOURCES unit/rules/metric_world_test.cpp
  LIBRARIES sentinel::rules
)
sentinel_add_unit_test(rules_rule_event_rotation_test
  SOURCES unit/rules/rule_event_rotation_test.cpp
  LIBRARIES sentinel::rules
)
sentinel_add_unit_test(verify_config_test
  SOURCES unit/verify/verification_config_test.cpp
  LIBRARIES sentinel::verify
)
sentinel_add_unit_test(verify_http_verifier_test
  SOURCES unit/verify/http_verifier_test.cpp
  LIBRARIES sentinel::verify
)
sentinel_add_unit_test(verify_service_test
  SOURCES unit/verify/verification_service_test.cpp
  LIBRARIES sentinel::verify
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

# Phase 2 reference vision benchmark harness (manual, not run in CI).
add_executable(sentinel-vision-bench tools/vision_bench.cpp)
set_target_properties(sentinel-vision-bench PROPERTIES OUTPUT_NAME "sentinel-vision-bench")
target_link_libraries(sentinel-vision-bench PRIVATE sentinel::vision)
target_compile_definitions(sentinel-vision-bench PRIVATE SENTINEL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(WIN32)
  target_link_libraries(sentinel-vision-bench PRIVATE psapi)
endif()
sentinel_apply_strict_warnings(sentinel-vision-bench)
sentinel_apply_sanitizers(sentinel-vision-bench)

# RTSP rig integration tests: skipped unless the rig environment variables
# SENTINEL_RTSP_TEST_URL / SENTINEL_RTSP_BAD_AUTH_URL are set.
sentinel_add_unit_test(media_rtsp_rig_test
  SOURCES integration/media_rtsp_rig_test.cpp
  LIBRARIES sentinel::media
)
add_dependencies(media_rtsp_rig_test sentinel-media-child)
