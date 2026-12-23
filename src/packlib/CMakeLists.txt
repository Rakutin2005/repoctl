cmake_minimum_required(VERSION 3.20)
project(packlib VERSION 1.8.1 LANGUAGES C)

file(GLOB_RECURSE PACKLIB_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c)

add_library(packlib SHARED ${PACKLIB_SOURCES})
target_include_directories(packlib
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include/repoctl>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/packlib)
target_compile_definitions(packlib PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(packlib PRIVATE ${REPOCTL_WARNINGS})
target_link_libraries(packlib PRIVATE ${CMAKE_DL_LIBS})
set_target_properties(packlib PROPERTIES
    C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    VERSION ${PROJECT_VERSION} SOVERSION 1
    LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/packlib.map)
target_link_options(packlib PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/packlib.map")

install(TARGETS packlib LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/repoctl)
