#include "PtyProcess.hpp"
#include <QTimer>
#include <cstring>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <QThread>
#include <atomic>
#include <windows.h>
#else
#include <QSocketNotifier>
#include <cerrno>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#ifdef Q_OS_MACOS
#include <util.h>
#else
#include <pty.h>
#endif
#endif

struct PtyProcess::State {
    ProcessTree tree;
#ifdef Q_OS_WIN
    HPCON console = nullptr;
    HANDLE input = nullptr, output = nullptr, process = nullptr;
    QThread* reader = nullptr;
    std::atomic<DWORD> readerId{0};
    QTimer poll;
#else
    QProcess process;
    int master = -1, slave = -1;
    QSocketNotifier* read = nullptr;
    QSocketNotifier* writable = nullptr;
    QByteArray pending;
#endif
};

PtyProcess::PtyProcess(QObject* parent) : QObject(parent), state_(std::make_unique<State>()) {
#ifndef Q_OS_WIN
    auto& state = *state_;
    connect(&state.process, &QProcess::started, this, [this] {
        auto& s = *state_;
        if (s.slave >= 0) {
            ::close(s.slave);
            s.slave = -1;
        }
        QString error;
        if (!s.tree.attach(s.process.processId(), error)) {
            emit failed(error);
            stop();
            return;
        }
        emit started();
    });
    connect(&state.process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            emit failed(state_->process.errorString());
            close();
        }
    });
    connect(&state.process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus) {
                drain();
                close();
                emit finished(code);
            });
#else
    state_->poll.setInterval(40);
    connect(&state_->poll, &QTimer::timeout, this, [this] {
        if (state_->process && WaitForSingleObject(state_->process, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(state_->process, &code);
            close();
            emit finished(static_cast<int>(code));
        }
    });
#endif
}

PtyProcess::~PtyProcess() {
    disconnect();
    stop();
#ifndef Q_OS_WIN
    state_->process.disconnect(this);
    if (state_->process.state() != QProcess::NotRunning)
        state_->process.waitForFinished(1000);
#endif
    close();
}

bool PtyProcess::running() const {
#ifdef Q_OS_WIN
    return state_->process;
#else
    return state_->process.state() != QProcess::NotRunning;
#endif
}

void PtyProcess::start(const QString& program, const QStringList& arguments, const QString& directory,
                       const QProcessEnvironment& environment, int rows, int columns) {
    if (running())
        return;
    close();
    auto& s = *state_;
#ifdef Q_OS_WIN
    HANDLE inRead = nullptr, outWrite = nullptr;
    if (!CreatePipe(&inRead, &s.input, nullptr, 0) || !CreatePipe(&s.output, &outWrite, nullptr, 0)) {
        if (inRead)
            CloseHandle(inRead);
        if (outWrite)
            CloseHandle(outWrite);
        close();
        emit failed("Could not create terminal pipes.");
        return;
    }
    const auto result = CreatePseudoConsole({static_cast<SHORT>(columns), static_cast<SHORT>(rows)}, inRead,
                                            outWrite, 0, &s.console);
    CloseHandle(inRead);
    CloseHandle(outWrite);
    if (FAILED(result)) {
        close();
        emit failed("Could not create Windows pseudo console.");
        return;
    }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    QByteArray attributes(static_cast<qsizetype>(size), 0);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) {
        close();
        emit failed("Could not prepare terminal process.");
        return;
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    // Keep redirected launcher streams out of the pseudo console.
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.lpAttributeList = list;
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, s.console, sizeof(s.console),
                                   nullptr, nullptr)) {
        DeleteProcThreadAttributeList(list);
        close();
        emit failed("Could not attach terminal process.");
        return;
    }
    const auto quote = [](const QString& text) {
        QString result = "\"";
        int slashes = 0;
        for (QChar c : text) {
            if (c == '\\') {
                ++slashes;
                continue;
            }
            if (c == '\"')
                result += QString(slashes * 2 + 1, '\\') + '\"';
            else
                result += QString(slashes, '\\') + c;
            slashes = 0;
        }
        return result + QString(slashes * 2, '\\') + '\"';
    };
    QString command = quote(program);
    for (const auto& argument : arguments)
        command += ' ' + quote(argument);
    std::wstring line = command.toStdWString();
    QString environmentBlock;
    auto keys = environment.keys();
    keys.sort(Qt::CaseInsensitive);
    for (const auto& key : keys)
        environmentBlock += key + '=' + environment.value(key) + QChar(0);
    environmentBlock += QChar(0);
    PROCESS_INFORMATION process{};
    const bool ok =
        CreateProcessW(reinterpret_cast<LPCWSTR>(program.utf16()), line.data(), nullptr, nullptr, FALSE,
                       EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                       const_cast<ushort*>(environmentBlock.utf16()),
                       reinterpret_cast<LPCWSTR>(directory.utf16()), &startup.StartupInfo, &process);
    DeleteProcThreadAttributeList(list);
    if (!ok) {
        close();
        emit failed(QString("Could not start terminal process (%1).").arg(GetLastError()));
        return;
    }
    s.process = process.hProcess;
    QString error;
    if (!s.tree.attach(process.dwProcessId, error)) {
        stop();
        CloseHandle(process.hThread);
        close();
        emit failed(error);
        return;
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    const HANDLE output = s.output;
    s.reader = QThread::create([this, output] {
        state_->readerId.store(GetCurrentThreadId());
        char buffer[32768];
        DWORD count;
        while (ReadFile(output, buffer, sizeof(buffer), &count, nullptr) && count)
            emit received(QByteArray(buffer, static_cast<int>(count)));
    });
    s.reader->start();
    s.poll.start();
    emit started();
#else
    struct winsize dimensions{};
    dimensions.ws_row = static_cast<unsigned short>(rows);
    dimensions.ws_col = static_cast<unsigned short>(columns);
    if (openpty(&s.master, &s.slave, nullptr, nullptr, &dimensions) != 0) {
        emit failed(QString::fromLocal8Bit(strerror(errno)));
        close();
        return;
    }
    fcntl(s.master, F_SETFL, fcntl(s.master, F_GETFL) | O_NONBLOCK);
    fcntl(s.master, F_SETFD, FD_CLOEXEC);
    fcntl(s.slave, F_SETFD, FD_CLOEXEC);
    s.read = new QSocketNotifier(s.master, QSocketNotifier::Read, this);
    connect(s.read, &QSocketNotifier::activated, this, [this] { drain(); });
    s.writable = new QSocketNotifier(s.master, QSocketNotifier::Write, this);
    s.writable->setEnabled(false);
    connect(s.writable, &QSocketNotifier::activated, this, [this] { write({}); });
    s.tree.configure(s.process);
    const int master = s.master, slave = s.slave;
    s.process.setChildProcessModifier([master, slave] {
        if (setsid() < 0 || ioctl(slave, TIOCSCTTY, 0) < 0 || dup2(slave, STDIN_FILENO) < 0 ||
            dup2(slave, STDOUT_FILENO) < 0 || dup2(slave, STDERR_FILENO) < 0)
            _exit(126);
        ::close(master);
        if (slave > STDERR_FILENO)
            ::close(slave);
    });
    s.process.setWorkingDirectory(directory);
    s.process.setProcessEnvironment(environment);
    s.process.start(program, arguments);
#endif
}

void PtyProcess::drain() {
#ifndef Q_OS_WIN
    auto& state = *state_;
    if (state.master < 0)
        return;
    QByteArray data;
    char buffer[16384];
    while (data.size() < 256 * 1024) {
        const auto count = ::read(state.master, buffer, sizeof(buffer));
        if (count > 0)
            data.append(buffer, count);
        else {
            if (count < 0 && errno == EINTR)
                continue;
            if (count == 0 || (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                if (state.read)
                    state.read->setEnabled(false);
            }
            break;
        }
    }
    if (!data.isEmpty())
        emit received(data);
#endif
}

void PtyProcess::write(const QByteArray& bytes) {
    auto& s = *state_;
#ifdef Q_OS_WIN
    if (s.input && !bytes.isEmpty()) {
        DWORD count = 0;
        WriteFile(s.input, bytes.constData(), static_cast<DWORD>(bytes.size()), &count, nullptr);
    }
#else
    if (s.master < 0)
        return;
    if (s.pending.size() + bytes.size() > 1024 * 1024) {
        emit failed("Terminal input queue is full.");
        return;
    }
    s.pending += bytes;
    while (!s.pending.isEmpty()) {
        const auto written = ::write(s.master, s.pending.constData(), static_cast<size_t>(s.pending.size()));
        if (written > 0)
            s.pending.remove(0, written);
        else if (written < 0 && errno == EINTR)
            continue;
        else
            break;
    }
    if (s.writable)
        s.writable->setEnabled(!s.pending.isEmpty());
#endif
}

void PtyProcess::resize(int rows, int columns) {
#ifdef Q_OS_WIN
    if (state_->console)
        ResizePseudoConsole(state_->console, {static_cast<SHORT>(columns), static_cast<SHORT>(rows)});
#else
    if (state_->master >= 0) {
        struct winsize size{};
        size.ws_row = static_cast<unsigned short>(rows);
        size.ws_col = static_cast<unsigned short>(columns);
        ioctl(state_->master, TIOCSWINSZ, &size);
    }
#endif
}

void PtyProcess::stop() {
    state_->tree.terminate();
#ifndef Q_OS_WIN
    if (running())
        state_->process.kill();
#else
    if (state_->process)
        TerminateProcess(state_->process, 1);
#endif
}

void PtyProcess::close() {
    auto& s = *state_;
#ifdef Q_OS_WIN
    s.poll.stop();
    if (s.console) {
        ClosePseudoConsole(s.console);
        s.console = nullptr;
    }
    if (s.reader) {
        HANDLE thread = OpenThread(THREAD_TERMINATE, FALSE, s.readerId.load());
        if (thread) {
            CancelSynchronousIo(thread);
            CloseHandle(thread);
        }
        s.reader->wait();
        delete s.reader;
        s.reader = nullptr;
    }
    if (s.input) {
        CloseHandle(s.input);
        s.input = nullptr;
    }
    if (s.output) {
        CloseHandle(s.output);
        s.output = nullptr;
    }
    if (s.process) {
        CloseHandle(s.process);
        s.process = nullptr;
    }
#else
    delete s.read;
    s.read = nullptr;
    delete s.writable;
    s.writable = nullptr;
    if (s.master >= 0)
        ::close(s.master);
    if (s.slave >= 0)
        ::close(s.slave);
    s.master = s.slave = -1;
    s.pending.clear();
#endif
    s.tree.reset();
}
