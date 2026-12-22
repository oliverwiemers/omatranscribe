#pragma once

#include <QEventLoopLocker>
#include <QObject>
#include <QSettings>
#include <QStringList>
#include <memory>

#include "job.h"

class FolderPicker;
class ModelStore;

// What the window shows and does: the choices, and the one job at a time.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool transcript READ transcript WRITE setTranscript NOTIFY optionsChanged)
    Q_PROPERTY(bool audio READ audio WRITE setAudio NOTIFY optionsChanged)
    Q_PROPERTY(bool video READ video WRITE setVideo NOTIFY optionsChanged)
    Q_PROPERTY(bool keepAudio READ keepAudio WRITE setKeepAudio NOTIFY optionsChanged)
    Q_PROPERTY(bool canStart READ canStart NOTIFY optionsChanged)
    Q_PROPERTY(QString outputDirectory READ outputDirectory NOTIFY optionsChanged)
    Q_PROPERTY(bool running READ running NOTIFY jobChanged)
    // One word per Job::Stage, which the window puts into the user's language.
    Q_PROPERTY(QString stage READ stage NOTIFY jobChanged)
    Q_PROPERTY(double progress READ progress NOTIFY jobChanged)
    Q_PROPERTY(QString title READ title NOTIFY jobChanged)
    Q_PROPERTY(QString failure READ failure NOTIFY jobChanged)
    Q_PROPERTY(QStringList warnings READ warnings NOTIFY jobChanged)
    Q_PROPERTY(QString transcriptPath READ transcriptPath NOTIFY jobChanged)
    Q_PROPERTY(QString mediaPath READ mediaPath NOTIFY jobChanged)
    Q_PROPERTY(bool modelPresent READ modelPresent NOTIFY jobChanged)
    Q_PROPERTY(int modelMegabytes READ modelMegabytes CONSTANT)

public:
    // Takes what it is handed as is; the picker may be null.
    Backend(Transcriber *transcriber, ModelStore *models, FolderPicker *picker, const Job::Tools &tools = {},
            const QString &settingsFile = {}, QObject *parent = nullptr);

    bool transcript() const { return m_options.transcript; }
    // On whenever there is a transcript, which is made from it.
    bool audio() const { return m_options.wantsSound(); }
    bool video() const { return m_options.video; }
    bool keepAudio() const { return m_options.keepAudio; }
    bool canStart() const { return m_options.wantsAnything(); }
    QString outputDirectory() const { return m_options.outputDirectory; }
    void setTranscript(bool on);
    void setAudio(bool on);
    void setVideo(bool on);
    void setKeepAudio(bool on);

    bool running() const { return m_job.running(); }
    QString stage() const;
    double progress() const { return m_job.progress(); }
    QString title() const { return m_job.video().title; }
    QString failure() const { return m_job.failure(); }
    QStringList warnings() const { return m_job.warnings(); }
    QString transcriptPath() const { return m_job.transcriptPath(); }
    QString mediaPath() const { return m_job.mediaPath(); }
    bool modelPresent() const;
    int modelMegabytes() const;

    Q_INVOKABLE void start(const QString &url);
    Q_INVOKABLE void cancel() { m_job.cancel(); }
    Q_INVOKABLE void chooseFolder();
    Q_INVOKABLE void openTranscript();
    Q_INVOKABLE void openFolder();
    Q_INVOKABLE void copyTranscript();
    // The path with the home folder as "~", for showing.
    Q_INVOKABLE static QString shortPath(const QString &path);

signals:
    void optionsChanged();
    void jobChanged();
    void copied();
    void problem(const QString &message);

private:
    void announce();

    QSettings m_settings;
    ModelStore *m_models;
    FolderPicker *m_picker;
    JobOptions m_options;
    Job m_job;
    // Keeps the app alive while a job runs on after its window closed.
    std::unique_ptr<QEventLoopLocker> m_keepRunning;
};
