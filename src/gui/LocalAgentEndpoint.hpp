#pragma once
#include "../application/BackgroundJob.hpp"
#include <QJsonArray>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <functional>

class LocalAgentEndpoint final : public QObject {
    Q_OBJECT
    QTcpServer server_;
    BackgroundJob work_;
    QString token_;
    QPointer<QTcpSocket> active_;
    void accept();

  public:
    using Generator =
        std::function<QString(const QJsonArray&, const QJsonArray&, int, const BackgroundJob::Cancel&)>;
    Generator generate;
    explicit LocalAgentEndpoint(QObject* parent = nullptr);
    bool start();
    void stop();
    QString endpoint() const;

    QString token() const {
        return token_;
    }
};
