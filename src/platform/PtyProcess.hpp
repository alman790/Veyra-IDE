#pragma once
#include "ProcessTree.hpp"
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <memory>

class PtyProcess final : public QObject {
    Q_OBJECT
    struct State;
    std::unique_ptr<State> state_;
    void close();
    void drain();

  public:
    explicit PtyProcess(QObject* parent = nullptr);
    ~PtyProcess() override;
    bool running() const;
    void start(const QString& program, const QStringList& arguments, const QString& directory,
               const QProcessEnvironment& environment, int rows, int columns);
    void write(const QByteArray& bytes);
    void resize(int rows, int columns);
    void stop();

  signals:
    void received(const QByteArray& bytes);
    void started();
    void finished(int exitCode);
    void failed(const QString& error);
};
