// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Vela.Controls' shared pieces under Qt Quick Test (docs/visual-coherence.md
// §6.8, §6.9): the tst_*.qml files next to this one. A private vela.conf
// sets the durations three times Vela's, so a fade can be caught halfway;
// with VELA_TEST_ANIMATION_EFFECTS=no it turns animation effects off, and the
// tests that need them on skip themselves (two ctest entries).

#include "accessibleprobe.h"
#include "controls.h"
#include "look.h"
#include "iconprovider.h"
#include "quicktest.h"

#include <QAbstractItemModel>
#include <QAccessible>
#include <QPointingDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QWheelEvent>
#include <QQmlEngine>
#include <QtQml/qqmlextensionplugin.h>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)

// A virtual table and a two-level tree. Even the offscreen fixture can
// scroll through a million cells without allocating them.
class Sheet : public QAbstractItemModel {
    Q_OBJECT

public:
    using QAbstractItemModel::QAbstractItemModel;
    int rowCount(const QModelIndex& parent = {}) const override
    {
        if (!parent.isValid()) {
            return 10000;
        }
        return parent.column() == 0 && parent.internalId() == 0 ? 4 : 0;
    }
    int columnCount(const QModelIndex& = {}) const override { return 100; }
    QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override
    {
        return hasIndex(row, column, parent) ? createIndex(row, column, quintptr(parent.row() + 1)) : QModelIndex {};
    }
    QModelIndex parent(const QModelIndex& index) const override
    {
        return index.internalId() ? createIndex(int(index.internalId() - 1), 0, quintptr(0)) : QModelIndex {};
    }
    QVariant data(const QModelIndex& index, int role) const override
    {
        return index.isValid() && role == Qt::DisplayRole ? QVariant(index.row()) : QVariant {};
    }

    Q_INVOKABLE void swipe(QQuickItem* view, int dx, int dy)
    {
        const auto send = [this, view](QPoint delta, Qt::ScrollPhase phase) {
            const QPointF at = view->mapToScene({ view->width() / 2, view->height() / 2 });
            QWheelEvent event(at, view->window()->mapToGlobal(at), delta, delta * 8, Qt::NoButton, Qt::NoModifier,
                phase, false, Qt::MouseEventSynthesizedBySystem, &m_touchpad);
            event.setTimestamp(m_time += 8);
            QCoreApplication::sendEvent(view->window(), &event);
        };
        send({}, Qt::ScrollBegin);
        for (int i = 0; i < 18; ++i) {
            send({ dx, dy }, Qt::ScrollUpdate);
        }
        send({}, Qt::ScrollEnd);
    }

private:
    QPointingDevice m_touchpad { QStringLiteral("touchpad"), 0, QInputDevice::DeviceType::TouchPad,
        QPointingDevice::PointerType::Finger, QInputDevice::Capability::Position | QInputDevice::Capability::Scroll, 2,
        0 };
    quint64 m_time = 1000;
};

class Setup : public QObject {
    Q_OBJECT

public slots:
    void qmlEngineAvailable(QQmlEngine* engine)
    {
        // Controls set their accessible role and state only once a screen
        // reader is there.
        QAccessible::setActive(true);
        vela::controls::install(*engine, Appearance::Mode::Apps);
        engine->addImageProvider(QStringLiteral("fileicon"), new IconProvider(32));
    }
};

int main(int argc, char** argv)
{
    qmlRegisterType<vela::test::Look>("Vela.Test", 1, 0, "TestLook");
    qmlRegisterType<Sheet>("Vela.Test", 1, 0, "TestSheet");
    vela::test::AccessibleProbe::install();
    Setup setup;
    return vela::test::quickTestMain(argc, argv, "controls", QUICK_TEST_SOURCE_DIR, &setup);
}

#include "controls_test.moc"
