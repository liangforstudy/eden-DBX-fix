// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QObject>

class MainWindow;
class QTcpServer;
class QTcpSocket;

class AutomationServer final : public QObject {
    Q_OBJECT

public:
    static std::unique_ptr<AutomationServer> CreateFromEnvironment(MainWindow* main_window);
    ~AutomationServer() override;

private:
    AutomationServer(MainWindow* main_window, QByteArray token);

    bool Listen(quint16 port);
    void OnNewConnection();
    void OnReadyRead(QTcpSocket* socket);
    void HandleRequest(QTcpSocket* socket, const QJsonObject& request);
    void SendSuccess(QTcpSocket* socket, const QString& id, const QJsonObject& result = {});
    void SendError(QTcpSocket* socket, const QString& id, const QString& error);

    MainWindow* main_window;
    QByteArray token;
    std::unique_ptr<QTcpServer> server;
    QHash<QTcpSocket*, QByteArray> buffers;
};
