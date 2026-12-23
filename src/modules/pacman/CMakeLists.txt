cmake_minimum_required(VERSION 3.20)
project(repoctl_module_pacman LANGUAGES C)

# Independent subproject: can be configured on its own (it then pulls in
# packlib, repolib and the module helpers from the parent source tree).
if(NOT DEFINED REPOCTL_WARNINGS)
    set(REPOCTL_WARNINGS -Wall -Wextra -Wpedantic -Wconversion -Wshadow
        -Wmissing-prototypes -Wstrict-prototypes -Wformat=2 -Wundef)
endif()
include(GNUInstallDirs)
get_filename_component(REPOCTL_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
foreach(dep packlib repolib)
    if(NOT TARGET ${dep})
        add_subdirectory(${REPOCTL_SRC}/${dep} ${CMAKE_CURRENT_BINARY_DIR}/${dep})
    endif()
endforeach()
if(NOT TARGET repoctl_mc)
    add_subdirectory(${REPOCTL_SRC}/modules/common ${CMAKE_CURRENT_BINARY_DIR}/mc)
endif()
if(NOT DEFINED REPOCTL_MODULE_DIR)
    set(REPOCTL_MODULE_DIR lib/repoctl)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(PACMAN_MOD_DEPS REQUIRED IMPORTED_TARGET libarchive)

file(GLOB PACMAN_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c)
add_library(repoctl_pacman MODULE ${PACMAN_SOURCES})
target_include_directories(repoctl_pacman PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(repoctl_pacman PRIVATE packlib repolib repoctl_mc PkgConfig::PACMAN_MOD_DEPS)
target_compile_definitions(repoctl_pacman PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(repoctl_pacman PRIVATE ${REPOCTL_WARNINGS})
target_link_options(repoctl_pacman PRIVATE
    "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/pacman.map"
    "LINKER:-Bsymbolic-functions" "LINKER:--no-undefined")
set_target_properties(repoctl_pacman PROPERTIES
    PREFIX "lib" OUTPUT_NAME "pacman" C_STANDARD 17 C_EXTENSIONS OFF
    LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/pacman.map)

install(TARGETS repoctl_pacman LIBRARY DESTINATION ${REPOCTL_MODULE_DIR})
