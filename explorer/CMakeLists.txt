# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# File Explorer (vela-files): Qt Quick with QtQuick.Templates only (no full Qt
# Quick Controls style), to start fast. It reuses shell pieces: installed apps
# ("Open with"), thumbnails, KDE service menus and system actions.
# The shared menu stack comes from Vela.Controls.
find_package(Qt6 6.5 REQUIRED COMPONENTS DBus Gui Network Qml Quick QuickControls2 Svg WaylandClient)

qt_standard_project_setup(REQUIRES 6.5)

# Optional: the PDF first page in the quick preview (Space).
find_package(Qt6 6.5 QUIET COMPONENTS Pdf PdfQuick)
if(Qt6Pdf_FOUND AND Qt6PdfQuick_FOUND)
    set(FILES_HAVE_PDF TRUE)
endif()
# Optional: videos and sounds playing in the quick preview.
find_package(Qt6 6.5 QUIET COMPONENTS Multimedia)
if(Qt6Multimedia_FOUND)
    set(FILES_HAVE_MEDIA TRUE)
endif()

set(SHELL_SRC ${PROJECT_SOURCE_DIR}/shell/src)

# The Explorer's C++ code, shared by the app and its tests.
add_library(vela-files-core OBJECT
    src/fileops.cpp
    src/fileops.h
    src/foldermodel.cpp
    src/foldermodel.h
    src/picker.cpp
    src/picker.h
    src/peek.cpp
    src/peek.h
    src/places.cpp
    src/places.h
    ${PROJECT_SOURCE_DIR}/common/filetransferrequest.h # its notification's title is translated here
    ${PROJECT_SOURCE_DIR}/common/src/breezeicons.h
    ${PROJECT_SOURCE_DIR}/common/src/iconprovider.h
    ${SHELL_SRC}/links.h)
target_include_directories(vela-files-core PUBLIC src ${SHELL_SRC} ${PROJECT_SOURCE_DIR}/common/src)
target_compile_options(vela-files-core PRIVATE -Wall -Wextra)
if(FILES_HAVE_PDF)
    target_compile_definitions(vela-files-core PUBLIC VELA_FILES_PDF)
endif()
if(FILES_HAVE_MEDIA)
    target_compile_definitions(vela-files-core PUBLIC VELA_FILES_MEDIA)
endif()
target_link_libraries(vela-files-core PUBLIC
    vela-apps vela-system-actions vela-removal vela-service-menus vela-thumbnails
    vela-dates vela-process vela-chooser-wire
    Qt6::DBus
    Qt6::Gui
    Qt6::Network
    Qt6::Qml
    Qt6::Quick
    Qt6::Svg)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FILES_WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_get_variable(FILES_WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)
set(foreign_xml ${FILES_WAYLAND_PROTOCOLS_DIR}/unstable/xdg-foreign/xdg-foreign-unstable-v2.xml)
set(foreign_protocol ${CMAKE_CURRENT_BINARY_DIR}/xdg-foreign-unstable-v2)
add_custom_command(
    OUTPUT ${foreign_protocol}-client-protocol.h ${foreign_protocol}-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${foreign_xml} ${foreign_protocol}-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${foreign_xml} ${foreign_protocol}-protocol.c
    DEPENDS ${foreign_xml})

qt_add_executable(vela-files src/main.cpp src/foreignparent.cpp src/foreignparent.h
    src/pickerprocess.cpp src/pickerprocess.h
    ${foreign_protocol}-client-protocol.h ${foreign_protocol}-protocol.c)
target_include_directories(vela-files PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

set(PEEK_PDF_QML "")
if(FILES_HAVE_PDF)
    set(PEEK_PDF_QML qml/PeekPdf.qml)
endif()
set(PEEK_MEDIA_QML "")
if(FILES_HAVE_MEDIA)
    set(PEEK_MEDIA_QML qml/PeekMedia.qml)
endif()

set(FILES_QML_FILES
    qml/Main.qml
    qml/PickerWindow.qml
    qml/PickerPage.qml
    qml/PickerOptions.qml
    qml/TabPage.qml
    qml/FolderSelection.qml
    qml/NavPane.qml
    qml/FilesLayer.qml
    qml/AddressBar.qml
    qml/CommandBar.qml
    qml/SelectionBand.qml
    qml/ViewPosition.qml
    qml/DetailsView.qml
    qml/IconView.qml
    qml/FileItemArea.qml
    qml/OpenArea.qml
    qml/TouchScroll.qml
    qml/HomePage.qml
    qml/ThisPcPage.qml
    qml/StatusBar.qml
    qml/FolderStatus.qml
    qml/ProgressPanel.qml
    qml/DeletionReport.qml
    qml/FileIcon.qml
    qml/RenameField.qml
    qml/ScrollBar.qml
    qml/PreviewPane.qml
    qml/QuickPeek.qml
    qml/viewkeys.js
    ${PEEK_PDF_QML}
    ${PEEK_MEDIA_QML})

foreach(file IN LISTS FILES_QML_FILES)
    get_filename_component(name ${file} NAME)
    set_source_files_properties(${file} PROPERTIES QT_RESOURCE_ALIAS ${name})
endforeach()

qt_add_qml_module(vela-files
    URI Vela.Files
    VERSION 1.0
    IMPORT_PATH ${PROJECT_BINARY_DIR}/common # Vela.Controls, for qmllint
    QML_FILES ${FILES_QML_FILES})

target_compile_options(vela-files PRIVATE -Wall -Wextra)
target_link_libraries(vela-files PRIVATE vela-alloc
    vela-files-core PkgConfig::FILES_WAYLAND_CLIENT
    Vela::Controls)

# The tests (ctest): copies and moves without a UI, with the cases that must
# never lose data (replace, disk full, type change).
if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-files-test tests/transfers.cpp)
    target_compile_options(vela-files-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-files-test PRIVATE vela-files-core Qt6::Test)
    # Inject competing writers and disk errors at the actual syscall boundaries.
    target_link_options(vela-files-test PRIVATE "LINKER:--wrap=renameat2" "LINKER:--wrap=rename"
        "LINKER:--wrap=linkat" "LINKER:--wrap=syncfs" "LINKER:--wrap=unlinkat" "LINKER:--wrap=fdatasync"
        "LINKER:--wrap=lstat" "LINKER:--wrap=lstat64" "LINKER:--wrap=statx")
    qt_add_executable(vela-files-peek-test tests/peek.cpp)
    target_link_libraries(vela-files-peek-test PRIVATE vela-files-core Qt6::Test)
    vela_add_qt_test(NAME files-peek COMMAND vela-files-peek-test ISOLATE_XDG)
    # Keep transfers directly runnable under Memcheck. Only the fake logind
    # case needs dbus-run-session, which wraps the test executable.
    vela_add_qt_test(NAME files-copies COMMAND vela-files-test ISOLATE_XDG TIMEOUT 120)
    vela_add_qt_test(NAME files-copies-inhibit COMMAND vela-files-test keepsAwakeWhileWorking
        REQUIRE_PRIVATE_DBUS ISOLATE_XDG TIMEOUT 60)

    # Selection and asynchronous navigation on a temporary filesystem.
    qt_add_executable(vela-files-picker-test tests/picker_test.cpp)
    target_compile_options(vela-files-picker-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-files-picker-test PRIVATE vela-files-core Qt6::Test)
    target_link_options(vela-files-picker-test PRIVATE "LINKER:--wrap=statx")
    vela_add_qt_test(NAME files-picker COMMAND vela-files-picker-test ISOLATE_XDG)
    # The icons the folder's entries show, on an icon theme of the test's own.
    qt_add_executable(vela-files-foldermodel-test tests/foldermodel_test.cpp)
    target_compile_options(vela-files-foldermodel-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-files-foldermodel-test PRIVATE vela-files-core Qt6::Test)
    target_link_options(vela-files-foldermodel-test PRIVATE "LINKER:--wrap=statx")
    vela_add_qt_test(NAME files-foldermodel COMMAND vela-files-foldermodel-test ISOLATE_XDG)

    qt_add_executable(vela-files-places-test tests/places_test.cpp)
    target_compile_options(vela-files-places-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-files-places-test PRIVATE vela-files-core Qt6::Test)
    vela_add_qt_test(NAME files-places COMMAND vela-files-places-test PRIVATE_DBUS ISOLATE_XDG)

    # The views under Qt Quick Test (tests/tst_*.qml), on the QML in qml/:
    # recycled delegates take their state without a fade.
    find_package(Qt6 6.5 REQUIRED COMPONENTS QuickTest)
    qt_add_executable(vela-files-views-test tests/views_test.cpp)
    target_compile_definitions(vela-files-views-test PRIVATE
        QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests"
        VELA_TEST_FILES_IT="${CMAKE_CURRENT_BINARY_DIR}/vela-files_it.qm")
    target_compile_options(vela-files-views-test PRIVATE -Wall -Wextra)
    target_include_directories(vela-files-views-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests)
    target_link_libraries(vela-files-views-test PRIVATE vela-files-core vela-controls vela-controlsplugin Qt6::QuickTest)
    # Give each default Qt Quick suite its own process and Memcheck budget.
    # In particular the tab tests create a new Files window for each data row.
    file(GLOB view_suites CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/tst_*.qml")
    foreach(suite IN LISTS view_suites)
        get_filename_component(name "${suite}" NAME_WE)
        string(REGEX REPLACE "^tst_" "" name "${name}")
        if(name STREQUAL "views")
            set(test files-views)
        else()
            set(test "files-views-${name}")
        endif()
        vela_add_qt_test(NAME ${test} COMMAND vela-files-views-test -input "${suite}" TIMEOUT 120)
    endforeach()
    # Under a theme of expressive controls and motion (common/tests/quicktest.h,
    # VELA_TEST_THEME), on tests/expressive/ only.
    vela_add_qt_test(NAME files-views-expressive
        COMMAND vela-files-views-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 120 ENVIRONMENT "VELA_TEST_THEME=expressive")
    vela_add_qt_test(NAME files-views-expressive-buttons
        COMMAND vela-files-views-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/tst_toolbutton.qml
        TIMEOUT 45 ENVIRONMENT "VELA_TEST_THEME=expressive")
    vela_add_qt_test(NAME files-navigation-expressive
        COMMAND vela-files-views-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/tst_navigation.qml
        TIMEOUT 45 ENVIRONMENT "VELA_TEST_THEME=expressive")
    foreach(suite IN ITEMS conflicts rename renamelayout)
        vela_add_qt_test(NAME files-${suite}-expressive
            COMMAND vela-files-views-test -input "${CMAKE_CURRENT_SOURCE_DIR}/tests/tst_${suite}.qml"
            TIMEOUT 30 ENVIRONMENT "VELA_TEST_THEME=expressive" "VELA_TEST_ANIMATION_EFFECTS=no")
    endforeach()
    # The expressive controls alone.
    vela_add_qt_test(NAME files-views-expressive-controls
        COMMAND vela-files-views-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 120 ENVIRONMENT "VELA_TEST_THEME=controls")
endif()

install(TARGETS vela-files RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES vela-files.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)

vela_add_translations(vela-files i18n
    SOURCE_TARGETS vela-files vela-files-core vela-controls
    vela-apps vela-system-actions vela-service-menus vela-thumbnails
    PLURALS_TS_FILE i18n/vela-files_en.ts)

if(TARGET vela-files-views-test)
    add_dependencies(vela-files-views-test vela-files_lrelease)
endif()
