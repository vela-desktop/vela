// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// The wheel over a Flickable, ListView, GridView, TableView or TreeView
// (common/src/wheelscroller.h): a line in it, `WheelScroll {}`, and every
// view moves by the same distance a notch, none lost however fast the wheel
// turns. Every scrolling view has one: scripts/check-qml-scroll.py.
WheelScroller {
    duration: Theme.normal * Theme.motion
}
