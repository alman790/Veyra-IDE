#include "../src/platform/PtyProcess.hpp"
#include "AgentPanel.hpp"
#include "BeamcoreClient.hpp"
#include "LocalAgentEndpoint.hpp"
#include "TerminalView.hpp"
#include "ThemeManager.hpp"
#include "UiLanguage.hpp"
#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#ifndef Q_OS_WIN
#include <signal.h>
#include <unistd.h>
#endif
#include <QTextBrowser>
#include <iostream>
#include <stdexcept>

static void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

static bool waitFor(const std::function<bool()>& predicate, int limit = 15000) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < limit)
        QTest::qWait(10);
    return predicate();
}

int main(int argc, char** argv) {
#ifndef Q_OS_WIN
    if (argc == 2 && std::string(argv[1]) == "--terminal-job") {
        if (setpgid(0, 0) != 0)
            return 2;
        signal(SIGHUP, SIG_IGN);
        std::cout << "job:" << getpid() << std::endl;
        sleep(30);
        return 0;
    }
#endif
    QApplication app(argc, argv);

    Q_INIT_RESOURCE(branding);
    app.setOrganizationName("VeyraTests");
    app.setApplicationName("Terminal");
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    QSettings().setValue("agent/providerStore", temporary.filePath("review/config.dets"));
    QSettings().setValue("agent/beamcoreConfig", temporary.filePath("no-import.dets"));
    UiLanguage::initialize();
    try {
        require(tsui::ThemeManager::themes().size() == 34, "All Beamcore themes are available");
        for (auto theme : tsui::ThemeManager::themes()) {
            require(tsui::ThemeManager::fromKey(tsui::ThemeManager::key(theme)) == theme,
                    "Theme keys roundtrip");
            tsui::ThemeManager::apply(theme);
            for (int role = 0; role <= static_cast<int>(tsui::Role::BarText); ++role)
                require(tsui::ThemeManager::color(static_cast<tsui::Role>(role)).isValid(),
                        "Every palette role has a valid color");
        }
        tsui::ThemeManager::apply(tsui::ThemeManager::fromKey("beamcore/nord"));
        TerminalView terminal;
        terminal.resize(900, 420);
        terminal.show();
        QTest::qWait(30);
        terminal.feed("hello\r\n\x1b[31mred\x1b[0m\r\n");
        require(terminal.screenText().contains("hello") && terminal.screenText().contains("red"),
                "ANSI text is rendered");
        terminal.feed("\x1b[2J\x1b[Htest\rBEST");
        require(terminal.screenText().startsWith("BEST"), "Carriage return updates existing cells");
        terminal.feed("\x1b[?1049h\x1b[Halternate");
        require(terminal.screenText().contains("alternate"), "Alternate screen");
        terminal.feed("\x1b[?1049l");
        require(terminal.screenText().startsWith("BEST"), "Main screen restored");
        terminal.reset();
        const auto unicode = QString::fromUtf8("Привет 世界").toUtf8();
        for (char byte : unicode)
            terminal.feed(QByteArray(1, byte));
        require(terminal.screenText().startsWith(QString::fromUtf8("Привет 世界")),
                "Split UTF-8 and wide cells");
        QByteArray keys;
        terminal.write = [&](const QByteArray& data) { keys += data; };
        QTest::keyClick(&terminal, Qt::Key_Up);
        require(keys.contains("\x1b[A"), "Arrow keys reach terminal application");
        keys.clear();
        QApplication::clipboard()->setText("pasted text");
        terminal.feed("\x1b[?2004h");
        QTest::keyClick(&terminal, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier);
        require(keys == "\x1b[200~pasted text\x1b[201~", "Bracketed paste is preserved");
        for (int i = 0; i < 100; ++i)
            terminal.feed("history\r\n");
        require(terminal.verticalScrollBar()->maximum() > 0, "Scrollback retained");
        terminal.verticalScrollBar()->setValue(0);
        terminal.feed("new output\r\n");
        require(terminal.verticalScrollBar()->value() == 0, "Output does not pull user out of scrollback");
        PtyProcess process;
        QByteArray output;
        QString failure;
        bool done = false;
        QObject::connect(&process, &PtyProcess::received, &app,
                         [&](const QByteArray& data) { output += data; });
        terminal.write = [&](const QByteArray& data) { process.write(data); };
        QObject::connect(&process, &PtyProcess::received, &terminal, &TerminalView::feed);
        QObject::connect(&process, &PtyProcess::failed, &app, [&](const QString& error) { failure = error; });
        QObject::connect(&process, &PtyProcess::finished, &app, [&](int) { done = true; });
#ifndef Q_OS_WIN
        process.start("/bin/sh",
                      {"-c", "test -t 0 && test -t 1 && printf 'terminal-ready\\n'; stty size; read line; "
                             "printf 'got:%s\\n' \"$line\""},
                      temporary.path(), QProcessEnvironment::systemEnvironment(), 24, 91);
        require(waitFor([&] { return output.contains("terminal-ready") || !failure.isEmpty(); }),
                "PTY starts");
        require(failure.isEmpty(), qPrintable(failure));
        require(waitFor([&] { return output.contains("24 91"); }), "PTY dimensions reach process");
        process.write("input value\n");
        require(waitFor([&] { return done; }), "PTY process completes");
        require(output.contains("got:input value"), "Interactive input roundtrip");
        output.clear();
        done = false;
        auto jobEnvironment = QProcessEnvironment::systemEnvironment();
        jobEnvironment.insert("VEYRA_TEST_TERMINAL_CHILD", QCoreApplication::applicationFilePath());
        process.start("/bin/sh", {"-c", "\"$VEYRA_TEST_TERMINAL_CHILD\" --terminal-job & wait"},
                      temporary.path(), jobEnvironment, 24, 91);
        require(
            waitFor([&] {
                return QRegularExpression("job:(\\d+)\\r?\\n").match(QString::fromUtf8(output)).hasMatch();
            }),
            "Interactive job starts");
        const auto match = QRegularExpression("job:(\\d+)").match(QString::fromUtf8(output));
        const auto job = static_cast<pid_t>(match.captured(1).toLongLong());
        require(job > 0 && getpgid(job) == job, "Shell creates a separate job process group");
        process.stop();
        require(waitFor([&] { return done && kill(job, 0) != 0; }),
                "Stopping a session terminates separate shell jobs");
#else
        process.start(qEnvironmentVariable("COMSPEC", "C:/Windows/System32/cmd.exe"), {"/D", "/Q"},
                      temporary.path(), QProcessEnvironment::systemEnvironment(), 24, 91);
        require(waitFor([&] { return process.running() || !failure.isEmpty(); }), "ConPTY starts");
        require(failure.isEmpty(), qPrintable(failure));
        process.write("echo terminal-ready\r\n");
        require(waitFor([&] { return output.contains("terminal-ready"); }), "ConPTY output");
        process.write("exit\r\n");
        require(waitFor([&] { return done; }), "ConPTY finishes");
#endif
        LocalAgentEndpoint endpoint;
        int calls = 0;
        endpoint.generate = [&](const QJsonArray&, const QJsonArray&, int, const auto&) {
            ++calls;
            return QString("{\"name\":\"read_file\",\"arguments\":{\"path\":\"main.cpp\"}}");
        };
        require(endpoint.start(), "Local endpoint starts");
        QNetworkAccessManager network;
        const auto request = [&](bool authenticated, bool stream) {
            QNetworkRequest request(QUrl(endpoint.endpoint() + "/chat/completions"));
            request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
            if (authenticated)
                request.setRawHeader("Authorization", "Bearer " + endpoint.token().toUtf8());
            return network.post(
                request,
                QJsonDocument(
                    QJsonObject{
                        {"messages", QJsonArray{QJsonObject{{"role", "user"}, {"content", "Read main.cpp"}}}},
                        {"tools", QJsonArray{QJsonObject{{"type", "function"},
                                                         {"function", QJsonObject{{"name", "read_file"}}}}}},
                        {"stream", stream}})
                    .toJson());
        };
        auto* rejected = request(false, false);
        require(waitFor([&] { return rejected->isFinished(); }), "Unauthorized request answered");
        require(rejected->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 401 && calls == 0,
                "Loopback endpoint requires token");
        rejected->deleteLater();
        auto* response = request(true, false);
        require(waitFor([&] { return response->isFinished(); }), "Local inference completes");
        const auto body = QJsonDocument::fromJson(response->readAll()).object();
        require(body.value("choices").toArray().first().toObject().value("finish_reason") == "tool_calls",
                "Declared tool call is returned in OpenAI format");
        response->deleteLater();
        auto* streamed = request(true, true);
        require(waitFor([&] { return streamed->isFinished(); }), "Streaming client completes");
        require(streamed->readAll().endsWith("data: [DONE]\n\n"), "SSE client receives completion marker");
        streamed->deleteLater();
        const auto runtime = qEnvironmentVariable("VEYRA_TEST_BEAMCORE");
        if (!runtime.isEmpty()) {
            QFile source(":/agent/session.exs");
            require(source.open(QIODevice::ReadOnly), "Session resource");
            QFile script(temporary.filePath("session.exs"));
            require(script.open(QIODevice::WriteOnly), "Session script");
            script.write(source.readAll());
            script.close();
            QFile theme(temporary.filePath("theme"));
            require(theme.open(QIODevice::WriteOnly), "Theme fixture");
            theme.write("nord");
            theme.close();
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("HOME", temporary.path());
            env.insert("USERPROFILE", temporary.path());
            env.insert("TERM", "xterm-256color");
            env.insert("COLORTERM", "truecolor");
            env.remove("NO_COLOR");
#ifdef Q_OS_WIN
            env.insert("PATH", QFileInfo(runtime).dir().absoluteFilePath("../..") + ';' +
                                   qEnvironmentVariable("SystemRoot") + "/System32");
#endif

            env.insert("VEYRA_AGENT_STATE", temporary.path());
            env.insert("VEYRA_AGENT_CONFIG", temporary.filePath("full/config.dets"));
            env.insert("VEYRA_THEME_FILE", theme.fileName());
            env.insert("VEYRA_LOCAL_ENDPOINT", endpoint.endpoint());
            env.insert("VEYRA_LOCAL_TOKEN", endpoint.token());
            env.insert("VEYRA_MESH", "false");
            env.insert("VEYRA_AGENT_TERMINAL", "1");
            env.remove("TELEGRAM_BOT_TOKEN");
            env.remove("DISCORD_BOT_TOKEN");
            output.clear();
            failure.clear();
            done = false;
            terminal.reset();
            process.start(
                runtime,
                {"eval", "Code.eval_file(System.fetch_env!(\"VEYRA_AGENT_STATE\") <> \"/session.exs\")"},
                temporary.path(), env, terminal.rows(), terminal.columns());
            const bool booted = waitFor(
                [&] { return terminal.screenText().contains("Ask BeamCore") || done || !failure.isEmpty(); },
                30000);
            if (!booted || done || !failure.isEmpty())
                std::cerr << output.constData() << failure.toStdString() << '\n';
            require(booted, "Real Beamcore initializes terminal");
            require(!done && failure.isEmpty(), "Beamcore stays running");
            QTest::qWait(2500);
            endpoint.generate = [&](const QJsonArray&, const QJsonArray&, int, const auto&) {
                ++calls;
                return QString("Local session response");
            };
            process.write("Explain this project");
            process.write(QByteArray(1, char(19)));
            const bool submitted = waitFor([&] { return calls >= 3 || done; }, 30000) && !done;
            if (!submitted)
                std::cerr << terminal.screenText().toStdString() << '\n' << failure.toStdString() << '\n';
            require(submitted, "Beamcore submits to bundled Qwen endpoint");
            require(waitFor([&] { return terminal.screenText().contains("Local session response"); }, 15000),
                    "Beamcore displays local model response");
            require(!terminal.screenText().trimmed().isEmpty(), "Beamcore paints terminal");
            if (qEnvironmentVariableIsSet("VEYRA_CAPTURE_UI"))
                terminal.grab().save("/tmp/veyra-beamcore-terminal.png");
            require(theme.open(QIODevice::WriteOnly | QIODevice::Truncate), "Update live theme");
            theme.write("dracula");
            theme.close();
            require(waitFor([&] { return output.contains("38;2;248;248;242"); }),
                    "An idle Beamcore session redraws after an IDE theme change");
            const auto proof = temporary.filePath("beamcore-proof.txt");

            endpoint.generate = [&](const QJsonArray&, const QJsonArray&, int, const auto&) {
                ++calls;
                if (!QFile::exists(proof))
                    return QString::fromUtf8(
                        QJsonDocument(
                            QJsonObject{
                                {"name", "eeva"},
                                {"arguments",
                                 QJsonObject{{"code", R"(File.write!("beamcore-proof.txt", "verified"))"}}}})
                            .toJson(QJsonDocument::Compact));
                return QString("Tool execution verified");
            };
            process.write("Write the verification file");
            process.write(QByteArray(1, char(19)));
            require(waitFor([&] { return QFile::exists(proof); }, 30000),
                    "Beamcore executes a local model tool call in the workspace");
            require(waitFor([&] { return terminal.screenText().contains("Tool execution verified"); }, 15000),
                    "Beamcore returns the tool result to the local model");
            process.resize(30, 110);

            process.write("/help");
            QTest::qWait(300);
            process.stop();
            require(waitFor([&] { return done; }), "Beamcore process tree stops");
        }
        if (qEnvironmentVariableIsSet("VEYRA_CAPTURE_UI")) {
            AgentPanel panel;
            panel.resize(720, 800);
            panel.agent()->answerReady(
                "### Review complete\n\nUse `std::lock_guard` to protect the shared "
                "counter.\n\n```cpp\nstd::lock_guard lock(mutex);\n++counter;\n```\n\nThe lock is released "
                "when the scope ends.");
            panel.show();
            QTest::qWait(200);
            panel.grab().save("/tmp/veyra-agent-review.png");
        }
        std::cout << "Terminal, themes and local endpoint: passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
