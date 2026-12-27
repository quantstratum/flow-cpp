cmake_minimum_required(VERSION 3.25)

project(
  flow-cpp
  VERSION 0.1.2
  DESCRIPTION "Read only C++23 client for the QuantStratum Flow data API"
  LANGUAGES CXX
)

# Not for publication: there are no install or package rules until the owner decides on it and on
# the licence.

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(FLOW_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
option(FLOW_BUILD_EXAMPLES "Build the examples" ${PROJECT_IS_TOP_LEVEL})
option(FLOW_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(FLOW_SANITIZE "Build with the address and undefined behaviour sanitizers" OFF)

# WebSocket is not experimental since 8.11, and 8.14 lets the client send the pong. A libcurl built
# without it opens no stream.
find_package(CURL 8.14 REQUIRED)

include(FetchContent)
FetchContent_Declare(
  nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
  SYSTEM
  FIND_PACKAGE_ARGS 3.11
)
FetchContent_MakeAvailable(nlohmann_json)
if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND TARGET nlohmann_json)
  # The Apple driver looks in /usr/local/include before any system directory, so an old copy there
  # would win. An ordinary directory comes first, and the prefix keeps its warnings out.
  set_target_properties(nlohmann_json PROPERTIES SYSTEM OFF)
  add_compile_options(--system-header-prefix=nlohmann/)
endif()

add_library(
  flow STATIC
  src/client.cpp
  src/curl_common.cpp
  src/curl_transport.cpp
  src/decimal.cpp
  src/decode.cpp
  src/http.cpp
  src/models.cpp
  src/stream.cpp
  src/websocket.cpp
)
add_library(flow::flow ALIAS flow)
target_include_directories(flow PUBLIC include)
target_link_libraries(flow PRIVATE CURL::libcurl nlohmann_json::nlohmann_json)

set(FLOW_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
if(FLOW_WARNINGS_AS_ERRORS)
  list(APPEND FLOW_WARNINGS -Werror)
endif()
target_compile_options(flow PRIVATE ${FLOW_WARNINGS})

if(FLOW_SANITIZE)
  target_compile_options(
    flow PUBLIC -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
  )
  target_link_options(flow PUBLIC -fsanitize=address,undefined)
endif()

if(FLOW_BUILD_EXAMPLES)
  foreach(example history live)
    add_executable(${example} examples/${example}.cpp)
    target_link_libraries(${example} PRIVATE flow::flow)
    target_compile_options(${example} PRIVATE ${FLOW_WARNINGS})
  endforeach()
endif()

if(FLOW_BUILD_TESTS)
  enable_testing()
  find_package(Threads REQUIRED)
  add_executable(
    flow_tests
    tests/main.cpp
    tests/test_client.cpp
    tests/test_conformance.cpp
    tests/test_http.cpp
    tests/test_loopback.cpp
    tests/test_stream.cpp
    tests/test_values.cpp
  )
  # The tests of the values also read the internal headers.
  target_include_directories(flow_tests PRIVATE src)
  target_compile_definitions(
    flow_tests PRIVATE FLOW_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
  )
  target_link_libraries(flow_tests PRIVATE flow::flow nlohmann_json::nlohmann_json Threads::Threads)
  target_compile_options(flow_tests PRIVATE ${FLOW_WARNINGS})
  add_test(NAME flow_tests COMMAND flow_tests)
endif()
