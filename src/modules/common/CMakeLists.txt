cmake_minimum_required(VERSION 3.20)
project(repoctl_mc LANGUAGES C)

# Shared helpers for the bundled format modules. Built once as a static PIC
# library and linked into each module; nothing is exported from modules.
if(NOT TARGET repoctl_mc)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(MC_DEPS REQUIRED IMPORTED_TARGET libarchive zlib libcrypto)

    add_library(repoctl_mc STATIC
        src/buf.c src/file.c src/digest.c src/compress.c
        src/pkg.c src/repo.c src/render.c src/groups.c)
    target_include_directories(repoctl_mc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(repoctl_mc PUBLIC packlib repolib PkgConfig::MC_DEPS)
    target_compile_definitions(repoctl_mc PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(repoctl_mc PRIVATE ${REPOCTL_WARNINGS})
    set_target_properties(repoctl_mc PROPERTIES
        POSITION_INDEPENDENT_CODE ON C_STANDARD 17 C_EXTENSIONS OFF
        C_VISIBILITY_PRESET hidden)
endif()
