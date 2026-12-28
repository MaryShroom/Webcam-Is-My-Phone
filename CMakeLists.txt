cmake_minimum_required(VERSION 3.22)
project(phonecam VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(PHONECAM_BUILD_DAEMON "Build the host daemon" ON)
option(PHONECAM_BUILD_GUI    "Build the SDL2/ImGui preview GUI" OFF)

if(PHONECAM_BUILD_DAEMON)
    add_subdirectory(daemon)
endif()

if(PHONECAM_BUILD_GUI AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/gui/CMakeLists.txt")
    add_subdirectory(gui)
endif()
