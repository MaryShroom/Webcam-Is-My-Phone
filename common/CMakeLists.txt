add_library(wimp_common STATIC
    ingest_loop.cpp
)

target_include_directories(wimp_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_features(wimp_common
    PUBLIC
        cxx_std_20
)

target_compile_options(wimp_common
    PRIVATE
        -Wall -Wextra -Wpedantic
)
