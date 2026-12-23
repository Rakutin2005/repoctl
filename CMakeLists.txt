cmake_minimum_required(VERSION 3.20)
project(repoctl VERSION 1.8.1 LANGUAGES C)

include(GNUInstallDirs)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(REPOCTL_WARNINGS
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wmissing-prototypes
    -Wstrict-prototypes -Wformat=2 -Wundef)

option(REPOCTL_WERROR "Treat warnings as errors" OFF)
if(REPOCTL_WERROR)
    list(APPEND REPOCTL_WARNINGS -Werror)
endif()

option(REPOCTL_MODULE_RPM    "Build the rpm module"    ON)
option(REPOCTL_MODULE_DEB    "Build the deb module"    ON)
option(REPOCTL_MODULE_PACMAN "Build the pacman module" ON)
option(REPOCTL_MODULE_DOCKER "Build the docker module" ON)
option(REPOCTL_MODULE_MSI    "Build the msi module (legacy stub)" OFF)
option(REPOCTL_WITH_KERBEROS "repoctlws: Kerberos/SPNEGO via GSSAPI" ON)
option(REPOCTL_WITH_PAM      "repoctlws: PAM authentication" ON)

set(REPOCTL_MODULE_DIR "${CMAKE_INSTALL_FULL_LIBDIR}/repoctl" CACHE PATH
    "Install directory for format modules")

add_subdirectory(src/packlib)
add_subdirectory(src/repolib)
add_subdirectory(src/common)
add_subdirectory(src/modules/common)
foreach(m rpm deb pacman docker msi)
    string(TOUPPER ${m} M)
    if(REPOCTL_MODULE_${M})
        add_subdirectory(src/modules/${m})
    endif()
endforeach()
add_subdirectory(src/repoctld)
add_subdirectory(src/repoctl)
add_subdirectory(src/repoctlws)

enable_testing()
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt)
    add_subdirectory(tests)
endif()

# configuration examples, service units, web server snippets
install(FILES packaging/etc/repoctl/repoctld.conf packaging/etc/repoctl/repoctlws.conf
        DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/repoctl)
install(DIRECTORY packaging/etc/repoctl/repos.d DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/repoctl)
install(FILES packaging/systemd/repoctld.service packaging/systemd/repoctlws.service
        DESTINATION lib/systemd/system)
install(FILES packaging/systemd/repoctl.pam DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/pam.d
        RENAME repoctlws)
install(FILES packaging/nginx/repoctl.conf src/modules/README.md
        DESTINATION ${CMAKE_INSTALL_DOCDIR})

# tools: docker legacy (image.tar) -> layer store converter
install(PROGRAMS tools/docker-legacy-convert DESTINATION ${CMAKE_INSTALL_DATADIR}/repoctl/tools)

# web UI (build first: cd ui && npm ci && npm run build)
install(DIRECTORY ui/dist/ DESTINATION ${CMAKE_INSTALL_DATADIR}/repoctl/ui OPTIONAL)
