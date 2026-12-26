// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// What Vela's Qt Quick Test runners (the controls', the shell's, Settings',
// Files') share: a private home, offscreen with Qt Quick's software renderer
// (no GPU in CI), and a vela.conf with durations three times Vela's, so a
// fade can be caught halfway; with VELA_TEST_ANIMATION_EFFECTS=no animation
// effects are off (two ctest entries per runner). With
// VELA_TEST_THEME=expressive the private config also has a theme with the
// expressive controls and motion (controls-variant and motion-variant
// expressive) and the shell's expressive variants (quicksettings-,
// startmenu- and notifications-variant), and vela.conf chooses it: the
// *-expressive ctest entries, which run the tests in the suite's
// expressive/ folder (-input). VELA_TEST_THEME=controls, motion, color or
// shell sets one piece alone (controls-variant, motion-variant,
// color-source=wallpaper with a wallpaper color of #2e7d32 in the cache, or
// the three shell variants): the *-expressive-<piece> entries, on the same
// folder, whose tests skip what their theme doesn't set.

#include "renderingpolicy.h"
#include "testconfig.h"

#include <QtQuickTest/quicktest.h>

namespace vela::test {

/** Run QML tests with private configuration, controlled motion and the production text policy. */
inline int quickTestMain(int argc, char** argv, const char* name, const char* sourceDir, QObject* setup)
{
    QTemporaryDir home;
    qputenv("XDG_CONFIG_HOME", home.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_CACHE_HOME", home.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    if (qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND")) {
        qputenv("QT_QUICK_BACKEND", "software");
    }
    if (!writeConfig(home)) {
        return 1;
    }
    vela::rendering::configureApplication();
    return quick_test_main_with_setup(argc, argv, name, sourceDir, setup);
}

} // namespace vela::test
