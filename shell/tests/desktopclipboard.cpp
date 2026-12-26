// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "desktopmodel.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QTest>

class DesktopClipboardTest : public QObject {
    Q_OBJECT

private slots:
    void copyAsPath()
    {
        DesktopModel desktop(nullptr);
        const QString trash = QStringLiteral("trash:/");
        const QString first = QStringLiteral("/a b/it's");
        desktop.copyAsPath({ first, trash, QStringLiteral("/$HOME/λ"), first, trash });
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("'/a b/it'\\''s' '/$HOME/λ' '/a b/it'\\''s'"));
        desktop.copyAsPath({ trash });
        QVERIFY(QGuiApplication::clipboard()->text().isEmpty());
    }
};

int main(int argc, char** argv)
{
    // DesktopModel watches the desktop and trash directories on construction.
    QTemporaryDir home;
    if (!home.isValid()) {
        return 1;
    }
    qputenv("HOME", home.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", home.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_DATA_HOME", home.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_CACHE_HOME", home.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("XDG_STATE_HOME", home.filePath(QStringLiteral("state")).toUtf8());
    QGuiApplication app(argc, argv);
    DesktopClipboardTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "desktopclipboard.moc"
