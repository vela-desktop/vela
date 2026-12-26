# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Qt Quick glyph shader coverage uses OpenGL RHI (Mesa software under
# Xvfb in hosted CI), not the compositor's real Vulkan GPU. Keep this
# separate from real-GPU tests; never fall back to the software painter.
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.6)
    # Only the optional glyph test uses the private RHI headers.
    find_package(Qt6 6.6 REQUIRED COMPONENTS GuiPrivate)
    qt_add_executable(vela-text-rendering-test tests/text_rendering.cpp)
    target_compile_definitions(vela-text-rendering-test PRIVATE
        TEXT_SCENE="${CMAKE_CURRENT_SOURCE_DIR}/tests/TextRenderingScene.qml")
    target_compile_options(vela-text-rendering-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-text-rendering-test PRIVATE
        vela-controls vela-controlsplugin Qt6::GuiPrivate)
    vela_add_qt_test(NAME text-rendering-rhi COMMAND vela-text-rendering-test
        TIMEOUT 60 SKIP_RETURN_CODE 77 LABELS rhi)
else()
    message(STATUS "Qt ${Qt6_VERSION}: RHI glyph test requires Qt >= 6.6")
endif()
