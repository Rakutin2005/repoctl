# ctest registration. Module tests need the native tools of each format
# (rpmbuild/rpm, dpkg-deb/apt, tar+zstd, docker+nginx); e2e tests need only
# the built tree.
set(T ${CMAKE_CURRENT_SOURCE_DIR})
set(W ${CMAKE_BINARY_DIR}/test-work)

add_test(NAME e2e_daemon_cli COMMAND ${T}/e2e/daemon_cli.sh ${CMAKE_BINARY_DIR} ${W}/e2e)
add_test(NAME e2e_repoctlws  COMMAND ${T}/e2e/ws.sh ${CMAKE_BINARY_DIR} ${W}/ws)
foreach(m rpm deb pacman docker)
    add_test(NAME module_${m} COMMAND ${T}/modules/run.sh ${m} ${W}/module-${m})
    set_tests_properties(module_${m} PROPERTIES LABELS module TIMEOUT 900)
endforeach()
set_tests_properties(e2e_daemon_cli e2e_repoctlws PROPERTIES LABELS e2e TIMEOUT 300)

# UI deployment (nginx + built ui/dist) and real client checks (docker images:
# almalinux:9, debian:bookworm, archlinux). Run with: ctest -L ui / -L clients
if(EXISTS ${CMAKE_SOURCE_DIR}/ui/dist/index.html)
    add_test(NAME e2e_ui COMMAND ${T}/e2e/ui.sh ${CMAKE_BINARY_DIR} ${W}/ui)
    set_tests_properties(e2e_ui PROPERTIES LABELS "e2e;ui" TIMEOUT 300)
endif()
add_test(NAME e2e_clients COMMAND ${T}/e2e/connect_clients.sh ${CMAKE_BINARY_DIR} ${W}/clients)
set_tests_properties(e2e_clients PROPERTIES LABELS clients TIMEOUT 900)
