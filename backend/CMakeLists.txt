cmake_minimum_required(VERSION 3.24)
project(cdn VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(CDN_BUILD_TESTS "Build the unit and integration tests" ON)
set(CDN_SANITIZE "" CACHE STRING "Search for errors while running: address or thread (Linux only)")

# Dependencies come from the system package manager (MSYS2 on Windows, apt in
# Docker), so nothing is downloaded or compiled from source at configure time.
find_package(Threads REQUIRED)
find_package(Boost 1.81 REQUIRED CONFIG)
find_package(nlohmann_json 3.10 REQUIRED CONFIG)
find_package(spdlog 1.9 REQUIRED CONFIG)
find_package(OpenSSL REQUIRED COMPONENTS SSL Crypto)
find_package(ZLIB REQUIRED)
find_library(BROTLI_ENCODER brotlienc REQUIRED)

if(CDN_SANITIZE STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
elseif(CDN_SANITIZE STREQUAL "thread")
  # Asio's fences are not understood by it, which gives thousands of warnings.
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -Wno-tsan)
  add_link_options(-fsanitize=thread)
elseif(CDN_SANITIZE)
  message(FATAL_ERROR "CDN_SANITIZE must be address or thread")
endif()

add_library(cdn_core STATIC
  src/cache/cache_entry.cpp
  src/cache/cache_policy.cpp
  src/cache/cache_store.cpp
  src/cache/compression.cpp
  src/cache/disk_cache.cpp
  src/common/config.cpp
  src/common/http_date.cpp
  src/common/logger.cpp
  src/control/runtime_config.cpp
  src/edge/edge_control.cpp
  src/edge/edge_handler.cpp
  src/monitoring/admin.cpp
  src/monitoring/edge_clients.cpp
  src/monitoring/health.cpp
  src/monitoring/log_buffer.cpp
  src/monitoring/objects.cpp
  src/monitoring/process_usage.cpp
  src/monitoring/purge.cpp
  src/monitoring/server_stats.cpp
  src/network/client_address.cpp
  src/network/conditional.cpp
  src/network/endpoint_dispatcher.cpp
  src/network/forwarding.cpp
  src/network/http_reply.cpp
  src/network/http_server.cpp
  src/network/io_thread_pool.cpp
  src/network/query.cpp
  src/network/range.cpp
  src/network/tls.cpp
  src/network/upstream_client.cpp
  src/origin/mime_types.cpp
  src/origin/static_file_handler.cpp
  src/origin/url_path.cpp
  src/proxy/proxy_handler.cpp
  src/router/delivery.cpp
  src/router/edge.cpp
  src/router/edge_pool.cpp
  src/router/health_checker.cpp
  src/router/load_balancer.cpp
  src/router/rate_limiter.cpp)
target_include_directories(cdn_core PUBLIC include)
target_link_libraries(cdn_core PUBLIC
  Boost::headers nlohmann_json::nlohmann_json spdlog::spdlog OpenSSL::SSL OpenSSL::Crypto
  ZLIB::ZLIB ${BROTLI_ENCODER}
  Threads::Threads)
# Stream files in 64 KiB pieces; the 4 KiB default costs 16 times the reads.
target_compile_definitions(cdn_core PUBLIC BOOST_BEAST_FILE_BUFFER_SIZE=65536)
# Debug builds stop at any misuse of the standard library, such as reading past
# the end of a string, instead of continuing with wrong data.
target_compile_definitions(cdn_core PUBLIC $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
# Asio and Beast dominate compile time; parse them once.
target_precompile_headers(cdn_core PRIVATE
  <boost/asio.hpp> <boost/beast.hpp> <nlohmann/json.hpp> <spdlog/spdlog.h>)

if(WIN32)
  target_compile_definitions(cdn_core PUBLIC _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(cdn_core PUBLIC ws2_32 mswsock)
endif()

if(MSVC)
  target_compile_options(cdn_core PUBLIC /W4 /permissive- /utf-8 /bigobj)
else()
  target_compile_options(cdn_core PUBLIC -Wall -Wextra -Wpedantic)
  if(MINGW)
    target_compile_options(cdn_core PUBLIC -Wa,-mbig-obj)
    # Asio has two kinds of threads for MinGW and picks one by whether pthread.h
    # was included before it. Files that differ in this must not be linked
    # together: one would wait for a thread of the other kind, which returns at
    # once, and the thread would go on in memory that has been freed.
    target_compile_definitions(cdn_core PUBLIC BOOST_ASIO_HAS_PTHREADS=1)
  endif()
endif()

add_executable(cdn_node src/main.cpp)
target_link_libraries(cdn_node PRIVATE cdn_core)
target_precompile_headers(cdn_node REUSE_FROM cdn_core)

# The API server needs PostgreSQL and Redis libraries, which only Linux builds have.
# Everything else is built without them.
find_package(PkgConfig)
if(PKG_CONFIG_FOUND)
  pkg_check_modules(PQXX IMPORTED_TARGET libpqxx>=7.9)
  pkg_check_modules(HIREDIS IMPORTED_TARGET hiredis>=1.0)
endif()
if(PQXX_FOUND AND HIREDIS_FOUND)
  set(CDN_BUILD_API ON)
  # It asks for 64-bit file offsets, which 64-bit systems have anyway. The definition
  # would keep the precompiled header from being used.
  set_target_properties(PkgConfig::HIREDIS PROPERTIES INTERFACE_COMPILE_OPTIONS "")
  add_library(cdn_api_core STATIC
    src/api/account_routes.cpp
    src/api/administration_routes.cpp
    src/api/analytics_routes.cpp
    src/api/cache_routes.cpp
    src/api/infrastructure_routes.cpp
    src/api/input.cpp
    src/api/live_hub.cpp
    src/api/log_routes.cpp
    src/api/node_views.cpp
    src/api/router.cpp
    src/control/collector.cpp
    src/control/desired_state.cpp
    src/control/node_client.cpp
    src/control/reconciler.cpp
    src/database/migrations.cpp
    src/database/pool.cpp
    src/database/redis.cpp
    src/security/accounts.cpp
    src/security/secrets.cpp)
  target_link_libraries(cdn_api_core PUBLIC cdn_core PkgConfig::PQXX PkgConfig::HIREDIS)
  target_precompile_headers(cdn_api_core REUSE_FROM cdn_core)
  add_executable(cdn_api src/api_main.cpp)
  target_link_libraries(cdn_api PRIVATE cdn_api_core)
  target_precompile_headers(cdn_api REUSE_FROM cdn_core)
else()
  message(STATUS "libpqxx or hiredis not found: building without the API server")
endif()

if(CDN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
