cmake_minimum_required(VERSION 3.28)
project(msi C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

find_path(PACKLIB_INCLUDE_DIR packlib.h PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../../packlib/include NO_DEFAULT_PATH)
find_path(REPOLIB_INCLUDE_DIR repolib.h PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../../repolib/include NO_DEFAULT_PATH)

add_library(msi SHARED
    src/package.c
    src/repository.c
    src/render.c
    src/memory.c
)

target_include_directories(msi PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${PACKLIB_INCLUDE_DIR}
    ${REPOLIB_INCLUDE_DIR}
)

target_compile_options(msi PRIVATE
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wmissing-prototypes
)

set_target_properties(msi PROPERTIES
    PREFIX "lib"
    OUTPUT_NAME "msi"
    VERSION 1.0.0
    SOVERSION 1
    LINK_OPTIONS "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/msi.map"
)

find_library(PACKLIB_LIBRARY NAMES packlib PATHS msi/../../.. NO_DEFAULT_PATH)
find_library(REPOLIB_LIBRARY NAMES repolib PATHS msi/../../.. NO_DEFAULT_PATH)
target_link_libraries(msi PRIVATE ${PACKLIB_LIBRARY} ${REPOLIB_LIBRARY})
