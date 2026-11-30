#include "BeamcoreClient.hpp"
#include "ToolDiscovery.hpp"
#include "UiLanguage.hpp"
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

BeamcoreClient::BeamcoreClient(QObject* parent) : QObject(parent) {
    deadline_.setSingleShot(true);
    connect(&deadline_, &QTimer::timeout, this, [this] {
        stop();
        emit failed(UiLanguage::tr("The agent request timed out."));
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this,
            [this] { process_.readAllStandardOutput(); });
    connect(&server_, &QTcpServer::newConnection, this, [this] {
        while (server_.hasPendingConnections()) {
            auto* candidate = server_.nextPendingConnection();
            auto handshake = std::make_shared<QByteArray>();
            QTimer::singleShot(2000, candidate, [this, candidate] {
                if (socket_ != candidate)
                    candidate->abort();
            });
            connect(candidate, &QTcpSocket::disconnected, candidate, &QObject::deleteLater);
            connect(candidate, &QTcpSocket::readyRead, this, [this, candidate, handshake] {
                if (socket_ == candidate) {
                    consume();
                    return;
                }
                *handshake += candidate->readAll();
                const auto newline = handshake->indexOf('\n');
                if (handshake->size() > 4096 || socket_) {
                    candidate->abort();
                    return;
                }
                if (newline < 0)
                    return;
                const auto auth = QJsonDocument::fromJson(handshake->left(newline)).object();
                if (token_.isEmpty() || auth.value("token").toString().toUtf8() != token_) {
                    candidate->abort();
                    return;
                }
                socket_ = candidate;
                pending_ = handshake->mid(newline + 1);
                consume();
            });
        }
    });
    connect(&process_, &QProcess::readyReadStandardError, this, [this] { process_.readAllStandardError(); });
    tree_.configure(process_);
#ifdef Q_OS_WIN
    process_.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW;
    });
#endif
    connect(&process_, &QProcess::started, this, [this] {
        QString error;
        if (!tree_.attach(process_.processId(), error)) {
            process_.kill();
            emit failed(error);
        }
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            closeTransport();
            lock_.reset();
            deadline_.stop();
            emit failed(
                UiLanguage::tr("Beamcore could not be started. Check its executable in the agent settings."));
        }
    });
    connect(&process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int, QProcess::ExitStatus) {
                tree_.reset();
                closeTransport();
                lock_.reset();
                deadline_.stop();
                ready_ = false;
                const bool restart = stopping_ && !queued_.isEmpty();
                stopping_ = false;
                if (restart) {
                    QString error;
                    if (!start(error)) {
                        queued_ = {};
                        emit failed(error);
                    }
                    return;
                }

                if (activeId_ >= 0 || !queued_.isEmpty()) {
                    activeId_ = -1;
                    queued_ = {};
                    emit failed(UiLanguage::tr("Beamcore stopped before completing the request."));
                }
            });
}

BeamcoreClient::~BeamcoreClient() {
    process_.disconnect(this);
    stop();
    if (process_.state() != QProcess::NotRunning)
        process_.waitForFinished(1000);
}

QString BeamcoreClient::executable() {
    auto configured = QSettings().value("agent/beamcoreExecutable").toString();
    if (configured.startsWith("~/"))
        configured = QDir::homePath() + configured.mid(1);
    if (!configured.isEmpty()) {
        const auto custom = ToolDiscovery::find(configured);
        if (!custom.isEmpty())
            return custom;
    }
    const auto base = QCoreApplication::applicationDirPath();
#ifdef Q_OS_WIN
    const QStringList bundled{base + "/beamcore/bin/beamcore.exe"};
#else
    const QStringList bundled{base + "/../Resources/beamcore/bin/beamcore",
                              base + "/../share/VeyraIDE/beamcore/bin/beamcore",
                              base + "/beamcore/bin/beamcore"};
#endif
    for (const auto& path : bundled)
        if (QFileInfo::exists(path))
            return QDir::cleanPath(path);
    return ToolDiscovery::find("beamcore");
}

QString BeamcoreClient::providerStore() {
    return QSettings()
        .value("agent/providerStore",
               QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/agent/providers.dets")
        .toString();
}

bool BeamcoreClient::releaseStore() {
    if (!running()) {
        lock_.reset();
        return true;
    }
    if (activeId_ >= 0 || !queued_.isEmpty())
        return false;
    if (socket_)
        socket_->disconnectFromHost();
    return process_.waitForFinished(1500);
}

bool BeamcoreClient::start(QString& error) {

    if (running()) {
        if (stopping_) {
            error = UiLanguage::tr("The previous agent process is stopping. Try again shortly.");
            return false;
        }
        return true;
    }
    stopping_ = false;
    const auto program = executable();
    if (program.isEmpty() || !state_.isValid()) {
        error = UiLanguage::tr("The bundled Beamcore runtime is unavailable.");
        return false;
    }
    QFile source(":/agent/bridge.exs");
    QFile bridge(state_.filePath("bridge.exs"));
    if (!source.open(QIODevice::ReadOnly) || !bridge.open(QIODevice::WriteOnly) ||
        bridge.write(source.readAll()) < 0) {
        error = UiLanguage::tr("The Beamcore adapter could not be prepared.");
        return false;
    }
    bridge.close();
    closeTransport();
    if (!server_.listen(QHostAddress::LocalHost, 0)) {
        error = UiLanguage::tr("The bundled Beamcore runtime is unavailable.");
        return false;
    }
    token_ = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
    auto environment = ToolDiscovery::environment();
    environment.insert("VEYRA_AGENT_STATE", state_.path());
    environment.remove("VEYRA_AGENT_TERMINAL");
    environment.insert("VEYRA_AGENT_PORT", QString::number(server_.serverPort()));
    environment.insert("VEYRA_AGENT_TOKEN", QString::fromUtf8(token_));
    const auto store = providerStore();
    QDir().mkpath(QFileInfo(store).absolutePath());
    lock_ = std::make_unique<QLockFile>(store + ".lock");
    if (!lock_->tryLock()) {
        error = UiLanguage::tr("The provider store is in use by another session.");
        lock_.reset();
        closeTransport();
        return false;
    }
    environment.insert("VEYRA_AGENT_CONFIG", store);

    const auto config = QSettings().value("agent/beamcoreConfig").toString();
    if (!config.isEmpty())
        environment.insert("VEYRA_BEAMCORE_CONFIG", config);
    environment.remove("TELEGRAM_BOT_TOKEN");
    environment.remove("DISCORD_BOT_TOKEN");
    environment.remove("BEAMCORE_TARGET_NODE");
    process_.setProcessEnvironment(environment);
    process_.setWorkingDirectory(state_.path());
    ready_ = false;
    pending_.clear();
    process_.start(program,
                   {"eval", "Code.eval_file(System.fetch_env!(\"VEYRA_AGENT_STATE\") <> \"/bridge.exs\")"});
    deadline_.start(20000);
    return true;
}

void BeamcoreClient::send(const QJsonObject& message) {
    if (socket_)
        socket_->write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
}

void BeamcoreClient::request(const QJsonObject& message) {
    queued_ = message;
    if (stopping_)
        return;
    QString error;
    if (!start(error)) {
        queued_ = {};
        emit failed(error);
        return;
    }
    if (ready_) {
        deadline_.start(20000);
        send(queued_);
    }
}

void BeamcoreClient::requestProviders() {
    request({{"method", "providers"}});
}

void BeamcoreClient::saveProvider(const QJsonObject& provider) {
    request({{"method", "save_provider"}, {"provider", provider}});
}

void BeamcoreClient::removeProvider(const QString& name) {
    request({{"method", "remove_provider"}, {"name", name}});
}

void BeamcoreClient::chat(const QJsonArray& messages, const QString& provider, const QString& model) {
    QString error;
    if (!start(error)) {
        emit failed(error);
        return;
    }
    activeId_ = ++nextId_;
    queued_ = {
        {"method", "chat"},     {"id", activeId_}, {"backend", provider.isEmpty() ? "local" : "remote"},
        {"provider", provider}, {"model", model},  {"messages", messages},
        {"max_tokens", 768}};
    if (ready_) {
        deadline_.start(180000);
        send(queued_);
    }
}

void BeamcoreClient::inferenceResult(int id, const QString& content) {
    if (id == activeId_ && running())
        send({{"method", "inference_result"}, {"id", id}, {"content", content}});
}

void BeamcoreClient::consume() {
    if (socket_)
        pending_ += socket_->readAll();
    if (pending_.size() > 2 * 1024 * 1024) {
        stop();
        emit failed(UiLanguage::tr("The agent response exceeded its size limit."));
        return;
    }
    int newline = -1;
    while ((newline = pending_.indexOf('\n')) >= 0) {
        const auto line = pending_.left(newline);
        pending_.remove(0, newline + 1);
        if (!line.startsWith("VEYRA_AGENT "))
            continue;
        const auto message = QJsonDocument::fromJson(line.mid(12)).object();
        const auto type = message.value("type").toString();
        if (type == "ready") {
            ready_ = true;
            deadline_.start(180000);
            if (!queued_.isEmpty())
                send(queued_);
        } else if (type == "providers") {
            queued_ = {};
            deadline_.stop();
            emit providersReceived(message.value("providers").toArray());
        } else if (type == "inference" && activeId_ >= 0 && message.value("id").toInt(-1) == activeId_)
            emit inferenceRequested(activeId_, message.value("messages").toArray(),
                                    message.value("max_tokens").toInt(768));
        else if (type == "response" && activeId_ >= 0 && message.value("id").toInt(-1) == activeId_) {
            activeId_ = -1;
            queued_ = {};
            deadline_.stop();
            emit responseReceived(message.value("content").toString());
        } else if (type == "error") {
            activeId_ = -1;
            queued_ = {};
            deadline_.stop();
            emit failed(message.value("message").toString());
        }
    }
}

void BeamcoreClient::stop() {
    activeId_ = -1;
    queued_ = {};
    deadline_.stop();
    if (running()) {
        stopping_ = true;
        tree_.terminate();
        process_.kill();
    }
    ready_ = false;
    pending_.clear();
    closeTransport();
}

void BeamcoreClient::closeTransport() {
    socket_.clear();
    server_.close();
    for (auto* connection : server_.findChildren<QTcpSocket*>()) {
        connection->abort();
        connection->deleteLater();
    }
    token_.clear();
}
