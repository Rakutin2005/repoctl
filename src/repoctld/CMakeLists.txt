cmake_minimum_required(VERSION 3.20)
project(repoctld LANGUAGES C)

add_executable(repoctld main.c config.c store.c jobs.c commands.c)
find_package(Threads REQUIRED)
target_link_libraries(repoctld PRIVATE packlib repolib repoctl_common Threads::Threads)
target_compile_definitions(repoctld PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(repoctld PRIVATE ${REPOCTL_WARNINGS})
set_target_properties(repoctld PROPERTIES C_STANDARD 17 C_EXTENSIONS OFF
    INSTALL_RPATH "${CMAKE_INSTALL_FULL_LIBDIR}")
install(TARGETS repoctld RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
