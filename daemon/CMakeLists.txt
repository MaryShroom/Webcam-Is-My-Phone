find_package(PkgConfig REQUIRED)
pkg_check_modules(UDEV REQUIRED IMPORTED_TARGET libudev)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec)
pkg_check_modules(AVUTIL REQUIRED IMPORTED_TARGET libavutil)
pkg_check_modules(SWSCALE REQUIRED IMPORTED_TARGET libswscale)

add_executable(wimp
    src/main.cpp
    src/usb_watcher.cpp
)

target_include_directories(wimp
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/../common
)

target_link_libraries(wimp
    PRIVATE
        PkgConfig::UDEV
        PkgConfig::AVCODEC
        PkgConfig::AVUTIL
        PkgConfig::SWSCALE
)

target_compile_options(wimp
    PRIVATE
        -Wall -Wextra -Wpedantic
)

include(GNUInstallDirs)
install(TARGETS wimp RUNTIME DESTINATION ${CMAKE_BINDIR})
