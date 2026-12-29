// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Theme and surface-style configuration parser (common/src/themefile.h):
// arbitrary key=value files across all layers, taskbar layout computation,
// blur-look serialization, and name/color validation.

#include "fuzz.h"
#include "themefile.h"
#include "themetokens.h"

#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QMetaType>
#include <QString>
#include <QVariant>

#include <cmath>

namespace {

void silenceQtWarnings(QtMsgType, const QMessageLogContext &, const QString &)
{
}

void checkLayout(const vela::themes::TaskbarLayout &layout)
{
    if (layout.margin < 0 || layout.margin > 24 || layout.radius < 0 || layout.radius > 48 || layout.edge < 0
        || layout.edge > 2 || layout.floating != (layout.margin > 0 || layout.radius > 0)
        || (!layout.fit && layout.edge != 0)) {
        __builtin_trap();
    }
}

} // namespace

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const bool silenced = [] {
        qInstallMessageHandler(silenceQtWarnings);
        return true;
    }();
    (void)silenced;

    if (size == 0) {
        return 0;
    }

    const auto layer = static_cast<vela::themes::Layer>(data[0] % vela::themes::LayerCount);
    QByteArray payload(reinterpret_cast<const char *>(data + 1), qsizetype(size - 1));
    QBuffer buffer(&payload);
    if (!buffer.open(QIODevice::ReadOnly | QIODevice::Text)) {
        __builtin_trap();
    }

    const vela::themes::File file = vela::themes::read(buffer, QStringLiteral("fuzz.conf"), layer);

    // Every accepted token must belong to the target layer and match its schema type.
    for (auto it = file.tokens.cbegin(); it != file.tokens.cend(); ++it) {
        const QString &key = it.key();
        const QVariant &value = it.value();
        const bool moded = key.startsWith(QLatin1String("dark.")) || key.startsWith(QLatin1String("light."));
        const QString base = moded ? key.section(u'.', 1) : key;
        const vela::themes::Token *t = vela::themes::token(base);
        const bool blur = !moded && vela::themes::isBlurKey(key);
        if ((!t && !blur) || !vela::themes::belongsTo(base, layer)) {
            __builtin_trap();
        }
        if (blur || (t && t->kind == vela::themes::TokenKind::Number)) {
            if (value.typeId() != QMetaType::Double || !std::isfinite(value.toDouble())) {
                __builtin_trap();
            }
        } else if (t && t->kind == vela::themes::TokenKind::Color) {
            if (value.typeId() != QMetaType::QColor || !value.value<QColor>().isValid()) {
                __builtin_trap();
            }
        } else if (t && t->kind == vela::themes::TokenKind::Variant) {
            if (value.typeId() != QMetaType::QString
                || !vela::themes::variants().value(base).contains(value.toString())) {
                __builtin_trap();
            }
        }
    }

    for (const vela::themes::Problem &problem : file.problems) {
        if (vela::themes::kindName(problem.kind).isEmpty() || vela::themes::describe(problem).isEmpty()
            || vela::themes::toVariant(problem).isEmpty()) {
            __builtin_trap();
        }
    }

    checkLayout(vela::themes::taskbarLayout(file.tokens, false));
    checkLayout(vela::themes::taskbarLayout(file.tokens, true));
    (void)vela::themes::setsTaskbarLayout(file.tokens, false);
    (void)vela::themes::setsTaskbarLayout(file.tokens, true);
    if (vela::themes::blurLook("*", file.tokens, false).isEmpty()
        || vela::themes::blurLook("vela-taskbar", file.tokens, true).isEmpty()) {
        __builtin_trap();
    }

    // Name and color validators on the raw input text.
    const QString text = QString::fromUtf8(payload.constData(), payload.size());
    const QString firstLine = text.section(u'\n', 0, 0).trimmed();
    if (vela::themes::validName(firstLine)) {
        if (firstLine.isEmpty() || firstLine.size() > 128 || firstLine.contains(u'/') || firstLine.contains(u'\\')
            || firstLine.startsWith(u'.')) {
            __builtin_trap();
        }
    }
    if (vela::themes::validColor(firstLine)) {
        if (!firstLine.startsWith(u'#') || (firstLine.size() != 7 && firstLine.size() != 9)
            || !QColor::fromString(firstLine).isValid()) {
            __builtin_trap();
        }
    }
    return 0;
}
