#pragma once
#include "../platform/PtyProcess.hpp"
#include <QWidget>
#include <functional>
class TerminalView;
class QLabel;
class QPushButton;

class TerminalWidget final : public QWidget {
    Q_OBJECT
    PtyProcess process_;
    TerminalView* output_;
    QLabel* title_;
    QLabel* status_;
    QPushButton* launch_;
    QPushButton* stop_;
    std::function<QString()> directory_;
    QString program_;
    QStringList arguments_;
    QProcessEnvironment environment_;
    bool custom_ = false;

  public:
    std::function<bool()> prepare;
    explicit TerminalWidget(std::function<QString()> directory, QWidget* parent = nullptr);
    void setCommand(const QString& program, const QStringList& arguments,
                    const QProcessEnvironment& environment);
    void start();
    void stop();

    bool running() const {
        return process_.running();
    }

    TerminalView* view() const {
        return output_;
    }

  signals:
    void sessionFinished();
    void sessionStarted();
};
