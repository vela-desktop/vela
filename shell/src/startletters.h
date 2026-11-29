// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>
#include <QStringList>

namespace vela::start {

// How a letter of "All apps" is chosen and let go (docs/start-menu.md
// §5.3), in the order Settings > Start lists them: start/letterFilter in
// vela-shell.conf says which are on. The alphabet itself always works.
//   listLetter  a click on the letter beside the first app of its group
//   wheel       the wheel over the alphabet steps to the letter before or after
//   swipe       a sideways swipe over the list steps the same way
//   keyboard    Alt+letter picks it, Alt+Left/Right step, Backspace lets go
//   chip        "All apps › R ×" in the title lets go
//   clickAgain  a click on the chosen letter lets go
//   escape      the first Esc lets go, the next closes Start
//   resetOnOpen Start opens on all apps, whatever was chosen before
inline const QStringList& letterFilterIds()
{
    static const QStringList ids { QStringLiteral("listLetter"), QStringLiteral("wheel"), QStringLiteral("swipe"),
        QStringLiteral("keyboard"), QStringLiteral("chip"), QStringLiteral("clickAgain"), QStringLiteral("escape"),
        QStringLiteral("resetOnOpen") };
    return ids;
}

// All but the keyboard's.
inline QStringList defaultLetterFilter()
{
    QStringList ids = letterFilterIds();
    ids.removeAll(QStringLiteral("keyboard"));
    return ids;
}

} // namespace vela::start
