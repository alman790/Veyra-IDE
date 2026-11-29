#pragma once
#include "LocalAgentEndpoint.hpp"
#include <QLockFile>
#include <QWidget>
#include <functional>
class BeamcoreClient;
class TerminalWidget;

class BeamcoreSession final : public QWidget {
    Q_OBJECT
    TerminalWidget* terminal_;
    BeamcoreClient* bridge_;
    LocalAgentEndpoint local_;
    std::unique_ptr<QLockFile> lock_;
    QString state_;
    std::function<QString()> workspace_;
    bool prepare();
    void writeTheme();

  public:
    explicit BeamcoreSession(BeamcoreClient* bridge, QWidget* parent = nullptr);

    ~BeamcoreSession() override;

    void setWorkspace(std::function<QString()> workspace) {
        workspace_ = std::move(workspace);
    }

  signals:
    void activeChanged(bool active);

  protected:
    void changeEvent(QEvent* event) override;
};
