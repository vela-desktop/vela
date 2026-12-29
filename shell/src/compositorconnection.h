// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// A lasting connection to the compositor's command socket, or to another
// socket that talks in lines: made again every second while it is missing,
// since the other side may start later or restart. For one command and its
// reply use compositor::ask() (compositorsocket.h).
//
//     connect(&m_connection, &CompositorConnection::connected, this,
//         [this] { m_connection.send("watch brightness"); });
//     connect(&m_connection, &CompositorConnection::line, this, &Brightness::apply);
//     m_connection.open(path);
//
// Nothing is sent again after a reconnection: `connected` says what to ask.
// As a member it needs no care on destruction: it emits nothing then.

#include <QByteArray>
#include <QLocalSocket>
#include <QObject>
#include <QString>
#include <QTimer>

class CompositorConnection : public QObject {
    Q_OBJECT

public:
    // When several lines arrive together: every one, or only the newest, for
    // a sender whose every line is its whole state.
    enum class Lines { All, Newest };

    explicit CompositorConnection(Lines lines = Lines::All, QObject* parent = nullptr);
    ~CompositorConnection() override;

    // Connects, and keeps trying until close(). Without effect if open.
    void open(const QString& path);
    void close();
    bool isConnected() const { return m_connected; }

    // Without the newline. False if there is no connection, or if more would
    // wait than the other side may leave unread, which ends it.
    bool send(const QByteArray& line);
    // Ends the connection, or gives up connecting, and tries again in a
    // second: the other side is confused or silent.
    void drop();

signals:
    void connected();
    void line(const QByteArray& line); // without the newline
    // Every line that arrived together was emitted: the state is up to date.
    void caughtUp();
    // After `connected`: nothing the other side said holds any more.
    void disconnected();
    // Couldn't connect, or not within three seconds.
    void unavailable();

private:
    void attempt();
    void read();

    const Lines m_lines;
    QString m_path; // empty while closed
    QLocalSocket m_socket;
    QTimer m_retry;
    QTimer m_deadline; // for connecting
    QByteArray m_buffer;
    bool m_connected = false;
};
