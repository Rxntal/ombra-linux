# Ombra for Linux. The buffer, the MP4 writer, the markers and the JSON are the Windows version's own files,
# built over compat/windows.h; everything else here is Linux's.
enable_language(C)
include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(OMBRA_DEPS REQUIRED IMPORTED_TARGET
    libpipewire-0.3 libavcodec libavutil libswscale wayland-client gio-2.0 gio-unix-2.0)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
pkg_get_variable(WAYLAND_PROTOCOLS wayland-protocols pkgdatadir)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(OMBRA_PROTOCOL_DIR "${CMAKE_CURRENT_BINARY_DIR}/protocols")
file(MAKE_DIRECTORY "${OMBRA_PROTOCOL_DIR}")
set(OMBRA_PROTOCOL_FILES)
# The capture source's code names the toplevel list's interface, so that one is generated too.
foreach(name IN ITEMS ext-image-capture-source ext-image-copy-capture ext-foreign-toplevel-list)
    set(xml "${WAYLAND_PROTOCOLS}/staging/${name}/${name}-v1.xml")
    set(header "${OMBRA_PROTOCOL_DIR}/${name}-v1-client-protocol.h")
    set(code "${OMBRA_PROTOCOL_DIR}/${name}-v1.c")
    add_custom_command(OUTPUT "${header}" COMMAND "${WAYLAND_SCANNER}" client-header "${xml}" "${header}" DEPENDS "${xml}" VERBATIM)
    add_custom_command(OUTPUT "${code}" COMMAND "${WAYLAND_SCANNER}" private-code "${xml}" "${code}" DEPENDS "${xml}" VERBATIM)
    list(APPEND OMBRA_PROTOCOL_FILES "${header}" "${code}")
endforeach()

add_library(ombra_linux STATIC
    ../ombra/av1.cpp
    ../ombra/clip_file.cpp
    ../ombra/hevc.cpp
    ../ombra/json.cpp
    ../ombra/marker.cpp
    ../ombra/mux.cpp
    ../ombra/ring.cpp
    compat/win32.cpp
    audio.cpp
    capture_portal.cpp
    capture_wayland.cpp
    desktop.cpp
    encoder.cpp
    engine.cpp
    pipeline.cpp
    platform.cpp
    server.cpp
    settings.cpp
    ${OMBRA_PROTOCOL_FILES})
target_include_directories(ombra_linux PUBLIC "${CMAKE_SOURCE_DIR}/src" compat "${OMBRA_PROTOCOL_DIR}")
target_compile_options(ombra_linux PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
target_compile_definitions(ombra_linux PUBLIC OMBRA_LINUX_VERSION="${PROJECT_VERSION}")
target_link_libraries(ombra_linux PUBLIC PkgConfig::OMBRA_DEPS Threads::Threads)

add_executable(ombra main.cpp)
target_link_libraries(ombra PRIVATE ombra_linux)

# The window. The engine and the command line don't need it, or GTK.
option(OMBRA_UI "Build the window, ombra-ui (GTK 4 and libadwaita)" ON)
if(OMBRA_UI)
    pkg_check_modules(OMBRA_UI_DEPS REQUIRED IMPORTED_TARGET libadwaita-1 libavformat libavcodec libswscale)
    add_executable(ombra-ui ui/main.cpp ui/picture.cpp)
    target_link_libraries(ombra-ui PRIVATE ombra_linux PkgConfig::OMBRA_UI_DEPS)
endif()

enable_testing()
add_executable(ombra-tests "${CMAKE_SOURCE_DIR}/tests/linux/linux_tests.cpp")
target_include_directories(ombra-tests PRIVATE "${CMAKE_SOURCE_DIR}/third_party")
target_link_libraries(ombra-tests PRIVATE ombra_linux)
add_test(NAME ombra-tests COMMAND ombra-tests)

install(TARGETS ombra RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(OMBRA_UI)
    install(TARGETS ombra-ui RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    # With the full path: a menu whose PATH lacks the install folder would leave the app out.
    configure_file(packaging/io.github.zyrecx.Ombra.desktop.in io.github.zyrecx.Ombra.desktop @ONLY)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/io.github.zyrecx.Ombra.desktop" DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES "${CMAKE_SOURCE_DIR}/docs/img/ombra-mark.svg" DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps"
            RENAME io.github.zyrecx.Ombra.svg)
endif()
configure_file(packaging/ombra.service.in ombra.service @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/ombra.service" DESTINATION "${CMAKE_INSTALL_DATADIR}/systemd/user")
