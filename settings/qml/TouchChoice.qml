// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// A failed write leaves the saved string unchanged. ComboBox has already
// moved its index before chosen, so restore it even without a change signal.
// Rebind on model changes too, as outputs can arrive in a different order.
Choice {
    required property string saved
    signal selected(string code)

    function savedIndex() {
        return Math.max(0, model.findIndex(o => o.code === saved))
    }
    currentIndex: savedIndex()
    onChosen: index => {
        selected(model[index].code)
        if (currentIndex !== savedIndex())
            currentIndex = Qt.binding(savedIndex)
    }
}
