// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/automation_server.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

#include <QCoreApplication>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include "common/fs/fs_paths.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "input_common/drivers/virtual_gamepad.h"
#include "yuzu/main_window.h"

namespace {
constexpr qsizetype MaxRequestBytes = 1024 * 1024;

std::optional<int> KeyFromName(QString name) {
    name = name.trimmed().toUpper();
    if (name.size() == 1 && ((name[0] >= QLatin1Char{'A'} && name[0] <= QLatin1Char{'Z'}) ||
                             (name[0] >= QLatin1Char{'0'} && name[0] <= QLatin1Char{'9'}))) {
        return name[0].unicode();
    }
    if (name.startsWith(QLatin1Char{'F'})) {
        bool ok{};
        const int number = name.mid(1).toInt(&ok);
        if (ok && number >= 1 && number <= 24) {
            return Qt::Key_F1 + number - 1;
        }
    }
    static const std::array<std::pair<QStringView, int>, 20> keys{{
        {u"ENTER", Qt::Key_Return},
        {u"ESC", Qt::Key_Escape},
        {u"SPACE", Qt::Key_Space},
        {u"TAB", Qt::Key_Tab},
        {u"BACKSPACE", Qt::Key_Backspace},
        {u"DELETE", Qt::Key_Delete},
        {u"HOME", Qt::Key_Home},
        {u"END", Qt::Key_End},
        {u"PAGEUP", Qt::Key_PageUp},
        {u"PAGEDOWN", Qt::Key_PageDown},
        {u"LEFT", Qt::Key_Left},
        {u"UP", Qt::Key_Up},
        {u"RIGHT", Qt::Key_Right},
        {u"DOWN", Qt::Key_Down},
        {u"SHIFT", Qt::Key_Shift},
        {u"CTRL", Qt::Key_Control},
        {u"ALT", Qt::Key_Alt},
        {u"META", Qt::Key_Meta},
        {u"INSERT", Qt::Key_Insert},
        {u"PAUSE", Qt::Key_Pause},
    }};
    const auto it = std::ranges::find(keys, QStringView{name}, &std::pair<QStringView, int>::first);
    return it == keys.end() ? std::nullopt : std::optional<int>{it->second};
}

Qt::KeyboardModifiers ModifiersFromJson(const QJsonArray& values, QString* error) {
    Qt::KeyboardModifiers modifiers{};
    for (const auto& value : values) {
        const auto name = value.toString().trimmed().toUpper();
        if (name == QStringLiteral("SHIFT")) {
            modifiers |= Qt::ShiftModifier;
        } else if (name == QStringLiteral("CTRL")) {
            modifiers |= Qt::ControlModifier;
        } else if (name == QStringLiteral("ALT")) {
            modifiers |= Qt::AltModifier;
        } else if (name == QStringLiteral("META")) {
            modifiers |= Qt::MetaModifier;
        } else {
            *error = QStringLiteral("unsupported modifier: %1").arg(name);
            return {};
        }
    }
    return modifiers;
}

std::optional<int> ButtonFromName(QString name) {
    using Button = InputCommon::VirtualGamepad::VirtualButton;
    name = name.trimmed().toUpper();
    static const std::array<std::pair<QStringView, Button>, 20> buttons{{
        {u"A", Button::ButtonA},         {u"B", Button::ButtonB},
        {u"X", Button::ButtonX},         {u"Y", Button::ButtonY},
        {u"LSTICK", Button::StickL},     {u"RSTICK", Button::StickR},
        {u"L", Button::TriggerL},        {u"R", Button::TriggerR},
        {u"ZL", Button::TriggerZL},      {u"ZR", Button::TriggerZR},
        {u"PLUS", Button::ButtonPlus},   {u"MINUS", Button::ButtonMinus},
        {u"LEFT", Button::ButtonLeft},   {u"UP", Button::ButtonUp},
        {u"RIGHT", Button::ButtonRight}, {u"DOWN", Button::ButtonDown},
        {u"SL", Button::ButtonSL},       {u"SR", Button::ButtonSR},
        {u"HOME", Button::ButtonHome},   {u"CAPTURE", Button::ButtonCapture},
    }};
    const auto it =
        std::ranges::find(buttons, QStringView{name}, &std::pair<QStringView, Button>::first);
    return it == buttons.end() ? std::nullopt : std::optional<int>{static_cast<int>(it->second)};
}
} // namespace

std::unique_ptr<AutomationServer> AutomationServer::CreateFromEnvironment(MainWindow* main_window) {
    const auto port_text = qEnvironmentVariable("EDEN_MCP_PORT");
    const auto token = qgetenv("EDEN_MCP_TOKEN");
    if (port_text.isEmpty() && token.isEmpty()) {
        return {};
    }
    bool ok{};
    const auto port = port_text.toUShort(&ok);
    if (!ok || port == 0 || token.size() < 16) {
        LOG_ERROR(Frontend, "Invalid Eden automation endpoint environment");
        return {};
    }
    auto result = std::unique_ptr<AutomationServer>{new AutomationServer(main_window, token)};
    if (!result->Listen(port)) {
        return {};
    }
    return result;
}

AutomationServer::AutomationServer(MainWindow* main_window_, QByteArray token_)
    : QObject(main_window_), main_window(main_window_), token(std::move(token_)),
      server(std::make_unique<QTcpServer>()) {}

AutomationServer::~AutomationServer() {
    // QTcpServer owns accepted sockets. Disconnect their context-bound callbacks before destroying
    // the server so no disconnected signal can touch buffers while member teardown is in progress.
    for (auto* socket : buffers.keys()) {
        QObject::disconnect(socket, nullptr, this, nullptr);
    }
    if (server) {
        QObject::disconnect(server.get(), nullptr, this, nullptr);
        server.reset();
    }
    buffers.clear();
}

bool AutomationServer::Listen(quint16 port) {
    connect(server.get(), &QTcpServer::newConnection, this, &AutomationServer::OnNewConnection);
    if (!server->listen(QHostAddress::LocalHost, port)) {
        LOG_ERROR(Frontend, "Failed to start Eden automation endpoint: {}",
                  server->errorString().toStdString());
        return false;
    }
    LOG_INFO(Frontend, "Eden automation endpoint listening on 127.0.0.1:{}", port);
    return true;
}

void AutomationServer::OnNewConnection() {
    while (auto* socket = server->nextPendingConnection()) {
        buffers.insert(socket, {});
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] { OnReadyRead(socket); });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            buffers.remove(socket);
            socket->deleteLater();
        });
    }
}

void AutomationServer::OnReadyRead(QTcpSocket* socket) {
    auto& buffer = buffers[socket];
    buffer += socket->readAll();
    if (buffer.size() > MaxRequestBytes) {
        SendError(socket, {}, QStringLiteral("request exceeds 1 MiB"));
        return;
    }
    const auto newline = buffer.indexOf('\n');
    if (newline < 0) {
        return;
    }
    QJsonParseError parse_error{};
    const auto document = QJsonDocument::fromJson(buffer.left(newline), &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
        SendError(socket, {}, QStringLiteral("invalid JSON request"));
        return;
    }
    HandleRequest(socket, document.object());
}

void AutomationServer::HandleRequest(QTcpSocket* socket, const QJsonObject& request) {
    const auto id = request.value(QStringLiteral("id")).toString();
    if (id.isEmpty()) {
        SendError(socket, {}, QStringLiteral("id is required"));
        return;
    }
    if (request.value(QStringLiteral("token")).toString().toUtf8() != token) {
        SendError(socket, id, QStringLiteral("unauthorized"));
        return;
    }
    const auto method = request.value(QStringLiteral("method")).toString();
    const auto params = request.value(QStringLiteral("params")).toObject();

    if (method == QStringLiteral("ping")) {
        const auto log_path = Common::FS::GetEdenPath(Common::FS::EdenPath::LogDir) / LOG_FILE;
        SendSuccess(socket, id,
                    {{QStringLiteral("service"), QStringLiteral("eden-control")},
                     {QStringLiteral("version"), 2},
                     {QStringLiteral("log_path"),
                      QString::fromStdString(Common::FS::PathToUTF8String(log_path))}});
        return;
    }
    if (method == QStringLiteral("status")) {
        SendSuccess(socket, id,
                    {{QStringLiteral("running"), main_window->AutomationGameRunning()},
                     {QStringLiteral("ready"), main_window->AutomationReady()}});
        return;
    }
    if (method == QStringLiteral("screen_size")) {
        const auto size = main_window->AutomationScreenSize();
        SendSuccess(
            socket, id,
            {{QStringLiteral("width"), size.width()}, {QStringLiteral("height"), size.height()}});
        return;
    }
    if (method == QStringLiteral("key")) {
        const auto key = KeyFromName(params.value(QStringLiteral("key")).toString());
        const auto action = params.value(QStringLiteral("action")).toString(QStringLiteral("tap"));
        const int hold_ms = std::clamp(params.value(QStringLiteral("hold_ms")).toInt(50), 0, 10000);
        QString error;
        const auto modifiers =
            ModifiersFromJson(params.value(QStringLiteral("modifiers")).toArray(), &error);
        if (!key || !error.isEmpty() ||
            (action != QStringLiteral("tap") && action != QStringLiteral("down") &&
             action != QStringLiteral("up"))) {
            SendError(socket, id, error.isEmpty() ? QStringLiteral("invalid key request") : error);
            return;
        }
        if (action != QStringLiteral("up")) {
            main_window->AutomationKey(*key, modifiers, true);
        }
        if (action == QStringLiteral("tap")) {
            QTimer::singleShot(hold_ms, this, [this, key = *key, modifiers] {
                main_window->AutomationKey(key, modifiers, false);
            });
        } else if (action == QStringLiteral("up")) {
            main_window->AutomationKey(*key, modifiers, false);
        }
        SendSuccess(socket, id);
        return;
    }
    if (method == QStringLiteral("button")) {
        const auto button = ButtonFromName(params.value(QStringLiteral("button")).toString());
        const auto action = params.value(QStringLiteral("action")).toString(QStringLiteral("tap"));
        const int hold_ms = std::clamp(params.value(QStringLiteral("hold_ms")).toInt(50), 0, 10000);
        const int player = params.value(QStringLiteral("player")).toInt(0);
        if (!button || player < 0 || player > 9 ||
            (action != QStringLiteral("tap") && action != QStringLiteral("down") &&
             action != QStringLiteral("up"))) {
            SendError(socket, id, QStringLiteral("invalid button request"));
            return;
        }
        if (action != QStringLiteral("up")) {
            main_window->AutomationButton(player, *button, true);
        }
        if (action == QStringLiteral("tap")) {
            QTimer::singleShot(hold_ms, this, [this, player, button = *button] {
                main_window->AutomationButton(player, button, false);
            });
        } else if (action == QStringLiteral("up")) {
            main_window->AutomationButton(player, *button, false);
        }
        SendSuccess(socket, id);
        return;
    }
    if (method == QStringLiteral("touch")) {
        const double source_width = params.value(QStringLiteral("source_width")).toDouble();
        const double source_height = params.value(QStringLiteral("source_height")).toDouble();
        const double x = params.value(QStringLiteral("x")).toDouble();
        const double y = params.value(QStringLiteral("y")).toDouble();
        const int finger = params.value(QStringLiteral("finger_id")).toInt();
        const auto action = params.value(QStringLiteral("action")).toString(QStringLiteral("tap"));
        const int duration =
            std::clamp(params.value(QStringLiteral("duration_ms")).toInt(100), 0, 30000);
        if (source_width <= 0 || source_height <= 0 || x < 0 || y < 0 || x > source_width ||
            y > source_height || finger < 0 || finger > 15) {
            SendError(socket, id, QStringLiteral("invalid touch coordinates"));
            return;
        }
        const float nx = static_cast<float>(x / source_width);
        const float ny = static_cast<float>(y / source_height);
        if (action == QStringLiteral("down")) {
            main_window->AutomationTouch(nx, ny, finger, 0);
        } else if (action == QStringLiteral("move")) {
            main_window->AutomationTouch(nx, ny, finger, 1);
        } else if (action == QStringLiteral("up")) {
            main_window->AutomationTouch(nx, ny, finger, 2);
        } else if (action == QStringLiteral("tap") || action == QStringLiteral("long_press")) {
            main_window->AutomationTouch(nx, ny, finger, 0);
            QTimer::singleShot(duration, this,
                               [this, finger] { main_window->AutomationTouch(0, 0, finger, 2); });
        } else if (action == QStringLiteral("swipe")) {
            const double end_x = params.value(QStringLiteral("end_x")).toDouble(-1);
            const double end_y = params.value(QStringLiteral("end_y")).toDouble(-1);
            if (end_x < 0 || end_y < 0 || end_x > source_width || end_y > source_height) {
                SendError(socket, id, QStringLiteral("invalid swipe endpoint"));
                return;
            }
            const float end_nx = static_cast<float>(end_x / source_width);
            const float end_ny = static_cast<float>(end_y / source_height);
            const int steps = std::clamp(duration / 16, 2, 60);
            main_window->AutomationTouch(nx, ny, finger, 0);
            for (int step = 1; step <= steps; ++step) {
                QTimer::singleShot(duration * step / steps, this,
                                   [this, nx, ny, end_nx, end_ny, finger, step, steps] {
                                       const float ratio = static_cast<float>(step) / steps;
                                       main_window->AutomationTouch(nx + (end_nx - nx) * ratio,
                                                                    ny + (end_ny - ny) * ratio,
                                                                    finger, 1);
                                       if (step == steps) {
                                           main_window->AutomationTouch(0, 0, finger, 2);
                                       }
                                   });
            }
        } else {
            SendError(socket, id, QStringLiteral("invalid touch action"));
            return;
        }
        SendSuccess(socket, id);
        return;
    }
    if (method == QStringLiteral("screenshot")) {
        const auto path = params.value(QStringLiteral("path")).toString();
        QString error;
        QPointer<QTcpSocket> guarded_socket{socket};
        if (!main_window->AutomationScreenshot(
                path,
                [this, guarded_socket, id, path](bool saved) {
                    QMetaObject::invokeMethod(
                        this,
                        [this, guarded_socket, id, path, saved] {
                            if (!guarded_socket) {
                                return;
                            }
                            if (saved) {
                                SendSuccess(
                                    guarded_socket, id,
                                    {{QStringLiteral("path"), QFileInfo(path).absoluteFilePath()}});
                            } else {
                                SendError(guarded_socket, id,
                                          QStringLiteral("renderer failed to save screenshot"));
                            }
                        },
                        Qt::QueuedConnection);
                },
                &error)) {
            SendError(socket, id, error);
            return;
        }
        return;
    }
    if (method == QStringLiteral("load_game")) {
        QString error;
        if (!main_window->AutomationLoadGame(params.value(QStringLiteral("base_path")).toString(),
                                             params.value(QStringLiteral("update_path")).toString(),
                                             &error)) {
            SendError(socket, id, error);
            return;
        }
        SendSuccess(socket, id);
        return;
    }
    if (method == QStringLiteral("flush_logs")) {
        Common::Log::Stop();
        const auto log_path = Common::FS::GetEdenPath(Common::FS::EdenPath::LogDir) / LOG_FILE;
        SendSuccess(socket, id,
                    {{QStringLiteral("path"),
                      QString::fromStdString(Common::FS::PathToUTF8String(log_path))}});
        return;
    }
    if (method == QStringLiteral("shutdown")) {
        SendSuccess(socket, id);
        QTimer::singleShot(50, main_window, &MainWindow::AutomationShutdown);
        return;
    }
    SendError(socket, id, QStringLiteral("unknown method"));
}

void AutomationServer::SendSuccess(QTcpSocket* socket, const QString& id,
                                   const QJsonObject& result) {
    const QJsonObject response{{QStringLiteral("id"), id},
                               {QStringLiteral("ok"), true},
                               {QStringLiteral("result"), result}};
    socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
    socket->disconnectFromHost();
}

void AutomationServer::SendError(QTcpSocket* socket, const QString& id, const QString& error) {
    const QJsonObject response{{QStringLiteral("id"), id},
                               {QStringLiteral("ok"), false},
                               {QStringLiteral("error"), error}};
    socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
    socket->disconnectFromHost();
}
