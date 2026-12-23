cmake_minimum_required(VERSION 3.20)
project(repoctl_common LANGUAGES C)

# Helpers shared by the repoctld/repoctl/repoctlws executables (not modules).
add_library(repoctl_common STATIC src/conf.c src/proto.c src/json.c)
target_include_directories(repoctl_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(repoctl_common PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(repoctl_common PRIVATE ${REPOCTL_WARNINGS})
set_target_properties(repoctl_common PROPERTIES C_STANDARD 17 C_EXTENSIONS OFF)
