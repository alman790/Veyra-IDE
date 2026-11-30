#include "BeamcoreSession.hpp"
#include "BeamcoreClient.hpp"
#include "TerminalView.hpp"
#include "TerminalWidget.hpp"
#include "ThemeManager.hpp"
#include "ToolDiscovery.hpp"
#include "UiLanguage.hpp"
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>

BeamcoreSession::BeamcoreSession(BeamcoreClient* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge), local_(this) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 8, 0, 0);
    auto* note =
        new QLabel(UiLanguage::tr("Beamcore runs in this workspace. Its tools can edit files and execute "
                                  "commands. Use the Review tab for changes that you apply yourself."));
    note->setWordWrap(true);
    note->setProperty("class", "caption");
    layout->addWidget(note);
    auto* tools = new QHBoxLayout;
    auto* settings = new QPushButton(UiLanguage::tr("Settings · F3"));
    auto* commands = new QPushButton(UiLanguage::tr("Commands · /"));
    auto* mesh = new QCheckBox(UiLanguage::tr("Enable mesh on next start"));
    mesh->setChecked(QSettings().value("agent/meshEnabled", false).toBool());
    connect(mesh, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue("agent/meshEnabled", on); });
    tools->addWidget(settings);
    tools->addWidget(commands);
    tools->addStretch();
    tools->addWidget(mesh);
    layout->addLayout(tools);
    terminal_ = new TerminalWidget([this] { return workspace_ ? workspace_() : QDir::homePath(); });
    terminal_->setObjectName("beamcoreTerminal");
    terminal_->setCommand({}, {}, {});
    terminal_->prepare = [this] { return prepare(); };
    layout->addWidget(terminal_, 1);
    connect(settings, &QPushButton::clicked, this, [this] {
        if (terminal_->running()) {
            terminal_->view()->sendKey(static_cast<VTermKey>(VTERM_KEY_FUNCTION(3)));
            terminal_->view()->setFocus();
        }
    });
    connect(commands, &QPushButton::clicked, this, [this] {
        if (terminal_->running()) {
            terminal_->view()->write("/");
            terminal_->view()->setFocus();
        }
    });
    connect(terminal_, &TerminalWidget::sessionStarted, this, [this] { emit activeChanged(true); });
    connect(terminal_, &TerminalWidget::sessionFinished, this, [this] {
        lock_.reset();
        local_.stop();
        emit activeChanged(false);
    });
}

BeamcoreSession::~BeamcoreSession() {
    terminal_->disconnect(this);
    terminal_->stop();
    delete terminal_;
}

bool BeamcoreSession::prepare() {
    const auto root = workspace_ ? workspace_() : QString();
    if (root.isEmpty() || !QDir(root).exists()) {
        terminal_->view()->feed(UiLanguage::tr("Open a project folder before starting Beamcore.").toUtf8() +
                                "\r\n");
        return false;
    }

    if (!bridge_->releaseStore()) {
        terminal_->view()->feed(
            UiLanguage::tr("Finish the current agent request before starting a session.").toUtf8() + "\r\n");
        return false;
    }

    const auto store = BeamcoreClient::providerStore();
    QDir().mkpath(QFileInfo(store).absolutePath());
    lock_ = std::make_unique<QLockFile>(store + ".lock");
    if (!lock_->tryLock()) {
        terminal_->view()->feed(UiLanguage::tr("The provider store is in use by another session.").toUtf8() +
                                "\r\n");
        return false;
    }
    const auto program = BeamcoreClient::executable();
    if (program.isEmpty()) {
        lock_.reset();
        terminal_->view()->feed(UiLanguage::tr("The bundled Beamcore runtime is unavailable.").toUtf8() +
                                "\r\n");
        return false;
    }
    state_ = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/agent/session";
    QDir().mkpath(state_);
    QFile::setPermissions(state_, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QFile source(":/agent/session.exs");
    QSaveFile script(state_ + "/session.exs");
    if (!source.open(QIODevice::ReadOnly) || !script.open(QIODevice::WriteOnly) ||
        script.write(source.readAll()) < 0 || !script.commit()) {
        lock_.reset();
        return false;
    }
    auto environment = ToolDiscovery::environment();
    environment.insert("VEYRA_AGENT_STATE", state_);
    environment.insert("VEYRA_AGENT_TERMINAL", "1");
    environment.insert("VEYRA_AGENT_CONFIG", store);
    environment.insert("VEYRA_THEME_FILE", state_ + "/theme");
    environment.insert("VEYRA_MESH",
                       QSettings().value("agent/meshEnabled", false).toBool() ? "true" : "false");
    environment.remove("NO_COLOR");
    environment.remove("TELEGRAM_BOT_TOKEN");
    environment.remove("DISCORD_BOT_TOKEN");
    environment.remove("BEAMCORE_TARGET_NODE");
#if TS_HAS_LOCAL_MODEL
    if (!local_.start()) {
        lock_.reset();
        return false;
    }
    environment.insert("VEYRA_LOCAL_ENDPOINT", local_.endpoint());
    environment.insert("VEYRA_LOCAL_TOKEN", local_.token());
#endif
    writeTheme();
    terminal_->setCommand(
        program, {"eval", "Code.eval_file(System.fetch_env!(\"VEYRA_AGENT_STATE\") <> \"/session.exs\")"},
        environment);
    return true;
}

void BeamcoreSession::writeTheme() {
    if (state_.isEmpty())
        return;
    auto key = tsui::ThemeManager::key(tsui::ThemeManager::current());
    key = key.startsWith("beamcore/") ? key.mid(9) : "default";
    QSaveFile file(state_ + "/theme");
    if (file.open(QIODevice::WriteOnly)) {
        file.write(key.toUtf8());
        file.commit();
    }
}

void BeamcoreSession::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        writeTheme();
}
