// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "taskbarmodel.h"

#include "appmodel.h"
#include "config.h"
#include "launcherentry.h"
#include "workspaces.h"
#include "foreigntoplevels.h"
#include "windowiconname.h"
#include "shellcontroller.h"

#include <QSettings>

#include <algorithm>
#include <utility>

TaskbarModel::TaskbarModel(AppModel* apps, ForeignToplevelManager* windows, QObject* parent)
    : ListDiff::Model(parent)
    , m_apps(apps)
    , m_windows(windows)
{
    connect(m_windows, &ForeignToplevelManager::windowsChanged, this, &TaskbarModel::rebuild);
    connect(m_apps, &AppModel::catalogRevisionChanged, this, &TaskbarModel::rebuild);
    QSettings settings;
    if (settings.contains(QStringLiteral("taskbar/pinned"))) {
        m_pinsSaved = true;
        m_pinnedIds = settings.value(QStringLiteral("taskbar/pinned")).toStringList();
        rebuild();
    }
}

TaskbarModel::TaskbarModel(TaskbarModel* source, Config* config, Workspaces* workspaces, LauncherEntry* launcherEntry,
    const QString& output, QObject* parent)
    : ListDiff::Model(parent)
    , m_source(source)
    , m_config(config)
    , m_workspaces(workspaces)
    , m_launcherEntry(launcherEntry)
    , m_output(output)
    , m_apps(source->m_apps)
    , m_windows(source->m_windows)
{
    connect(source, &TaskbarModel::itemsChanged, this, &TaskbarModel::rebuild);
    connect(config, &Config::taskbarChanged, this, &TaskbarModel::rebuild);
    connect(workspaces, &Workspaces::changed, this, &TaskbarModel::rebuild);
    connect(launcherEntry, &LauncherEntry::changed, this, &TaskbarModel::updateBadges);
    rebuild();
}

void TaskbarModel::setPinnedIds(const QStringList& ids)
{
    if (ids == m_pinnedIds) {
        return;
    }
    QSettings settings;
    settings.setValue(QStringLiteral("taskbar/pinned"), ids);
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        return;
    }
    m_pinsSaved = true;
    m_pinnedIds = ids;
    emit pinnedIdsChanged();
    rebuild();
}

void TaskbarModel::pin(const QString& desktopId)
{
    if (!desktopId.isEmpty() && !m_pinnedIds.contains(desktopId)) {
        setPinnedIds(m_pinnedIds + QStringList { desktopId });
    }
}

void TaskbarModel::unpin(const QString& desktopId)
{
    QStringList ids = m_pinnedIds;
    if (ids.removeAll(desktopId) > 0) {
        setPinnedIds(ids);
    }
}

void TaskbarModel::move(int from, int to)
{
    if (from < 0 || from >= m_items.size() || to < 0 || to >= m_items.size() || from == to) {
        return;
    }
    if (m_source) {
        m_source->move(m_source->rowForKey(m_items[from].key), m_source->rowForKey(m_items[to].key));
        return;
    }
    const bool pinned = m_items[from].pinned;
    // Within its own group (pinned first, then the others).
    int first = 0;
    int last = int(m_items.size()) - 1;
    for (int i = 0; i < m_items.size(); ++i) {
        if (m_items[i].pinned != pinned) {
            if (pinned) {
                last = std::min(last, i - 1);
            } else {
                first = std::max(first, i + 1);
            }
        }
    }
    to = std::clamp(to, first, last);
    if (to == from) {
        return;
    }
    QStringList keys;
    for (const Item& item : std::as_const(m_items)) {
        if (item.pinned == pinned) {
            keys << (pinned ? item.desktopId : item.key);
        }
    }
    keys.move(from - first, to - first);
    if (pinned) {
        // Pinned apps not shown (apps not installed) stay too, at the end.
        QStringList ids = keys;
        for (const QString& id : std::as_const(m_pinnedIds)) {
            if (!ids.contains(id)) {
                ids << id;
            }
        }
        setPinnedIds(ids);
    } else {
        QStringList order = keys;
        for (const QString& key : std::as_const(m_unpinnedOrder)) {
            if (!order.contains(key)) {
                order << key;
            }
        }
        m_unpinnedOrder = order;
        rebuild();
    }
}

QList<TaskbarModel::Item> TaskbarModel::buildItems()
{
    QList<Item> items;
    QHash<QString, qsizetype> pins;
    QHash<QString, qsizetype> pinnedNames;
    // Keep the first installed version (package or Flatpak) by display
    // name. A dropped launcher always runs its own command.
    for (const QString& id : std::as_const(m_pinnedIds)) {
        const auto* app = m_apps->find(id);
        if (!app || app->name.isEmpty() || pins.contains(id)) {
            continue;
        }
        if (!AppModel::isImportedLauncher(id)) {
            if (pinnedNames.contains(app->name)) {
                continue;
            }
            pinnedNames.insert(app->name, items.size());
        }
        pins.insert(id, items.size());
        items.append({ id, id, app->name, app->icon, true, {} });
    }

    // Group in one pass. Keep the order chosen by the user, then append
    // previously unseen keys in the order their first window appeared.
    QHash<QString, Item> running;
    QStringList opened;
    for (ForeignToplevel* window : m_windows->windows()) {
        if (window->parentWindow) {
            continue;
        }
        const auto* app = m_apps->resolveApplication(window->appId);
        const QString key = app ? app->id : QStringLiteral("app:") + window->appId;
        qsizetype row = pins.value(key, -1);
        if (row < 0 && app && !AppModel::isImportedLauncher(key)) {
            row = pinnedNames.value(app->name, -1);
        }
        if (row >= 0) {
            items[row].windows.append(window);
            continue;
        }
        auto it = running.find(key);
        if (it == running.end()) {
            opened.append(key);
            it = running.insert(key,
                Item { key, app ? app->id : QString(), app ? app->name : window->title,
                    app ? app->icon : windowThemeName(window->appId), false, {} });
        }
        it->windows.append(window);
    }

    m_unpinnedOrder.removeIf([&](const QString& key) { return !running.contains(key); });
    for (const auto& key : std::as_const(m_unpinnedOrder)) {
        items.append(running.take(key));
    }
    for (const auto& key : std::as_const(opened)) {
        if (running.contains(key)) {
            m_unpinnedOrder.append(key);
            items.append(running.take(key));
        }
    }

    for (Item& item : items) {
        item.badgeGroup = LauncherEntry::badgeGroup(item.desktopId);
        item.hasWindows = !item.windows.isEmpty();
        item.captureWindowRoles();
    }
    return items;
}

QList<TaskbarModel::Item> TaskbarModel::filteredItems() const
{
    QList<Item> items = m_source->m_items;
    const bool displayFilter = m_config->taskbarAllScreens() && m_config->taskbarAppsOn() == QLatin1String("window");
    const bool desktopFilter = m_config->taskbarWindowsFrom() != QLatin1String("all");
    QHash<const ForeignToplevel*, ForeignToplevel*> attentionTargets;
    if (m_config->taskbarAttention()) {
        for (ForeignToplevel* window : m_windows->windows()) {
            if (!m_workspaces->needsAttention(window->identifier)) {
                continue;
            }
            const ForeignToplevel* owner = window;
            for (qsizetype hops = 0; owner->parentWindow && hops < m_windows->windows().size(); ++hops) {
                owner = owner->parentWindow;
            }
            attentionTargets.insert(owner, window);
        }
    }
    for (Item& item : items) {
        readBadge(item);
        item.attention = item.urgent && item.pinned && item.windows.isEmpty();
        const auto count = item.windows.size();
        item.windows.removeIf([&](const ForeignToplevel* window) {
            const QString output = m_workspaces->outputOf(window->identifier);
            if (displayFilter && !output.isEmpty() && output != m_output) {
                return true;
            }
            if (auto* target = attentionTargets.value(window)) {
                item.attention = true;
                item.attentionTarget = target;
                return false;
            }
            if (item.urgent) {
                item.attention = true;
                return false;
            }
            const int desktop = m_workspaces->workspaceOf(window->identifier);
            return desktopFilter && desktop >= 0 && desktop != m_workspaces->current();
        });
        if (count != item.windows.size()) {
            item.captureWindowRoles();
        }
    }
    items.removeIf([](const Item& item) { return !item.pinned && item.windows.isEmpty(); });
    return items;
}

int TaskbarModel::rowForKey(const QString& key) const
{
    for (int i = 0; i < m_items.size(); ++i) {
        if (m_items[i].key == key) {
            return i;
        }
    }
    return -1;
}

ForeignToplevel* TaskbarModel::attentionWindow(const Item& item) const
{
    if (item.attention && m_workspaces) {
        if (item.attentionTarget) {
            return item.attentionTarget;
        }
        if (m_launcherEntry->badge(item.desktopId).urgent && !item.windows.isEmpty()) {
            return *std::max_element(item.windows.cbegin(), item.windows.cend(),
                [](const ForeignToplevel* a, const ForeignToplevel* b) { return a->lastActivated < b->lastActivated; });
        }
    }
    return nullptr;
}

void TaskbarModel::Item::captureWindowRoles()
{
    windowActive = false;
    activeWindowId.clear();
    windowIds.clear();
    for (const auto* window : std::as_const(windows)) {
        if (!windowActive && window->activated) {
            windowActive = true;
            activeWindowId = window->identifier;
        }
        if (!window->identifier.isEmpty()) {
            windowIds.append(window->identifier);
        }
    }

    // Icons use activation order. Previews and cycling keep opening order.
    iconWindowIds = windowIds;
    if (windowIds.size() > 1) {
        auto recent = windows;
        std::stable_sort(recent.begin(), recent.end(),
            [](const auto* a, const auto* b) { return a->lastActivated > b->lastActivated; });
        iconWindowIds.clear();
        for (const auto* window : std::as_const(recent)) {
            if (!window->identifier.isEmpty()) {
                iconWindowIds.append(window->identifier);
            }
        }
    }
}

QList<int> TaskbarModel::Item::changedRoles(const Item& next) const
{
    QList<int> roles;
    if (name != next.name) roles << Qt::DisplayRole << NameRole;
    if (icon != next.icon) roles << IconRole;
    if (iconWindowIds != next.iconWindowIds) roles << IconWindowIdsRole;
    if (pinned != next.pinned) roles << PinnedRole;
    if (windows.size() != next.windows.size()) roles << WindowCountRole;
    if (windowActive != next.windowActive) roles << WindowActiveRole;
    if (desktopId != next.desktopId) roles << DesktopIdRole;
    if (windowIds != next.windowIds) roles << WindowIdsRole;
    if (attention != next.attention) roles << AttentionRole;
    if (activeWindowId != next.activeWindowId) roles << ActiveWindowIdRole;
    if (badgeCount != next.badgeCount) roles << BadgeCountRole;
    if (progress != next.progress) roles << ProgressRole;
    if (hasWindows != next.hasWindows) roles << HasWindowsRole;
    return roles;
}

void TaskbarModel::readBadge(Item& item) const
{
    const auto badge = m_launcherEntry->badge(item.desktopId);
    const auto count = m_config->taskbarBadges() ? badge.count : 0;
    item.badgeCount = count > 99 ? QStringLiteral("99+") : count > 0 ? QString::number(count) : QString();
    item.progress = m_config->taskbarProgress() ? badge.progress : -1;
    item.urgent = m_config->taskbarAttention() && badge.urgent;
}

void TaskbarModel::updateBadges(const QStringList& groups)
{
    // Urgency can bring in a window from another desktop, even an entire
    // missing button. Counts and progress never affect membership or layout.
    for (const Item& source : std::as_const(m_source->m_items)) {
        if (!groups.contains(source.badgeGroup)) {
            continue;
        }
        const int row = rowForKey(source.key);
        const bool wasUrgent = row >= 0 && m_items.at(row).urgent;
        Item next = row >= 0 ? m_items.at(row) : source;
        readBadge(next);
        if (next.urgent != wasUrgent) {
            rebuild();
            return;
        }
        if (row >= 0) {
            const auto roles = m_items.at(row).changedRoles(next);
            if (!roles.isEmpty()) {
                m_items[row] = std::move(next);
                emit dataChanged(index(row), index(row), roles);
            }
        }
    }
}

void TaskbarModel::rebuild()
{
    QList<Item> items = m_source ? filteredItems() : buildItems();
    const auto keys = [](const QList<Item>& rows) {
        QStringList result;
        result.reserve(rows.size());
        for (const auto& item : rows) {
            result.append(item.key);
        }
        return result;
    };
    const auto from = keys(m_items);
    const auto to = keys(items);
    QList<ListDiff::Step> steps;
    constexpr int maxSteps = 64;
    if (from != to && !ListDiff::plan(from, to, steps, maxSteps)) {
        beginResetModel();
        m_buttonRects.clear();
        m_items = std::move(items);
        endResetModel();
        m_membershipChanged = true;
    } else {
        for (const auto& step : std::as_const(steps)) {
            if (step.kind == ListDiff::Step::Remove) {
                for (int row = step.first; row <= step.last; ++row) {
                    m_buttonRects.remove(from.at(row));
                }
                m_membershipChanged = true;
            }
        }
        applySteps(m_items, steps, items);
        for (int row = 0; row < items.size(); ++row) {
            Item& old = m_items[row];
            const Item& next = items.at(row);
            m_membershipChanged |= old.windows != next.windows;
            const auto roles = old.changedRoles(next);
            old = next;
            if (!roles.isEmpty()) {
                emit dataChanged(index(row), index(row), roles);
            }
        }
    }
    if (m_membershipChanged) {
        scheduleButtonRects();
    }
    emit itemsChanged();
}

quint64 TaskbarModel::activationCount() const
{
    return ForeignToplevel::activationCount();
}

QStringList TaskbarModel::appIds(int row) const
{
    QStringList out;
    if (row < 0 || row >= m_items.size()) {
        return out;
    }
    for (ForeignToplevel* window : m_items.at(row).windows) {
        if (window && !out.contains(window->appId)) {
            out << window->appId;
        }
    }
    return out;
}

void TaskbarModel::setButtonGeometry(int row, QWindow* panel, const QRectF& rect)
{
    if (row < 0 || row >= m_items.size()) {
        return;
    }
    if (panel != m_panel) {
        m_panel = panel;
        m_buttonRects.clear();
        m_windowsWithRect.clear();
    }
    const auto& key = m_items.at(row).key;
    const auto aligned = rect.toAlignedRect();
    const auto old = m_buttonRects.constFind(key);
    if (old != m_buttonRects.cend() && *old == aligned) {
        return;
    }
    m_membershipChanged |= old == m_buttonRects.cend();
    m_buttonRects.insert(key, aligned);
    m_dirtyButtons.insert(key);
    scheduleButtonRects();
}

void TaskbarModel::scheduleButtonRects()
{
    if (m_panel && !m_rectsScheduled) {
        m_rectsScheduled = true;
        QMetaObject::invokeMethod(this, &TaskbarModel::sendButtonRects, Qt::QueuedConnection);
    }
}

void TaskbarModel::sendButtonRects()
{
    m_rectsScheduled = false;
    if (!m_panel) {
        return;
    }
    const bool reconcile = std::exchange(m_membershipChanged, false);
    const auto dirty = std::exchange(m_dirtyButtons, {});
    QSet<ForeignToplevel*> shown;
    for (const Item& item : std::as_const(m_items)) {
        if (!reconcile && !dirty.contains(item.key)) {
            continue;
        }
        const auto rect = m_buttonRects.constFind(item.key);
        if (rect == m_buttonRects.constEnd()) {
            continue;
        }
        for (ForeignToplevel* window : item.windows) {
            window->setButtonRect(m_panel, *rect);
            if (reconcile) {
                shown.insert(window);
            }
        }
    }
    if (reconcile) {
        // Only a window still managed but now filtered needs a clear.
        const auto& windows = m_windows->windows();
        const QSet<ForeignToplevel*> live(windows.cbegin(), windows.cend());
        for (const auto& window : std::as_const(m_windowsWithRect)) {
            if (window && !shown.contains(window) && live.contains(window)) {
                window->setButtonRect(m_panel, {});
            }
        }
        m_windowsWithRect.clear();
        for (auto* window : std::as_const(shown)) {
            m_windowsWithRect.append(window);
        }
    }
}

int TaskbarModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(m_items.size());
}

QVariant TaskbarModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_items.size()) {
        return {};
    }
    const Item& item = m_items.at(index.row());
    switch (role) {
    case KeyRole: return item.key;
    case Qt::DisplayRole:
    case NameRole: return item.name;
    case IconRole: return item.icon;
    case PinnedRole: return item.pinned;
    case WindowCountRole: return int(item.windows.size());
    case DesktopIdRole: return item.desktopId;
    case HasWindowsRole: return item.hasWindows;
    case AttentionRole: return item.attention;
    case BadgeCountRole: return item.badgeCount;
    case ProgressRole: return item.progress;
    case ActiveWindowIdRole: return item.activeWindowId;
    case WindowIdsRole: return item.windowIds;
    case IconWindowIdsRole: return item.iconWindowIds;
    case WindowActiveRole: return item.windowActive;
    default: return {};
    }
}

QHash<int, QByteArray> TaskbarModel::roleNames() const
{
    return {
        { KeyRole, "key" },
        { NameRole, "name" },
        { IconRole, "iconName" },
        { IconWindowIdsRole, "iconWindowIds" },
        { PinnedRole, "pinned" },
        { WindowCountRole, "windowCount" },
        { WindowActiveRole, "windowActive" },
        { DesktopIdRole, "desktopId" },
        { WindowIdsRole, "windowIds" },
        { AttentionRole, "attention" },
        { ActiveWindowIdRole, "activeWindowId" },
        { BadgeCountRole, "badgeCount" },
        { ProgressRole, "progress" },
        { HasWindowsRole, "hasWindows" },
    };
}

void TaskbarModel::activate(int row)
{
    if (row < 0 || row >= m_items.size()) {
        return;
    }
    const Item& item = m_items.at(row);
    if (ForeignToplevel* window = attentionWindow(item)) {
        window->requestActivate();
        return;
    }
    if (item.windows.isEmpty()) {
        ForeignToplevel* hidden = m_source ? m_source->recentWindow(m_source->rowForKey(item.key)) : nullptr;
        if (hidden) {
            hidden->requestActivate();
        } else {
            m_apps->launchId(item.desktopId);
        }
        return;
    }

    const auto active = std::find_if(item.windows.cbegin(), item.windows.cend(),
        [](const ForeignToplevel* window) { return window->activated; });
    if (active != item.windows.cend()) {
        if (item.windows.size() == 1) {
            (*active)->requestMinimize();
        } else {
            // Several windows of the same app: move to the next one.
            const qsizetype next = (active - item.windows.cbegin() + 1) % item.windows.size();
            item.windows.at(next)->requestActivate();
        }
        return;
    }
    // Otherwise the app's most recently used window comes back.
    const auto recent = std::max_element(item.windows.cbegin(), item.windows.cend(),
        [](const ForeignToplevel* a, const ForeignToplevel* b) { return a->lastActivated < b->lastActivated; });
    (*recent)->requestActivate();
}

bool TaskbarModel::showApp(const QString& desktopId)
{
    for (const Item& item : std::as_const(m_items)) {
        if (!desktopId.isEmpty() && item.desktopId == desktopId && !item.windows.isEmpty()) {
            const auto recent = std::max_element(item.windows.cbegin(), item.windows.cend(),
                [](const ForeignToplevel* a, const ForeignToplevel* b) { return a->lastActivated < b->lastActivated; });
            (*recent)->requestActivate();
            return true;
        }
    }
    return false;
}

bool TaskbarModel::isLauncherDrop(const QUrl& url) const
{
    return AppModel::isLauncherUrl(url);
}

bool TaskbarModel::pinDropped(const QUrl& url, int row)
{
    TaskbarModel* source = m_source ? m_source : this;
    const QString id = m_apps->importTaskbarLauncher(url);
    if (id.isEmpty()) {
        return false;
    }
    QStringList pins = source->pinnedIds();
    const QString successor =
        row >= 0 && row < m_items.size() && m_items[row].pinned ? m_items[row].desktopId : QString();
    if (successor == id) {
        return true;
    }
    pins.removeAll(id);
    const qsizetype index = pins.indexOf(successor);
    pins.insert(index < 0 ? pins.size() : index, id);
    source->setPinnedIds(pins);
    return source->pinnedIds() == pins;
}

void TaskbarModel::raiseWindow(int row)
{
    if (ForeignToplevel* window = recentWindow(row)) {
        window->requestActivate();
    }
}

void TaskbarModel::launchNew(int row)
{
    if (row >= 0 && row < m_items.size() && !m_items.at(row).desktopId.isEmpty()) {
        m_apps->launchId(m_items.at(row).desktopId);
    }
}

ForeignToplevel* TaskbarModel::recentWindow(int row) const
{
    if (row < 0 || row >= m_items.size() || m_items.at(row).windows.isEmpty()) {
        return nullptr;
    }
    const QList<ForeignToplevel*>& windows = m_items.at(row).windows;
    return *std::max_element(windows.cbegin(), windows.cend(),
        [](const ForeignToplevel* a, const ForeignToplevel* b) { return a->lastActivated < b->lastActivated; });
}

void TaskbarModel::closeWindows(int row)
{
    if (row >= 0 && row < m_items.size()) {
        for (ForeignToplevel* window : m_items.at(row).windows) {
            window->requestClose();
        }
    }
}

void TaskbarModel::endTask(int row)
{
    ForeignToplevel* window = recentWindow(row);
    if (!window && m_source && row >= 0 && row < m_items.size()) {
        window = m_source->recentWindow(m_source->rowForKey(m_items.at(row).key));
    }
    if (!window) {
        return;
    }
    if (!window->identifier.isEmpty()) {
        ShellController::sendToCompositor("window " + window->identifier.toUtf8() + " end-task");
        return;
    }
    if (!window->appId.isEmpty()) {
        const QByteArray appId = window->appId.toUtf8();
        for (char c : appId) {
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) {
                return;
            }
        }
        ShellController::sendToCompositor("end-task " + appId);
    }
}

QVariantMap TaskbarModel::windowState(int row) const
{
    const ForeignToplevel* window = recentWindow(row);
    if (!window) {
        return {};
    }
    return { { QStringLiteral("maximized"), window->maximized }, { QStringLiteral("minimized"), window->minimized } };
}

void TaskbarModel::windowAction(int row, const QString& action)
{
    ForeignToplevel* window = recentWindow(row);
    if (!window) {
        return;
    }
    if (action == QLatin1String("restore")) {
        if (window->minimized) {
            window->requestActivate();
        } else if (window->maximized) {
            window->requestMaximize(false);
        }
    } else if (action == QLatin1String("minimize")) {
        window->requestMinimize();
    } else if (action == QLatin1String("maximize")) {
        window->requestMaximize(true);
    } else if (action == QLatin1String("close")) {
        window->requestClose();
    } else if (action == QLatin1String("move") || action == QLatin1String("resize")) {
        // From the keyboard, like on Windows: the window comes forward and the
        // compositor moves it with the arrows.
        window->requestActivate();
        ShellController::sendToCompositor("window active " + action.toLatin1());
    }
}

void TaskbarModel::toggleDesktop()
{
    if (m_source) {
        m_source->toggleDesktop();
        return;
    }
    QList<ForeignToplevel*> visible;
    for (ForeignToplevel* window : m_windows->windows()) {
        if (!window->minimized) {
            visible.append(window);
        }
    }
    if (!visible.isEmpty()) {
        m_hiddenByDesktop.clear();
        for (ForeignToplevel* window : std::as_const(visible)) {
            m_hiddenByDesktop.append(window);
            window->requestMinimize();
        }
        return;
    }
    // Everything already minimized: the previous ones come back, the most
    // recent last (in front).
    std::sort(m_hiddenByDesktop.begin(), m_hiddenByDesktop.end(),
        [](const QPointer<ForeignToplevel>& a, const QPointer<ForeignToplevel>& b) {
            return (a ? a->lastActivated : 0) < (b ? b->lastActivated : 0);
        });
    for (const QPointer<ForeignToplevel>& window : std::as_const(m_hiddenByDesktop)) {
        if (window) {
            window->requestActivate();
        }
    }
    m_hiddenByDesktop.clear();
}

#include "moc_taskbarmodel.cpp"
