find_package(GTest REQUIRED CONFIG)
include(GoogleTest)

add_executable(cdn_tests
  cache_test.cpp
  config_test.cpp
  edge_test.cpp
  endpoint_dispatcher_test.cpp
  fuzz_test.cpp
  http_server_test.cpp
  monitoring_test.cpp
  origin_test.cpp
  proxy_test.cpp
  router_test.cpp
  runtime_config_test.cpp
  tls_test.cpp)
target_link_libraries(cdn_tests PRIVATE cdn_core GTest::gtest GTest::gtest_main)
target_precompile_headers(cdn_tests REUSE_FROM cdn_core)

# Runs the finished program as separate processes.
add_executable(cdn_system_tests cluster.cpp system_test.cpp)
target_link_libraries(cdn_system_tests PRIVATE cdn_core GTest::gtest GTest::gtest_main)
target_precompile_headers(cdn_system_tests REUSE_FROM cdn_core)
add_dependencies(cdn_system_tests cdn_node)

# Prints speed figures; see scripts/load-test.ps1.
add_executable(cdn_load_test cluster.cpp load_test.cpp)
target_link_libraries(cdn_load_test PRIVATE cdn_core)
target_precompile_headers(cdn_load_test REUSE_FROM cdn_core)
add_dependencies(cdn_load_test cdn_node)

# Set on the files that need them: target-wide definitions would not match the
# flags the shared precompiled header was built with.
set_source_files_properties(cluster.cpp config_test.cpp fuzz_test.cpp PROPERTIES
  COMPILE_DEFINITIONS "CDN_CONFIG_DIR=\"${PROJECT_SOURCE_DIR}/../config\";CDN_NODE_PROGRAM=\"$<TARGET_FILE:cdn_node>\""
  SKIP_PRECOMPILE_HEADERS ON)

# PRE_TEST: enumerate tests when ctest runs rather than as a build step.
set(CDN_TEST_TIMEOUT 60)
if(CDN_SANITIZE)
  set(CDN_TEST_TIMEOUT 240)  # Everything is several times slower.
endif()
gtest_discover_tests(cdn_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT ${CDN_TEST_TIMEOUT})
# Each of these keeps several processes busy, so ctest runs fewer at a time.
gtest_discover_tests(cdn_system_tests DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 120 PROCESSORS 2 LABELS system)
# Far too short for meaningful figures, but any error fails the test.
add_test(NAME LoadTest.ShortRun COMMAND cdn_load_test --seconds 0.2)
set_tests_properties(LoadTest.ShortRun PROPERTIES TIMEOUT 120 PROCESSORS 2 LABELS system)

if(CDN_BUILD_API)
  add_executable(cdn_api_tests api_test.cpp collector_test.cpp
    operation_test.cpp)
  target_link_libraries(cdn_api_tests PRIVATE cdn_api_core GTest::gtest GTest::gtest_main)
  target_compile_definitions(cdn_api_tests PRIVATE
    CDN_MIGRATIONS_DIR="${PROJECT_SOURCE_DIR}/../database/migrations")
  gtest_discover_tests(cdn_api_tests DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT ${CDN_TEST_TIMEOUT} LABELS api)
endif()
