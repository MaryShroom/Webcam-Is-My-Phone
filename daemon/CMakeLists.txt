find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(UDEV REQUIRED IMPORTED_TARGET libudev)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec)
pkg_check_modules(AVUTIL REQUIRED IMPORTED_TARGET libavutil)
pkg_check_modules(SWSCALE REQUIRED IMPORTED_TARGET libswscale)

add_executable(wimp
    src/main.cpp
    src/usb_watcher.cpp
    src/decoder.cpp
    src/transform.cpp
    src/v4l2_sink.cpp
    src/pacer.cpp
    src/shm_preview.cpp
    src/control_server.cpp
)

target_include_directories(wimp
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(wimp
    PRIVATE
        wimp_common
        PkgConfig::UDEV
        PkgConfig::AVCODEC
        PkgConfig::AVUTIL
        PkgConfig::SWSCALE
        Threads::Threads
)

target_compile_options(wimp
    PRIVATE
        -Wall -Wextra -Wpedantic
)

include(GNUInstallDirs)
install(TARGETS wimp RUNTIME DESTINATION ${CMAKE_BINDIR})
