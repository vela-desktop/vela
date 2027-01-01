# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

find_package(PkgConfig REQUIRED)

# wlroots changes API at every minor version and installs a pkg-config file
# with the version in its name. Vela supports the 0.20 API.
set(VELA_WLROOTS "wlroots-0.20" CACHE STRING "pkg-config name of wlroots")

pkg_check_modules(WLROOTS REQUIRED IMPORTED_TARGET ${VELA_WLROOTS})
pkg_check_modules(WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
pkg_check_modules(PIXMAN REQUIRED IMPORTED_TARGET pixman-1)
pkg_check_modules(LIBINPUT REQUIRED IMPORTED_TARGET libinput)
# Vela's renderer (docs/renderer.md): Vulkan, output buffers with GBM.
pkg_check_modules(VULKAN REQUIRED IMPORTED_TARGET vulkan>=1.4)
pkg_check_modules(GBM REQUIRED IMPORTED_TARGET gbm)
pkg_check_modules(LIBDRM REQUIRED IMPORTED_TARGET libdrm)
# The compositor's text (window titles): KDE's fonts through fontconfig.
pkg_check_modules(FONTS REQUIRED IMPORTED_TARGET freetype2 harfbuzz fontconfig)
# Optional for theme artwork. Client-supplied pixels work without it.
pkg_check_modules(RSVG IMPORTED_TARGET librsvg-2.0 cairo)
# The X11 window manager connection (xwayland.c), when wlroots has Xwayland.
pkg_check_modules(XCB IMPORTED_TARGET xcb)
pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols>=1.32)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)

# Some wlroots headers include the protocols' "server" headers. With wlroots
# 0.20 only some are installed, so generate the headers we use.
set(VELA_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${VELA_GENERATED_DIR})
set(VELA_PROTOCOL_HEADERS)

function(vela_server_protocol xml name)
    set(header ${VELA_GENERATED_DIR}/${name}-protocol.h)
    add_custom_command(
        OUTPUT ${header}
        COMMAND ${WAYLAND_SCANNER} server-header ${xml} ${header}
        DEPENDS ${xml}
        COMMENT "Generating ${name}-protocol.h")
    list(APPEND VELA_PROTOCOL_HEADERS ${header})
    set(VELA_PROTOCOL_HEADERS ${VELA_PROTOCOL_HEADERS} PARENT_SCOPE)
endfunction()

vela_server_protocol(${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml xdg-shell)
vela_server_protocol(${WAYLAND_PROTOCOLS_DIR}/staging/cursor-shape/cursor-shape-v1.xml cursor-shape-v1)
vela_server_protocol(${PROJECT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml
    wlr-layer-shell-unstable-v1)

# Protocols implemented by Vela need interface code, including the output
# capture adapter and its referenced foreign-toplevel interface.
set(VELA_OWN_PROTOCOL_SOURCES)
function(vela_own_protocol xml name)
    set(header ${VELA_GENERATED_DIR}/${name}-protocol.h)
    set(code ${VELA_GENERATED_DIR}/${name}-protocol.c)
    add_custom_command(
        OUTPUT ${header} ${code}
        COMMAND ${WAYLAND_SCANNER} server-header ${xml} ${header}
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${code}
        DEPENDS ${xml}
        COMMENT "Generating the ${name} server")
    list(APPEND VELA_OWN_PROTOCOL_SOURCES ${header} ${code})
    set(VELA_OWN_PROTOCOL_SOURCES ${VELA_OWN_PROTOCOL_SOURCES} PARENT_SCOPE)
endfunction()

vela_own_protocol(${WAYLAND_PROTOCOLS_DIR}/staging/ext-background-effect/ext-background-effect-v1.xml
    ext-background-effect-v1)
vela_own_protocol(${PROJECT_SOURCE_DIR}/protocols/vela-surface-discovery-v1.xml vela-surface-discovery-v1)
vela_own_protocol(${PROJECT_SOURCE_DIR}/protocols/vela-output-preview-v1.xml vela-output-preview-v1)
vela_own_protocol(${PROJECT_SOURCE_DIR}/protocols/vela-toplevel-identifier-v1.xml vela-toplevel-identifier-v1)
vela_own_protocol(${PROJECT_SOURCE_DIR}/protocols/vela-toplevel-icon-v1.xml vela-toplevel-icon-v1)
vela_own_protocol(${WAYLAND_PROTOCOLS_DIR}/staging/ext-image-capture-source/ext-image-capture-source-v1.xml
    ext-image-capture-source-v1)
vela_own_protocol(${WAYLAND_PROTOCOLS_DIR}/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml
    ext-foreign-toplevel-list-v1)
# Xwayland's own xdg-output: the outputs in pixels (x11_root.c).
vela_own_protocol(${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-output/xdg-output-unstable-v1.xml
    xdg-output-unstable-v1)

# The generated interfaces and headers have a single producer, even when
# several protocol fixtures and the compositor build in parallel.
add_library(vela-server-protocols STATIC ${VELA_OWN_PROTOCOL_SOURCES})
target_link_libraries(vela-server-protocols PRIVATE PkgConfig::WAYLAND_SERVER)
set_target_properties(vela-server-protocols PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

# Client side, to talk to the host compositor when Vela runs in a window
# (nested.c).
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
set(VELA_CLIENT_PROTOCOL_SOURCES)
function(vela_client_protocol xml name)
    set(header ${VELA_GENERATED_DIR}/${name}-client-protocol.h)
    set(code ${VELA_GENERATED_DIR}/${name}-protocol.c)
    add_custom_command(
        OUTPUT ${header} ${code}
        COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${header}
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${code}
        DEPENDS ${xml}
        COMMENT "Generating the ${name} client")
    list(APPEND VELA_CLIENT_PROTOCOL_SOURCES ${header} ${code})
    set(VELA_CLIENT_PROTOCOL_SOURCES ${VELA_CLIENT_PROTOCOL_SOURCES} PARENT_SCOPE)
endfunction()

vela_client_protocol(${WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml viewporter)
vela_client_protocol(${WAYLAND_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml fractional-scale-v1)
vela_client_protocol(${WAYLAND_PROTOCOLS_DIR}/unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml
    keyboard-shortcuts-inhibit-unstable-v1)

include("${PROJECT_SOURCE_DIR}/cmake/VelaShaders.cmake")

# The modules without wlroots or a GPU (pure logic, covered by the tests):
# shared by the compositor and the tests.
add_library(vela-pure STATIC
    src/backlight_choice.c
    src/brightness_model.c
    src/buffer.c
    src/color.c
    src/command_parse.c
    src/config.c
    src/cursor_config.c
    src/desktop_conf.c
    src/diagnostics.c
    src/kde_config.c
    src/geometry.c
    src/icon_cache.c
    src/icon_theme.c
    src/incident.c
    src/keymap_options.c
    src/legacy_names.c
    src/lock_keys.c
    src/lock_state.c
    src/motion.c
    src/output_arrangement.c
    src/output_config.c
    src/output_key.c
    src/path_security.c
    src/region.c
    src/security_policy.c
    src/sun.c
    src/supervisor_child.c
    src/supervisor_monitor.c
    src/sync.c
    src/touch_gesture.c
    src/touch_policy.c
    src/touch_sequence.c
    src/util.c
    src/x11_icon.c
    src/x11_space.c)
target_include_directories(vela-pure PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(vela-pure PUBLIC _GNU_SOURCE)
target_compile_options(vela-pure PRIVATE -Wall -Wextra -Wno-unused-parameter)
set_target_properties(vela-pure PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_link_libraries(vela-pure PUBLIC vela-alloc vela-sandbox vela-shortcuts PkgConfig::XKBCOMMON)
find_library(MATH_LIBRARY m)
if(MATH_LIBRARY)
    target_link_libraries(vela-pure PUBLIC ${MATH_LIBRARY})
endif()

# Timing changes affect the compositor and its tests, not the daemons,
# fuzz replays or small fixtures which also consume vela-pure.
add_library(vela-frame-clock STATIC src/frame_clock.c)
target_compile_options(vela-frame-clock PRIVATE -Wall -Wextra -Wno-unused-parameter)
set_target_properties(vela-frame-clock PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_link_libraries(vela-frame-clock PUBLIC vela-pure)

# Only the adapter exchanges region storage with wlroots.
add_library(vela-wlr-region STATIC src/region_wlr.c)
target_compile_definitions(vela-wlr-region PRIVATE WLR_USE_UNSTABLE)
target_compile_options(vela-wlr-region PRIVATE -Wall -Wextra)
target_link_libraries(vela-wlr-region PUBLIC vela-pure PkgConfig::WLROOTS PRIVATE PkgConfig::PIXMAN)
set_target_properties(vela-wlr-region PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

# The compositor's objects, compiled once: the installed executable links
# them, and so does the test build that counts allocations (below).
add_library(vela-compositor-objects OBJECT
    src/a11y.c
    src/activation.c
    src/capture_watch.c
    src/error_screen.c
    src/bindings.c
    src/bluetooth.c
    src/brightness.c
    src/client_policy.c
    src/command.c
    src/decoration.c
    src/focus.c
    src/icons.c
    src/input.c
    src/interact.c
    src/keyboard.c
    src/discovery.c
    src/layer.c
    src/lock.c
    src/power.c
    src/sleep.c
    src/main.c
    src/nested.c
    src/output.c
    src/cursor_plane.c
    src/output_manager.c
    src/output_preview.c
    src/popup.c
    src/polkit.c
    src/process.c
    src/recovery_panel.c
    src/server.c
    src/session.c
    src/shell.c
    src/snap.c
    src/snapshot.c
    src/supervisor.c
    src/supervisor_children.c
    src/switcher.c
    src/test_input.c
    src/text.c
    src/touch.c
    src/touch_feedback.c
    src/updates.c
    src/view.c
    src/window_icon.c
    src/workspace.c
    src/x11_root.c
    src/xwayland.c
    src/render/allocator.c
    src/render/formats.c
    src/render/linear.c
    src/render/pass.c
    src/render/pixel_buffer.c
    src/render/renderer.c
    src/render/wait_arrays.c
    src/render/texture.c
    src/render/vulkan.c
    src/render/vulkan_allocator.c
    src/scene/capture.c
    src/scene/output_capture.c
    src/scene/effects.c
    src/scene/frame.c
    src/scene/ready.c
    src/scene/scene.c
    src/scene/surface.c
    ${VELA_SHADERS}
    ${VELA_PROTOCOL_HEADERS}
    ${VELA_CLIENT_PROTOCOL_SOURCES})

target_include_directories(vela-compositor-objects PRIVATE
    ${VELA_GENERATED_DIR} ${VELA_SHADER_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(vela-compositor-objects PRIVATE WLR_USE_UNSTABLE
    VELA_LIBEXECDIR="${CMAKE_INSTALL_FULL_LIBEXECDIR}"
    VELA_HAVE_UPDATER=$<BOOL:${VELA_BUILD_UPDATER}>)
if(VELA_BUILD_SHELL)
    target_link_libraries(vela-compositor-objects PRIVATE vela-languages)
else()
    # Without Qt catalogs the recovery panel still has its built-in labels.
    set_property(SOURCE src/recovery_panel.c APPEND PROPERTY COMPILE_DEFINITIONS VELA_LANGUAGE_CODES="en,it")
endif()
# Only Vulkan and the fixture that includes its implementation read the version.
set_property(SOURCE src/render/vulkan.c tests/vulkan_device_init_test.c APPEND PROPERTY COMPILE_DEFINITIONS
    VELA_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    VELA_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    VELA_VERSION_PATCH=${PROJECT_VERSION_PATCH})
# With Vulkan, structs are initialized naming only the fields needed (the
# others are zero): the warning about omitted fields would be noise.
target_compile_options(vela-compositor-objects PRIVATE -Wall -Wextra -Wno-unused-parameter
    -Wno-missing-field-initializers)
set_target_properties(vela-compositor-objects PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
# Whether a touchscreen or pen is built in comes from udev (docs/touch.md §5.2).
pkg_check_modules(VELA_COMPOSITOR_UDEV IMPORTED_TARGET libudev)
if(VELA_COMPOSITOR_UDEV_FOUND)
    target_compile_definitions(vela-compositor-objects PRIVATE VELA_HAVE_UDEV=1)
    target_link_libraries(vela-compositor-objects PUBLIC PkgConfig::VELA_COMPOSITOR_UDEV)
else()
    message(WARNING "libudev development files missing. Built-in touchscreens and pens will use external device mapping (docs/touch.md).")
endif()
# Logind lock hints, initial lid state and session bus idle inhibition are best-effort.
pkg_check_modules(VELA_COMPOSITOR_SYSTEMD IMPORTED_TARGET libsystemd)
if(VELA_COMPOSITOR_SYSTEMD_FOUND)
    target_sources(vela-compositor-objects PRIVATE src/buswatch.c src/screensaver.c)
    target_compile_definitions(vela-compositor-objects PRIVATE VELA_HAVE_LOGIND=1)
    target_link_libraries(vela-compositor-objects PUBLIC PkgConfig::VELA_COMPOSITOR_SYSTEMD)
endif()

target_link_libraries(vela-compositor-objects PUBLIC
    vela-server-protocols
    vela-frame-clock
    PkgConfig::WLROOTS
    PkgConfig::WAYLAND_SERVER
    PkgConfig::WAYLAND_CLIENT
    PkgConfig::XKBCOMMON
    vela-wlr-region
    PkgConfig::LIBINPUT
    PkgConfig::VULKAN
    PkgConfig::GBM
    PkgConfig::LIBDRM
    PkgConfig::FONTS)
if(XCB_FOUND)
    target_link_libraries(vela-compositor-objects PUBLIC PkgConfig::XCB)
endif()
if(RSVG_FOUND)
    target_link_libraries(vela-compositor-objects PUBLIC PkgConfig::RSVG)
    target_compile_definitions(vela-compositor-objects PRIVATE VELA_HAVE_RSVG=1)
else()
    message(STATUS "librsvg not found: title bar icons limited to client-supplied pixels")
endif()

add_executable(vela-compositor)
target_link_libraries(vela-compositor PRIVATE vela-compositor-objects)

install(TARGETS vela-compositor RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# The compositor tests (ctest), without a GPU or wlroots: frame timing, curves,
# sharpness geometry, color, sun, settings. They need GoogleTest (the gtest
# package) and the test tools enabled.
if(VELA_BUILD_TOOLS)
    # The LD_PRELOAD test shims below are never instrumented. With ASan its
    # runtime must come first in the initial library list, so a test's
    # LD_PRELOAD becomes "<asan runtime>:<shim>"; ASan's interceptors then
    # reach the shim as the next definition.
    set(VELA_TEST_PRELOAD_PREFIX "")
    set(VELA_TEST_ASAN OFF)
    if(CMAKE_C_FLAGS MATCHES "-fsanitize=[^ ]*address")
        set(VELA_TEST_ASAN ON)
        foreach(runtime libasan.so libclang_rt.asan-x86_64.so)
            execute_process(COMMAND ${CMAKE_C_COMPILER} -print-file-name=${runtime}
                OUTPUT_VARIABLE asan_runtime OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(IS_ABSOLUTE "${asan_runtime}" AND EXISTS "${asan_runtime}")
                set(VELA_TEST_PRELOAD_PREFIX "${asan_runtime}:")
                break()
            endif()
        endforeach()
    endif()
    set(VELA_TEST_PRELOAD_PREFIX "${VELA_TEST_PRELOAD_PREFIX}" CACHE INTERNAL "ASan runtime before test shims")

    # The helpers' entry points, wrapped by tests/alloc_count.c to count the
    # calls of Vela's own code (docs/memory-allocation-policy.md, "Frame path").
    set(VELA_ALLOC_COUNT_WRAP -Wl,--wrap=vela_try_realloc -Wl,--wrap=vela_alloc_at -Wl,--wrap=vela_grow_size_at
        -Wl,--wrap=vela_grow_int_at -Wl,--wrap=vela_strdup_at -Wl,--wrap=vela_strndup_at
        -Wl,--wrap=vela_asprintf_at)
    # The same compositor, objects and all, with the counter: the functional
    # frame-path test (tests/functional/test_frame_path.py) runs it. Never
    # installed.
    add_executable(vela-compositor-alloc-count tests/alloc_count.c)
    target_link_libraries(vela-compositor-alloc-count PRIVATE vela-compositor-objects)
    target_link_options(vela-compositor-alloc-count PRIVATE ${VELA_ALLOC_COUNT_WRAP})
    target_compile_options(vela-compositor-alloc-count PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-compositor-alloc-count PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)

    # Change the availability of the display protocols over a private pipe
    # without adding switches or IPC to an installed compositor.
    add_executable(vela-compositor-surface-changes tests/surface_changes.c ${VELA_PROTOCOL_HEADERS})
    target_link_libraries(vela-compositor-surface-changes PRIVATE vela-compositor-objects)
    target_include_directories(vela-compositor-surface-changes PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-compositor-surface-changes PRIVATE WLR_USE_UNSTABLE)
    target_link_options(vela-compositor-surface-changes PRIVATE -Wl,--wrap=wl_global_create -Wl,--wrap=wlr_seat_create)
    target_compile_options(vela-compositor-surface-changes PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-compositor-surface-changes PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)

    add_executable(vela-region-test tests/region_test.c)
    target_link_libraries(vela-region-test PRIVATE vela-pure)
    target_compile_options(vela-region-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-region-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.region COMMAND vela-region-test)

    # Exercise the fallible growth path even on small test scenes. Only
    # region.c changes its inline threshold. The layout stays identical.
    add_library(vela-small-region OBJECT src/region.c)
    target_link_libraries(vela-small-region PRIVATE vela-pure)
    target_compile_definitions(vela-small-region PRIVATE VELA_REGION_INLINE=1)
    set_target_properties(vela-small-region PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_executable(vela-compositor-region-fail tests/region_fail.c)
    target_link_libraries(vela-compositor-region-fail PRIVATE vela-compositor-objects vela-small-region)
    target_compile_definitions(vela-compositor-region-fail PRIVATE WLR_USE_UNSTABLE)
    target_link_options(vela-compositor-region-fail PRIVATE -Wl,--wrap=vela_try_realloc
        -Wl,--wrap=vela_pass_submit -Wl,--wrap=vela_server_output_rendered
        -Wl,--wrap=vela_region_union -Wl,--wrap=vela_region_union_rect -Wl,--wrap=vela_region_intersect
        -Wl,--wrap=vela_region_subtract -Wl,--wrap=vela_region_from_wlr -Wl,--wrap=vela_region_rotate_buffer)
    target_compile_options(vela-compositor-region-fail PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-compositor-region-fail PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)

    # LD_PRELOAD shim that makes getline fail partway through a chosen file,
    # and the configuration-read test that runs under it.
    add_library(vela-getline-fail-preload MODULE tests/getline_fail_preload.c)
    target_link_libraries(vela-getline-fail-preload PRIVATE ${CMAKE_DL_LIBS})
    target_compile_options(vela-getline-fail-preload PRIVATE -Wall -Wextra -Werror -fno-sanitize=all)
    set_target_properties(vela-getline-fail-preload PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    # sd-event sources that fail as with descriptors exhausted, for the
    # daemons' tests (tests/updates, tests/bluetooth).
    add_library(vela-sd-event-fail-preload MODULE tests/sd_event_fail_preload.c)
    target_link_libraries(vela-sd-event-fail-preload PRIVATE ${CMAKE_DL_LIBS})
    target_compile_options(vela-sd-event-fail-preload PRIVATE -Wall -Wextra -Werror -fno-sanitize=all)
    set_target_properties(vela-sd-event-fail-preload PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    # Supervisor libc failures and isolated command-event registration failure.
    add_library(vela-libc-fail-preload MODULE tests/libc_fail_preload.c)
    target_link_libraries(vela-libc-fail-preload PRIVATE ${CMAKE_DL_LIBS} PkgConfig::WAYLAND_SERVER)
    target_compile_options(vela-libc-fail-preload PRIVATE -Wall -Wextra -Werror -fno-sanitize=all)
    set_target_properties(vela-libc-fail-preload PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_executable(vela-config-read-test tests/config_read_test.c)
    target_link_libraries(vela-config-read-test PRIVATE vela-pure)
    target_compile_options(vela-config-read-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-config-read-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_dependencies(vela-config-read-test vela-getline-fail-preload)
    # The ENOMEM case aborts in a child: flush its coverage.
    if(CMAKE_C_FLAGS MATCHES "--coverage")
        target_compile_definitions(vela-config-read-test PRIVATE VELA_TEST_COVERAGE)
    endif()
    add_test(NAME compositor.config-read COMMAND vela-config-read-test
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(compositor.config-read PROPERTIES
        ENVIRONMENT "LD_PRELOAD=${VELA_TEST_PRELOAD_PREFIX}$<TARGET_FILE:vela-getline-fail-preload>")

    # The icon cache's entry budget and least-recently-used eviction.
    add_executable(vela-icon-cache-test tests/icon_cache_test.c)
    target_link_libraries(vela-icon-cache-test PRIVATE vela-pure)
    target_compile_options(vela-icon-cache-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-icon-cache-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.icon-cache COMMAND vela-icon-cache-test)

    add_executable(vela-x11-icon-test tests/x11_icon_test.c)
    target_link_libraries(vela-x11-icon-test PRIVATE vela-pure)
    target_compile_options(vela-x11-icon-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-x11-icon-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.x11-icon COMMAND vela-x11-icon-test)

    add_executable(vela-window-icon-test tests/window_icon_test.c ${VELA_PROTOCOL_HEADERS})
    target_include_directories(vela-window-icon-test PRIVATE ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-window-icon-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-window-icon-test PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(vela-window-icon-test PRIVATE vela-server-protocols vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER PkgConfig::LIBDRM)
    set_target_properties(vela-window-icon-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.window-icon COMMAND vela-window-icon-test)

    # The same budget through the icon loader, on an icon theme the test
    # writes: icons.c itself, with librsvg when the compositor has it.
    add_executable(vela-icons-test tests/icons_test.c src/icons.c)
    target_link_libraries(vela-icons-test PRIVATE vela-pure PkgConfig::WLROOTS)
    if(RSVG_FOUND)
        target_link_libraries(vela-icons-test PRIVATE PkgConfig::RSVG)
        target_compile_definitions(vela-icons-test PRIVATE VELA_HAVE_RSVG=1)
    endif()
    target_compile_options(vela-icons-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-icons-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.icons COMMAND vela-icons-test
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

    # The title text (text.c) against the renderer it replaced, on the Noto
    # Sans subsets in tests/fonts: the old pixels kept, ink outside the line
    # box, margins, the widths a title stays the same at, bitmap glyphs
    # (docs/font-rendering-improvements.md).
    add_executable(vela-text-test tests/text_test.c) # includes src/text.c
    target_link_libraries(vela-text-test PRIVATE vela-pure PkgConfig::FONTS PkgConfig::WLROOTS)
    target_compile_options(vela-text-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-text-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.text COMMAND vela-text-test ${CMAKE_CURRENT_SOURCE_DIR}/tests/fonts
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

    add_executable(vela-device-loss-policy-test tests/device_loss_policy_test.c)
    target_include_directories(vela-device-loss-policy-test PRIVATE src)
    set_target_properties(vela-device-loss-policy-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    target_compile_options(vela-device-loss-policy-test PRIVATE -Wall -Wextra -Werror)
    add_test(NAME compositor.device-loss-policy COMMAND vela-device-loss-policy-test)

    # Inject a synchronous renderer failure while the production compositor
    # starts its backend. No GPU, socket or session programs are needed.
    add_executable(vela-startup-failure-test tests/startup_failure_test.c)
    target_compile_definitions(vela-startup-failure-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-startup-failure-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-startup-failure-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    target_link_libraries(vela-startup-failure-test PRIVATE vela-compositor-objects)
    target_link_options(vela-startup-failure-test PRIVATE -Wl,--wrap=main -Wl,--wrap=vela_server_create
        -Wl,--wrap=wl_display_add_socket_auto -Wl,--wrap=wlr_backend_start -Wl,--wrap=vela_input_set_cursor_name
        -Wl,--wrap=vela_commands_listen -Wl,--wrap=vela_polkit_agent_start -Wl,--wrap=vela_bluetooth_start
        -Wl,--wrap=vela_updates_start -Wl,--wrap=vela_brightness_start -Wl,--wrap=vela_server_destroy)
    add_test(NAME compositor.startup-failure COMMAND vela-startup-failure-test)
    set_tests_properties(compositor.startup-failure PROPERTIES TIMEOUT 10)

    # Run the production vkCreateDevice/vela_vulkan_create error path against
    # deterministic entry-point stubs, without opening a GPU or Wayland session.
    add_executable(vela-vulkan-device-init-test tests/vulkan_device_init_test.c src/render/formats.c)
    target_include_directories(vela-vulkan-device-init-test PRIVATE src)
    target_compile_definitions(vela-vulkan-device-init-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-vulkan-device-init-test PRIVATE -ffunction-sections -fdata-sections
        -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    target_link_options(vela-vulkan-device-init-test PRIVATE -Wl,--gc-sections)
    target_link_libraries(vela-vulkan-device-init-test PRIVATE vela-pure PkgConfig::VULKAN
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER PkgConfig::LIBDRM)
    set_target_properties(vela-vulkan-device-init-test PROPERTIES C_STANDARD 17
        C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.vulkan-device-init COMMAND vela-vulkan-device-init-test)

    add_executable(vela-vulkan-allocator-test tests/vulkan_allocator_test.c src/render/formats.c)
    target_include_directories(vela-vulkan-allocator-test PRIVATE src)
    target_compile_definitions(vela-vulkan-allocator-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-vulkan-allocator-test PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(vela-vulkan-allocator-test PRIVATE vela-pure PkgConfig::VULKAN
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER PkgConfig::LIBDRM)
    set_target_properties(vela-vulkan-allocator-test PROPERTIES C_STANDARD 17
        C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.vulkan-allocator COMMAND vela-vulkan-allocator-test)

    # GPU-free policy test: verifies that the cursor-specific flags cannot
    # leak into ordinary output/capture allocations.
    add_executable(vela-cursor-policy-test tests/cursor_policy_test.c)
    target_include_directories(vela-cursor-policy-test PRIVATE src)
    target_compile_definitions(vela-cursor-policy-test PRIVATE WLR_USE_UNSTABLE)
    target_link_libraries(vela-cursor-policy-test PRIVATE PkgConfig::GBM PkgConfig::LIBDRM PkgConfig::WLROOTS)
    target_compile_options(vela-cursor-policy-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-cursor-policy-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.cursor-policy COMMAND vela-cursor-policy-test)

    # The GBM allocator's attempts with GBM and the Vulkan probe replaced:
    # a cursor buffer Vulkan can't import moves on to the next flags, and the
    # cursor log says why (errno) when availability changes.
    add_executable(vela-gbm-allocator-test tests/gbm_allocator_test.c)
    target_include_directories(vela-gbm-allocator-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-gbm-allocator-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-gbm-allocator-test PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    target_link_libraries(vela-gbm-allocator-test PRIVATE vela-pure PkgConfig::GBM PkgConfig::LIBDRM
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER PkgConfig::VULKAN)
    set_target_properties(vela-gbm-allocator-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.gbm-allocator COMMAND vela-gbm-allocator-test)

    # The cursor plane on the real wlroots without a GPU (pixman renderer,
    # CPU buffers): the dedicated swapchain, its replacement after a
    # screen-off, and when wlroots' own or the software cursor is used.
    add_executable(vela-cursor-plane-test tests/cursor_plane_test.c src/cursor_plane.c src/render/pixel_buffer.c)
    target_include_directories(vela-cursor-plane-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-cursor-plane-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-cursor-plane-test PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    target_link_libraries(vela-cursor-plane-test PRIVATE vela-pure PkgConfig::GBM PkgConfig::LIBDRM
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    set_target_properties(vela-cursor-plane-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.cursor-plane COMMAND vela-cursor-plane-test)

    # Real focus selection and Unix socket framing, without a renderer/GPU.
    add_executable(vela-shell-ipc-test tests/shell_ipc_test.c src/focus.c src/shell.c
        ${VELA_PROTOCOL_HEADERS})
    target_include_directories(vela-shell-ipc-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-shell-ipc-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-shell-ipc-test PRIVATE -ffunction-sections -fdata-sections
        -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    target_link_options(vela-shell-ipc-test PRIVATE -Wl,--gc-sections)
    target_link_libraries(vela-shell-ipc-test PRIVATE vela-pure PkgConfig::WLROOTS
        PkgConfig::WAYLAND_SERVER PkgConfig::VULKAN PkgConfig::LIBDRM)
    set_target_properties(vela-shell-ipc-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.shell-ipc COMMAND vela-shell-ipc-test)
    set_tests_properties(compositor.shell-ipc PROPERTIES TIMEOUT 10)

    # Exercise the actual display protocol and watchdog without Vulkan/DRM.
    add_executable(vela-display-test-server
        ${PROJECT_SOURCE_DIR}/settings/tests/display_server.c
        src/output_manager.c src/output_preview.c)
    target_include_directories(vela-display-test-server PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-display-test-server PRIVATE WLR_USE_UNSTABLE
        VELA_OUTPUT_PREVIEW_TIMEOUT_MS=1200)
    target_compile_options(vela-display-test-server PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_options(vela-display-test-server PRIVATE -Wl,--wrap=wlr_output_test_state)
    target_link_libraries(vela-display-test-server PRIVATE vela-server-protocols vela-pure PkgConfig::WLROOTS
        PkgConfig::WAYLAND_SERVER)

    # CPU scene comparison, using the actual private frame function. Discard
    # unrelated rendering sections so these tools need no compositor or GPU.
    set(VELA_SCENE_DIFF_REFERENCE "" CACHE FILEPATH
        "Optional compatible frame.c from a prior revision, for scene-diff benchmarking")
    set(diff_drivers vela-scene-diff-driver)
    set(diff_targets vela-scene-diff-bench vela-scene-diff-test)
    if(VELA_SCENE_DIFF_REFERENCE)
        list(APPEND diff_drivers vela-scene-diff-reference-driver)
        list(APPEND diff_targets vela-scene-diff-reference)
    endif()
    foreach(driver IN LISTS diff_drivers)
        add_library(${driver} OBJECT tests/frame_diff_driver.c ${VELA_PROTOCOL_HEADERS})
        target_include_directories(${driver} PRIVATE src ${VELA_GENERATED_DIR})
        target_compile_definitions(${driver} PRIVATE WLR_USE_UNSTABLE)
        target_compile_options(${driver} PRIVATE -ffunction-sections -fdata-sections
            -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
        target_link_libraries(${driver} PRIVATE vela-pure PkgConfig::WLROOTS
            PkgConfig::WAYLAND_SERVER)
        set_target_properties(${driver} PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    endforeach()
    if(VELA_SCENE_DIFF_REFERENCE)
        get_filename_component(diff_reference "${VELA_SCENE_DIFF_REFERENCE}" ABSOLUTE)
        target_compile_definitions(vela-scene-diff-reference-driver PRIVATE VELA_FRAME_SOURCE="${diff_reference}")
    endif()
    foreach(target IN LISTS diff_targets)
        set(driver vela-scene-diff-driver)
        if(target STREQUAL "vela-scene-diff-reference")
            set(driver vela-scene-diff-reference-driver)
        endif()
        add_executable(${target} tests/frame_diff_bench.c $<TARGET_OBJECTS:${driver}>)
        target_include_directories(${target} PRIVATE src)
        target_compile_definitions(${target} PRIVATE WLR_USE_UNSTABLE)
        target_compile_options(${target} PRIVATE -Wall -Wextra)
        target_link_options(${target} PRIVATE -Wl,--gc-sections)
        target_link_libraries(${target} PRIVATE vela-wlr-region
            PkgConfig::WAYLAND_SERVER)
        set_target_properties(${target} PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    endforeach()
    target_compile_definitions(vela-scene-diff-test PRIVATE VELA_DIFF_ALLOCATION_TEST)

    # The frame path's damage fallback on the CPU, with region allocation failures
    # (the test's own malloc). Not with ASan, whose allocator it would replace.
    if(NOT VELA_TEST_ASAN)
        add_executable(vela-damage-fallback-test tests/damage_fallback_test.c ${VELA_PROTOCOL_HEADERS})
        target_include_directories(vela-damage-fallback-test PRIVATE src ${VELA_GENERATED_DIR}
            ${PROJECT_SOURCE_DIR}/common/tests)
        target_compile_definitions(vela-damage-fallback-test PRIVATE WLR_USE_UNSTABLE)
        target_compile_options(vela-damage-fallback-test PRIVATE -ffunction-sections -fdata-sections
            -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unused-function)
        target_link_options(vela-damage-fallback-test PRIVATE -Wl,--gc-sections)
        target_link_libraries(vela-damage-fallback-test PRIVATE vela-wlr-region vela-small-region
            PkgConfig::WAYLAND_SERVER)
        set_target_properties(vela-damage-fallback-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON
            C_EXTENSIONS OFF)
        add_test(NAME compositor.damage-fallback COMMAND vela-damage-fallback-test)
        set_tests_properties(compositor.damage-fallback PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    target_link_options(vela-scene-diff-test PRIVATE -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free)
    add_test(NAME compositor.scene-diff COMMAND vela-scene-diff-test --test)

    # The locker recovery state machine must be exercised on CPU-only CI.
    add_executable(vela-lock-retry-test tests/lock_retry_policy_test.c)
    target_include_directories(vela-lock-retry-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    set_target_properties(vela-lock-retry-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    target_compile_options(vela-lock-retry-test PRIVATE -Wall -Wextra -Werror)
    add_test(NAME compositor.lock-retry-policy COMMAND vela-lock-retry-test)

    # CPU-only Vulkan wait-array tests: force failure of either realloc and
    # verify independent capacities and steady-state allocation reuse.
    add_executable(vela-wait-arrays-oom-test
        tests/wait_arrays_oom_test.c src/render/wait_arrays.c)
    target_include_directories(vela-wait-arrays-oom-test PRIVATE src)
    target_compile_options(vela-wait-arrays-oom-test PRIVATE -Wall -Wextra -Werror)
    target_link_options(vela-wait-arrays-oom-test PRIVATE -Wl,--wrap=realloc)
    target_link_libraries(vela-wait-arrays-oom-test PRIVATE vela-pure PkgConfig::VULKAN)
    set_target_properties(vela-wait-arrays-oom-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.wait-arrays-oom COMMAND vela-wait-arrays-oom-test)

    # Production readback helpers: packed alpha, untouched padding and Vulkan
    # allocation/map failures, with Vulkan entry points stubbed instead of a GPU.
    add_executable(vela-readback-test tests/readback_test.c src/render/formats.c
        src/render/wait_arrays.c ${VELA_SHADERS})
    target_include_directories(vela-readback-test PRIVATE src ${VELA_SHADER_DIR} ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-readback-test PRIVATE WLR_USE_UNSTABLE _POSIX_C_SOURCE=200809L)
    target_compile_options(vela-readback-test PRIVATE -ffunction-sections -fdata-sections
        -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    target_link_options(vela-readback-test PRIVATE -Wl,--gc-sections)
    target_link_libraries(vela-readback-test PRIVATE vela-wlr-region
        PkgConfig::VULKAN PkgConfig::WAYLAND_SERVER PkgConfig::LIBDRM)
    set_target_properties(vela-readback-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.readback COMMAND vela-readback-test)

    # The frame path's drawing without a GPU: the production pass, renderer and
    # texture code with Vulkan stubbed, counting the helpers' calls
    # (docs/memory-allocation-policy.md, "Frame path"). libvulkan is not
    # linked, so an entry point without its stub fails at link time instead
    # of reaching the real loader with fake handles.
    add_library(vela-render-test-objects OBJECT tests/alloc_count.c src/render/formats.c src/render/linear.c
        src/render/wait_arrays.c)
    target_include_directories(vela-render-test-objects PUBLIC src tests ${VELA_SHADER_DIR} ${VELA_GENERATED_DIR}
        ${VULKAN_INCLUDE_DIRS})
    target_compile_definitions(vela-render-test-objects PUBLIC WLR_USE_UNSTABLE _GNU_SOURCE)
    target_compile_options(vela-render-test-objects PUBLIC -ffunction-sections -fdata-sections
        -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    target_link_options(vela-render-test-objects INTERFACE -Wl,--gc-sections ${VELA_ALLOC_COUNT_WRAP})
    target_link_libraries(vela-render-test-objects PUBLIC vela-wlr-region
        PkgConfig::WAYLAND_SERVER PkgConfig::LIBDRM)
    set_target_properties(vela-render-test-objects PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

    add_executable(vela-frame-path-test tests/frame_path_test.c ${VELA_SHADERS})
    target_link_libraries(vela-frame-path-test PRIVATE vela-render-test-objects)
    set_target_properties(vela-frame-path-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.frame-path COMMAND vela-frame-path-test)

    # Shared-memory uploads under the staging budget, the deferred uploads'
    # atomic switch and progress, and the image-extent cap: the production
    # renderer, texture and pass code on a fake device that runs the copies
    # and draws in memory (docs/memory-allocation-policy.md, point 6).
    add_executable(vela-upload-test tests/upload_test.c ${VELA_SHADERS})
    target_link_libraries(vela-upload-test PRIVATE vela-render-test-objects)
    set_target_properties(vela-upload-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.upload-staging COMMAND vela-upload-test)

    # Real output-source damage/idle policy with GPU work replaced by terminal
    # frame notifications; no private wlroots session state is accessed.
    add_executable(vela-capture-damage-test tests/capture_damage_test.c)
    target_include_directories(vela-capture-damage-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-capture-damage-test PRIVATE WLR_USE_UNSTABLE _POSIX_C_SOURCE=200809L)
    target_compile_options(vela-capture-damage-test PRIVATE -ffunction-sections -fdata-sections
        -Wall -Wextra -Wno-unused-parameter)
    target_link_options(vela-capture-damage-test PRIVATE -Wl,--gc-sections)
    target_link_libraries(vela-capture-damage-test PRIVATE vela-server-protocols vela-wlr-region
        PkgConfig::WAYLAND_SERVER PkgConfig::LIBDRM PkgConfig::VULKAN m)
    set_target_properties(vela-capture-damage-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.capture-damage COMMAND vela-capture-damage-test)

    # Linux /proc enumeration and SIGTERM/SIGKILL child cleanup, no GPU.
    add_executable(vela-supervisor-children-test
        tests/supervisor_children_test.c src/supervisor_children.c)
    target_include_directories(vela-supervisor-children-test PRIVATE src)
    target_compile_definitions(vela-supervisor-children-test PRIVATE _GNU_SOURCE)
    target_compile_options(vela-supervisor-children-test PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-supervisor-children-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.supervisor-children COMMAND vela-supervisor-children-test)

    # Xwayland's own xdg-output: the global filter, the outputs in pixels and
    # their updates, with headless wlroots outputs and two clients, no GPU.
    set(xdg_output_client ${VELA_GENERATED_DIR}/xdg-output-unstable-v1-client-protocol.h)
    add_custom_command(
        OUTPUT ${xdg_output_client}
        COMMAND ${WAYLAND_SCANNER} client-header
            ${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-output/xdg-output-unstable-v1.xml ${xdg_output_client}
        DEPENDS ${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-output/xdg-output-unstable-v1.xml
        COMMENT "Generating xdg-output-unstable-v1-client-protocol.h")
    add_executable(vela-x11-root-test tests/x11_root_test.c src/x11_root.c
        ${VELA_PROTOCOL_HEADERS} ${xdg_output_client})
    target_include_directories(vela-x11-root-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-x11-root-test PRIVATE WLR_USE_UNSTABLE _POSIX_C_SOURCE=200809L)
    target_compile_options(vela-x11-root-test PRIVATE -Wall -Wextra -Wno-unused-parameter
        -Wno-missing-field-initializers)
    target_link_libraries(vela-x11-root-test PRIVATE vela-server-protocols vela-pure PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER
        PkgConfig::WAYLAND_CLIENT)
    set_target_properties(vela-x11-root-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.x11-root COMMAND vela-x11-root-test)

    # Same-client surface discovery over private sockets, without a GPU.
    set(discovery_xml ${PROJECT_SOURCE_DIR}/protocols/vela-surface-discovery-v1.xml)
    set(discovery_client ${VELA_GENERATED_DIR}/vela-surface-discovery-v1-client-protocol.h)
    add_custom_command(OUTPUT ${discovery_client}
        COMMAND ${WAYLAND_SCANNER} client-header ${discovery_xml} ${discovery_client}
        DEPENDS ${discovery_xml})
    add_executable(vela-discovery-test tests/discovery_test.c src/discovery.c ${discovery_client})
    target_include_directories(vela-discovery-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-discovery-test PRIVATE WLR_USE_UNSTABLE _GNU_SOURCE)
    target_compile_options(vela-discovery-test PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(vela-discovery-test PRIVATE vela-server-protocols vela-alloc PkgConfig::WLROOTS
        PkgConfig::WAYLAND_SERVER PkgConfig::WAYLAND_CLIENT)
    set_target_properties(vela-discovery-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.discovery COMMAND vela-discovery-test)
    set_tests_properties(compositor.discovery PROPERTIES TIMEOUT 10)

    # App activation over real Wayland sockets with wlroots' token/serial
    # validation; focus effects are observed without rendering or a GPU.
    set(activation_xml ${WAYLAND_PROTOCOLS_DIR}/staging/xdg-activation/xdg-activation-v1.xml)
    set(activation_client ${VELA_GENERATED_DIR}/xdg-activation-v1-client-protocol.h)
    set(activation_code ${VELA_GENERATED_DIR}/xdg-activation-v1-client-protocol.c)
    add_custom_command(OUTPUT ${activation_client} ${activation_code}
        COMMAND ${WAYLAND_SCANNER} client-header ${activation_xml} ${activation_client}
        COMMAND ${WAYLAND_SCANNER} private-code ${activation_xml} ${activation_code}
        DEPENDS ${activation_xml})
    # A panel to click; its protocol names xdg-shell's popups.
    set(activation_layer_xml ${PROJECT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml)
    set(activation_layer_client ${VELA_GENERATED_DIR}/wlr-layer-shell-unstable-v1-client-protocol.h)
    set(activation_layer_code ${VELA_GENERATED_DIR}/activation-test-layer-shell.c)
    set(activation_xdg_code ${VELA_GENERATED_DIR}/activation-test-xdg-shell.c)
    add_custom_command(OUTPUT ${activation_layer_client} ${activation_layer_code} ${activation_xdg_code}
        COMMAND ${WAYLAND_SCANNER} client-header ${activation_layer_xml} ${activation_layer_client}
        COMMAND ${WAYLAND_SCANNER} private-code ${activation_layer_xml} ${activation_layer_code}
        COMMAND ${WAYLAND_SCANNER} private-code ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml
            ${activation_xdg_code}
        DEPENDS ${activation_layer_xml})
    add_executable(vela-activation-test tests/activation_test.c src/activation.c ${activation_client}
        ${activation_code} ${activation_layer_client} ${activation_layer_code} ${activation_xdg_code}
        ${VELA_PROTOCOL_HEADERS})
    target_include_directories(vela-activation-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-activation-test PRIVATE WLR_USE_UNSTABLE _GNU_SOURCE)
    target_compile_options(vela-activation-test PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(vela-activation-test PRIVATE vela-alloc PkgConfig::WLROOTS
        PkgConfig::WAYLAND_SERVER PkgConfig::WAYLAND_CLIENT)
    set_target_properties(vela-activation-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.activation COMMAND vela-activation-test)
    set_tests_properties(compositor.activation PROPERTIES TIMEOUT 10)

    # Ready-commit subsurface traversal stays linear on deep committed chains.
    add_executable(vela-ready-test tests/ready_test.c src/scene/ready.c)
    target_include_directories(vela-ready-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-ready-test PRIVATE WLR_USE_UNSTABLE _GNU_SOURCE)
    target_compile_options(vela-ready-test PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(vela-ready-test PRIVATE vela-pure PkgConfig::WLROOTS PkgConfig::LIBDRM
        PkgConfig::WAYLAND_SERVER PkgConfig::WAYLAND_CLIENT)
    set_target_properties(vela-ready-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME compositor.ready COMMAND vela-ready-test)
    set_tests_properties(compositor.ready PROPERTIES TIMEOUT 10)

    # Who captures the screen (capture_watch.c, docs/screen-sharing.md): wlroots'
    # capture managers, a headless output drawn by pixman, clients in this
    # process and a clock the test moves; no GPU.
    set(capture_watch_clients)
    foreach(protocol
            staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1
            staging/ext-image-capture-source/ext-image-capture-source-v1
            staging/ext-image-copy-capture/ext-image-copy-capture-v1)
        get_filename_component(name ${protocol} NAME)
        set(header ${VELA_GENERATED_DIR}/${name}-client-protocol.h)
        add_custom_command(OUTPUT ${header}
            COMMAND ${WAYLAND_SCANNER} client-header ${WAYLAND_PROTOCOLS_DIR}/${protocol}.xml ${header}
            DEPENDS ${WAYLAND_PROTOCOLS_DIR}/${protocol}.xml
            COMMENT "Generating ${name}-client-protocol.h")
        list(APPEND capture_watch_clients ${header})
    endforeach()
    # Not among Vela's own protocols: their interface code too.
    foreach(protocol
            ${WAYLAND_PROTOCOLS_DIR}/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml
            ${PROJECT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml)
        get_filename_component(name ${protocol} NAME_WE)
        set(code ${VELA_GENERATED_DIR}/${name}-client-protocol.c)
        add_custom_command(OUTPUT ${code}
            COMMAND ${WAYLAND_SCANNER} private-code ${protocol} ${code}
            DEPENDS ${protocol}
            COMMENT "Generating ${name}-client-protocol.c")
        list(APPEND capture_watch_clients ${code})
    endforeach()
    set(screencopy_client ${VELA_GENERATED_DIR}/wlr-screencopy-unstable-v1-client-protocol.h)
    add_custom_command(OUTPUT ${screencopy_client}
        COMMAND ${WAYLAND_SCANNER} client-header ${PROJECT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml
            ${screencopy_client}
        DEPENDS ${PROJECT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml
        COMMENT "Generating wlr-screencopy-unstable-v1-client-protocol.h")
    add_executable(vela-capture-watch-test tests/capture_watch_test.c src/capture_watch.c src/buffer.c
        ${VELA_PROTOCOL_HEADERS} ${capture_watch_clients} ${screencopy_client})
    target_include_directories(vela-capture-watch-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-capture-watch-test PRIVATE WLR_USE_UNSTABLE _GNU_SOURCE)
    target_compile_options(vela-capture-watch-test PRIVATE -Wall -Wextra -Wno-unused-parameter
        -Wno-missing-field-initializers)
    target_link_libraries(vela-capture-watch-test PRIVATE vela-server-protocols vela-alloc PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER
        PkgConfig::WAYLAND_CLIENT)
    set_target_properties(vela-capture-watch-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.capture-watch COMMAND vela-capture-watch-test)

    # Pull the production objects used by this fixture, leaving the compositor's
    # main entry point in the archive. No graphics device is initialized.
    add_library(vela-compositor-test-core STATIC)
    target_link_libraries(vela-compositor-test-core PRIVATE vela-compositor-objects)
    add_executable(vela-command-socket-test tests/command_socket_test.c)
    target_include_directories(vela-command-socket-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-command-socket-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-command-socket-test PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(vela-command-socket-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    target_link_options(vela-command-socket-test PRIVATE -Wl,--wrap=fopen -Wl,--wrap=accept4)
    add_test(NAME compositor.command-socket COMMAND vela-command-socket-test)
    set_tests_properties(compositor.command-socket PROPERTIES TIMEOUT 30)

    add_executable(vela-swipe-test tests/swipe_test.c)
    target_include_directories(vela-swipe-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-swipe-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-swipe-test PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(vela-swipe-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    add_test(NAME compositor.swipe COMMAND vela-swipe-test)

    add_executable(vela-window-capture-test tests/window_capture_test.c)
    target_include_directories(vela-window-capture-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-window-capture-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-window-capture-test PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(vela-window-capture-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER PkgConfig::LIBDRM PkgConfig::VULKAN)
    add_test(NAME compositor.window-capture COMMAND vela-window-capture-test)

    # The dedicated cursor allocator on the real GPU: Vulkan-drawable cursor
    # buffers on the render node, or the fallback where Vulkan can't draw into
    # ARGB8888 LINEAR. Skipped (77) without a Vulkan 1.4 GPU.
    add_executable(vela-cursor-allocator-test tests/cursor_allocator_test.c)
    target_include_directories(vela-cursor-allocator-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-cursor-allocator-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-cursor-allocator-test PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    target_link_libraries(vela-cursor-allocator-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER PkgConfig::LIBDRM)
    add_test(NAME compositor.cursor-allocator COMMAND vela-cursor-allocator-test)
    set_tests_properties(compositor.cursor-allocator PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 LABELS gpu)

    add_executable(vela-lock-launcher-test tests/lock_launcher_test.c)
    target_include_directories(vela-lock-launcher-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-lock-launcher-test PRIVATE WLR_USE_UNSTABLE)
    target_link_libraries(vela-lock-launcher-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    add_test(NAME compositor.lock-launcher COMMAND vela-lock-launcher-test)
    set_tests_properties(compositor.lock-launcher PROPERTIES TIMEOUT 15)

    # The compositor's children on a real event loop, no GPU: an exit reaches
    # its callback, and a child that can't be watched is reaped.
    add_executable(vela-process-test tests/process_test.c src/process.c)
    target_include_directories(vela-process-test PRIVATE src)
    target_compile_definitions(vela-process-test PRIVATE VELA_LIBEXECDIR="${CMAKE_INSTALL_FULL_LIBEXECDIR}")
    target_compile_options(vela-process-test PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    target_link_libraries(vela-process-test PRIVATE vela-pure PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    set_target_properties(vela-process-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME compositor.process COMMAND vela-process-test)
    set_tests_properties(compositor.process PROPERTIES TIMEOUT 30)

    add_executable(vela-shell-recovery-test tests/shell_recovery_test.c)
    target_include_directories(vela-shell-recovery-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-shell-recovery-test PRIVATE WLR_USE_UNSTABLE)
    target_compile_options(vela-shell-recovery-test PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(vela-shell-recovery-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    target_link_options(vela-shell-recovery-test PRIVATE -Wl,--wrap=vela_child_start -Wl,--wrap=wl_event_source_timer_update)
    add_test(NAME compositor.shell-recovery COMMAND vela-shell-recovery-test)
    set_tests_properties(compositor.shell-recovery PROPERTIES TIMEOUT 10)

    add_executable(vela-power-test tests/power_test.c)
    target_include_directories(vela-power-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-power-test PRIVATE WLR_USE_UNSTABLE)
    target_link_libraries(vela-power-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    target_link_options(vela-power-test PRIVATE -Wl,--wrap=vela_now_ns -Wl,--wrap=vela_sleep_status
        -Wl,--wrap=vela_sleep_cover -Wl,--wrap=vela_lock_screen -Wl,--wrap=vela_sleep_suspend)
    add_test(NAME compositor.power COMMAND vela-power-test)

    add_executable(vela-output-recovery-test tests/output_recovery_test.c)
    target_include_directories(vela-output-recovery-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-output-recovery-test PRIVATE WLR_USE_UNSTABLE)
    target_link_libraries(vela-output-recovery-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    target_link_options(vela-output-recovery-test PRIVATE -Wl,--wrap=vela_output_enable_fallback
        -Wl,--wrap=wl_event_source_timer_update)
    add_test(NAME compositor.output-recovery COMMAND vela-output-recovery-test)

    add_executable(vela-output-wake-test tests/output_wake_test.c)
    target_include_directories(vela-output-wake-test PRIVATE src ${VELA_GENERATED_DIR})
    target_compile_definitions(vela-output-wake-test PRIVATE WLR_USE_UNSTABLE)
    target_link_libraries(vela-output-wake-test PRIVATE vela-compositor-test-core vela-pure
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
    target_link_options(vela-output-wake-test PRIVATE -Wl,--wrap=wlr_output_commit_state
        -Wl,--wrap=wlr_output_configure_primary_swapchain -Wl,--wrap=wlr_swapchain_acquire
        -Wl,--wrap=vela_server_animate
        -Wl,--wrap=wl_event_source_timer_update -Wl,--wrap=vela_now_ns)
    add_test(NAME compositor.output-wake COMMAND vela-output-wake-test)

    if(VELA_COMPOSITOR_SYSTEMD_FOUND)
        add_executable(vela-buswatch-test tests/buswatch_test.c src/buswatch.c)
        target_include_directories(vela-buswatch-test PRIVATE src)
        target_compile_options(vela-buswatch-test PRIVATE -Wall -Wextra -Wno-unused-parameter)
        target_link_libraries(vela-buswatch-test PRIVATE vela-pure PkgConfig::WAYLAND_SERVER
            PkgConfig::VELA_COMPOSITOR_SYSTEMD)
        add_test(NAME compositor.buswatch COMMAND vela-buswatch-test)
        set_tests_properties(compositor.buswatch PROPERTIES TIMEOUT 30)

        # Both fixtures use the same logind definitions. The standalone
        # buswatch test above has a different warning and dependency set.
        add_library(vela-logind-test-bus OBJECT src/buswatch.c)
        target_include_directories(vela-logind-test-bus PUBLIC src ${VELA_GENERATED_DIR})
        target_compile_definitions(vela-logind-test-bus PUBLIC WLR_USE_UNSTABLE VELA_HAVE_LOGIND=1)
        target_link_libraries(vela-logind-test-bus PUBLIC vela-pure PkgConfig::WLROOTS
            PkgConfig::WAYLAND_SERVER PkgConfig::VELA_COMPOSITOR_SYSTEMD)

        add_executable(vela-sleep-test tests/sleep_test.c)
        target_link_libraries(vela-sleep-test PRIVATE vela-logind-test-bus)
        add_test(NAME compositor.sleep COMMAND ${Python3_EXECUTABLE} -c
            "import subprocess, sys
from harness import PrivateBus, isolate_from_host
isolate_from_host()
with PrivateBus() as bus: subprocess.run([sys.argv[1], bus.address], check=True, timeout=20)"
            $<TARGET_FILE:vela-sleep-test>
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/tests/functional)
        set_tests_properties(compositor.sleep PROPERTIES TIMEOUT 30)

        add_executable(vela-screensaver-test tests/screensaver_test.c)
        target_include_directories(vela-screensaver-test PRIVATE src ${VELA_GENERATED_DIR})
        target_compile_definitions(vela-screensaver-test PRIVATE WLR_USE_UNSTABLE)
        target_compile_options(vela-screensaver-test PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
        target_link_libraries(vela-screensaver-test PRIVATE vela-compositor-test-core vela-pure
            PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER PkgConfig::VELA_COMPOSITOR_SYSTEMD)
        target_link_options(vela-screensaver-test PRIVATE -Wl,--wrap=sd_bus_open_user -Wl,--wrap=wl_event_source_timer_update)
        add_test(NAME compositor.screensaver
            COMMAND ${Python3_EXECUTABLE} -c
                "import subprocess, sys
from harness import PrivateBus, isolate_from_host
isolate_from_host()
with PrivateBus() as bus: subprocess.run([sys.argv[1], bus.address], check=True, timeout=10)"
                $<TARGET_FILE:vela-screensaver-test>
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/tests/functional)
        set_tests_properties(compositor.screensaver PROPERTIES TIMEOUT 20)

        add_executable(vela-bluetooth-hint-test tests/bluetooth_hint_test.c src/bluetooth.c)
        target_link_libraries(vela-bluetooth-hint-test PRIVATE vela-logind-test-bus)
        target_link_options(vela-bluetooth-hint-test PRIVATE -Wl,--wrap=sd_bus_process)
        add_test(NAME compositor.bluetooth-hint
            COMMAND ${Python3_EXECUTABLE} -c
                "import subprocess, sys
from harness import PrivateBus
with PrivateBus() as bus: subprocess.run([sys.argv[1], bus.address], check=True, timeout=10)"
                $<TARGET_FILE:vela-bluetooth-hint-test>
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/tests/functional)
        set_tests_properties(compositor.bluetooth-hint PROPERTIES TIMEOUT 20)
    endif()

    # Which vela-update-daemon the compositor starts, if any: with Vela's
    # updater, and without it (VELA_BUILD_UPDATER=OFF).
    foreach(updater IN ITEMS 1 0)
        set(name updates-start)
        if(NOT updater)
            set(name updates-start-managed)
        endif()
        add_executable(vela-${name}-test tests/updates_start_test.c src/updates.c)
        target_include_directories(vela-${name}-test PRIVATE src ${VELA_GENERATED_DIR})
        target_compile_definitions(vela-${name}-test PRIVATE WLR_USE_UNSTABLE _POSIX_C_SOURCE=200809L
            VELA_HAVE_UPDATER=${updater})
        target_compile_options(vela-${name}-test PRIVATE -Wall -Wextra -Wno-unused-parameter)
        target_link_libraries(vela-${name}-test PRIVATE PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER)
        set_target_properties(vela-${name}-test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
        add_test(NAME compositor.${name} COMMAND vela-${name}-test)
    endforeach()

    find_package(GTest)
    if(GTest_FOUND)
        add_executable(vela-compositor-tests
            tests/backlight_choice_test.cpp
            tests/brightness_model_test.cpp
            tests/command_parse_test.cpp
            tests/frame_clock_test.cpp
            tests/motion_test.cpp
            tests/geometry_test.cpp
            tests/color_sun_test.cpp
            tests/settings_test.cpp
            tests/output_arrangement_test.cpp
            tests/output_config_test.cpp
            tests/output_key_test.cpp
            tests/path_security_test.cpp
            tests/incident_test.cpp
            tests/security_policy_test.cpp
            tests/lock_state_test.cpp
            tests/supervisor_child_test.cpp
            tests/supervisor_monitor_test.cpp
            tests/diagnostics_test.cpp
            tests/super_numbers_test.cpp
            tests/cursor_config_test.cpp
            tests/kde_config_test.cpp
            tests/shortcuts_test.cpp
            tests/keymap_options_test.cpp
            tests/lock_keys_test.cpp
            tests/sync_test.cpp
            tests/buffer_test.cpp
            tests/touch_policy_test.cpp
            tests/touch_sequence_test.cpp
            tests/wine_recovery_test.cpp
            tests/x11_space_test.cpp)
        target_compile_options(vela-compositor-tests PRIVATE -Wall -Wextra)
        target_include_directories(vela-compositor-tests PRIVATE ${PROJECT_SOURCE_DIR}/common/tests)
        target_compile_definitions(vela-compositor-tests PRIVATE
            VELA_TEST_PRIVATE_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-fixtures"
            VELA_DOCS_DIR="${PROJECT_SOURCE_DIR}/docs")
        target_link_libraries(vela-compositor-tests PRIVATE vela-frame-clock GTest::gtest_main)
        if(VELA_TEST_PCH)
            target_precompile_headers(vela-compositor-tests PRIVATE <gtest/gtest.h>)
        endif()
        include(GoogleTest)
        gtest_discover_tests(vela-compositor-tests TEST_PREFIX "compositor.")
    else()
        message(STATUS "GoogleTest not found: no compositor tests (package gtest)")
    endif()
endif()
