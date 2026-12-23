cmake_minimum_required(VERSION 3.20)
project(repoctl_module_rpm LANGUAGES C)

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
pkg_check_modules(RPM_MOD_DEPS REQUIRED IMPORTED_TARGET expat)

file(GLOB RPM_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c)
add_library(repoctl_rpm MODULE ${RPM_SOURCES})
target_include_directories(repoctl_rpm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(repoctl_rpm PRIVATE packlib repolib repoctl_mc PkgConfig::RPM_MOD_DEPS)
target_compile_definitions(repoctl_rpm PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(repoctl_rpm PRIVATE ${REPOCTL_WARNINGS})
target_link_options(repoctl_rpm PRIVATE
    "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/rpm.map"
    "LINKER:-Bsymbolic-functions" "LINKER:--no-undefined")
set_target_properties(repoctl_rpm PROPERTIES
    PREFIX "lib" OUTPUT_NAME "rpm" C_STANDARD 17 C_EXTENSIONS OFF
    LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rpm.map)

install(TARGETS repoctl_rpm LIBRARY DESTINATION ${REPOCTL_MODULE_DIR})
