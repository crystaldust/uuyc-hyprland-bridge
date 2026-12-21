cmake_minimum_required(VERSION 3.22)
project(uuyc-hyprland-bridge VERSION 0.1.2 LANGUAGES C CXX)

include(GNUInstallDirs)

option(BUILD_SELFTEST "Build standalone D-Bus selftest executable" OFF)
option(BUILD_TESTS "Build automated unit and integration tests" OFF)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(HYPRLAND REQUIRED hyprland)
pkg_check_modules(GIO REQUIRED gio-2.0 gio-unix-2.0 glib-2.0 gobject-2.0)
pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client)
pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)
pkg_check_modules(PIPEWIRE REQUIRED libpipewire-0.3)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN_DIR}")

set(VPTR_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-virtual-pointer-unstable-v1.xml")
set(VKBD_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/virtual-keyboard-unstable-v1.xml")

add_custom_command(
  OUTPUT "${GEN_DIR}/wlr-virtual-pointer-unstable-v1-client-protocol.h"
         "${GEN_DIR}/wlr-virtual-pointer-unstable-v1-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" client-header "${VPTR_XML}" "${GEN_DIR}/wlr-virtual-pointer-unstable-v1-client-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" private-code "${VPTR_XML}" "${GEN_DIR}/wlr-virtual-pointer-unstable-v1-protocol.c"
  DEPENDS "${VPTR_XML}"
)

add_custom_command(
  OUTPUT "${GEN_DIR}/virtual-keyboard-unstable-v1-client-protocol.h"
         "${GEN_DIR}/virtual-keyboard-unstable-v1-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" client-header "${VKBD_XML}" "${GEN_DIR}/virtual-keyboard-unstable-v1-client-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" private-code "${VKBD_XML}" "${GEN_DIR}/virtual-keyboard-unstable-v1-protocol.c"
  DEPENDS "${VKBD_XML}"
)

add_library(uuyc-hyprland-bridge SHARED
  src/plugin.cpp
  src/hypr_monitors.cpp
  src/virtual_input.cpp
  src/bridge.cpp
  "${GEN_DIR}/wlr-virtual-pointer-unstable-v1-protocol.c"
  "${GEN_DIR}/virtual-keyboard-unstable-v1-protocol.c"
)

set_target_properties(uuyc-hyprland-bridge PROPERTIES
  PREFIX ""
  CXX_VISIBILITY_PRESET hidden
  C_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)

target_include_directories(uuyc-hyprland-bridge PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${GEN_DIR}"
  ${HYPRLAND_INCLUDE_DIRS}
  ${GIO_INCLUDE_DIRS}
  ${WAYLAND_CLIENT_INCLUDE_DIRS}
  ${XKBCOMMON_INCLUDE_DIRS}
  ${PIPEWIRE_INCLUDE_DIRS}
)

target_compile_options(uuyc-hyprland-bridge PRIVATE
  ${HYPRLAND_CFLAGS_OTHER}
  ${PIPEWIRE_CFLAGS_OTHER}
  -fno-gnu-unique
  -Wall -Wextra -Wno-unused-parameter
)

target_link_libraries(uuyc-hyprland-bridge PRIVATE
  ${GIO_LIBRARIES}
  ${WAYLAND_CLIENT_LIBRARIES}
  ${XKBCOMMON_LIBRARIES}
  ${PIPEWIRE_LIBRARIES}
)

install(TARGETS uuyc-hyprland-bridge
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/uuyc-hyprland-bridge"
)

install(FILES LICENSE
  DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/${PROJECT_NAME}"
)

if(BUILD_SELFTEST)
  add_executable(bridge-selftest
    src/selftest.cpp
    src/hypr_monitors.cpp
    src/virtual_input.cpp
    src/bridge.cpp
    "${GEN_DIR}/wlr-virtual-pointer-unstable-v1-protocol.c"
    "${GEN_DIR}/virtual-keyboard-unstable-v1-protocol.c"
  )

  target_include_directories(bridge-selftest PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GEN_DIR}"
    ${GIO_INCLUDE_DIRS}
    ${WAYLAND_CLIENT_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS}
    ${PIPEWIRE_INCLUDE_DIRS}
  )

  target_compile_options(bridge-selftest PRIVATE
    ${PIPEWIRE_CFLAGS_OTHER}
  )

  target_link_libraries(bridge-selftest PRIVATE
    ${GIO_LIBRARIES}
    ${WAYLAND_CLIENT_LIBRARIES}
    ${XKBCOMMON_LIBRARIES}
    ${PIPEWIRE_LIBRARIES}
  )
endif()

if(BUILD_TESTS)
  enable_testing()
  add_executable(dpms-wake-test
    tests/dpms_wake_test.cpp
    src/hypr_monitors.cpp
    src/virtual_input.cpp
    src/bridge.cpp
    "${GEN_DIR}/wlr-virtual-pointer-unstable-v1-protocol.c"
    "${GEN_DIR}/virtual-keyboard-unstable-v1-protocol.c"
  )

  target_include_directories(dpms-wake-test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GEN_DIR}"
    ${GIO_INCLUDE_DIRS}
    ${WAYLAND_CLIENT_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS}
    ${PIPEWIRE_INCLUDE_DIRS}
  )

  target_compile_options(dpms-wake-test PRIVATE
    ${PIPEWIRE_CFLAGS_OTHER}
    -Wall -Wextra -Wno-unused-parameter
  )

  target_link_libraries(dpms-wake-test PRIVATE
    ${GIO_LIBRARIES}
    ${WAYLAND_CLIENT_LIBRARIES}
    ${XKBCOMMON_LIBRARIES}
    ${PIPEWIRE_LIBRARIES}
  )

  add_test(NAME dpms-wake-test COMMAND dpms-wake-test)

  add_executable(plugin-reload-test
    tests/plugin_reload_test.cpp
    src/hypr_monitors.cpp
  )

  set_target_properties(plugin-reload-test PROPERTIES
    ENABLE_EXPORTS ON
  )

  target_include_directories(plugin-reload-test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    ${GIO_INCLUDE_DIRS}
  )

  target_compile_options(plugin-reload-test PRIVATE
    -Wall -Wextra -Wno-unused-parameter
  )

  target_link_libraries(plugin-reload-test PRIVATE
    ${GIO_LIBRARIES}
    ${CMAKE_DL_LIBS}
  )

  add_test(NAME plugin-reload-test COMMAND plugin-reload-test "$<TARGET_FILE:uuyc-hyprland-bridge>")
endif()
