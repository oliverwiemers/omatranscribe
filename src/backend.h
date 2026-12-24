#pragma once

#include <QEventLoopLocker>
#include <QObject>
#include <QSettings>
#include <QStringList>
#include <QVariantList>
#include <memory>

#include "job.h"
#include "speakernames.h"

class FolderPicker;
class ModelStore;

// What the window shows and does: the choices, and the one job at a time.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool transcript READ transcript WRITE setTranscript NOTIFY optionsChanged)
    Q_PROPERTY(bool audio READ audio WRITE setAudio NOTIFY optionsChanged)
    Q_PROPERTY(bool video READ video WRITE setVideo NOTIFY optionsChanged)
    Q_PROPERTY(bool keepAudio READ keepAudio WRITE setKeepAudio NOTIFY optionsChanged)
    Q_PROPERTY(QString model READ model WRITE setModel NOTIFY optionsChanged)
    Q_PROPERTY(bool speakers READ speakers WRITE setSpeakers NOTIFY optionsChanged)
    Q_PROPERTY(bool markdown READ markdown WRITE setMarkdown NOTIFY optionsChanged)
    Q_PROPERTY(bool text READ text WRITE setText NOTIFY optionsChanged)
    Q_PROPERTY(bool subtitles READ subtitles WRITE setSubtitles NOTIFY optionsChanged)
    Q_PROPERTY(bool timestamps READ timestamps WRITE setTimestamps NOTIFY optionsChanged)
    Q_PROPERTY(int maxResolution READ maxResolution WRITE setMaxResolution NOTIFY optionsChanged)
    Q_PROPERTY(bool compatible READ compatible WRITE setCompatible NOTIFY optionsChanged)
    Q_PROPERTY(bool canStart READ canStart NOTIFY optionsChanged)
    Q_PROPERTY(QString outputDirectory READ outputDirectory NOTIFY optionsChanged)
    Q_PROPERTY(bool running READ running NOTIFY jobChanged)
    // One word per Job::Stage, which the window puts into the user's language.
    Q_PROPERTY(QString stage READ stage NOTIFY jobChanged)
    Q_PROPERTY(double progress READ progress NOTIFY jobChanged)
    Q_PROPERTY(QString title READ title NOTIFY jobChanged)
    Q_PROPERTY(QString failure READ failure NOTIFY jobChanged)
    Q_PROPERTY(QStringList warnings READ warnings NOTIFY jobChanged)
    Q_PROPERTY(QStringList transcriptPaths READ transcriptPaths NOTIFY jobChanged)
    Q_PROPERTY(QString mediaPath READ mediaPath NOTIFY jobChanged)
    // The voices in the transcript, as { name, share, sample }.
    Q_PROPERTY(QVariantList voices READ voices NOTIFY voicesChanged)
    // The speech models, as { key, megabytes, present, downloading }.
    Q_PROPERTY(QVariantList models READ models NOTIFY modelsChanged)
    Q_PROPERTY(double modelProgress READ modelProgress NOTIFY modelProgressChanged)
    // What the next transcript has to download first, or 0.
    Q_PROPERTY(int missingMegabytes READ missingMegabytes NOTIFY modelsChanged)

public:
    // Takes what it is handed as is; the picker may be null.
    Backend(Transcriber *transcriber, ModelStore *models, FolderPicker *picker, const Job::Tools &tools = {},
            const QString &settingsFile = {}, QObject *parent = nullptr);

    bool transcript() const { return m_options.transcript; }
    // On whenever there is a transcript, which is made from it.
    bool audio() const { return m_options.wantsSound(); }
    bool video() const { return m_options.video; }
    bool keepAudio() const { return m_options.keepAudio; }
    QString model() const { return m_options.model; }
    bool speakers() const { return m_options.speakers; }
    bool markdown() const { return m_options.formats.testFlag(TranscriptFormat::Markdown); }
    bool text() const { return m_options.formats.testFlag(TranscriptFormat::Text); }
    bool subtitles() const { return m_options.formats.testFlag(TranscriptFormat::Subtitles); }
    bool timestamps() const { return m_options.timestamps; }
    int maxResolution() const { return m_options.maxResolution; }
    bool compatible() const { return m_options.compatible; }
    bool canStart() const { return m_options.wantsAnything(); }
    QString outputDirectory() const { return m_options.outputDirectory; }
    void setTranscript(bool on);
    void setAudio(bool on);
    void setVideo(bool on);
    void setKeepAudio(bool on);
    void setModel(const QString &key);
    void setSpeakers(bool on);
    void setMarkdown(bool on) { setFormat(TranscriptFormat::Markdown, on); }
    void setText(bool on) { setFormat(TranscriptFormat::Text, on); }
    void setSubtitles(bool on) { setFormat(TranscriptFormat::Subtitles, on); }
    void setTimestamps(bool on);
    void setMaxResolution(int resolution);
    void setCompatible(bool on);

    bool running() const { return m_job.running(); }
    QString stage() const;
    double progress() const { return m_job.progress(); }
    QString title() const { return m_job.video().title; }
    QString failure() const { return m_job.failure(); }
    QStringList warnings() const { return m_job.warnings(); }
    QStringList transcriptPaths() const { return m_job.transcriptPaths(); }
    QString mediaPath() const { return m_job.mediaPath(); }
    QVariantList voices() const;
    QVariantList models() const;
    double modelProgress() const;
    int missingMegabytes() const;

    Q_INVOKABLE void start(const QString &url);
    Q_INVOKABLE void cancel() { m_job.cancel(); }
    Q_INVOKABLE void chooseFolder();
    // Names a voice in the files; two with one name become one.
    Q_INVOKABLE void nameVoice(int index, const QString &name);
    Q_INVOKABLE void downloadModel(const QString &key);
    Q_INVOKABLE void cancelModelDownload();
    Q_INVOKABLE void removeModel(const QString &key);
    Q_INVOKABLE void openTranscript();
    Q_INVOKABLE void openFolder();
    Q_INVOKABLE void copyTranscript();
    // The path with the home folder as "~", for showing.
    Q_INVOKABLE static QString shortPath(const QString &path);

signals:
    void optionsChanged();
    void jobChanged();
    void voicesChanged();
    void modelsChanged();
    void modelProgressChanged();
    void copied();
    void named();
    void problem(const QString &message);

private:
    void announce();
    void setFormat(TranscriptFormat format, bool on);
    // Changes a choice and remembers it for the next time.
    template <typename T> void choose(T &option, const T &value, const char *key);

    QSettings m_settings;
    ModelStore *m_models;
    FolderPicker *m_picker;
    JobOptions m_options;
    Job m_job;
    SpeakerNames m_names;
    QList<SpeakerSummary> m_voices;
    // Keeps the app alive while a job runs on after its window closed.
    std::unique_ptr<QEventLoopLocker> m_keepRunning;
};
