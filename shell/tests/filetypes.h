// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Apps and file types of a test's own, in a private home, for the tests of
// what opens a file (open_with.cpp and settings/tests/defaultapps_test.cpp).

#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

namespace FileTypes {

// A path in the private home's data directory.
inline QString home(const QString& path)
{
    return qEnvironmentVariable("XDG_DATA_HOME") + u'/' + path;
}

inline bool write(const QString& path, const QByteArray& text)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(text) == text.size();
}

inline bool install(const QString& id, const QByteArray& name, const QByteArray& mimes, const QByteArray& extra = {})
{
    return write(home(QStringLiteral("applications/") + id),
        "[Desktop Entry]\nType=Application\nName=" + name + "\nMimeType=" + mimes + "\n" + extra
            + (extra.contains("Exec=") ? "" : "Exec=true %f\n"));
}

// Shaped as shared-mime-info's for an .exe, so that its version doesn't
// matter: x-test-pe (*.tpe) is a x-test-program, also known as x-test-dos, as
// portable-executable, x-msdownload and x-ms-dos-executable.
constexpr char types[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                         "<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n"
                         "<mime-type type=\"application/x-test-program\"><comment>program</comment>\n"
                         "<alias type=\"application/x-test-dos\"/><glob pattern=\"*.tprogram\"/></mime-type>\n"
                         "<mime-type type=\"application/x-test-pe\"><comment>new program</comment>\n"
                         "<sub-class-of type=\"application/x-test-program\"/><glob pattern=\"*.tpe\"/></mime-type>\n"
                         "<mime-type type=\"text/plain\"><comment>text</comment><glob pattern=\"*.txt\"/></mime-type>\n"
                         "</mime-info>\n";

// The private home, before the application and the first MIME database.
inline bool enter(const QTemporaryDir& sandbox)
{
    if (!sandbox.isValid()) {
        return false;
    }
    qputenv("XDG_DATA_HOME", QFile::encodeName(sandbox.filePath(QStringLiteral("user"))));
    qputenv("XDG_DATA_DIRS", QFile::encodeName(sandbox.filePath(QStringLiteral("system"))));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(sandbox.filePath(QStringLiteral("config"))));
    qputenv("XDG_CONFIG_DIRS", QFile::encodeName(sandbox.filePath(QStringLiteral("etc"))));
    qputenv("FLATPAK_SYSTEM_DIR", QFile::encodeName(sandbox.filePath(QStringLiteral("flatpak"))));
    qunsetenv("FLATPAK_USER_DIR");
    qunsetenv("XDG_CURRENT_DESKTOP");
    return write(home(QStringLiteral("mime/packages/vela-test.xml")), types);
}

} // namespace FileTypes
