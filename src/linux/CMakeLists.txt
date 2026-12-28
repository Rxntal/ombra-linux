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

# The settings: read, checked and described by the Windows version's own code.
set(OMBRA_SHARED_SETTINGS ../ombra/addon_path.cpp ../ombra/config.cpp ../ombra/games.cpp ../ombra/hotkey_spec.cpp ../ombra/hud_layout.cpp
    ../ombra/notice_log.cpp ../ombra/panel_layout.cpp ../ombra/window_target.cpp)
set_source_files_properties(${OMBRA_SHARED_SETTINGS} PROPERTIES COMPILE_OPTIONS "-w" COMPILE_DEFINITIONS OMBRA_NO_WINDOW)
add_library(ombra_linux STATIC
    ../ombra/av1.cpp
    ../ombra/clip_file.cpp
    ../ombra/hevc.cpp
    ../ombra/json.cpp
    ../ombra/marker.cpp
    ../ombra/mux.cpp
    ../ombra/ring.cpp
    ${OMBRA_SHARED_SETTINGS}
    compat/paths.cpp
    compat/win32.cpp
    audio.cpp
    capture_portal.cpp
    capture_wayland.cpp
    desktop.cpp
    encoder.cpp
    engine.cpp
    engine_overlay.cpp
    games.cpp
    hotkeys.cpp
    picture.cpp
    pipeline.cpp
    platform.cpp
    server.cpp
    settings.cpp
    toast.cpp
    ${OMBRA_PROTOCOL_FILES})
target_include_directories(ombra_linux PUBLIC "${CMAKE_SOURCE_DIR}/src" compat "${OMBRA_PROTOCOL_DIR}")
target_compile_options(ombra_linux PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
target_compile_definitions(ombra_linux PUBLIC OMBRA_LINUX_VERSION="${PROJECT_VERSION}")
target_link_libraries(ombra_linux PUBLIC PkgConfig::OMBRA_DEPS Threads::Threads)

add_executable(ombra main.cpp)
target_link_libraries(ombra PRIVATE ombra_linux)

# The window: the Windows overlay's own sources (src/ombra-ui, src/ombra), over compat's Direct2D and Win32.
# ui-port has what Linux does another way, and comes first on the include path. The engine doesn't need any of it.
option(OMBRA_UI "Build the window, ombra-ui (GTK 4)" ON)
if(OMBRA_UI)
    pkg_check_modules(OMBRA_UI_DEPS REQUIRED IMPORTED_TARGET gtk4 gtk4-layer-shell-0 pangocairo pangoft2 fontconfig librsvg-2.0
        gdk-pixbuf-2.0 libavformat libavcodec libavutil libswscale libswresample libpipewire-0.3)
    configure_file("${CMAKE_SOURCE_DIR}/cmake/version_defs.h.in" "${CMAKE_CURRENT_BINARY_DIR}/generated/ombra/version_defs.h" @ONLY)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/ombra/build_info.h" CONTENT "#pragma once\n#define OMBRA_BUILD_COMMIT \"linux\"\n")
    set(UI ../ombra-ui)
    set(CORE ../ombra)
    set(OMBRA_SHARED_UI
        ${UI}/addon_settings.cpp ${UI}/addons_page.cpp ${UI}/clips_screen.cpp ${UI}/driver.cpp ${UI}/engine_events.cpp ${UI}/frame_clock.cpp
        ${UI}/hud_edit.cpp ${UI}/hud_screen.cpp ${UI}/notifications_panel.cpp ${UI}/overlay_window.cpp ${UI}/panel_buttons.cpp ${UI}/panel_stack.cpp
        ${UI}/panel_window.cpp ${UI}/pipe_client.cpp ${UI}/popup_window.cpp ${UI}/screens.cpp ${UI}/setup_screen.cpp ${UI}/toast_window.cpp
        ${UI}/ui/attached_panel.cpp ${UI}/ui/color.cpp ${UI}/ui/containers.cpp ${UI}/ui/controls.cpp ${UI}/ui/disk_location.cpp ${UI}/ui/draw_probe.cpp
        ${UI}/ui/file_icon.cpp ${UI}/ui/flex.cpp ${UI}/ui/motion.cpp ${UI}/ui/navigation.cpp ${UI}/ui/notes_sheet.cpp ${UI}/ui/panel_view.cpp
        ${UI}/ui/picture_box.cpp ${UI}/ui/theme.cpp ${UI}/ui/widget.cpp
        ${CORE}/clip_ops.cpp ${CORE}/panel_feed.cpp ${CORE}/panel_visibility.cpp ${CORE}/sent_records.cpp ${CORE}/setup_plan.cpp
        ${CORE}/version.cpp ${CORE}/zip_writer.cpp)
    # Written for Microsoft's compiler; its warnings are the Windows build's.
    set_source_files_properties(${OMBRA_SHARED_UI} PROPERTIES COMPILE_OPTIONS "-w")
    add_executable(ombra-ui ${OMBRA_SHARED_UI} compat/gfx.cpp
        ui-port/audio_levels.cpp ui-port/clip_player.cpp ui-port/export.cpp ui-port/fonts.cpp ui-port/main.cpp ui-port/platform_ui.cpp ui-port/services.cpp
        ui-port/thumbnail.cpp ui-port/winhost.cpp ui-port/words.cpp)
    target_include_directories(ombra-ui BEFORE PRIVATE ui-port)
    target_include_directories(ombra-ui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_definitions(ombra-ui PRIVATE OMBRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    # The layer shell first: it stands in front of libwayland-client, and does nothing when loaded after it.
    pkg_check_modules(OMBRA_LAYER_SHELL REQUIRED IMPORTED_TARGET gtk4-layer-shell-0)
    target_link_libraries(ombra-ui PRIVATE -Wl,--no-as-needed gtk4-layer-shell -Wl,--as-needed ombra_linux PkgConfig::OMBRA_UI_DEPS)
    target_link_directories(ombra-ui PRIVATE ${OMBRA_LAYER_SHELL_LIBRARY_DIRS})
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
