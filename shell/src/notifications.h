// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The desktop notification server (org.freedesktop.Notifications): apps send
// messages here, the shell shows them at the bottom right like Windows 11. For
// QML it's a model: one row per visible notification.

#include "notification_parse.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QDBusContext>
#include <QDBusServiceWatcher>
#include <QHash>
#include <QImage>
#include <QQuickImageProvider>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QWindow> // complete, so that QML can pass one to invoke()

#include <functional>
#include <memory>
#include <vector>

// The notification center (Win+N): past notifications, most recent first,
// until dismissed. Those expired from the popup end up here (not "transient"
// ones) and, with "Do not disturb", all non-critical ones.
class NotificationHistory : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    using QAbstractListModel::QAbstractListModel;
    int count() const { return int(m_items.size()); }
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

signals:
    void countChanged();

private:
    friend class NotificationServer;
    struct Item {
        uint id = 0;
        QString appName;
        QString icon;
        QString summary;
        QString body;
        QVariantList actions;
        bool hasDefault = false;
        QDateTime time;
        QString sender; // see Notification
    };
    std::vector<Item> m_items; // most recent at the top
};

class NotificationServer : public QAbstractListModel, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(QObject* history READ history CONSTANT)
    // "Do not disturb": no popups (except critical ones), everything in the
    // center.
    Q_PROPERTY(bool doNotDisturb READ doNotDisturb WRITE setDoNotDisturb NOTIFY doNotDisturbChanged)
    // The same, turned on by a rule rather than by the user: while the
    // screen is shared (docs/screen-sharing.md §7). Never written into
    // doNotDisturb, never remembered.
    Q_PROPERTY(bool automaticDoNotDisturb READ automaticDoNotDisturb NOTIFY silencedChanged)
    // doNotDisturb or automaticDoNotDisturb: what popups and the bell follow.
    Q_PROPERTY(bool silenced READ silenced NOTIFY silencedChanged)
    Q_PROPERTY(bool inlineRepliesEnabled READ inlineRepliesEnabled NOTIFY inlineRepliesEnabledChanged)

public:
    enum Role {
        IdRole = Qt::UserRole + 1,
        AppNameRole,
        IconRole, // source for Image: theme, file or the notification's image
        SummaryRole,
        BodyRole,
        ActionsRole, // [{ key, label }], without the "default" action
        HasDefaultActionRole,
        CriticalRole,
        ReplyRevisionRole,
        ReplyPlaceholderRole,
        LowBatteryRole,
        TransferCompleteRole,
    };

    explicit NotificationServer(QObject* parent = nullptr);
    ~NotificationServer() override;

    // Takes the name on the session bus. false if there is another server
    // already (Plasma, when Vela runs nested or from a console).
    bool registerService();

    // Prepares the app `sender` (its unique name on the bus) for its window to
    // come to the front, `clicked` being the shell's window with the
    // notification. Calls `done` once, at once or later, with the activation
    // token for the app, if there is one: only then does the app hear of the
    // click. Without an activator it hears at once, with no token.
    using Activator = std::function<void(
        const QString& sender, QWindow* clicked, int contactId, std::function<void(const QString& token)> done)>;
    void setActivator(Activator activator) { m_activator = std::move(activator); }

    static constexpr int maxVisible = 4; // the oldest expire early
    int count() const { return int(m_items.size()); }
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // From QML, with the window and the finger that triggered the action
    // (-1 for a mouse or keyboard click).
    Q_INVOKABLE void invoke(uint id, const QString& action, QWindow* clicked = nullptr, int contactId = -1);
    Q_INVOKABLE void dismiss(uint id);
    bool inlineRepliesEnabled() const { return m_inlineRepliesEnabled; }
    void setInlineRepliesEnabled(bool enabled);
    Q_INVOKABLE bool reply(uint id, uint revision, const QString& text);
    // The mouse is over the notifications: they don't expire until it leaves.
    Q_INVOKABLE void setHovered(bool hovered);
    // The notification center opens: popups still on screen move into it, like
    // on Windows (before they stayed on top, covering the calendar).
    Q_INVOKABLE void collectPopups();

    // The notification center.
    QObject* history() { return &m_history; }
    bool doNotDisturb() const { return m_doNotDisturb; }
    void setDoNotDisturb(bool on);
    bool automaticDoNotDisturb() const { return m_automaticDoNotDisturb; }
    void setAutomaticDoNotDisturb(bool on);
    bool silenced() const { return m_doNotDisturb || m_automaticDoNotDisturb; }
    Q_INVOKABLE void invokeFromHistory(uint id, const QString& action, QWindow* clicked = nullptr, int contactId = -1);
    Q_INVOKABLE void dismissFromHistory(uint id);
    Q_INVOKABLE void clearHistory();

    QImage image(uint id) const { return m_images.value(id); }

    // --- D-Bus ---
public Q_SLOTS:
    Q_SCRIPTABLE QStringList GetCapabilities();
    Q_SCRIPTABLE uint Notify(const QString& app_name, uint replaces_id, const QString& app_icon,
        const QString& summary, const QString& body, const QStringList& actions, const QVariantMap& hints,
        int expire_timeout);
    Q_SCRIPTABLE void CloseNotification(uint id);
    Q_SCRIPTABLE QString GetServerInformation(QString& vendor, QString& version, QString& spec_version);

Q_SIGNALS:
    void countChanged();
    void doNotDisturbChanged();
    void silencedChanged();
    void inlineRepliesEnabledChanged();
    // The popups closed so far must not take their time to move out
    // (notificationstack.h): the center opens over them, the screen starts
    // being shared, or Do not disturb sent a replacement to the center.
    void popupsVanish();
    Q_SCRIPTABLE void NotificationClosed(uint id, uint reason);
    Q_SCRIPTABLE void ActionInvoked(uint id, const QString& action_key);
    // Declared for the interface's description. Never emitted, which would
    // give every app on the bus the token: sent to the notification's alone.
    Q_SCRIPTABLE void ActivationToken(uint id, const QString& activation_token);
    Q_SCRIPTABLE void NotificationReplied(uint id, const QString& text);

private:
    struct Notification {
        uint id = 0;
        QString appName;
        QString icon;
        QString summary;
        QString body;
        QVariantList actions;
        bool hasDefault = false;
        bool critical = false;
        bool transient = false; // doesn't go to the notification center
        bool lowBattery = false;
        bool transferComplete = false;
        uint replyRevision = 0; // the same id can be replaced while typing
        QString replyPlaceholder;
        QString sender; // the app's unique name on the bus; empty: the shell's own
        std::unique_ptr<QTimer> timer; // expiry; null: stays until dismissed
    };
    void toHistory(const Notification& n);
    void watchReplySenders();
    int historyRow(uint id) const;
    enum class Reason : uint { Expired = 1, Dismissed = 2, Closed = 3 };

    // announce: false when the app hears of it later (run).
    void close(uint id, Reason reason, bool announce = true);
    void run(uint id, const QString& action, const QString& sender, QWindow* clicked, int contactId);
    int rowOf(uint id) const;
    QString iconFor(uint id, const QString& appIcon, const QVariantMap& hints);

    std::vector<Notification> m_items; // most recent at the end
    QHash<uint, QImage> m_images;
    uint m_nextId = 1;
    uint m_nextReplyRevision = 1;
    bool m_inlineRepliesEnabled = false;
    QDBusServiceWatcher m_replySenders;
    bool m_hovered = false;
    bool m_doNotDisturb = false;
    bool m_automaticDoNotDisturb = false;
    NotificationHistory m_history;
    Activator m_activator;
};

// "image://notification/<id>": the image attached to a notification.
class NotificationImageProvider : public QQuickImageProvider {
public:
    explicit NotificationImageProvider(NotificationServer* server)
        : QQuickImageProvider(QQuickImageProvider::Image)
        , m_server(server)
    {
    }
    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override;

private:
    NotificationServer* m_server;
};
