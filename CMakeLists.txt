# Linux build (Ubuntu/GNOME). On Windows use build.bat.
#   sudo apt install build-essential cmake pkg-config libpipewire-0.3-dev libgtk-3-dev \
#        libayatana-appindicator3-dev libavcodec-dev libavformat-dev libavutil-dev libffmpeg-nvenc-dev
#   cmake -B build && cmake --build build -j
cmake_minimum_required(VERSION 3.16)
project(lance CXX)

if(WIN32)
  message(FATAL_ERROR "No Windows, use build.bat")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET
  libpipewire-0.3 gtk+-3.0 gio-unix-2.0 ayatana-appindicator3-0.1
  libavcodec libavformat libavutil ffnvcodec)

file(GLOB SOURCES src/core/*.cpp src/linux/*.cpp)
add_executable(lance ${SOURCES})
target_include_directories(lance PRIVATE src)
target_link_libraries(lance PRIVATE PkgConfig::DEPS ${CMAKE_DL_LIBS} pthread)
