// SPDX-License-Identifier: GPL-3.0-or-later

#include "vela_languages.h"

#include <QLocale>
#include <QSaveFile>
#include <QStringList>

int main(int argc, char** argv)
{
    if (argc != 2 && argc != 3) {
        return 1;
    }
    QSaveFile file(QString::fromLocal8Bit(argv[1]));
    if (!file.open(QIODevice::WriteOnly)) {
        return 1;
    }
    // Unknown codes must never inherit the build machine's locale.
    QLocale::setDefault(QLocale::c());
    const QString codes = argc == 3 ? QString::fromLatin1(argv[2]) : QStringLiteral(VELA_LANGUAGE_CODES);
    const QStringList languages = codes.split(u',');
    for (const QString& code : languages) {
        const QLocale locale(code);
        if (locale.language() == QLocale::C) {
            continue;
        }
        QByteArray name = locale.name().toLatin1() + ".UTF-8";
        // QLocale::name() drops the script. Keep the POSIX modifier for
        // languages such as Serbian where that would change the alphabet.
        if (QLocale(locale.name()).script() != locale.script()) {
            if (locale.script() == QLocale::LatinScript) {
                name += "@latin";
            } else if (locale.script() == QLocale::CyrillicScript) {
                name += "@cyrillic";
            } else {
                continue;
            }
        }
        const QByteArray row = "{ \"" + code.toLatin1() + "\", \"" + name + "\" },\n";
        if (file.write(row) != row.size()) {
            return 1;
        }
    }
    return file.commit() ? 0 : 1;
}
