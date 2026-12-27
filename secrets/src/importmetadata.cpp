// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "importmetadata.h"

namespace vela::secrets {

using namespace Qt::StringLiterals;

namespace {

// FreedesktopSecretKeyProvider's KWallet folder and key must both match.
// The Secret Service backend writes a schema but searches by application.
constexpr struct {
    QStringView folder;
    QStringView key;
    QStringView application;
} browsers[] = {
    { u"Chrome Keys", u"Chrome Safe Storage", u"chrome" },
    { u"Chromium Keys", u"Chromium Safe Storage", u"chromium" },
    { u"Brave Keys", u"Brave Safe Storage", u"brave" },
};
constexpr QStringView browserSchema = u"chrome_libsecret_os_crypt_password_v2";

bool validString(const QString& text)
{
    return text.isValidUtf16() && !text.contains(QChar::Null);
}

} // namespace

std::optional<ImportMetadata> kwalletMetadata(
    const QString& label, const Attributes& attributes, const QJsonObject& sidecar)
{
    const QString folder = attributes.value(u"server"_s);
    const QString key = attributes.value(u"user"_s);
    const QString type = attributes.value(u"type"_s);
    if (!attributes.contains(u"server"_s) || key.isEmpty() || label != folder + u'/' + key || !validString(label))
        return std::nullopt;
    if (type != u"password" && type != u"map" && type != u"base64") return std::nullopt;

    // KWalletFreedesktopAttributes indexes by the full location. A slash in
    // the key is legal. A folder containing one is ambiguous in this index.
    const auto record = sidecar.value(label);
    if (!record.isUndefined() && (!record.isObject() || folder.contains(u'/'))) return std::nullopt;
    const auto params = record.toObject();
    const auto mime = params.value(u"$fdo_mime_type"_s);
    if (!mime.isUndefined() && (!mime.isString() || !validString(mime.toString()))) return std::nullopt;
    const auto stored = params.value(u"attributes"_s);
    if (!stored.isUndefined() && !stored.isObject()) return std::nullopt;

    Attributes restored;
    const auto object = stored.toObject();
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (it.key().isEmpty() || !validString(it.key()) || !it.value().isString()
            || !validString(it.value().toString()))
            return std::nullopt;
        restored.insert(it.key(), it.value().toString());
    }

    // Only the original oo7 type describes its transport encoding. The
    // application's own "type" attribute can mean something else entirely.
    const bool stream = type == u"base64";
    const QString fallbackMime = stream ? u"application/octet-stream"_s : u"text/plain"_s;
    const QString contentType = mime.toString().isEmpty() ? fallbackMime : mime.toString();
    const QString nativeType = stream ? u"binary"_s : (type == u"password" ? u"plaintext"_s : u"map"_s);
    const Attributes native { { u"server"_s, folder }, { u"user"_s, key }, { u"type"_s, nativeType } };

    // ksecretd synthesizes native attributes on unlock. Frameworks 6.33
    // also writes the QtKeychain schema and MIME type on native writes.
    // Recognize only those exact shapes, never custom application fields.
    auto keychain = native;
    keychain.insert(u"xdg:schema"_s, u"org.qt.keychain"_s);
    if (type == u"password" && contentType == u"text/plain"
        && (restored.isEmpty() || restored == native || restored == keychain)) {
        for (const auto& browser : browsers) {
            if (folder == browser.folder && key == browser.key) {
                return ImportMetadata { key,
                    { { u"application"_s, browser.application.toString() },
                        { u"xdg:schema"_s, browserSchema.toString() } },
                    contentType };
            }
        }
    }
    if (restored.isEmpty()) return ImportMetadata { label, native, contentType, stream };
    return ImportMetadata { folder == u"Secret Service" ? key : label, restored, contentType, stream };
}

Attributes lookupAttributes(const Attributes& attributes)
{
    Attributes lookup = attributes;
    lookup.remove(u"xdg:content-type"_s); // oo7 adds this even when the caller supplied no MIME attribute.
    const QString schema = lookup.value(u"xdg:schema"_s);
    // A schema alone identifies a family, not a credential. In particular
    // an empty legacy note must not shadow every Generic CLI password.
    if (lookup.size() == 1 && lookup.contains(u"xdg:schema"_s)) return {};
    if (schema == browserSchema) {
        const QString app = lookup.value(u"application"_s);
        for (const auto& browser : browsers) {
            if (app == browser.application) return { { u"application"_s, app } };
        }
    }
    // go-keyring searches both fields, including when the username is empty.
    // oo7 adds the generic schema when reading legacy GNOME Keyring items.
    if ((!lookup.contains(u"xdg:schema"_s) || schema == u"org.freedesktop.Secret.Generic")
        && lookup.contains(u"service"_s) && lookup.contains(u"username"_s))
        return { { u"service"_s, lookup.value(u"service"_s) }, { u"username"_s, lookup.value(u"username"_s) } };
    return lookup;
}

} // namespace vela::secrets
