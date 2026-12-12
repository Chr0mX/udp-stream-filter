cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" OFF)
option(ENABLE_QT "Use Qt functionality" OFF)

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
  find_package(Qt6 COMPONENTS Widgets Core)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
endif()

# --- Added: OpenCV (core+imgproc+imgcodecs), statically linked ------------
# Configure with the vcpkg static triplet so these get baked into the
# plugin DLL directly, e.g.:
#   cmake --preset windows-x64 ^
#     -DCMAKE_TOOLCHAIN_FILE=<vcpkg-root>/scripts/buildsystems/vcpkg.cmake ^
#     -DVCPKG_TARGET_TRIPLET=x64-windows-static
# JPEG encoding uses OpenCV's own imgcodecs (cv::imencode) rather than a
# separate libjpeg-turbo dependency, since libjpeg-turbo is unreliable to
# link across native package managers (e.g. Ubuntu's libturbojpeg0-dev is a
# non-PIC static archive that cannot link into a shared module at all).
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE ${OpenCV_LIBS})
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${OpenCV_INCLUDE_DIRS})

# Match vcpkg's static triplet's CRT linkage (/MT) so there's no
# RuntimeLibrary mismatch at link time, and so the installed plugin needs
# no VC++ redistributable on the end user's machine.
set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# ----------------------------------------------------------------------------

# NOTE: replace src/plugin-main.c with your plugin source file and update
# this line to match its filename.
# udp_stream_filter.cpp holds the OBS module entry points and the filter's
# create/destroy/update/video_render lifecycle; the render-thread capture +
# encode-thread pipeline, the UDP socket/wire-protocol send path, and the
# Filters-dialog properties UI each live in their own translation unit -- see
# src/udp_stream_filter.h for the struct and the declarations shared across
# them.
target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/module_colour.cpp
    src/udp_stream_filter.cpp
    src/udp_stream_capture.cpp
    src/udp_stream_net.cpp
    src/udp_stream_properties.cpp
    src/udp_stream_filter.h
    src/udp_stream_util.h
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

# Second, independent plugin: "UDP Hud (Colour)" (OCR crop + game ROI streams,
# weapon detector, aim-lead inputs). Its own module, DLL, install folder and
# installer, so it installs next to "Colour" without touching it. It shares the
# capture / encode / UDP-send code but registers only its own filter.
# Not built on macOS.
if(NOT APPLE)
  add_library(ColourHUD MODULE)
  target_link_libraries(ColourHUD PRIVATE OBS::libobs ${OpenCV_LIBS})
  target_include_directories(ColourHUD PRIVATE ${OpenCV_INCLUDE_DIRS})
  set_target_properties(ColourHUD PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_sources(
    ColourHUD
    PRIVATE
      src/module_hud.cpp
      src/weapon_hud_filter.cpp
      src/udp_stream_capture.cpp
      src/udp_stream_net.cpp
      src/weapon_hud_filter.h
      src/weapon_hud_util.h
      src/weapon_detect.h
      src/aim_lead.h
      src/udp_stream_filter.h
      src/udp_stream_util.h
  )
  set_target_properties_plugin(ColourHUD PROPERTIES OUTPUT_NAME ColourHUD)
endif()

# Pure unit tests for crop/header/trailer helpers (no OBS/OpenCV linkage).
option(ENABLE_UDP_STREAM_TESTS "Build udp_stream_util unit tests" ON)
if(ENABLE_UDP_STREAM_TESTS)
  enable_testing()
  add_executable(udp_stream_tests tests/test_udp_stream_util.cpp)
  target_include_directories(udp_stream_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME udp_stream_tests COMMAND udp_stream_tests)
  add_executable(weapon_hud_tests tests/test_weapon_hud_util.cpp)
  target_include_directories(weapon_hud_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME weapon_hud_tests COMMAND weapon_hud_tests)
  add_executable(weapon_detect_tests tests/test_weapon_detect.cpp)
  target_include_directories(weapon_detect_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME weapon_detect_tests COMMAND weapon_detect_tests)
endif()
