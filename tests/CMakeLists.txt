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
sentinel_add_unit_test(store_sqlite_test
  SOURCES unit/store/sqlite_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(store_migrations_test
  SOURCES unit/store/migrations_test.cpp
  LIBRARIES sentinel::store
)
sentinel_add_unit_test(app_cli_test
  SOURCES unit/app/cli_test.cpp
  LIBRARIES sentinel::app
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
