// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Use keyed options for a model whose order can change during selection.
Card {
    id: row
    nameControls: false
    property alias model: picker.model
    property alias options: picker.keyedOptions
    required property int currentIndex
    property alias usable: picker.usable
    property alias controlName: picker.objectName
    property string accessibleName: title
    signal chosen(int index, string key)
    trailing: Choice {
        id: picker
        Accessible.name: row.accessibleName
        currentIndex: row.currentIndex
        onChosen: index => row.chosen(index, row.options?.[index]?.key ?? "")
        // A popup can finish before the new model resets the combo's
        // internal index. Reapply the owner's choice after that reset.
        function reconcile() {
            if (currentIndex !== row.currentIndex)
                currentIndex = Qt.binding(() => row.currentIndex)
        }
        onActivated: reconcile()
        onModelChanged: Qt.callLater(reconcile)
    }
}
