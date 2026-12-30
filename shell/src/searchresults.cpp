// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "searchresults.h"

#include "appmodel.h"
#include "appsearch.h"
#include "calculator.h"
#include "listdiff.h"
#include "settingscatalog.h"

#include <algorithm>
#include <limits>

namespace {

QString groupName(SearchResults::Group group)
{
    switch (group) {
    case SearchResults::Group::Calculator: return QStringLiteral("calculator");
    case SearchResults::Group::Apps: return QStringLiteral("app");
    case SearchResults::Group::Windows: return QStringLiteral("window");
    case SearchResults::Group::Settings: return QStringLiteral("setting");
    case SearchResults::Group::Session: return QStringLiteral("session");
    }
    return {};
}

int bestTier(const QList<SearchResults::Row>& rows)
{
    int best = std::numeric_limits<int>::max();
    for (const SearchResults::Row& row : rows) {
        best = std::min(best, row.tier);
    }
    return best;
}

} // namespace

SearchResults::SearchResults(AppModel* apps, QObject* parent)
    : QAbstractListModel(parent)
    , m_apps(apps)
{
    // The catalogue changing (an app installed while Start is open) or the
    // usage reordering the apps: the apps' rows follow. Not while the query
    // is being set, which rebuilds once at the end.
    const auto follow = [this] {
        if (!m_settingQuery) {
            rebuild();
        }
    };
    connect(m_apps, &QAbstractItemModel::modelReset, this, follow);
    connect(m_apps, &QAbstractItemModel::rowsInserted, this, follow);
    connect(m_apps, &QAbstractItemModel::rowsRemoved, this, follow);
    connect(m_apps, &QAbstractItemModel::rowsMoved, this, follow);
    connect(m_apps, &QAbstractItemModel::dataChanged, this, follow);
}

int SearchResults::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : count();
}

QVariant SearchResults::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) {
        return {};
    }
    const Row& row = m_rows.at(index.row());
    switch (role) {
    case KindRole:
    case GroupRole: return groupName(row.group);
    case ResultIdRole: return row.id;
    case TitleRole:
    case Qt::DisplayRole: return row.title;
    case SubtitleRole: return row.subtitle;
    case IconRole: return row.icon;
    default: return {};
    }
}

QHash<int, QByteArray> SearchResults::roleNames() const
{
    return {
        { KindRole, "kind" },
        { GroupRole, "group" },
        { ResultIdRole, "resultId" },
        { TitleRole, "title" },
        { SubtitleRole, "subtitle" },
        { IconRole, "iconName" },
    };
}

void SearchResults::setQuery(const QString& query)
{
    if (query == m_query) {
        return;
    }
    m_query = query;
    m_settingQuery = true;
    m_apps->setQuery(query);
    m_settingQuery = false;
    rebuild();
    emit queryChanged();
}

QVariantMap SearchResults::actionAt(int row) const
{
    if (row < 0 || row >= m_rows.size()) return {};
    const Row& r = m_rows.at(row);
    return { { QStringLiteral("kind"), groupName(r.group) }, { QStringLiteral("id"), r.id } };
}

void SearchResults::setSessionActions(const QVariantList& actions)
{
    if (m_sessionActions == actions) return;
    m_sessionActions = actions;
    rebuild();
    emit sessionActionsChanged();
}

bool SearchResults::activate(int row)
{
    if (row < 0 || row >= m_rows.size()) {
        return false;
    }
    // A copy: launching records the use, which can reorder m_rows before
    // the launch is done with the row.
    const Row r = m_rows.at(row);
    switch (r.group) {
    case Group::Apps: return m_apps->launchId(r.id);
    case Group::Settings: return m_openSettings && m_openSettings(r.target);
    case Group::Windows: return m_activateWindow && m_activateWindow(r.target);
    case Group::Calculator: return m_copy && m_copy(r.target);
    default: return false;
    }
}

bool SearchResults::copyExpression(int row)
{
    if (row < 0 || row >= m_rows.size() || m_rows.at(row).group != Group::Calculator || !m_copy) {
        return false;
    }
    return m_copy(m_rows.at(row).id);
}

void SearchResults::setClipboard(std::function<bool(const QString&)> copy)
{
    m_copy = std::move(copy);
}

void SearchResults::setSettingsOpener(std::function<bool(const QString&)> open)
{
    m_openSettings = std::move(open);
    rebuild();
    emit sourcesChanged();
}

void SearchResults::setHasTouchscreen(bool available)
{
    if (m_hasTouchscreen != available) {
        m_hasTouchscreen = available;
        rebuild();
    }
}

void SearchResults::retranslate()
{
    m_settingsPrepared = false;
    m_settings.clear();
    rebuild();
}

void SearchResults::prepareSettings()
{
    if (m_settingsPrepared) {
        return;
    }
    m_settingsPrepared = true;
    int index = 0;
    for (const SettingsCatalog::Entry& entry : SettingsCatalog::entries()) {
        const SettingsCatalog::Page* page = SettingsCatalog::page(QLatin1StringView(entry.page));
        const int id = index++;
        if (!page || !page->searchable) {
            continue;
        }
        SettingsItem item;
        item.id = QString::number(id);
        item.page = QString::fromLatin1(entry.page);
        item.title = SettingsCatalog::translate(entry.text);
        // "Night light — System › Display": where it is, down to its page
        // unless the entry is the page itself.
        const QString pageTitle = SettingsCatalog::translate(page->title);
        const QString location = SettingsCatalog::location(item.page);
        if (item.title == pageTitle) {
            item.location = location;
        } else {
            item.location = location.isEmpty() ? pageTitle : location + QStringLiteral(" › ") + pageTitle;
        }
        item.icon = QString::fromLatin1(page->icon);
        item.needsTouchscreen = page->needsTouchscreen;
        item.fields = AppSearch::prepare(item.title, {}, SettingsCatalog::translate(entry.keywords), {}, {});
        m_settings.append(std::move(item));
    }
}

QList<SearchResults::Row> SearchResults::settingsRows(const AppSearch::Query& query)
{
    if (!m_openSettings || query.isEmpty()) {
        return {};
    }
    prepareSettings();
    // The title by its name's tiers and as a substring, the keywords by the
    // start of a word (§4.4); nothing approximate.
    QList<Row> rows;
    for (const SettingsItem& item : std::as_const(m_settings)) {
        if (item.needsTouchscreen && !m_hasTouchscreen) {
            continue;
        }
        const int tier = AppSearch::tier(item.fields, query);
        if (tier == AppSearch::NoMatch || tier == AppSearch::CommandPrefix || tier > AppSearch::TagPrefix) {
            continue;
        }
        rows.append({ Group::Settings, item.id, item.title, item.location, item.icon, tier, item.page });
    }
    // By tier, then in the catalogue's order.
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.tier < b.tier; });
    if (rows.size() > maxSettings) {
        rows.resize(maxSettings);
    }
    return rows;
}

QList<SearchResults::Row> SearchResults::ordered(const QList<QList<Row>>& groups)
{
    QList<Row> calculator;
    QList<Row> apps; // with the windows after them
    QList<Row> windows;
    QList<Row> settings;
    QList<Row> session;
    for (const QList<Row>& group : groups) {
        for (const Row& row : group) {
            switch (row.group) {
            case Group::Calculator: calculator.append(row); break;
            case Group::Apps: apps.append(row); break;
            case Group::Windows: windows.append(row); break;
            case Group::Settings: settings.append(row); break;
            case Group::Session: session.append(row); break;
            }
        }
    }
    // The apps' block is placed by its apps, by its windows if it has none.
    const int appsTier = apps.isEmpty() ? bestTier(windows) : bestTier(apps);
    apps += windows;
    QList<Row> out = calculator;
    if (bestTier(settings) < appsTier) {
        out += settings;
        out += apps;
    } else {
        out += apps;
        out += settings;
    }
    out += session;
    return out;
}

int SearchResults::keyOf(const Row& row)
{
    const QString name = groupName(row.group) + u'\x1f' + row.id;
    const auto it = m_keyIds.constFind(name);
    if (it != m_keyIds.cend()) {
        return *it;
    }
    const int key = int(m_keyIds.size());
    m_keyIds.insert(name, key);
    return key;
}

void SearchResults::setWindowSource(std::function<QList<Window>()> list, std::function<bool(const QString&)> activate)
{
    m_windows = std::move(list);
    m_activateWindow = std::move(activate);
    m_preparedWindows.clear();
    m_windowsDirty = true;
    rebuild();
}

void SearchResults::windowsChanged()
{
    m_windowsDirty = true;
    if (!m_query.trimmed().isEmpty()) {
        rebuild();
    }
}

QList<SearchResults::Row> SearchResults::windowRows(const AppSearch::Query& query, QStringList* matches)
{
    if (!m_windows || query.isEmpty()) {
        return {};
    }
    if (m_windowsDirty) {
        // The list again, and the text of the windows that changed folded:
        // a key only reads what is prepared here.
        m_windowList = m_windows();
        m_windowsDirty = false;
        QHash<QString, PreparedWindow> prepared;
        prepared.reserve(m_windowList.size());
        for (const Window& window : std::as_const(m_windowList)) {
            PreparedWindow p = m_preparedWindows.value(window.id);
            if (p.title != window.title || p.appName != window.appName || p.foldedTitle.isNull()) {
                p.title = window.title;
                p.appName = window.appName;
                p.app = AppSearch::prepare(window.appName, {}, {}, {}, {});
                p.foldedTitle = AppSearch::fold(window.title);
                p.titleWords = AppSearch::words(window.title);
            }
            prepared.insert(window.id, std::move(p));
        }
        m_preparedWindows = std::move(prepared); // closed windows forgotten
    }
    QList<AppSearch::Query> words; // each word alone, for the app's name
    words.reserve(query.words.size());
    for (const QString& word : query.words) {
        words.append(AppSearch::Query(word));
    }
    QList<Row> rows;
    for (const Window& window : std::as_const(m_windowList)) {
        const PreparedWindow& p = *m_preparedWindows.constFind(window.id);
        // Each word by the app's name (its tiers 1-4) or by the title (a
        // word of it starting so, or containing it from three letters),
        // and the weakest word decides.
        int weakest = AppSearch::NoMatch;
        for (const AppSearch::Query& alone : std::as_const(words)) {
            const QString& word = alone.text;
            int t = AppSearch::tier(p.app, alone);
            if (t > AppSearch::Initials) {
                t = AppSearch::NoMatch;
            }
            if (t == AppSearch::NoMatch) {
                const bool inTitle = std::any_of(p.titleWords.cbegin(), p.titleWords.cend(), [&word](const QString& w) {
                    return w.startsWith(word);
                }) || (word.size() >= 3 && p.foldedTitle.contains(word));
                t = inTitle ? AppSearch::Substring : AppSearch::NoMatch;
            }
            if (t == AppSearch::NoMatch) {
                weakest = AppSearch::NoMatch;
                break;
            }
            weakest = std::max(weakest, t);
        }
        if (weakest != AppSearch::NoMatch) {
            if (matches) matches->append(window.id);
            const QString title = window.title.isEmpty() ? window.appName : window.title;
            // The app's name, unless the title already says it.
            QString subtitle = window.appName == title ? QString() : window.appName;
            if (!window.desktop.isEmpty()) {
                subtitle = subtitle.isEmpty() ? window.desktop : subtitle + QStringLiteral(" — ") + window.desktop;
            }
            rows.append({ Group::Windows, window.id, title, subtitle, window.icon, weakest, window.id });
        }
    }
    // By tier, then in the order the windows opened.
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.tier < b.tier; });
    if (rows.size() > maxWindows) {
        rows.resize(maxWindows);
    }
    return rows;
}

void SearchResults::rebuild()
{
    QList<Row> appRows;
    QList<Row> settingRows;
    QList<Row> windowRowList;
    QList<Row> calculatorRows;
    QList<Row> sessionRows;
    QStringList matches;
    if (!m_query.trimmed().isEmpty()) {
        // The calculator first, when the query is a calculation (§4.6): its
        // expression is the row's id, so that a key that changes the
        // expression changes the row.
        if (const std::optional<Calculator::Answer> answer = Calculator::evaluate(m_query)) {
            calculatorRows.append(
                { Group::Calculator, answer->expression, answer->text, answer->expression + QStringLiteral(" ="),
                    QStringLiteral("accessories-calculator"), 0, answer->number });
        }
        const AppSearch::Query query(m_query);
        settingRows = settingsRows(query);
        windowRowList = windowRows(query, &matches);
        // Session actions are explicit name matches only. Never suggest
        // sleep, restart, etc. from a typo or a loose subsequence.
        for (const QVariant& action : std::as_const(m_sessionActions)) {
            const QVariantMap entry = action.toMap();
            const QString title = entry.value(QStringLiteral("title")).toString();
            const int tier = AppSearch::tier(AppSearch::prepare(title, {}, {}, {}, {}), query);
            if (tier >= AppSearch::ExactName && tier <= AppSearch::NameWordPrefix) {
                sessionRows.append({ Group::Session, entry.value(QStringLiteral("id")).toString(), title, {},
                    entry.value(QStringLiteral("icon")).toString(), tier, {} });
            }
        }
        const int count = m_apps->rowCount();
        appRows.reserve(count);
        for (int r = 0; r < count; ++r) {
            const QModelIndex index = m_apps->index(r);
            appRows.append({ Group::Apps, index.data(AppModel::IdRole).toString(),
                index.data(AppModel::NameRole).toString(), index.data(AppModel::SecondLineRole).toString(),
                index.data(AppModel::IconRole).toString(), m_apps->tierAt(r), QString() });
        }
    }
    if (m_matchingWindows != matches) {
        m_matchingWindows = matches;
        emit matchingWindowsChanged();
    }
    QList<Row> rows = ordered({ calculatorRows, appRows, windowRowList, settingRows, sessionRows });

    QList<int> keys;
    keys.reserve(rows.size());
    for (const Row& row : std::as_const(rows)) {
        keys.append(keyOf(row));
    }

    const int previousCount = count();
    constexpr int maxSteps = 32; // as AppModel: past it, a reset costs less
    QList<ListDiff::Step> steps;
    if (!ListDiff::plan(m_keys, keys, steps, maxSteps)) {
        beginResetModel();
        m_rows = std::move(rows);
        m_keys = std::move(keys);
        endResetModel();
    } else {
        for (const ListDiff::Step& step : std::as_const(steps)) {
            switch (step.kind) {
            case ListDiff::Step::Remove:
                beginRemoveRows({}, step.first, step.last);
                m_rows.remove(step.first, step.last - step.first + 1);
                m_keys.remove(step.first, step.last - step.first + 1);
                endRemoveRows();
                break;
            case ListDiff::Step::Insert:
                beginInsertRows({}, step.first, step.last);
                m_rows.insert(step.first, step.last - step.first + 1, Row {});
                m_keys.insert(step.first, step.last - step.first + 1, 0);
                std::copy(rows.cbegin() + step.first, rows.cbegin() + step.last + 1, m_rows.begin() + step.first);
                std::copy(keys.cbegin() + step.first, keys.cbegin() + step.last + 1, m_keys.begin() + step.first);
                endInsertRows();
                break;
            case ListDiff::Step::Move:
                beginMoveRows({}, step.first, step.first, {}, step.last);
                m_rows.move(step.first, step.last);
                m_keys.move(step.first, step.last);
                endMoveRows();
                break;
            }
        }
        Q_ASSERT(m_keys == keys);
        // Rows that stayed may have changed (an app renamed): their data now.
        for (int r = 0; r < rows.size(); ++r) {
            const Row& now = rows.at(r);
            Row& was = m_rows[r];
            if (was.title != now.title || was.subtitle != now.subtitle || was.icon != now.icon || was.tier != now.tier
                || was.target != now.target) {
                was = now;
                emit dataChanged(index(r), index(r));
            }
        }
    }
    if (m_rows.isEmpty()) {
        m_keyIds.clear(); // nothing shown: the numbers can start again
    }
    if (count() != previousCount) {
        emit countChanged();
    }
}

#include "moc_searchresults.cpp"
