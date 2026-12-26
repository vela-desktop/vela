# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Vulkan glyph coverage also runs on Mesa's lavapipe in hosted CI.
# Xvfb supplies a private QPA display, no window ever appears on it.
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.6)
    # Only the optional glyph test uses the private RHI headers.
    find_package(Qt6 6.6 REQUIRED COMPONENTS GuiPrivate)
    qt_add_executable(vela-text-rendering-test tests/text_rendering.cpp)
    target_compile_definitions(vela-text-rendering-test PRIVATE
        TEXT_SCENE="${CMAKE_CURRENT_SOURCE_DIR}/tests/TextRenderingScene.qml")
    target_compile_options(vela-text-rendering-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-text-rendering-test PRIVATE
        vela-controls vela-controlsplugin Qt6::GuiPrivate)
    find_program(XVFB_RUN xvfb-run)
    find_program(XAUTH xauth)
    if(XVFB_RUN AND XAUTH)
        set(glyph_runner "${XVFB_RUN}" -a)
        set(glyph_platform xcb)
    else()
        set(glyph_platform offscreen) # The binary reports a skip.
    endif()
    vela_add_qt_test(NAME text-rendering-rhi COMMAND ${glyph_runner} "$<TARGET_FILE:vela-text-rendering-test>"
        PLATFORM ${glyph_platform} ISOLATE_XDG
        TIMEOUT 60 SKIP_RETURN_CODE 77 LABELS rhi)
else()
    message(STATUS "Qt ${Qt6_VERSION}: RHI glyph test requires Qt >= 6.6")
endif()
