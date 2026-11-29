#include "TerminalWidget.hpp"
#include "TerminalView.hpp"
#include "ToolDiscovery.hpp"
#include "UiLanguage.hpp"
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

TerminalWidget::TerminalWidget(std::function<QString()> directory, QWidget* parent)
    : QWidget(parent), directory_(std::move(directory)) {
    setObjectName("terminalWidget");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* header = new QWidget;
    header->setObjectName("terminalHeader");
    auto* controls = new QHBoxLayout(header);
    controls->setContentsMargins(10, 6, 10, 6);
    title_ = new QLabel(UiLanguage::tr("Terminal"));
    title_->setTextFormat(Qt::PlainText);
    title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    title_->setMinimumWidth(80);
    status_ = new QLabel(UiLanguage::tr("Ready"));
    status_->setProperty("class", "caption");
    status_->setMaximumWidth(180);
    launch_ = new QPushButton(UiLanguage::tr("Start session"));
    launch_->setObjectName("terminalStart");
    auto* clear = new QPushButton(UiLanguage::tr("Clear"));
    stop_ = new QPushButton(UiLanguage::tr("Stop"));
    stop_->setObjectName("terminalStop");
    stop_->setEnabled(false);
    controls->addWidget(title_, 1);
    controls->addWidget(status_);
    controls->addWidget(launch_);
    controls->addWidget(clear);
    controls->addWidget(stop_);
    layout->addWidget(header);
    output_ = new TerminalView;
    layout->addWidget(output_, 1);
    output_->write = [this](const QByteArray& data) {
        if (!process_.running() && !custom_)
            start();
        process_.write(data);
    };
    output_->resized = [this](int rows, int cols) { process_.resize(rows, cols); };
    output_->titleChanged = [this](const QString& title) { title_->setText(title.left(200)); };
    connect(launch_, &QPushButton::clicked, this, &TerminalWidget::start);
    connect(clear, &QPushButton::clicked, output_, &TerminalView::reset);
    connect(stop_, &QPushButton::clicked, this, &TerminalWidget::stop);
    connect(&process_, &PtyProcess::received, output_, &TerminalView::feed);
    connect(&process_, &PtyProcess::started, this, [this] {
        status_->setText(UiLanguage::tr("Running"));
        launch_->setEnabled(false);
        stop_->setEnabled(true);
        output_->setFocus();
        emit sessionStarted();
    });
    connect(&process_, &PtyProcess::failed, this, [this](const QString& error) {
        status_->setText(UiLanguage::text(error));
        status_->setToolTip(UiLanguage::text(error));
        emit sessionFinished();
        launch_->setEnabled(true);
        stop_->setEnabled(false);
    });
    connect(&process_, &PtyProcess::finished, this, [this](int code) {
        status_->setText(UiLanguage::tr("Exited") + " · " + QString::number(code));
        launch_->setEnabled(true);
        stop_->setEnabled(false);
        emit sessionFinished();
    });
}

void TerminalWidget::setCommand(const QString& program, const QStringList& arguments,
                                const QProcessEnvironment& environment) {
    custom_ = true;
    program_ = program;
    arguments_ = arguments;
    environment_ = environment;
}

void TerminalWidget::start() {
    if (process_.running())
        return;
    if (prepare && !prepare())
        return;
    auto directory = directory_ ? directory_() : QString();
    if (directory.isEmpty() || !QDir(directory).exists())
        directory = QDir::homePath();
    auto environment = custom_ ? environment_ : ToolDiscovery::environment();
    environment.insert("TERM", "xterm-256color");
    environment.insert("COLORTERM", "truecolor");
    auto program = program_;
    auto arguments = arguments_;
    if (!custom_) {
#ifdef Q_OS_WIN
        program = qEnvironmentVariable("COMSPEC", "C:/Windows/System32/cmd.exe");
        arguments = {"/D", "/Q"};
#else
        program = qEnvironmentVariable("SHELL", "/bin/sh");
        arguments = {"-i"};
#endif
    }
    title_->setText(QFileInfo(program).fileName() + " · " + QDir::toNativeSeparators(directory));
    output_->reset();
    process_.start(program, arguments, directory, environment, output_->rows(), output_->columns());
}

void TerminalWidget::stop() {
    process_.stop();
}
