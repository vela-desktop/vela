// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "peek.h"

#include <QMimeDatabase>
#include <QStringDecoder>

namespace peek {

namespace {

// Drop an incomplete UTF-8 sequence at the end of `bytes` (up to 3 bytes).
void trimIncompleteUtf8Tail(QByteArray& bytes)
{
    int i = bytes.size() - 1;
    int back = 0;
    while (i >= 0 && back < 3 && (uchar(bytes[i]) & 0xC0) == 0x80) {
        --i;
        ++back;
    }
    if (i >= 0) {
        const uchar lead = uchar(bytes[i]);
        if (lead >= 0xC2 && lead <= 0xF4) {
            const int need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
            if (back + 1 < need) {
                bytes.truncate(i);
            }
        }
    }
}

} // namespace

QString classify(const QString& mime, bool isDir, bool imageReadable, bool pdfSupported, bool mediaSupported)
{
    const QMimeDatabase mimes;
    if (isDir) {
        return QStringLiteral("folder");
    }
    // Before images: QtPdf's image plugin makes a PDF readable as its first page.
    if (pdfSupported && mime == QLatin1String("application/pdf")) {
        return QStringLiteral("pdf");
    }
    if (imageReadable) {
        return QStringLiteral("image");
    }
    if (mediaSupported && (mime.startsWith(QLatin1String("video/")) || mime.startsWith(QLatin1String("audio/")))) {
        return QStringLiteral("media");
    }
    const QMimeType type = mimes.mimeTypeForName(mime);
    if ((type.isValid() && type.inherits(QStringLiteral("text/plain"))) || mime == QLatin1String("application/json")
        || mime == QLatin1String("application/xml") || mime == QLatin1String("application/x-shellscript")) {
        return QStringLiteral("text");
    }
    return QStringLiteral("other");
}

bool looksLikeText(const QByteArray& head)
{
    if (head.isEmpty() || head.contains('\0')) {
        return false;
    }
    QByteArray sample = head;
    trimIncompleteUtf8Tail(sample);
    if (sample.isEmpty()) {
        return false;
    }
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString decoded = decoder.decode(sample);
    Q_UNUSED(decoded);
    return !decoder.hasError();
}

QString truncateText(const QByteArray& head, qint64 fileSize, int maxBytes, bool* truncated)
{
    QByteArray bytes = head.left(maxBytes);
    const bool cut = fileSize > bytes.size();
    if (truncated) {
        *truncated = cut;
    }
    if (cut) {
        trimIncompleteUtf8Tail(bytes);
    }
    QString text = QString::fromUtf8(bytes);
    text.replace(u'\t', QStringLiteral("    "));
    return text;
}

} // namespace peek
