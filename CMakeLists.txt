cmake_minimum_required(VERSION 3.24)
project(juice-ice-adapter LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  # Static CRT so the resulting binary has no external runtime DLL dependencies.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

include(FetchContent)

# ---------------------------------------------------------------------------
# Dependency: libjuice
# ---------------------------------------------------------------------------
set(NATIVE_ICE_LIBJUICE_DIR "" CACHE PATH "Path to local libjuice source directory")

set(NO_TESTS ON CACHE BOOL "" FORCE)
set(NO_SERVER ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

if(NATIVE_ICE_LIBJUICE_DIR AND EXISTS "${NATIVE_ICE_LIBJUICE_DIR}/CMakeLists.txt")
  message(STATUS "Using local libjuice at: ${NATIVE_ICE_LIBJUICE_DIR}")
  add_subdirectory("${NATIVE_ICE_LIBJUICE_DIR}" "${CMAKE_BINARY_DIR}/_deps/libjuice" EXCLUDE_FROM_ALL)
  set(_libjuice_check_dir "${NATIVE_ICE_LIBJUICE_DIR}")
else()
  FetchContent_Declare(
    libjuice
    GIT_REPOSITORY https://github.com/paullouisageneau/libjuice.git
    GIT_TAG        v1.7.6
    PATCH_COMMAND  git checkout -- include/ src/
      COMMAND      git apply --whitespace=nowarn "${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/libjuice-skip-private-relay-pairs.patch"
      COMMAND      git apply --whitespace=nowarn "${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/libjuice-turn-release.patch"
      COMMAND      git apply --whitespace=nowarn "${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/libjuice-consent-requests.patch"
      COMMAND      git apply --whitespace=nowarn "${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/libjuice-ice-role.patch"
  )
  FetchContent_MakeAvailable(libjuice)
  set(_libjuice_check_dir "${libjuice_SOURCE_DIR}")
endif()

file(READ "${_libjuice_check_dir}/src/addr.h" _libjuice_addr_h)
string(FIND "${_libjuice_addr_h}" "addr_is_private" _libjuice_patched_idx)
file(READ "${_libjuice_check_dir}/include/juice/juice.h" _libjuice_juice_h)
string(FIND "${_libjuice_juice_h}" "consent_from_requests" _libjuice_consent_idx)
string(FIND "${_libjuice_juice_h}" "ice_role" _libjuice_role_idx)
file(READ "${_libjuice_check_dir}/src/agent.c" _libjuice_agent_c)
string(FIND "${_libjuice_agent_c}" "agent_release_turn_allocations" _libjuice_turn_release_idx)
if(_libjuice_patched_idx EQUAL -1 OR _libjuice_consent_idx EQUAL -1 OR _libjuice_role_idx EQUAL -1 OR _libjuice_turn_release_idx EQUAL -1)
  message(FATAL_ERROR
    "libjuice at ${_libjuice_check_dir} is missing required patches in cmake/patches/. "
    "Apply cmake/patches/*.patch (or delete ${CMAKE_BINARY_DIR}/_deps/libjuice-* when using FetchContent) and reconfigure.")
endif()

# ---------------------------------------------------------------------------
# Dependency: nlohmann/json & GoogleTest
# ---------------------------------------------------------------------------
FetchContent_Declare(
  nlohmann_json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG        v3.11.3
)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(nlohmann_json)

include(CTest)

# ---------------------------------------------------------------------------
# Core library: netlink + bridge
# ---------------------------------------------------------------------------
add_library(native_ice_core STATIC
  src/netlink/IceAgent.cpp
  src/netlink/IceAgent.h
  src/netlink/Signal.cpp
  src/netlink/Signal.h
  src/bridge/GpgNet.cpp
  src/bridge/GpgNet.h
  src/bridge/PeerSession.cpp
  src/bridge/PeerSession.h
  src/bridge/RpcProtocol.cpp
  src/bridge/RpcProtocol.h
  src/bridge/Bridge.cpp
  src/bridge/Bridge.h
  src/bridge/Socket.h
)

target_include_directories(native_ice_core
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(native_ice_core
  PUBLIC
    nlohmann_json::nlohmann_json
  PRIVATE
    LibJuice::LibJuiceStatic
)

if(WIN32)
  target_link_libraries(native_ice_core PUBLIC ws2_32 winmm)
  target_compile_definitions(native_ice_core
    PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX
    PRIVATE _CRT_SECURE_NO_WARNINGS
  )
endif()

if(MSVC)
  target_compile_options(native_ice_core PRIVATE /W4 /WX)
else()
  target_compile_options(native_ice_core PRIVATE -Wall -Wextra -Werror)
endif()

set(NATIVE_ICE_VERSION "dev" CACHE STRING "Version string printed by --version")

# ---------------------------------------------------------------------------
# Executable: juice-ice-adapter
# ---------------------------------------------------------------------------
if(WIN32)
  add_executable(juice-ice-adapter
    src/main.cpp
    src/ui/AdapterUi.h
    src/ui/AdapterUi_win.cpp
    src/ui/DiagnosticsView.h
    src/ui/DiagnosticsView.cpp
    src/ui/resource.h
    src/ui/resource.rc
  )
  target_link_libraries(juice-ice-adapter
    PRIVATE
      native_ice_core
      comctl32
      shell32
      user32
      gdi32
  )
  if(MSVC)
    target_link_options(juice-ice-adapter PRIVATE "/MANIFEST:NO")
  endif()
else()
  add_executable(juice-ice-adapter
    src/main.cpp
    src/ui/AdapterUi.h
    src/ui/AdapterUi_stub.cpp
    src/ui/DiagnosticsView.h
    src/ui/DiagnosticsView.cpp
  )
  target_link_libraries(juice-ice-adapter
    PRIVATE
      native_ice_core
  )
endif()

target_compile_definitions(juice-ice-adapter PRIVATE NATIVE_ICE_VERSION="${NATIVE_ICE_VERSION}")

if(WIN32)
  target_compile_definitions(juice-ice-adapter PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

if(MSVC)
  target_compile_options(juice-ice-adapter PRIVATE /W4 /WX)
else()
  target_compile_options(juice-ice-adapter PRIVATE -Wall -Wextra -Werror)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(BUILD_TESTING)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.15.2
  )
  set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)

  add_executable(native_ice_tests
    tests/SmokeTests.cpp
    tests/SignalTests.cpp
    tests/PeerSessionTests.cpp
    tests/RpcProtocolTests.cpp
    tests/BridgeIntegrationTests.cpp
    tests/LibjuiceBugTests.cpp
    tests/DiagnosticsViewTests.cpp
    src/ui/DiagnosticsView.cpp
  )
  target_link_libraries(native_ice_tests
    PRIVATE
      native_ice_core
      GTest::gtest_main
  )
  if(WIN32)
    target_compile_definitions(native_ice_tests PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
  endif()

  if(MSVC)
    target_compile_options(native_ice_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(native_ice_tests PRIVATE -Wall -Wextra -Werror)
  endif()

  include(GoogleTest)
  gtest_discover_tests(native_ice_tests
    PROPERTIES
      TIMEOUT 15
  )
endif()
