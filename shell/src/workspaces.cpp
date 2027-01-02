// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "workspaces.h"

#include "compositorsocket.h"
#include "shellcontroller.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <utility>

Workspaces::Workspaces(QObject* parent)
    : QObject(parent)
{
    m_state.names << QStringLiteral("Desktop 1");
}

void Workspaces::query()
{
    update(compositor::ask("workspaces", 200));
}

void Workspaces::update(const QByteArray& json)
{
    const QJsonObject state = QJsonDocument::fromJson(json).object();
    if (state.isEmpty()) {
        return;
    }
    Snapshot next;
    next.current = state[QStringLiteral("current")].toInt();
    for (const QJsonValue& name : state[QStringLiteral("names")].toArray()) {
        next.names << name.toString();
    }
    QSet<qint64> seen;
    const auto ids = state[QStringLiteral("ids")].toArray();
    if (ids.size() == next.names.size()) {
        for (const auto& value : ids) {
            const qint64 id = value.toInteger();
            if (id <= 0 || seen.contains(id)) {
                next.keys.clear();
                break;
            }
            seen.insert(id);
            next.keys << QString::number(id);
        }
    }
    next.windows = state[QStringLiteral("windows")].toObject().toVariantMap();
    next.outputs = state[QStringLiteral("outputs")].toObject().toVariantMap();
    for (const QJsonValue& id : state[QStringLiteral("attention")].toArray()) {
        next.attention.insert(id.toString());
    }
    for (const QJsonValue& app : state[QStringLiteral("stickyApps")].toArray()) {
        next.stickyApps << app.toString();
    }
    next.snapGroups = state[QStringLiteral("snapGroups")].toArray().toVariantList();
    if (m_state == next) {
        return;
    }
    m_state = std::move(next);
    emit changed();
}

int Workspaces::workspaceOf(const QString& window) const
{
    const auto it = m_state.windows.constFind(window);
    return it == m_state.windows.cend() ? -2 : it.value().toInt();
}

void Workspaces::switchTo(const QString& key)
{
    if (m_state.keys.contains(key)) {
        ShellController::sendToCompositor("workspace switch @" + key.toLatin1());
    }
}

void Workspaces::create(bool switchTo)
{
    ShellController::sendToCompositor(switchTo ? "workspace new switch" : "workspace new");
}

void Workspaces::remove(const QString& key)
{
    if (m_state.keys.contains(key)) {
        ShellController::sendToCompositor("workspace close @" + key.toLatin1());
    }
}

void Workspaces::rename(const QString& key, const QString& name)
{
    if (m_state.keys.contains(key)) {
        ShellController::sendToCompositor("workspace rename @" + key.toLatin1() + ' ' + name.simplified().toUtf8());
    }
}

void Workspaces::move(const QString& key, int direction)
{
    if (m_state.keys.contains(key) && (direction == 1 || direction == -1)) {
        ShellController::sendToCompositor("workspace move @" + key.toLatin1() + (direction == 1 ? " right" : " left"));
    }
}

void Workspaces::moveWindow(const QString& window, const QString& key)
{
    if (m_state.keys.contains(key) && m_state.windows.contains(window)) {
        ShellController::sendToCompositor("window " + window.toLatin1() + " move-to @" + key.toLatin1());
    }
}

void Workspaces::moveWindowToNew(const QString& window)
{
    ShellController::sendToCompositor("window " + window.toLatin1() + " move-to-new");
}

void Workspaces::setWindowSticky(const QString& window, bool on)
{
    ShellController::sendToCompositor("window " + window.toLatin1() + (on ? " sticky" : " unsticky"));
}

void Workspaces::setAppSticky(const QString& window, bool on)
{
    ShellController::sendToCompositor("window " + window.toLatin1() + (on ? " app-sticky" : " app-unsticky"));
}

#include "moc_workspaces.cpp"
