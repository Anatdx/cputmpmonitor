cmake_minimum_required(VERSION 3.16)
project(cputemp-hid VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)

add_executable(cputemp-hid src/cputemp_hid.cpp)

# Older GCC (<9) needs std::filesystem linked separately.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9.0)
  target_link_libraries(cputemp-hid stdc++fs)
endif()

include(GNUInstallDirs)

# systemd/udev dirs default to /lib so Debian's dh_installsystemd finds the unit
# and generates the enable/start hooks. Override with -DSYSTEMD_UNIT_DIR=/usr/lib/...
# (e.g. Arch) when /usr/lib is preferred.
set(SYSTEMD_UNIT_DIR "/lib/systemd/system" CACHE PATH "systemd system unit directory")
set(UDEV_RULES_DIR   "/lib/udev/rules.d"   CACHE PATH "udev rules directory")

install(TARGETS cputemp-hid RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES systemd/cputemp-hid.service DESTINATION ${SYSTEMD_UNIT_DIR})
install(FILES udev/99-cputemp-hid.rules   DESTINATION ${UDEV_RULES_DIR})
