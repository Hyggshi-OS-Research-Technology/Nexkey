# SPDX-License-Identifier: MIT
# NexKey - uinput helper that lets direct typing replace text without errors.

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()

if(NOT PkgConfig_FOUND)
    message(WARNING "pkg-config not found: nexkey-uinput-server is skipped")
    return()
endif()

pkg_check_modules(LIBEVDEV QUIET IMPORTED_TARGET libevdev)
if(NOT LIBEVDEV_FOUND)
    message(WARNING "libevdev not found: nexkey-uinput-server is skipped "
                    "(install libevdev-dev to build it)")
    return()
endif()

add_executable(nexkey-uinput-server nexkey-uinput-server.cpp)
target_include_directories(nexkey-uinput-server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nexkey-uinput-server PRIVATE PkgConfig::LIBEVDEV)
nexkey_configure_target(nexkey-uinput-server)

install(TARGETS nexkey-uinput-server RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# The server runs as a system service, one instance per desktop user:
#   systemctl enable --now nexkey-uinput-server@USER.service
configure_file(data/nexkey-uinput-server@.service.in
    ${CMAKE_CURRENT_BINARY_DIR}/nexkey-uinput-server@.service @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/nexkey-uinput-server@.service
    DESTINATION lib/systemd/system)
install(FILES data/nexkey-uinput.modules-load.conf
    DESTINATION lib/modules-load.d
    RENAME nexkey-uinput.conf)
