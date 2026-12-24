#include "backend.h"

#include <QClipboard>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDesktopServices>
#include <QDir>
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
    // How someone likes their files is remembered. What to make of a link isn't:
    // every start offers a transcript.
    m_options.outputDirectory = m_settings.value("outputDirectory", JobOptions::defaultOutputDirectory()).toString();
    const QString model = m_settings.value("model", m_options.model).toString();
    if (model != "speakers" && !m_models->model(model).key.isEmpty())
        m_options.model = model;
    m_options.speakers = m_settings.value("speakers", m_options.speakers).toBool();
    m_options.formats = TranscriptFormats::fromInt(m_settings.value("formats", m_options.formats.toInt()).toInt() & 7);
    m_options.timestamps = m_settings.value("timestamps", m_options.timestamps).toBool();
    m_options.maxResolution = m_settings.value("maxResolution", m_options.maxResolution).toInt();
    m_options.compatible = m_settings.value("compatible", m_options.compatible).toBool();

    connect(this, &Backend::optionsChanged, this, &Backend::modelsChanged);
    connect(m_models, &ModelStore::changed, this, &Backend::modelsChanged);
    connect(m_models, &ModelStore::progressed, this, &Backend::modelProgressChanged);
    connect(m_models, &ModelStore::failed, this, [this](const QString &reason) {
        // A job says so itself.
        if (!running())
            emit problem(reason);
    });
    connect(&m_job, &Job::changed, this, &Backend::jobChanged);
    connect(&m_job, &Job::ended, this, [this] {
        m_names = SpeakerNames(m_job.transcriptPaths(), m_job.speakerNames());
        m_voices = summarizeSpeakers(m_job.transcript());
        emit voicesChanged();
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

template <typename T> void Backend::choose(T &option, const T &value, const char *key) {
    option = value;
    m_settings.setValue(key, value);
    emit optionsChanged();
}

void Backend::setModel(const QString &key) { choose(m_options.model, key, "model"); }
void Backend::setSpeakers(bool on) { choose(m_options.speakers, on, "speakers"); }
void Backend::setTimestamps(bool on) { choose(m_options.timestamps, on, "timestamps"); }
void Backend::setMaxResolution(int resolution) { choose(m_options.maxResolution, resolution, "maxResolution"); }
void Backend::setCompatible(bool on) { choose(m_options.compatible, on, "compatible"); }

void Backend::setFormat(TranscriptFormat format, bool on) {
    m_options.formats.setFlag(format, on);
    m_settings.setValue("formats", m_options.formats.toInt());
    emit optionsChanged();
}

QString Backend::stage() const {
    return QString::fromLatin1(QMetaEnum::fromType<Job::Stage>().valueToKey(m_job.stage()));
}

QVariantList Backend::voices() const {
    qint64 total = 0;
    for (const SpeakerSummary &voice : m_voices)
        total += voice.talkMs;
    QVariantList list;
    for (qsizetype i = 0; i < m_voices.size(); ++i)
        list << QVariantMap{{"name", m_names.names().value(i)},
                            {"share", total > 0 ? double(m_voices[i].talkMs) / double(total) : 0},
                            {"sample", m_voices[i].sample}};
    return list;
}

void Backend::nameVoice(int index, const QString &name) {
    const QStringList before = m_names.names();
    if (const QString reason = m_names.rename(index, name); !reason.isEmpty())
        emit problem(tr("Saving the transcript failed: %1").arg(reason));
    else if (m_names.names() != before)
        emit named();
    // Also when nothing changed: a field that was emptied shows its name again.
    emit voicesChanged();
}

QVariantList Backend::models() const {
    QVariantList list;
    for (const ModelFile &model : m_models->models())
        list << QVariantMap{{"key", model.key},
                            {"megabytes", qRound(double(model.size) / 1e6)},
                            {"present", m_models->isPresent(model.key)},
                            {"downloading", m_models->downloading() == model.key}};
    return list;
}

double Backend::modelProgress() const { return m_models->progress(); }

int Backend::missingMegabytes() const {
    return qRound(double(m_models->bytes(m_models->missing(m_options.models()))) / 1e6);
}

void Backend::downloadModel(const QString &key) {
    if (!running())
        m_models->download({key});
}

void Backend::cancelModelDownload() {
    if (!running())
        m_models->cancel();
}

void Backend::removeModel(const QString &key) {
    if (!running() && !m_models->remove(key))
        emit problem(tr("The model couldn't be removed."));
}

void Backend::start(const QString &url) {
    if (running())
        return;
    m_keepRunning = std::make_unique<QEventLoopLocker>();
    JobOptions options = m_options;
    options.url = url;
    m_names = {};
    m_voices.clear();
    emit voicesChanged();
    m_job.start(options);
}

void Backend::chooseFolder() {
    if (m_picker)
        m_picker->choose(m_options.outputDirectory);
}

void Backend::openTranscript() {
    if (!transcriptPaths().isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(transcriptPaths().constFirst()));
}

void Backend::openFolder() {
    const QString folder = m_job.stage() == Job::Done ? m_job.options().outputDirectory : outputDirectory();
    if (QDir(folder).exists())
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

void Backend::copyTranscript() {
    if (transcriptPaths().isEmpty())
        return;
    QString text;
    if (const QString reason = readText(transcriptPaths().constFirst(), &text); !reason.isEmpty()) {
        emit problem(reason);
        return;
    }
    QGuiApplication::clipboard()->setText(text);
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
