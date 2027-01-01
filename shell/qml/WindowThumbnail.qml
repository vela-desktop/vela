// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

Image {
    required property WindowPreviews previews
    required property string identifier
    readonly property var frame: previews && previews.session ? previews.session.frame(identifier) : null
    source: frame ? frame.source : ""
    cache: false
    asynchronous: false
    fillMode: Image.PreserveAspectFit
}
