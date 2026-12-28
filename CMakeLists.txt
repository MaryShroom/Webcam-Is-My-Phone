cmake_minimum_required(VERSION 3.22)
project(wimp VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(WIMP_BUILD_DAEMON "Build the host daemon" ON)
option(WIMP_BUILD_GUI    "Build the SDL2/ImGui preview GUI" OFF)
option(WIMP_BUILD_MOCK   "Build the mock socket/ingest harness" OFF)

add_subdirectory(common)

if(WIMP_BUILD_DAEMON)
    add_subdirectory(daemon)
endif()

if(WIMP_BUILD_GUI AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/gui/CMakeLists.txt")
    add_subdirectory(gui)
endif()

if(WIMP_BUILD_MOCK AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/mock.cpp")
    add_executable(wimp_mock "${CMAKE_CURRENT_SOURCE_DIR}/tools/mock.cpp")
    target_link_libraries(wimp_mock PRIVATE wimp_common)
    target_compile_options(wimp_mock PRIVATE -Wall -Wextra -Wpedantic)
endif()
