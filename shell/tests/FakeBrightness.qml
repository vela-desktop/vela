// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

QtObject {
    signal osdRequested(string name, real value, bool pending, bool reveal)
}
