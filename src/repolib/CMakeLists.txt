cmake_minimum_required(VERSION 3.20)
project(repolib VERSION 1.8.1 LANGUAGES C)

file(GLOB_RECURSE REPOLIB_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c)

add_library(repolib SHARED ${REPOLIB_SOURCES})
target_include_directories(repolib
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include/repoctl>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/repolib)
target_compile_definitions(repolib PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(repolib PRIVATE ${REPOCTL_WARNINGS})
target_link_libraries(repolib PUBLIC packlib PRIVATE ${CMAKE_DL_LIBS})
set_target_properties(repolib PROPERTIES
    C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    VERSION ${PROJECT_VERSION} SOVERSION 1
    LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/repolib.map)
target_link_options(repolib PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/repolib.map")

install(TARGETS repolib LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/repoctl)
