cmake_minimum_required(VERSION 3.20)
project(repoctl_cli LANGUAGES C)

add_executable(repoctl_cli main.c)
target_link_libraries(repoctl_cli PRIVATE packlib repolib repoctl_common)
target_compile_definitions(repoctl_cli PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(repoctl_cli PRIVATE ${REPOCTL_WARNINGS})
set_target_properties(repoctl_cli PROPERTIES OUTPUT_NAME repoctl C_STANDARD 17 C_EXTENSIONS OFF
    INSTALL_RPATH "${CMAKE_INSTALL_FULL_LIBDIR}")
install(TARGETS repoctl_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
