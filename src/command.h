#pragma once

#include <QObject>
#include <QPointer>
#include <functional>

class QProcess;

// One program at a time, run beside the app and stopped along with whatever it
// started itself.
class Command : public QObject {
    Q_OBJECT

public:
    // output is empty when the lines were asked for one by one.
    using Finished = std::function<void(bool ok, const QByteArray &output, const QString &errors)>;
    using Line = std::function<void(const QByteArray &line)>;

    using QObject::QObject;
    ~Command() override;

    void start(const QString &program, const QStringList &arguments, Finished finished, Line onLine = {});
    bool running() const;
    // Whether a signal ended the last one, rather than it itself.
    bool wasKilled() const { return m_killed; }
    // Asks it to end; finished is called once it has.
    void stop();

private:
    QPointer<QProcess> m_process;
    bool m_killed = false;
};
