#pragma once

#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QTemporaryDir>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

#include "transcriber.h"
#include "videoinfo.h"

class ModelStore;
class QProcess;
class QThread;

struct JobOptions {
    QString url;
    bool transcript = true;
    bool audio = true;
    bool video = false;
    // With a transcript and no video, whether the audio stays afterwards.
    bool keepAudio = true;
    QString outputDirectory;
    QString language; // empty: what the video says, or else detected

    // A transcript is made from the sound, so asking for one asks for that too.
    bool wantsSound() const { return audio || transcript; }
    bool wantsAnything() const { return transcript || audio || video; }
    bool discardsAudio() const { return transcript && !video && !keepAudio; }

    static QString defaultOutputDirectory();
};

// One link, from pasted to done: look it up, download it, transcribe it, write
// the files. The window and the command line both drive this.
class Job : public QObject {
    Q_OBJECT

public:
    enum Stage { Idle, LookingUp, Downloading, FetchingModel, Preparing, Transcribing, Done, Failed, Cancelled };
    Q_ENUM(Stage)

    // The programs it runs; tests put their own here.
    struct Tools {
        QString ytDlp = "yt-dlp";
        QString ffmpeg = "ffmpeg";
    };

    Job(Transcriber *transcriber, ModelStore *models, const Tools &tools, QObject *parent = nullptr);
    ~Job() override;

    void start(const JobOptions &options);
    // Ends in Cancelled once what runs has stopped.
    void cancel();

    Stage stage() const { return m_stage; }
    bool running() const { return m_stage > Idle && m_stage < Done; }
    double progress() const { return m_progress; } // 0 to 1, or -1 when unknown
    const VideoInfo &video() const { return m_video; }
    const JobOptions &options() const { return m_options; }
    QString transcriptPath() const { return m_transcriptPath; }
    QString mediaPath() const { return m_mediaPath; }
    QString language() const { return m_language; }
    QString failure() const { return m_failure; }
    QStringList warnings() const { return m_warnings; }

    static QStringList downloadArguments(const JobOptions &options, const QString &baseName,
                                         const QString &workDirectory, const QString &infoFile);
    // The reason in what yt-dlp printed, without its own prefixes.
    static QString ytDlpError(const QString &output);

signals:
    void changed();
    // Once per start(), with stage() being Done, Failed or Cancelled.
    void ended();

private:
    using Finished = std::function<void(bool ok, const QByteArray &output, const QString &errors)>;

    void run(const QString &program, const QStringList &arguments, Finished finished,
             std::function<void(const QByteArray &line)> onLine = {});
    void lookUp();
    void download();
    void fetchModel();
    void prepare();
    void transcribe();
    void write(const Transcript &transcript);
    void setStage(Stage stage);
    void setProgress(double progress);
    void fail(const QString &reason);
    void end(Stage stage);
    void stopProcess();
    QString existingMedia(const QString &baseName) const;
    QString baseName() const;

    Transcriber *m_transcriber;
    ModelStore *m_models;
    Tools m_tools;

    Stage m_stage = Idle;
    double m_progress = -1;
    JobOptions m_options;
    VideoInfo m_video;
    QString m_transcriptPath, m_mediaPath, m_language, m_failure;
    QStringList m_warnings;
    bool m_reusedMedia = false;

    std::unique_ptr<QTemporaryDir> m_work;
    QPointer<QProcess> m_process;
    QThread *m_thread = nullptr;
    std::vector<qint16> m_pcm;
    std::atomic<bool> m_cancel{false};
};
