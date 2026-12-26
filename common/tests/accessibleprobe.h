// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// What a screen reader is told about an item: its QAccessibleInterface, not
// the attached Accessible properties, which Qt's controls may overwrite or
// leave out once accessibility is active. Registered by the Qt Quick Test
// runners as the singleton `AccessibleProbe` of `Vela.Test` 1.0:
//
//     const state = AccessibleProbe.state(item)
//     compare(state.role, Accessible.CheckBox); verify(state.checked)

#include <QAccessible>
#include <QCoreApplication>
#include <QInputMethodEvent>
#include <QInputMethodQueryEvent>
#include <QObject>
#include <QQmlEngine>
#include <QVariantMap>

namespace vela::test {

class AccessibleProbe : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    /** `item`'s role, name, description and states as its interface reports them. */
    Q_INVOKABLE QVariantMap state(QObject* item) const
    {
        QAccessibleInterface* iface = item ? QAccessible::queryAccessibleInterface(item) : nullptr;
        if (!iface || !iface->isValid()) {
            return { { QStringLiteral("valid"), false } };
        }
        const QAccessible::State st = iface->state();
        return {
            { QStringLiteral("valid"), true },
            { QStringLiteral("role"), int(iface->role()) },
            { QStringLiteral("name"), iface->text(QAccessible::Name) },
            { QStringLiteral("description"), iface->text(QAccessible::Description) },
            { QStringLiteral("checkable"), bool(st.checkable) },
            { QStringLiteral("checked"), bool(st.checked) },
            { QStringLiteral("protectedText"), bool(st.passwordEdit) },
            { QStringLiteral("pressed"), bool(st.pressed) },
            { QStringLiteral("focusable"), bool(st.focusable) },
            { QStringLiteral("focused"), bool(st.focused) },
            { QStringLiteral("selected"), bool(st.selected) },
            { QStringLiteral("expanded"), bool(st.expanded) },
            { QStringLiteral("disabled"), bool(st.disabled) },
            { QStringLiteral("invisible"), bool(st.invisible) },
        };
    }

    /** Check the public value and text ranges without echoing either in the test log. */
    Q_INVOKABLE bool conceals(QObject* item, const QString& sample) const
    {
        auto* iface = item ? QAccessible::queryAccessibleInterface(item) : nullptr;
        if (!iface || !iface->isValid() || sample.isEmpty() || iface->text(QAccessible::Value).contains(sample)) {
            return false;
        }
        auto* range = iface->textInterface();
        return !range || !range->text(0, range->characterCount()).contains(sample);
    }

    /** Invoke the same action that a screen reader requests. */
    Q_INVOKABLE bool press(QObject* item) const
    {
        auto* iface = item ? QAccessible::queryAccessibleInterface(item) : nullptr;
        auto* action = iface && iface->isValid() ? iface->actionInterface() : nullptr;
        if (!action || !action->actionNames().contains(QAccessibleActionInterface::pressAction())) {
            return false;
        }
        action->doAction(QAccessibleActionInterface::pressAction());
        return true;
    }

    Q_INVOKABLE bool toggle(QObject* item) const
    {
        auto* iface = item ? QAccessible::queryAccessibleInterface(item) : nullptr;
        auto* action = iface && iface->isValid() ? iface->actionInterface() : nullptr;
        if (!action || !action->actionNames().contains(QAccessibleActionInterface::toggleAction())) {
            return false;
        }
        action->doAction(QAccessibleActionInterface::toggleAction());
        return true;
    }

    Q_INVOKABLE bool privateInput(QObject* editor) const
    {
        if (!editor) {
            return false;
        }
        QInputMethodQueryEvent event(
            Qt::ImQueryInput | Qt::ImHints | Qt::ImAbsolutePosition | Qt::ImTextBeforeCursor | Qt::ImTextAfterCursor);
        QCoreApplication::sendEvent(editor, &event);
        for (const auto query :
            { Qt::ImTextBeforeCursor, Qt::ImTextAfterCursor, Qt::ImSurroundingText, Qt::ImCurrentSelection }) {
            if (!event.value(query).toString().isEmpty()) {
                return false;
            }
        }
        const int hints = event.value(Qt::ImHints).toInt();
        const int required = int(Qt::ImhHiddenText | Qt::ImhNoPredictiveText | Qt::ImhSensitiveData);
        return (hints & required) == required && !event.value(Qt::ImCursorPosition).toInt()
            && !event.value(Qt::ImAnchorPosition).toInt() && !event.value(Qt::ImAbsolutePosition).toInt()
            && event.value(Qt::ImCursorRectangle).toRectF().height() > 0;
    }

    /** Deliver synthetic composition without an input method service. */
    Q_INVOKABLE void compose(QObject* editor, const QString& preedit, const QString& commit = {}) const
    {
        QInputMethodEvent event(preedit, {});
        if (!commit.isEmpty()) {
            event.setCommitString(commit);
        }
        QCoreApplication::sendEvent(editor, &event);
    }

    /** Turn accessibility off and on, as a screen reader starting after the program does. */
    Q_INVOKABLE void restart() const
    {
        QAccessible::setActive(false);
        QAccessible::setActive(true);
    }

    /** Register the singleton (call before the tests' engine loads them). */
    static void install()
    {
        qmlRegisterSingletonType<AccessibleProbe>("Vela.Test", 1, 0, "AccessibleProbe",
            [](QQmlEngine*, QJSEngine*) -> QObject* { return new AccessibleProbe; });
    }
};

} // namespace vela::test
