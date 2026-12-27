// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "desktopmodel.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

class DesktopClipboardTest : public QObject {
    Q_OBJECT

private slots:
    void fileUrls()
    {
        DesktopModel desktop(nullptr);
        const QString path = QStringLiteral("/a b/λ");
        const QString trash = QStringLiteral("trash:/");
        desktop.cut({ trash, path, trash });
        QVERIFY(desktop.canPaste());
        const auto* mime = QGuiApplication::clipboard()->mimeData();
        QCOMPARE(mime->urls(), QList<QUrl> { QUrl::fromLocalFile(path) });
        QCOMPARE(mime->data(QStringLiteral("application/x-kde-cutselection")), QByteArray("1"));
        QCOMPARE(mime->data(QStringLiteral("x-special/gnome-copied-files")), QByteArray("cut\nfile:///a%20b/%CE%BB"));
        desktop.copy({ trash });
        QCOMPARE(QGuiApplication::clipboard()->mimeData()->urls(), QList<QUrl> { QUrl::fromLocalFile(path) });
    }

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
