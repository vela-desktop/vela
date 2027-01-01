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

void Workspaces::switchTo(int index)
{
    ShellController::sendToCompositor("workspace switch " + QByteArray::number(index));
}

void Workspaces::create(bool switchTo)
{
    ShellController::sendToCompositor(switchTo ? "workspace new switch" : "workspace new");
}

void Workspaces::remove(int index)
{
    ShellController::sendToCompositor("workspace close " + QByteArray::number(index));
}

void Workspaces::rename(int index, const QString& name)
{
    ShellController::sendToCompositor("workspace rename " + QByteArray::number(index) + ' '
        + name.simplified().toUtf8());
}

void Workspaces::move(int from, int to)
{
    ShellController::sendToCompositor("workspace move " + QByteArray::number(from) + ' ' + QByteArray::number(to));
}

void Workspaces::moveWindow(const QString& window, int index)
{
    ShellController::sendToCompositor("window " + window.toLatin1() + " move-to " + QByteArray::number(index));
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
