#include "command.h"

#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>
#include <signal.h>

Command::~Command() {
    if (!m_process)
        return;
    stop();
    m_process->disconnect(this);
    if (!m_process->waitForFinished(2000))
        m_process->kill();
}

void Command::start(const QString &program, const QStringList &arguments, Finished finished, Line onLine) {
    auto *process = new QProcess(this);
    m_process = process;
    m_killed = false;
    // A session of its own: Ctrl+C in a terminal reaches the app alone, which
    // then stops everything in order.
    QProcess::UnixProcessParameters parameters;
    parameters.flags = QProcess::UnixProcessFlag::CreateNewSession;
#ifdef Q_OS_MACOS
    // Or it could inherit a pipe that Sound is just making, and keep it open.
    parameters.flags |= QProcess::UnixProcessFlag::CloseFileDescriptors;
#endif
    process->setUnixProcessParameters(parameters);
    process->setStandardInputFile(QProcess::nullDevice());

    const auto readLines = [process, onLine] {
        while (process->canReadLine())
            onLine(process->readLine().trimmed());
    };
    if (onLine)
        connect(process, &QProcess::readyReadStandardOutput, this, readLines);
    connect(process, &QProcess::errorOccurred, this, [this, process, finished](QProcess::ProcessError error) {
        // Every other error is followed by finished().
        if (error != QProcess::FailedToStart)
            return;
        m_process.clear();
        process->deleteLater();
        // What the system says of a missing program doesn't tell which it is.
        const QString program = process->program();
        finished(false, {}, QStandardPaths::findExecutable(program).isEmpty() ? tr("%1 isn't installed.").arg(QFileInfo(program).fileName())
                                                                              : process->errorString());
    });
    connect(process, &QProcess::finished, this, [this, process, finished, onLine, readLines](int code, QProcess::ExitStatus status) {
        if (onLine)
            readLines();
        // Before the callback, which may well start the next one.
        m_process.clear();
        process->deleteLater();
        m_killed = status == QProcess::CrashExit;
        finished(status == QProcess::NormalExit && code == 0, process->readAllStandardOutput(),
                 QString::fromUtf8(process->readAllStandardError()));
    });
    process->start(program, arguments);
}

bool Command::running() const { return m_process; }

void Command::stop() {
    if (!m_process || m_process->state() == QProcess::NotRunning)
        return;
    // yt-dlp starts ffmpeg, so the signal goes to its whole session. It is that
    // of Ctrl+C, at which yt-dlp clears up: any other leaves its copy of a
    // browser's cookies behind. One that doesn't take the hint is killed.
    const auto pid = pid_t(m_process->processId());
    if (pid <= 0)
        return;
    ::kill(-pid, SIGINT);
    QTimer::singleShot(3000, m_process, [process = m_process.data(), pid] {
        if (process->state() != QProcess::NotRunning)
            ::kill(-pid, SIGKILL);
    });
}
