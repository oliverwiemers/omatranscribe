#pragma once

#include <QObject>
#include <QStringList>
#include <QTemporaryDir>
#include <atomic>
#include <functional>
#include <memory>

#include "command.h"
#include "logins.h"
#include "render.h"
#include "transcriber.h"
#include "videoinfo.h"

class ModelStore;
class QThread;
class Sound;

struct JobOptions {
    QString url; // or the path of a file of one's own
    Login login; // for YouTube
    bool transcript = true;
    bool audio = true;
    bool video = false;
    // With a transcript and no video, whether the audio stays afterwards.
    bool keepAudio = true;
    QString outputDirectory;
    QString language; // empty: what the video says, or else detected

    QString model = "whisper";
    bool speakers = true;
    TranscriptFormats formats = TranscriptFormat::Markdown;
    bool timestamps = true;

    int maxResolution = 1080; // 0 for the best there is
    // H.264 and AAC in MP4, which plays everywhere, rather than the smallest files.
    bool compatible = false;

    // A transcript is made from the sound, so asking for one asks for that too.
    bool wantsSound() const { return audio || transcript; }
    bool wantsAnything() const { return transcript ? formats.toInt() != 0 : audio || video; }
    // The keys of the models it takes.
    QStringList models() const;
    bool discardsAudio() const { return transcript && !video && !keepAudio; }
    // The same for a file of one's own, of which a transcript is all there is
    // to get.
    JobOptions forFile() const;

    static QString defaultOutputDirectory();
};

// One link, from pasted to done: look it up, download it, transcribe it, write
// the files. Or one file, which is only read. The window and the command line
// both drive this.
class Job : public QObject {
    Q_OBJECT

public:
    // Waiting is where one that was only to load its video stays until goOn().
    enum Stage { Idle, LookingUp, Downloading, Waiting, FetchingModel, Preparing, Transcribing, FindingSpeakers, Done, Failed, Cancelled };
    Q_ENUM(Stage)

    // The programs it runs; tests put their own here.
    struct Tools {
        QString ytDlp = "yt-dlp";
        QString ffmpeg = "ffmpeg";
        QString ffprobe = "ffprobe";
    };

    Job(Transcriber *transcriber, ModelStore *models, const Tools &tools, QObject *parent = nullptr);
    ~Job() override;

    void start(const JobOptions &options);
    // Does what comes before transcribing, which is mostly waiting for the site,
    // so that another job can transcribe in the meantime.
    void startAhead(const JobOptions &options);
    void goOn();
    // Ends in Cancelled once what runs has stopped.
    void cancel();

    Stage stage() const { return m_stage; }
    bool running() const { return m_stage > Idle && m_stage < Done; }
    double progress() const { return m_progress; } // 0 to 1, or -1 when unknown
    const VideoInfo &video() const { return m_video; }
    const JobOptions &options() const { return m_options; }
    // One for each format, Markdown first.
    const QStringList &transcriptPaths() const { return m_transcriptPaths; }
    // Without their speakers' names, which are beside it: "Speaker 1" and so on.
    const Transcript &transcript() const { return m_transcript; }
    QStringList speakerNames() const;
    // What it saved, so nothing for a file of one's own.
    QString mediaPath() const { return m_mediaPath; }
    QString language() const { return m_transcript.language; }
    QString failure() const { return m_failure; }
    // It failed because the link leads to many videos, or the path to a folder.
    bool isCollection() const { return m_isCollection; }
    // It failed at something that would fail the next video too.
    bool isStuck() const { return m_isStuck; }
    // It failed because nobody answered, and left nothing behind.
    bool isOffline() const { return m_isOffline; }
    // It had no login, and failed at something that may take one.
    bool wantsLogin() const { return m_wantsLogin; }
    QStringList warnings() const { return m_warnings; }

    // name is the file's, without an ending. inPieces is what the probe says.
    static QStringList downloadArguments(const JobOptions &options, const QString &name, const QString &workDirectory,
                                         const QString &infoFile, bool inPieces = false);

signals:
    void changed();
    // Once per start(), with stage() being Done, Failed or Cancelled.
    void ended();

private:
    // Runs a program, and then goes on with finished unless the job was cancelled.
    void run(const QString &program, const QStringList &arguments, Command::Finished finished, Command::Line onLine = {});
    // Does the work on a thread, and then goes on here unless it was cancelled.
    void inBackground(std::function<void()> work, std::function<void()> then);
    Transcriber::Progress progressFromThread(Stage stage);
    void begin(const JobOptions &options);
    void lookUp();
    void lookAtFile();
    void chooseMedia();
    void useOrDownload(const QString &name);
    void download(const QString &name);
    void loaded();
    void fetchModel();
    void prepare();
    void transcribe();
    void findSpeakers();
    void write();
    void setStage(Stage stage);
    void setProgress(double progress);
    void fail(const QString &reason, bool stuck = false);
    // Fails, and is true, if the program isn't there.
    bool lacks(const QString &program, const QString &name);
    // Fails, and is true, if yt-dlp couldn't use the login.
    bool lostLogin(const QString &errors);
    // With what yt-dlp said.
    void failedToLoad(const QString &errors);
    void end(Stage stage);
    QString baseName() const;
    QString existingMedia(const QString &name) const;

    Transcriber *m_transcriber;
    ModelStore *m_models;
    Tools m_tools;

    Stage m_stage = Idle;
    double m_progress = -1;
    JobOptions m_options;
    VideoInfo m_video;
    Transcript m_transcript;
    QString m_mediaPath, m_failure;
    QStringList m_transcriptPaths, m_warnings;
    bool m_ahead = false, m_isCollection = false, m_isStuck = false, m_isOffline = false, m_wantsLogin = false,
         m_inPieces = false;

    std::unique_ptr<QTemporaryDir> m_work;
    Command m_command;
    QThread *m_thread = nullptr;
    std::unique_ptr<Sound> m_sound;
    std::atomic<bool> m_cancel{false};
};
