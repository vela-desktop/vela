// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

Item {
    required property Window host
    property int deactivations: 0

    width: 424
    height: 236
    function deactivate() { ++deactivations }
}
