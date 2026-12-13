# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# File Explorer (vela-files): Qt Quick with QtQuick.Templates only (no full Qt
# Quick Controls style), to start fast. It reuses shell pieces: installed apps
# ("Open with"), thumbnails, KDE service menus, system actions and the
# right-click menu component (MenuPanel.qml, with menufilter.js).
find_package(Qt6 6.5 REQUIRED COMPONENTS DBus Gui Network Qml Quick QuickControls2 Svg)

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
    src/peek.cpp
    src/peek.h
    src/places.cpp
    src/places.h
    ${PROJECT_SOURCE_DIR}/common/filetransferrequest.h # its notification's title is translated here
    ${SHELL_SRC}/appmodel.cpp
    ${SHELL_SRC}/appmodel.h
    ${SHELL_SRC}/appsearch.cpp
    ${SHELL_SRC}/appsearch.h
    ${SHELL_SRC}/appusage.cpp
    ${SHELL_SRC}/appusage.h
    ${SHELL_SRC}/knownapps.cpp
    ${SHELL_SRC}/knownapps.h
    ${SHELL_SRC}/filethumbnails.cpp
    ${SHELL_SRC}/filethumbnails.h
    ${PROJECT_SOURCE_DIR}/common/src/iconprovider.h
    ${SHELL_SRC}/links.h
    ${SHELL_SRC}/servicemenus.cpp
    ${SHELL_SRC}/servicemenus.h
    ${SHELL_SRC}/systemactions.cpp
    ${SHELL_SRC}/systemactions.h)
target_include_directories(vela-files-core PUBLIC src ${SHELL_SRC} ${PROJECT_SOURCE_DIR}/common/src)
target_compile_options(vela-files-core PRIVATE -Wall -Wextra)
if(FILES_HAVE_PDF)
    target_compile_definitions(vela-files-core PUBLIC VELA_FILES_PDF)
endif()
if(FILES_HAVE_MEDIA)
    target_compile_definitions(vela-files-core PUBLIC VELA_FILES_MEDIA)
endif()
target_link_libraries(vela-files-core PUBLIC
    vela-process
    Qt6::DBus
    Qt6::Gui
    Qt6::Network
    Qt6::Qml
    Qt6::Quick
    Qt6::Svg)

qt_add_executable(vela-files src/main.cpp)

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
    qml/TabPage.qml
    qml/NavPane.qml
    qml/FilesLayer.qml
    qml/AddressBar.qml
    qml/CommandBar.qml
    qml/DetailsView.qml
    qml/IconView.qml
    qml/HomePage.qml
    qml/ThisPcPage.qml
    qml/StatusBar.qml
    qml/MenuLayer.qml
    qml/ProgressPanel.qml
    qml/ToolButton.qml
    qml/FileIcon.qml
    qml/RenameField.qml
    qml/ScrollBar.qml
    qml/PreviewPane.qml
    qml/QuickPeek.qml
    qml/viewkeys.js
    ${PEEK_PDF_QML}
    ${PEEK_MEDIA_QML}
    ${PROJECT_SOURCE_DIR}/shell/qml/MenuPanel.qml
    ${PROJECT_SOURCE_DIR}/shell/qml/menufilter.js)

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
    vela-files-core
    vela-controls # Theme, Style (common/)
    vela-controlsplugin)

# The tests (ctest): copies and moves without a UI, with the cases that must
# never lose data (replace, disk full, type change).
if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-files-test tests/transfers.cpp)
    target_compile_options(vela-files-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-files-test PRIVATE vela-files-core Qt6::Test)
    # Fault injection and process interruption at the atomic replacement's
    # syscall boundary, without adding test hooks to the application.
    target_link_options(vela-files-test PRIVATE "LINKER:--wrap=renameat2")
    qt_add_executable(vela-files-peek-test tests/peek.cpp)
    target_link_libraries(vela-files-peek-test PRIVATE vela-files-core Qt6::Test)
    add_test(NAME files-peek COMMAND vela-files-peek-test)
    set_tests_properties(files-peek PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME files-copies COMMAND vela-files-test)
    set_tests_properties(files-copies PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # The icons the folder's entries show, on an icon theme of the test's own.
    qt_add_executable(vela-files-foldermodel-test tests/foldermodel_test.cpp)
    target_compile_options(vela-files-foldermodel-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-files-foldermodel-test PRIVATE vela-files-core Qt6::Test)
    add_test(NAME files-foldermodel COMMAND vela-files-foldermodel-test)
    set_tests_properties(files-foldermodel PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=")

    qt_add_executable(vela-files-places-test tests/places_test.cpp)
    target_compile_options(vela-files-places-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-files-places-test PRIVATE vela-files-core Qt6::Test)
    find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session)
    if(DBUS_RUN_SESSION_EXECUTABLE)
        add_test(NAME files-places
            COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} -- $<TARGET_FILE:vela-files-places-test>)
        set_tests_properties(files-places PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=")
    else()
        add_test(NAME files-places COMMAND vela-files-places-test)
        set_tests_properties(files-places PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=;DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent")
    endif()

    # The views under Qt Quick Test (tests/tst_*.qml), on the QML in qml/:
    # recycled delegates take their state without a fade.
    find_package(Qt6 6.5 REQUIRED COMPONENTS QuickTest)
    qt_add_executable(vela-files-views-test tests/views_test.cpp)
    target_compile_definitions(vela-files-views-test PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_options(vela-files-views-test PRIVATE -Wall -Wextra)
    target_include_directories(vela-files-views-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests)
    target_link_libraries(vela-files-views-test PRIVATE vela-files-core vela-controls vela-controlsplugin Qt6::QuickTest)
    add_test(NAME files-views COMMAND vela-files-views-test)
    set_tests_properties(files-views PROPERTIES TIMEOUT 120)
    # Under a theme of expressive controls and motion (common/tests/quicktest.h,
    # VELA_TEST_THEME), on tests/expressive/ only.
    add_test(NAME files-views-expressive COMMAND vela-files-views-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive)
    set_tests_properties(files-views-expressive PROPERTIES TIMEOUT 120 ENVIRONMENT "VELA_TEST_THEME=expressive")
    # The expressive controls alone.
    add_test(NAME files-views-expressive-controls COMMAND vela-files-views-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive)
    set_tests_properties(files-views-expressive-controls PROPERTIES TIMEOUT 120 ENVIRONMENT "VELA_TEST_THEME=controls")
endif()

install(TARGETS vela-files RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES vela-files.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)

# Translations: strings in the code are in English. Each language has its
# i18n/vela-files_<lang>.ts (it: Italian, pt: Brazilian Portuguese, de: German), compiled
# into the executable as :/i18n/vela-files_<lang>.qm and loaded by
# common/src/language.h. After changing texts:
#   cmake --build build --target update_translations
find_package(Qt6 6.7 REQUIRED COMPONENTS LinguistTools)
qt_add_translations(TARGETS vela-files SOURCE_TARGETS vela-files vela-files-core vela-controls
    TS_FILES i18n/vela-files_it.ts i18n/vela-files_pt.ts i18n/vela-files_de.ts
    # English needs a file only for the plural forms of "%n item(s)".
    PLURALS_TS_FILE i18n/vela-files_en.ts
    RESOURCE_PREFIX /i18n
    LUPDATE_TARGET vela-files_lupdate
    LRELEASE_TARGET vela-files_lrelease
    LUPDATE_OPTIONS -source-language en -no-obsolete -locations none)
