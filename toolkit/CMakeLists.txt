# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(vela-toolkit LANGUAGES C CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
    include(../cmake/VelaToolkit.cmake)
    include(../cmake/VelaQtTest.cmake)
    vela_add_toolkit()
    vela_prepare_import_tests()
endif()

find_package(Qt6 6.7 REQUIRED COMPONENTS DBus Gui Qml Quick QuickControls2 QuickTest Svg)
qt_standard_project_setup(REQUIRES 6.7)
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.8)
    qt_policy(SET QTP0004 NEW)
endif()

add_subdirectory(example)
add_subdirectory(gallery)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    vela_write_languages()
endif()
