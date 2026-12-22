#include "backend.h"

#include <QClipboard>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMetaEnum>
#include <QStandardPaths>
#include <QUrl>
#include <QWindow>
#include <algorithm>

#include "folderpicker.h"
#include "modelstore.h"

Backend::Backend(Transcriber *transcriber, ModelStore *models, FolderPicker *picker, const Job::Tools &tools,
                 const QString &settingsFile, QObject *parent)
    : QObject(parent),
      m_settings(settingsFile.isEmpty()
                     ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/omatranscribe/settings.ini"
                     : settingsFile,
                 QSettings::IniFormat),
      m_models(models), m_picker(picker), m_job(transcriber, models, tools) {
    m_options.outputDirectory = m_settings.value("outputDirectory", JobOptions::defaultOutputDirectory()).toString();
    connect(&m_job, &Job::changed, this, &Backend::jobChanged);
    connect(&m_job, &Job::ended, this, [this] {
        announce();
        m_keepRunning.reset();
    });
    if (m_picker) {
        connect(m_picker, &FolderPicker::chosen, this, [this](const QString &folder) {
            m_options.outputDirectory = folder;
            m_settings.setValue("outputDirectory", folder);
            emit optionsChanged();
        });
        connect(m_picker, &FolderPicker::failed, this, &Backend::problem);
    }
}

void Backend::setTranscript(bool on) {
    m_options.transcript = on;
    emit optionsChanged();
}

void Backend::setAudio(bool on) {
    if (!m_options.transcript)
        m_options.audio = on;
    // Also when nothing changed, so a checkbox that flipped itself flips back.
    emit optionsChanged();
}

void Backend::setVideo(bool on) {
    m_options.video = on;
    emit optionsChanged();
}

void Backend::setKeepAudio(bool on) {
    m_options.keepAudio = on;
    emit optionsChanged();
}

QString Backend::stage() const {
    return QString::fromLatin1(QMetaEnum::fromType<Job::Stage>().valueToKey(m_job.stage()));
}

bool Backend::modelPresent() const { return m_models->isPresent(); }

int Backend::modelMegabytes() const { return int(m_models->model().size / 1000000); }

void Backend::start(const QString &url) {
    if (running())
        return;
    m_keepRunning = std::make_unique<QEventLoopLocker>();
    JobOptions options = m_options;
    options.url = url;
    m_job.start(options);
}

void Backend::chooseFolder() {
    if (m_picker)
        m_picker->choose(m_options.outputDirectory);
}

void Backend::openTranscript() {
    if (!transcriptPath().isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(transcriptPath()));
}

void Backend::openFolder() {
    const QString folder = m_job.stage() == Job::Done ? m_job.options().outputDirectory : outputDirectory();
    if (QDir(folder).exists())
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

void Backend::copyTranscript() {
    QFile file(transcriptPath());
    if (transcriptPath().isEmpty() || !file.open(QIODevice::ReadOnly)) {
        if (!transcriptPath().isEmpty())
            emit problem(file.errorString());
        return;
    }
    QGuiApplication::clipboard()->setText(QString::fromUtf8(file.readAll()));
    emit copied();
}

QString Backend::shortPath(const QString &path) {
    const QString home = QDir::homePath();
    return path == home || path.startsWith(home + '/') ? '~' + path.mid(home.size()) : path;
}

// Someone who closed the window, or looks at another, learns how it went.
void Backend::announce() {
    const QWindowList windows = QGuiApplication::allWindows();
    const bool seen = std::any_of(windows.begin(), windows.end(), [](QWindow *window) { return window->isActive(); });
    if (seen || m_job.stage() == Job::Cancelled || QGuiApplication::platformName() == "offscreen")
        return;
    const bool failed = m_job.stage() == Job::Failed;
    QDBusMessage message = QDBusMessage::createMethodCall("org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                                          "org.freedesktop.Notifications", "Notify");
    message << QString("Omatranscribe") << uint(0) << QString("omatranscribe")
            << (failed ? tr("That didn't work") : title())
            << (failed ? m_job.failure() : tr("Saved to %1").arg(shortPath(m_job.options().outputDirectory))).toHtmlEscaped()
            << QStringList() << QVariantMap() << -1;
    QDBusConnection::sessionBus().send(message);
}
