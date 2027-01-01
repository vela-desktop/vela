// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-FileCopyrightText: 2026 Lowell137
// SPDX-License-Identifier: GPL-3.0-or-later

#include "themefile.h"

#include "themetokens.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QtLogging>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace vela::themes {

// The compositor's keys: the look of the blur behind Vela's acrylic surfaces
// (the taskbar, Start, quick settings...). Theme.qml has no token for them.
constexpr const char* blurKeys[] = { "blur-saturation", "blur-strength", "blur-tint" };

const LayerInfo& layerInfo(Layer layer)
{
    static const std::array<LayerInfo, LayerCount> info { {
        { "theme", "" },
        { "taskbar-style", "taskbar" },
        { "startmenu-style", "startmenu" },
        { "notifications-style", "notifications" },
    } };
    return info[layer];
}

Layer layerFor(const QString& surface)
{
    for (int i = 0; i < LayerCount; ++i) {
        if (surface == QLatin1String(layerInfo(Layer(i)).directory)) {
            return Layer(i);
        }
    }
    return LayerCount;
}

static QString subdirectory(Layer layer)
{
    const QString dir = QString::fromLatin1(layerInfo(layer).directory);
    return dir.isEmpty() ? QStringLiteral("vela/themes") : QStringLiteral("vela/themes/") + dir;
}

QString defaultTheme()
{
    return QStringLiteral("vela");
}

bool validName(const QString& name)
{
    static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_.-]{0,127}$"));
    return safe.match(name).hasMatch();
}

bool isBlurKey(const QString& key)
{
    return std::any_of(
        std::begin(blurKeys), std::end(blurKeys), [&key](const char* k) { return key == QLatin1String(k); });
}

QByteArray blurLook(const QByteArray& scope, const QVariantMap& theme, bool glass)
{
    QByteArray line("blur-look " + scope);
    for (const char* key : blurKeys) {
        const QVariant value = theme.value(QLatin1String(key));
        line += ' ' + QByteArray::number(value.typeId() == QMetaType::Double ? value.toDouble() : -1.0);
    }
    return line + (glass ? " 1" : " 0");
}

const Token* token(const QString& name)
{
    for (const Token& t : tokens) {
        if (name == QLatin1String(t.name)) {
            return &t;
        }
    }
    return nullptr;
}

const QMap<QString, QStringList>& variants()
{
    static const QMap<QString, QStringList> list {
        { QStringLiteral("taskbar-variant"),
            { QStringLiteral("default"), QStringLiteral("floating"), QStringLiteral("floating-split"),
                QStringLiteral("dock") } },
        { QStringLiteral("quicksettings-variant"),
            { QStringLiteral("default"), QStringLiteral("glass"), QStringLiteral("classic"),
                QStringLiteral("expressive") } },
        // Vela Expressive's Start menu and notification center (Styles.qml).
        { QStringLiteral("startmenu-variant"), { QStringLiteral("default"), QStringLiteral("expressive") } },
        { QStringLiteral("notifications-variant"), { QStringLiteral("default"), QStringLiteral("expressive") } },
        { QStringLiteral("controls-variant"), { QStringLiteral("default"), QStringLiteral("expressive") } },
        // Where the tonal palette starts (accentsource.h).
        { QStringLiteral("color-source"), { QStringLiteral("accent"), QStringLiteral("wallpaper") } },
        // How Vela's QML moves: the shared curve, or M3 Expressive's spatial
        // ones (Theme.qml); windows keep the compositor's either way.
        { QStringLiteral("motion-variant"), { QStringLiteral("default"), QStringLiteral("expressive") } },
    };
    return list;
}

bool belongsTo(const QString& key, Layer layer)
{
    switch (layer) {
    case Theme: return true;
    case Taskbar: return isBlurKey(key) || key == QLatin1String("taskbar") || key.startsWith(QLatin1String("taskbar-"));
    case StartMenu: return isBlurKey(key) || key.startsWith(QLatin1String("startmenu-"));
    case Notifications:
        return isBlurKey(key) || key.startsWith(QLatin1String("notifications-"))
            || key.startsWith(QLatin1String("quicksettings-"));
    case LayerCount: break;
    }
    return false;
}

Choice configured(const QString& velaConf)
{
    Choice choice;
    QFile file(velaConf);
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!file.atEnd()) {
            const QString line = QString::fromUtf8(file.readLine()).trimmed();
            for (int i = 0; i < LayerCount; ++i) {
                const QString prefix = QLatin1String(layerInfo(Layer(i)).key) + u'=';
                if (line.startsWith(prefix)) {
                    choice[i] = line.mid(prefix.size()).trimmed();
                }
            }
        }
    }
    if (choice[Theme].isEmpty()) {
        choice[Theme] = defaultTheme();
    }
    return choice;
}

QString configuredName(const QString& velaConf)
{
    return configured(velaConf)[Theme];
}

// The files a name can be, the user's first; none when the name is not valid.
static QStringList candidates(const QString& name, Layer layer)
{
    if (!validName(name) || layer >= LayerCount) {
        return {};
    }
    const QString relative = subdirectory(layer) + u'/' + name + QStringLiteral(".conf");
    return QStandardPaths::locateAll(QStandardPaths::GenericConfigLocation, relative)
        + QStandardPaths::locateAll(QStandardPaths::GenericDataLocation, relative);
}

QString userDirectory(Layer layer)
{
    return QDir::cleanPath(
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + u'/' + subdirectory(layer));
}

QStringList directories(Layer layer)
{
    const QString sub = subdirectory(layer);
    QStringList roots { QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + u'/' + sub };
    roots += QStandardPaths::locateAll(QStandardPaths::GenericConfigLocation, sub, QStandardPaths::LocateDirectory);
    roots += QStandardPaths::locateAll(QStandardPaths::GenericDataLocation, sub, QStandardPaths::LocateDirectory);
    QStringList existing;
    for (const QString& root : std::as_const(roots)) {
        const QString path = QDir::cleanPath(root);
        if (!existing.contains(path) && QFileInfo(path).isDir()) {
            existing.append(path);
        }
    }
    return existing;
}

QStringList watchedDirectories(Layer layer)
{
    QStringList dirs = directories(layer);
    QString user = userDirectory(layer);
    while (!QFileInfo(user).isDir() && user.contains(u'/')) {
        user = user.section(u'/', 0, -2);
        if (user.isEmpty()) {
            user = QStringLiteral("/");
        }
        if (QFileInfo(user).isDir()) {
            if (!dirs.contains(user)) {
                dirs.append(user);
            }
            break;
        }
    }
    return dirs;
}

bool validColor(const QString& value)
{
    static const QRegularExpression color(QStringLiteral("^#([0-9A-Fa-f]{6}|[0-9A-Fa-f]{8})$"));
    return color.match(value).hasMatch();
}

QString locate(const QString& name, Layer layer)
{
    const QStringList files = candidates(name, layer);
    return files.isEmpty() ? QString() : files.first();
}

QString kindName(Problem::Kind kind)
{
    switch (kind) {
    case Problem::NotKeyValue: return QStringLiteral("not-key-value");
    case Problem::UnknownToken: return QStringLiteral("unknown-token");
    case Problem::ExpectsColor: return QStringLiteral("expects-color");
    case Problem::ExpectsNumber: return QStringLiteral("expects-number");
    case Problem::UnknownVariant: return QStringLiteral("unknown-variant");
    case Problem::OtherSurface: return QStringLiteral("other-surface");
    case Problem::InvalidParent: return QStringLiteral("invalid-parent");
    case Problem::MissingParent: return QStringLiteral("missing-parent");
    case Problem::InheritanceCycle: return QStringLiteral("inheritance-cycle");
    case Problem::ChainTooLong: return QStringLiteral("chain-too-long");
    case Problem::UnsupportedSchema: return QStringLiteral("unsupported-schema");
    case Problem::TooLarge: return QStringLiteral("too-large");
    }
    return {};
}

QString describe(const Problem& p)
{
    QString what;
    switch (p.kind) {
    case Problem::NotKeyValue: what = QStringLiteral("not a key=value line, skipped"); break;
    case Problem::UnknownToken: what = QStringLiteral("%1 is not a theme token, skipped").arg(p.key); break;
    case Problem::ExpectsColor:
        what = QStringLiteral("%1 is a color, #RRGGBB or #AARRGGBB, not \"%2\": skipped").arg(p.key, p.value);
        break;
    case Problem::ExpectsNumber:
        what = QStringLiteral("%1 is a number, not \"%2\": skipped").arg(p.key, p.value);
        break;
    case Problem::UnknownVariant:
        what = QStringLiteral("%1=%2 is not one of Vela's layouts (%3): skipped")
                   .arg(p.key, p.value, variants().value(p.key.section(u'.', -1)).join(QStringLiteral(", ")));
        break;
    case Problem::OtherSurface:
        what = QStringLiteral("%1 is another surface's, not this style's: skipped").arg(p.key);
        break;
    case Problem::InvalidParent:
        what = QStringLiteral("inherits=%1 is not a theme name: inherits nothing").arg(p.value);
        break;
    case Problem::MissingParent:
        what = QStringLiteral("inherits=%1, which is not installed: inherits nothing").arg(p.value);
        break;
    case Problem::InheritanceCycle:
        what = QStringLiteral("inherits=%1, which inherits back from this theme: the chain stops here").arg(p.value);
        break;
    case Problem::ChainTooLong:
        what = QStringLiteral("inherits=%1 makes a chain of more than %2 themes: it stops here")
                   .arg(p.value)
                   .arg(maxChain);
        break;
    case Problem::UnsupportedSchema:
        what = QStringLiteral("schema-version=%1, and this Vela reads %2: the file is not used")
                   .arg(p.value)
                   .arg(schemaVersion);
        break;
    case Problem::TooLarge:
        what = QStringLiteral("larger than %1 KiB: the file is not used").arg(maxFileSize / 1024);
        break;
    }
    return p.line > 0 ? QStringLiteral("theme %1:%2: %3").arg(p.file).arg(p.line).arg(what)
                      : QStringLiteral("theme %1: %2").arg(p.file, what);
}

QVariantMap toVariant(const Problem& p)
{
    return { { QStringLiteral("kind"), kindName(p.kind) }, { QStringLiteral("file"), p.file },
        { QStringLiteral("line"), p.line }, { QStringLiteral("key"), p.key }, { QStringLiteral("value"), p.value } };
}

File read(QIODevice& in, const QString& origin, Layer layer)
{
    File file;
    const auto problem = [&file, &origin](
                             Problem::Kind kind, int line, const QString& key = {}, const QString& value = {}) {
        file.problems.append({ kind, origin, line, key, value });
        qWarning("%s", qPrintable(describe(file.problems.last())));
    };
    int number = 0;
    while (!in.atEnd()) {
        ++number;
        const QString line = QString::fromUtf8(in.readLine()).trimmed();
        if (line.isEmpty() || line.startsWith(u'#')) {
            continue;
        }
        const qsizetype equals = line.indexOf(u'=');
        const QString key = equals > 0 ? line.left(equals).trimmed() : QString();
        const QString value = equals > 0 ? line.mid(equals + 1).trimmed() : QString();
        if (key.isEmpty() || value.isEmpty()) {
            problem(Problem::NotKeyValue, number);
            continue;
        }
        if (key == QLatin1String("inherits")) {
            file.parent = value;
            file.parentLine = number;
            continue;
        }
        if (key == QLatin1String("schema-version")) {
            file.schema = value;
            file.schemaLine = number;
            continue;
        }
        const bool moded = key.startsWith(QLatin1String("dark.")) || key.startsWith(QLatin1String("light."));
        const QString name = moded ? key.section(u'.', 1) : key;
        const Token* t = token(name);
        const bool blur = !moded && isBlurKey(key);
        if (!t && !blur) {
            problem(Problem::UnknownToken, number, key, value);
            continue;
        }
        if (!belongsTo(name, layer)) {
            problem(Problem::OtherSurface, number, key, value);
            continue;
        }
        bool isNumber = false;
        const double d = value.toDouble(&isNumber);
        if (blur || t->kind == TokenKind::Number) {
            if (isNumber && std::isfinite(d)) {
                file.tokens.insert(key, d);
            } else {
                problem(Problem::ExpectsNumber, number, key, value);
            }
        } else if (t->kind == TokenKind::Color) {
            if (validColor(value)) {
                file.tokens.insert(key, QColor::fromString(value));
            } else {
                problem(Problem::ExpectsColor, number, key, value);
            }
        } else if (variants().value(name).contains(value)) {
            file.tokens.insert(key, value);
        } else {
            problem(Problem::UnknownVariant, number, key, value);
        }
    }
    return file;
}

bool Resolved::complete() const
{
    if (!unreadable.isEmpty()) {
        return false;
    }
    for (const Problem& problem : problems) {
        switch (problem.kind) {
        case Problem::InvalidParent:
        case Problem::MissingParent:
        case Problem::InheritanceCycle:
        case Problem::ChainTooLong:
        case Problem::UnsupportedSchema:
        case Problem::TooLarge: return false;
        default: break; // an invalid key only loses that key
        }
    }
    return true;
}

Resolved resolve(const QString& name, Layer layer)
{
    Resolved resolved;
    QList<QVariantMap> chain; // the file first, then its parents
    QString path = locate(name, layer);
    while (!path.isEmpty()) {
        const QString current = path;
        if (QFileInfo(path).size() > maxFileSize) {
            resolved.problems.append({ Problem::TooLarge, current, 0, {}, {} });
            qWarning("%s", qPrintable(describe(resolved.problems.last())));
            break;
        }
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly | QIODevice::Text)) {
            resolved.unreadable = current;
            break;
        }
        File file = read(in, current, layer);
        if (in.error() != QFileDevice::NoError) {
            resolved.unreadable = current;
            break;
        }
        resolved.problems += file.problems;
        const auto problem = [&resolved, &current](Problem::Kind kind, int line, const QString& value) {
            resolved.problems.append({ kind, current, line, {}, value });
            qWarning("%s", qPrintable(describe(resolved.problems.last())));
        };
        if (!file.schema.isEmpty() && file.schema != QString::number(schemaVersion)) {
            problem(Problem::UnsupportedSchema, file.schemaLine, file.schema);
            break;
        }
        resolved.files.append(current);
        chain.append(file.tokens);
        path.clear();
        if (file.parent.isEmpty()) {
            break;
        }
        // The first file of that name not already in the chain: a theme of
        // the user's can start from the installed one of the same name.
        const QStringList parents = candidates(file.parent, layer);
        for (const QString& candidate : parents) {
            if (!resolved.files.contains(candidate)) {
                path = candidate;
                break;
            }
        }
        if (!validName(file.parent)) {
            problem(Problem::InvalidParent, file.parentLine, file.parent);
        } else if (parents.isEmpty()) {
            problem(Problem::MissingParent, file.parentLine, file.parent);
        } else if (path.isEmpty()) {
            problem(Problem::InheritanceCycle, file.parentLine, file.parent);
        } else if (resolved.files.size() >= maxChain) {
            problem(Problem::ChainTooLong, file.parentLine, file.parent);
            path.clear();
        }
    }
    for (auto it = chain.crbegin(); it != chain.crend(); ++it) {
        resolved.tokens.insert(*it);
    }
    return resolved;
}

TaskbarLayout taskbarLayout(const QVariantMap& tokens, bool light)
{
    // Styles.qml's size(): the number rounded as JavaScript's Math.round()
    // does, clamped; the fallback without one.
    // Clamped before it becomes an int: a huge number would not fit in one.
    const auto size = [&tokens, light](const char* key, double fallback, int low, int high) {
        bool ok = false;
        const double number = themed(tokens, QLatin1String(key), light).toDouble(&ok);
        const double value = ok && std::isfinite(number) ? number : fallback;
        return int(std::clamp(std::floor(value + 0.5), double(low), double(high)));
    };
    TaskbarLayout layout;
    if (const QVariant variant = themed(tokens, QStringLiteral("taskbar-variant"), light);
        variant.typeId() == QMetaType::QString && !variant.toString().isEmpty()) {
        layout.variant = variant.toString();
    }
    // A variant other than the default floats and fits unless the keys say no.
    const bool styled = layout.variant != QLatin1String("default");
    layout.margin = size("taskbar-margin", styled ? 10 : 0, 0, 24);
    layout.radius = size("taskbar-radius", styled ? 18 : 0, 0, 48);
    layout.floating = layout.margin > 0 || layout.radius > 0;
    // Styles.qml's flag(): any number but 0.
    bool ok = false;
    const double fit = themed(tokens, QStringLiteral("taskbar-fit"), light).toDouble(&ok);
    layout.fit = layout.floating && (ok ? fit != 0 : styled);
    layout.edge = layout.fit ? size("taskbar-edge", layout.variant == QLatin1String("dock") ? 1 : 0, 0, 2) : 0;
    return layout;
}

bool setsTaskbarLayout(const QVariantMap& tokens, bool light)
{
    static const QStringList keys { QStringLiteral("taskbar-variant"), QStringLiteral("taskbar-margin"),
        QStringLiteral("taskbar-radius"), QStringLiteral("taskbar-fit"), QStringLiteral("taskbar-edge") };
    const QString mode = light ? QStringLiteral("light") : QStringLiteral("dark");
    return std::any_of(tokens.keyBegin(), tokens.keyEnd(), [&mode](const QString& key) {
        const QString prefix = key.section(u'.', 0, -2);
        return (prefix.isEmpty() || prefix == mode) && keys.contains(key.section(u'.', -1));
    });
}

Loaded load(const Choice& choice)
{
    Loaded loaded;
    for (int i = 0; i < LayerCount; ++i) {
        if (!choice[i].isEmpty()) {
            loaded.layers[i] = resolve(choice[i], Layer(i));
        }
    }
    return loaded;
}

Loaded loadConfigured(const QString& velaConf)
{
    return load(configured(velaConf));
}

bool Loaded::complete(const Choice& choice) const
{
    for (int i = 0; i < LayerCount; ++i) {
        if (!layers[i].complete()
            || (layers[i].files.isEmpty() && !choice[i].isEmpty() && (i != Theme || choice[i] != defaultTheme()))) {
            return false;
        }
    }
    return true;
}

QStringList Loaded::watchedFiles() const
{
    QStringList paths = files();
    for (const Resolved& layer : layers) {
        if (!layer.unreadable.isEmpty()) {
            paths.append(layer.unreadable);
        }
        for (const Problem& problem : layer.problems) {
            if (problem.kind == Problem::UnsupportedSchema || problem.kind == Problem::TooLarge) {
                paths.append(problem.file);
            }
        }
    }
    return paths;
}

bool Loaded::styled(Layer layer) const
{
    if (layer == Theme || layer >= LayerCount) {
        return false;
    }
    if (!layers[layer].files.isEmpty()) {
        return true;
    }
    const QStringList keys = layers[Theme].tokens.keys();
    return std::any_of(keys.begin(), keys.end(), [layer](const QString& key) {
        const QString name = key.startsWith(QLatin1String("dark.")) || key.startsWith(QLatin1String("light."))
            ? key.section(u'.', 1)
            : key;
        return name != QLatin1String("taskbar") && !isBlurKey(name) && belongsTo(name, layer);
    });
}

} // namespace vela::themes
