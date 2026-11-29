#include "LocalAgentEndpoint.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <stdexcept>

#if TS_HAS_LOCAL_MODEL
#include <ts/LocalCodeModel.hpp>
#endif
namespace {
void reply(QTcpSocket* socket, int code, const QJsonObject& object, bool stream = false) {
    if (!socket || socket->state() != QAbstractSocket::ConnectedState)
        return;
    QByteArray body = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (stream)
        body = "data: " + body + "\n\ndata: [DONE]\n\n";
    socket->write("HTTP/1.1 " + QByteArray::number(code) + (code == 200 ? " OK\r\n" : " Error\r\n") +
                  "Content-Type: " + (stream ? "text/event-stream" : "application/json") +
                  "\r\nConnection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" +
                  body);
    socket->disconnectFromHost();
}

QJsonObject failure(const QString& message) {
    return {{"error", QJsonObject{{"message", message}, {"type", "invalid_request_error"}}}};
}

QString inference(const QJsonArray& messages, const QJsonArray& tools, int limit,
                  const BackgroundJob::Cancel& cancel) {
#if TS_HAS_LOCAL_MODEL
    QString system = "You are a coding assistant in Veyra IDE. Use only information and tool results "
                     "provided. Never claim an action was performed without a tool result.";
    if (!tools.isEmpty())
        system += " To call a tool, output only a JSON object with keys name (one of the supplied tool "
                  "names) and arguments (an object). Otherwise answer the user directly. Available tools: " +
                  QString::fromUtf8(QJsonDocument(tools).toJson(QJsonDocument::Compact)).left(18000);
    QString prompt;
    for (const auto& value : messages) {
        const auto message = value.toObject();
        const auto role = message.value("role").toString();
        const auto content = message.value("content");
        const auto text =
            content.isString()
                ? content.toString()
                : QString::fromUtf8(QJsonDocument(content.toArray()).toJson(QJsonDocument::Compact));
        if (role == "system")
            system += '\n' + text.left(8000);
        else
            prompt += role + ": " + text + "\n";
        if (message.contains("tool_calls"))
            prompt +=
                "tool_calls: " +
                QString::fromUtf8(
                    QJsonDocument(message.value("tool_calls").toArray()).toJson(QJsonDocument::Compact)) +
                "\n";
    }
    return QString::fromStdString(ts::LocalCodeModel::generate(
        system.left(24000).toStdString(), prompt.right(16000).toStdString(), limit, cancel, {}, 8192));
#else
    Q_UNUSED(messages);
    Q_UNUSED(tools);
    Q_UNUSED(limit);
    Q_UNUSED(cancel);
    throw std::runtime_error("This build does not include the local model.");
#endif
}
}

LocalAgentEndpoint::LocalAgentEndpoint(QObject* parent)
    : QObject(parent), work_(this), token_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    generate = inference;
    connect(&server_, &QTcpServer::newConnection, this, &LocalAgentEndpoint::accept);
}

bool LocalAgentEndpoint::start() {
    return server_.isListening() || server_.listen(QHostAddress::LocalHost, 0);
}

void LocalAgentEndpoint::stop() {
    server_.close();
    if (active_)
        active_->abort();
    for (auto* client : server_.findChildren<QTcpSocket*>())
        client->abort();
    work_.cancel();
}

QString LocalAgentEndpoint::endpoint() const {
    return QString("http://127.0.0.1:%1/v1").arg(server_.serverPort());
}

void LocalAgentEndpoint::accept() {
    while (server_.hasPendingConnections()) {
        auto* socket = server_.nextPendingConnection();
        if (server_.findChildren<QTcpSocket*>().size() > 8) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        auto bytes = std::make_shared<QByteArray>();
        auto* timeout = new QTimer(socket);
        timeout->setSingleShot(true);
        timeout->start(10000);
        connect(timeout, &QTimer::timeout, socket, &QTcpSocket::abort);
        connect(socket, &QTcpSocket::disconnected, socket, &QTcpSocket::deleteLater);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, bytes, timeout] {
            *bytes += socket->readAll();
            if (bytes->size() > 1024 * 1024) {
                reply(socket, 413, failure("Request too large."));
                return;
            }
            const auto separator = bytes->indexOf("\r\n\r\n");
            if (separator < 0)
                return;
            const auto lines = bytes->left(separator).split('\n');
            QByteArray authorization;
            qint64 length = -1;
            for (auto line : lines) {
                line = line.trimmed();
                auto colon = line.indexOf(':');
                if (colon < 0)
                    continue;
                const auto key = line.left(colon).toLower();
                const auto value = line.mid(colon + 1).trimmed();
                if (key == "authorization")
                    authorization = value;
                if (key == "content-length") {
                    bool ok = false;
                    length = value.toLongLong(&ok);
                    if (!ok)
                        length = -1;
                }
                if (key == "transfer-encoding") {
                    reply(socket, 400, failure("Chunked requests are not supported."));
                    return;
                }
            }
            if (authorization != "Bearer " + token_.toUtf8()) {
                reply(socket, 401, failure("Authentication required."));
                return;
            }
            const auto request = lines.first().trimmed();
            if (request == "GET /v1/models HTTP/1.1") {
                reply(socket, 200,
                      {{"object", "list"},
                       {"data", QJsonArray{QJsonObject{
                                    {"id", "veyra-qwen"}, {"object", "model"}, {"owned_by", "veyra"}}}}});
                return;
            }
            if (request != "POST /v1/chat/completions HTTP/1.1" || length < 0 || length > 1024 * 1024) {
                reply(socket, 400, failure("Invalid request."));
                return;
            }
            if (bytes->size() < separator + 4 + length)
                return;
            timeout->stop();
            socket->disconnect(this);
            const auto document = QJsonDocument::fromJson(bytes->mid(separator + 4, length));
            const auto requestBody = document.object();
            const auto messages = requestBody.value("messages").toArray(),
                       tools = requestBody.value("tools").toArray();
            if (!document.isObject() || messages.isEmpty()) {
                reply(socket, 400, failure("Messages are required."));
                return;
            }
            if (work_.busy()) {
                reply(socket, 429, failure("The local model is busy."));
                return;
            }
            const int limit = std::clamp(requestBody.value("max_tokens").toInt(512), 1, 1024);
            const bool stream = requestBody.value("stream").toBool();
            active_ = socket;
            auto result = std::make_shared<QString>();
            const QPointer<QTcpSocket> client(socket);
            const auto generator = generate;
            connect(socket, &QTcpSocket::disconnected, &work_, &BackgroundJob::cancel);
            work_.start(
                [result, messages, tools, limit, generator](const auto& cancel, const auto&) {
                    *result = generator(messages, tools, limit, cancel);
                },
                [client, result, tools, stream](const QString& error, bool cancelled) {
                    if (!client || cancelled)
                        return;
                    if (!error.isEmpty()) {
                        reply(client, 500, failure(error));
                        return;
                    }
                    QJsonObject message{{"role", "assistant"}, {"content", *result}};
                    QString finish = "stop";
                    auto text = result->trimmed();
                    if (text.startsWith("```")) {
                        text = text.mid(text.indexOf('\n') + 1);
                        if (text.endsWith("```"))
                            text.chop(3);
                    }
                    const auto call = QJsonDocument::fromJson(text.toUtf8()).object();
                    const auto name = call.value("name").toString();
                    for (const auto& tool : tools)
                        if (!name.isEmpty() &&
                            tool.toObject().value("function").toObject().value("name").toString() == name &&
                            call.value("arguments").isObject()) {
                            message["content"] = QJsonValue::Null;
                            message["tool_calls"] = QJsonArray{QJsonObject{
                                {"id", "call_" + QUuid::createUuid().toString(QUuid::Id128)},
                                {"type", "function"},
                                {"index", 0},
                                {"function",
                                 QJsonObject{
                                     {"name", name},
                                     {"arguments",
                                      QString::fromUtf8(QJsonDocument(call.value("arguments").toObject())
                                                            .toJson(QJsonDocument::Compact))}}}}};
                            finish = "tool_calls";
                            break;
                        }
                    const QJsonObject choice{
                        {"index", 0}, {stream ? "delta" : "message", message}, {"finish_reason", finish}};
                    reply(client, 200,
                          {{"id", "chatcmpl-veyra"},
                           {"object", stream ? "chat.completion.chunk" : "chat.completion"},
                           {"model", "veyra-qwen"},
                           {"choices", QJsonArray{choice}}},
                          stream);
                });
        });
    }
}
