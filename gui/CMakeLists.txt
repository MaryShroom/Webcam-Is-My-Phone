find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
find_package(OpenGL REQUIRED)

include(FetchContent)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.5-docking
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)
FetchContent_GetProperties(imgui SOURCE_DIR WIMP_IMGUI_DIR)

set(WIMP_IMGUI_DIR "${imgui_SOURCE_DIR}")

include(GNUInstallDirs)

set(WIMP_ICON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/gui")

if(EXISTS "${WIMP_ICON_DIR}/wimp-gui.desktop")
    install(FILES "${WIMP_ICON_DIR}/wimp-gui.desktop"
            DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/applications")
endif()

foreach(sz IN ITEMS 16 32 48 64 128 256 512)
    set(icon_file "${WIMP_ICON_DIR}/wimp-gui-${sz}.png")
    if(EXISTS "${icon_file}")
        install(FILES "${icon_file}"
                DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/${sz}x${sz}/apps"
                RENAME "wimp-gui.png")
    endif()
endforeach()

add_executable(wimp-gui
    src/main.cpp
    src/shm_reader.cpp
    src/control_client.cpp
    ${WIMP_IMGUI_DIR}/imgui.cpp
    ${WIMP_IMGUI_DIR}/imgui_draw.cpp
    ${WIMP_IMGUI_DIR}/imgui_tables.cpp
    ${WIMP_IMGUI_DIR}/imgui_widgets.cpp
    ${WIMP_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
    ${WIMP_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
)

target_include_directories(wimp-gui
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${WIMP_IMGUI_DIR}
        ${WIMP_IMGUI_DIR}/backends
)

target_link_libraries(wimp-gui
    PRIVATE
        PkgConfig::SDL2
        OpenGL::GL
)

if(UNIX AND NOT APPLE)
    target_link_libraries(wimp-gui PRIVATE rt)
endif()

target_compile_options(wimp-gui PRIVATE -Wall -Wextra -Wpedantic)
install(TARGETS wimp-gui RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
