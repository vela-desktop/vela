// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "importmetadata.h"

#include <QHash>

#include <utility>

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

bool restoreWallet(QList<ImportEntry>& entries, const QJsonObject& sidecar, const std::function<bool()>& cancelled)
{
    // The sidecar flattens folder and key into one string. Count raw labels
    // before validating either part or rewriting Secret Service labels.
    QHash<QString, qsizetype> locations;
    for (const auto& entry : std::as_const(entries)) {
        if (cancelled()) return false;
        if (sidecar.contains(entry.metadata.label)) ++locations[entry.metadata.label];
    }
    for (auto& entry : entries) {
        if (cancelled()) return false;
        auto& meta = entry.metadata;
        if (locations.value(meta.label) > 1) {
            entry.action = ImportAction::Skip;
            continue;
        }
        const auto mapped = kwalletMetadata(meta.label, meta.attributes, sidecar);
        if (mapped)
            meta = *mapped;
        else
            entry.action = ImportAction::Fail;
    }
    return true;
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

bool matchesLookup(const Attributes& attributes, const Attributes& lookup)
{
    if (lookup.isEmpty()) return false;
    for (auto it = lookup.cbegin(); it != lookup.cend(); ++it) {
        const auto match = attributes.constFind(it.key());
        if (match == attributes.cend() || *match != it.value()) return false;
    }
    return true;
}

bool prepareImport(QList<ImportEntry>& entries, const QJsonObject* sidecar, const std::function<bool()>& cancelled)
{
    if (sidecar && !restoreWallet(entries, *sidecar, cancelled)) return false;

    QHash<QPair<QString, QString>, QList<qsizetype>> index;
    QHash<Attributes, qsizetype> lookups;
    for (qsizetype i = 0; i < entries.size(); ++i) {
        if (cancelled()) return false;
        auto& entry = entries[i];
        if (entry.action != ImportAction::Copy) continue;
        const auto& meta = entry.metadata;
        const auto lookup = lookupAttributes(meta.attributes);
        if (lookup.isEmpty()) {
            entry.action = ImportAction::Fail;
            continue;
        }
        lookups.insert(lookup, i);
        for (auto it = meta.attributes.cbegin(); it != meta.attributes.cend(); ++it)
            index[{ it.key(), it.value() }].append(i);
    }

    // Search each distinct lookup against *all* attributes, including those
    // of already ambiguous entries. A subset match disqualifies both ends.
    for (auto it = lookups.cbegin(); it != lookups.cend(); ++it) {
        const auto& lookup = it.key();
        // Every lookup field occurs in its own entry. Start with the rarest
        // field to avoid scanning a whole archive of e.g. one CLI service.
        auto candidates = index.cend();
        for (auto field = lookup.cbegin(); field != lookup.cend(); ++field) {
            const auto found = index.constFind({ field.key(), field.value() });
            if (found == index.cend()) return false;
            if (candidates == index.cend() || found->size() < candidates->size()) candidates = found;
        }
        if (candidates == index.cend()) return false;
        for (const auto other : *candidates) {
            if (cancelled()) return false;
            if (other == it.value() || !matchesLookup(entries.at(other).metadata.attributes, lookup)) continue;
            entries[it.value()].action = ImportAction::Skip;
            entries[other].action = ImportAction::Skip;
        }
    }
    return true;
}

} // namespace vela::secrets
