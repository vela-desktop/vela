// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "importmetadata.h"

#include <QTest>

using namespace Qt::StringLiterals;
using namespace vela::secrets;

class ImportMetadataTest : public QObject {
    Q_OBJECT

    static Attributes source(const QString& folder, const QString& key, const QString& type = u"password"_s)
    {
        return { { u"server"_s, folder }, { u"user"_s, key }, { u"type"_s, type },
            { u"xdg:content-type"_s, u"application/octet-stream"_s } };
    }

    static ImportEntry entry(const Attributes& attrs, const QString& label = u"Fixture"_s)
    {
        return { { label, attrs, {} } };
    }

    static bool neverCancelled() { return false; }

private slots:
    void sourceCollisions()
    {
        const Attributes cli { { u"service"_s, u"fixture"_s }, { u"username"_s, u""_s } };
        const Attributes browser { { u"xdg:schema"_s, u"chrome_libsecret_os_crypt_password_v2"_s },
            { u"application"_s, u"chromium"_s } };
        for (const auto& attrs : { cli, browser }) {
            auto a = attrs;
            auto b = attrs;
            a.insert(u"profile"_s, u"A"_s);
            b.insert(u"profile"_s, u"B"_s);
            auto distinct = attrs;
            if (attrs == cli)
                distinct.insert(u"username"_s, u"other"_s);
            else
                distinct.insert(u"application"_s, u"brave"_s);

            for (const bool reverse : { false, true }) {
                QList<ImportEntry> entries { entry(a), entry(distinct), entry(b) };
                if (reverse) entries.swapItemsAt(0, 2);
                QVERIFY(prepareImport(entries, nullptr, neverCancelled));
                QCOMPARE(entries.at(0).action, ImportAction::Skip);
                QCOMPARE(entries.at(1).action, ImportAction::Copy);
                QCOMPARE(entries.at(1).metadata.attributes, distinct);
                QCOMPARE(entries.at(2).action, ImportAction::Skip);
            }
        }
    }

    void subsetCollisions()
    {
        // A broad lookup shadows both specific items, even if they would
        // never match each other. Missing fields are distinct from empty ones.
        const Attributes broad { { u"service"_s, u"fixture"_s }, { u"username"_s, u""_s } };
        Attributes specific = broad;
        specific.insert(u"xdg:schema"_s, u"org.example.Other"_s);
        auto other = specific;
        other.insert(u"profile"_s, u"other"_s);
        specific.insert(u"profile"_s, u"first"_s);
        auto missing = specific;
        missing.remove(u"username"_s);
        missing.insert(u"profile"_s, u"third"_s);
        const Attributes note { { u"xdg:schema"_s, u"org.example.Other"_s } };
        QList<ImportEntry> entries { entry(specific), entry(broad), entry(other), entry(missing), entry(note) };
        QVERIFY(prepareImport(entries, nullptr, neverCancelled));
        QCOMPARE(entries.at(0).action, ImportAction::Skip);
        QCOMPARE(entries.at(1).action, ImportAction::Skip);
        QCOMPARE(entries.at(2).action, ImportAction::Skip);
        QCOMPARE(entries.at(3).action, ImportAction::Copy);
        QCOMPARE(entries.at(4).action, ImportAction::Fail);
    }

    void sharedWalletLocation()
    {
        const auto label = u"A/B/C"_s;
        const auto first = entry(source(u"A"_s, u"B/C"_s), label);
        const auto second = entry(source(u"A/B"_s, u"C"_s), label);
        const auto distinct = entry(source(u"A"_s, u"B/D"_s), u"A/B/D"_s);
        const QJsonObject fields { { u"account"_s, u"restored"_s } };
        const QJsonObject params { { u"attributes"_s, fields } };
        const QJsonObject sidecar { { label, params }, { distinct.metadata.label, params } };

        for (const bool reverse : { false, true }) {
            QList<ImportEntry> entries { first, second, distinct };
            if (reverse) entries.swapItemsAt(0, 1);
            QVERIFY(prepareImport(entries, &sidecar, neverCancelled));
            for (int i = 0; i < 2; ++i) {
                QCOMPARE(entries.at(i).action, ImportAction::Skip);
                QVERIFY(!entries.at(i).metadata.attributes.contains(u"account"_s));
            }
            QCOMPARE(entries.at(2).action, ImportAction::Copy);
            QCOMPARE(entries.at(2).metadata.attributes.value(u"account"_s), u"restored"_s);
        }
        // Without a shared sidecar mapping the two native locations have
        // distinct attributes. A unique slash in a key is legal either way.
        const QJsonObject unrelated { { distinct.metadata.label, params } };
        QList<ImportEntry> native { first, second };
        QVERIFY(prepareImport(native, &unrelated, neverCancelled));
        QCOMPARE(native.at(0).action, ImportAction::Copy);
        QCOMPARE(native.at(1).action, ImportAction::Copy);
        QVERIFY(native.at(0).metadata.attributes != native.at(1).metadata.attributes);

        QList<ImportEntry> mapped { first, distinct };
        QVERIFY(prepareImport(mapped, &sidecar, neverCancelled));
        QCOMPARE(mapped.at(0).action, ImportAction::Skip);
        QCOMPARE(mapped.at(1).action, ImportAction::Skip);
    }

    void cancelledImport()
    {
        const Attributes attrs { { u"account"_s, u"test"_s } };
        QList<ImportEntry> entries { entry(attrs), entry(attrs) };
        int checks = 0;
        QVERIFY(!prepareImport(entries, nullptr, [&] { return ++checks > entries.size(); }));
    }

    void nativeBrowsers()
    {
        for (const auto& name : { u"Chrome"_s, u"Chromium"_s, u"Brave"_s }) {
            const QString folder = name + u" Keys"_s;
            const QString key = name + u" Safe Storage"_s;
            const QString label = folder + u'/' + key;
            const auto input = source(folder, key);
            const QJsonObject native { { u"server"_s, folder }, { u"user"_s, key }, { u"type"_s, u"plaintext"_s } };
            const QJsonObject populated { { label, QJsonObject { { u"attributes"_s, native } } } };
            auto keychain = native;
            keychain.insert(u"xdg:schema"_s, u"org.qt.keychain"_s);
            const QJsonObject recent { { label,
                QJsonObject { { u"attributes"_s, keychain }, { u"$fdo_mime_type"_s, u"text/plain"_s } } } };
            for (const auto& index : { QJsonObject {}, populated, recent }) {
                const auto item = kwalletMetadata(label, input, index);
                QVERIFY(item);
                QCOMPARE(item->label, key);
                QCOMPARE(item->contentType, u"text/plain"_s);
                QVERIFY(!item->decodeBase64);
                const Attributes query { { u"application"_s, name.toLower() } };
                Attributes stored = query;
                stored.insert(u"xdg:schema"_s, u"chrome_libsecret_os_crypt_password_v2"_s);
                QCOMPARE(item->attributes, stored);
                QCOMPARE(lookupAttributes(stored), query);
            }
        }
    }

    void schemaAloneIsNotAnIdentity()
    {
        Attributes note { { u"xdg:schema"_s, u"org.freedesktop.Secret.Generic"_s },
            { u"xdg:content-type"_s, u"text/plain"_s } };
        QVERIFY(lookupAttributes(note).isEmpty());
        note.insert(u"service"_s, u"gh:example.invalid"_s);
        note.insert(u"username"_s, u"test"_s);
        QCOMPARE(lookupAttributes(note).size(), 2);
    }

    void unrelatedEntries()
    {
        for (const auto& input : { source(u"chrome Keys"_s, u"Chrome Safe Storage"_s),
                 source(u"Chrome Keys"_s, u"Chromium Safe Storage"_s), source(u"Other Keys"_s, u"Other Safe Storage"_s),
                 source(u"Chrome Keys"_s, u"Chrome Safe Storage"_s, u"map"_s) }) {
            const QString label = input.value(u"server"_s) + u'/' + input.value(u"user"_s);
            const auto item = kwalletMetadata(label, input, {});
            QVERIFY(item);
            QVERIFY(!item->attributes.contains(u"application"_s));
            QCOMPARE(item->label, label);
        }
        const auto input = source(u"Chrome Keys"_s, u"Chrome Safe Storage"_s);
        const QString label = u"Chrome Keys/Chrome Safe Storage"_s;
        const Attributes custom { { u"account"_s, u"test"_s }, { u"type"_s, u"base64"_s } };
        const QJsonObject fields { { u"account"_s, u"test"_s }, { u"type"_s, u"base64"_s } };
        const QJsonObject params { { u"attributes"_s, fields } };
        const auto item = kwalletMetadata(label, input, { { label, params } });
        QVERIFY(item);
        QCOMPARE(item->attributes, custom);
        QVERIFY(!item->decodeBase64);
    }

    void cliMetadata()
    {
        const QString label = u"Secret Service/Fixture"_s;
        const auto input = source(u"Secret Service"_s, u"Fixture"_s, u"base64"_s);
        const QJsonObject fields { { u"username"_s, u""_s }, { u"service"_s, u"fixture"_s }, { u"type"_s, u"note"_s } };
        const QJsonObject params { { u"attributes"_s, fields }, { u"$fdo_mime_type"_s, u"application/test"_s } };
        const auto item = kwalletMetadata(label, input, { { label, params } });
        QVERIFY(item);
        QCOMPARE(item->label, u"Fixture"_s);
        QVERIFY(item->decodeBase64);
        QCOMPARE(item->contentType, u"application/test"_s);
        const Attributes query { { u"service"_s, u"fixture"_s }, { u"username"_s, u""_s } };
        Attributes expected = query;
        expected.insert(u"type"_s, u"note"_s);
        QCOMPARE(item->attributes, expected);
        QCOMPARE(lookupAttributes(expected), query);
        expected.insert(u"xdg:schema"_s, u"org.freedesktop.Secret.Generic"_s);
        expected.insert(u"xdg:content-type"_s, u"application/octet-stream"_s);
        QCOMPARE(lookupAttributes(expected), query);
    }

    void customSchema()
    {
        const auto input = source(u"Fixture"_s, u"with/slash"_s);
        const QString label = u"Fixture/with/slash"_s;
        const QJsonObject fields { { u"application"_s, u"chrome"_s }, { u"xdg:schema"_s, u"org.example.Other"_s },
            { u"service"_s, u"storage"_s }, { u"username"_s, u"user"_s } };
        const QJsonObject params { { u"attributes"_s, fields } };
        const auto item = kwalletMetadata(label, input, { { label, params } });
        QVERIFY(item);
        QCOMPARE(item->label, label);
        QCOMPARE(item->attributes.size(), 4);
        auto withMime = item->attributes;
        withMime.insert(u"xdg:content-type"_s, u"text/plain"_s);
        QCOMPARE(lookupAttributes(withMime), item->attributes);
        QVERIFY(!kwalletMetadata(label, source(u"Fixture/with"_s, u"slash"_s), { { label, params } }));
    }

    void emptyMetadata()
    {
        const QString label = u"Example/file"_s;
        const auto input = source(u"Example"_s, u"file"_s, u"base64"_s);
        const QJsonObject empty { { u"attributes"_s, QJsonObject {} } };
        for (const auto& params : { QJsonObject {}, empty }) {
            const auto item = kwalletMetadata(label, input, { { label, params } });
            QVERIFY(item);
            QVERIFY(item->decodeBase64);
            QCOMPARE(item->contentType, u"application/octet-stream"_s);
            const Attributes native { { u"server"_s, u"Example"_s }, { u"user"_s, u"file"_s },
                { u"type"_s, u"binary"_s } };
            QCOMPARE(item->attributes, native);
        }
    }

    void malformedMetadata()
    {
        const QString label = u"Example/entry"_s;
        const auto input = source(u"Example"_s, u"entry"_s);
        QVERIFY(!kwalletMetadata(u"Example/other"_s, input, {}));
        QVERIFY(!kwalletMetadata(label, source(u"Example"_s, u"entry"_s, u"unknown"_s), {}));
        QVERIFY(!kwalletMetadata(label, input, { { label, false } }));
        const QJsonObject mixed { { u"valid"_s, u"string"_s }, { u"invalid"_s, 42 } };
        const QJsonObject nul { { u"invalid"_s, u"embedded\0null"_s } };
        for (const auto& params :
            { QJsonObject { { u"$fdo_mime_type"_s, false } }, QJsonObject { { u"attributes"_s, 1 } },
                QJsonObject { { u"attributes"_s, mixed } }, QJsonObject { { u"attributes"_s, nul } } })
            QVERIFY(!kwalletMetadata(label, input, { { label, params } }));
    }
};

QTEST_APPLESS_MAIN(ImportMetadataTest)
#include "importmetadata_test.moc"
