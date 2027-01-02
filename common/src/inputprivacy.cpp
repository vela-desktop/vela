// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "inputprivacy.h"

#include <QCoreApplication>
#include <QInputMethodQueryEvent>

void InputPrivacy::setConcealed(bool concealed)
{
    if (m_concealed == concealed) {
        return;
    }
    m_concealed = concealed;
    if (concealed) {
        parent()->installEventFilter(this);
    } else {
        parent()->removeEventFilter(this);
    }
    emit concealedChanged();
}

bool InputPrivacy::eventFilter(QObject* editor, QEvent* event)
{
    if (event->type() != QEvent::InputMethodQuery) {
        return false;
    }

    auto* query = static_cast<QInputMethodQueryEvent*>(event);
    const auto requested = query->queries();
    constexpr auto text =
        Qt::ImSurroundingText | Qt::ImTextBeforeCursor | Qt::ImTextAfterCursor | Qt::ImCurrentSelection;
    constexpr auto positions = Qt::ImCursorPosition | Qt::ImAnchorPosition | Qt::ImAbsolutePosition;
    constexpr auto privateQueries = text | positions | Qt::ImHints;
    if (!(requested & privateQueries)) {
        return false;
    }

    // A keyboard often batches the caret and editor state with the text.
    // Forward only the independent part. Its queries cannot re-enter this
    // branch. Positions in an empty surrounding string are both zero.
    const auto ordinary = requested & ~privateQueries;
    if (ordinary) {
        QInputMethodQueryEvent geometry(ordinary);
        QCoreApplication::sendEvent(editor, &geometry);
        for (quint32 bit = 1; bit; bit <<= 1) {
            const auto part = static_cast<Qt::InputMethodQuery>(bit);
            if (ordinary & part) {
                query->setValue(part, geometry.value(part));
            }
        }
    }
    for (auto part : { Qt::ImSurroundingText, Qt::ImTextBeforeCursor, Qt::ImTextAfterCursor, Qt::ImCurrentSelection }) {
        if (requested & part) {
            query->setValue(part, QString());
        }
    }
    for (auto part : { Qt::ImCursorPosition, Qt::ImAnchorPosition, Qt::ImAbsolutePosition }) {
        if (requested & part) {
            query->setValue(part, 0);
        }
    }
    if (requested & Qt::ImHints) {
        // Qt Quick 6.12 drops ImhHiddenText for the Password echo mode
        // even if the application explicitly set it on the text field.
        const int hints = editor->property("inputMethodHints").toInt();
        query->setValue(Qt::ImHints,
            hints | int(Qt::ImhHiddenText | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase));
    }
    event->accept();
    return true;
}
