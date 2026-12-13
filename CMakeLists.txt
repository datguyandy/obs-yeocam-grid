cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)
option(ENABLE_BUILD_LEGACY "Enable legacy build" OFF)

# All install layouts in a build share one binary. Keep legacy packages
# independent of the newer Qt and frontend runtime shipped with OBS 33.
if(ENABLE_BUILD_LEGACY)
  set(ENABLE_FRONTEND_API OFF)
  set(ENABLE_QT OFF)
endif()

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 REQUIRED COMPONENTS Widgets Core)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
endif()

if(ENABLE_QT AND ENABLE_FRONTEND_API)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/yeocam-dock.cpp)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE YEOCAM_DOCK)
endif()

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/plugin-main.c
    src/yeocam-grid.c
    src/yeocam-layout.c
    src/yeocam-beat.c
    src/yeocam-websocket.c
    src/yeocam-sequence.c
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

option(YEOCAM_BUILD_TESTS "Build the standalone Yeocam tests" OFF)
if(YEOCAM_BUILD_TESTS)
  enable_testing()
  foreach(suite IN ITEMS layout beat sequence)
    add_executable(${suite}-test tests/${suite}-test.c src/yeocam-${suite}.c)
    target_include_directories(${suite}-test PRIVATE src)
    if(NOT MSVC)
      target_link_libraries(${suite}-test PRIVATE m)
    endif()
    add_test(NAME ${suite} COMMAND ${suite}-test)
  endforeach()
endif()

set(YEOCAM_OBS_BIN "" CACHE PATH "Optional Windows OBS bin/64bit directory for the isolated D3D11 and Qt smoke test")
if(YEOCAM_BUILD_TESTS AND WIN32 AND YEOCAM_OBS_BIN AND ENABLE_QT AND ENABLE_FRONTEND_API)
  add_executable(
    obs-smoke-test
    tests/obs-smoke-test.cpp
    src/yeocam-grid.c
    src/yeocam-beat.c
    src/yeocam-layout.c
    src/yeocam-sequence.c
    src/yeocam-dock.cpp
  )
  target_include_directories(obs-smoke-test PRIVATE src)
  target_compile_definitions(obs-smoke-test PRIVATE YEOCAM_DOCK)
  target_link_libraries(obs-smoke-test PRIVATE OBS::libobs OBS::obs-frontend-api Qt6::Widgets)
  add_test(NAME obs-smoke COMMAND obs-smoke-test "${CMAKE_CURRENT_SOURCE_DIR}/data/locale/en-US.ini")
  set_tests_properties(
    obs-smoke
    PROPERTIES
      WORKING_DIRECTORY "${YEOCAM_OBS_BIN}"
      ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${YEOCAM_OBS_BIN}"
      ENVIRONMENT "QT_PLUGIN_PATH=${YEOCAM_OBS_BIN};QT_QPA_PLATFORM=minimal"
      TIMEOUT 45
  )
endif()
