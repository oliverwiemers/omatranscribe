#pragma once

#include <QEventLoopLocker>
#include <QObject>
#include <QSettings>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <memory>

#include "background.h"
#include "collection.h"
#include "history.h"
#include "job.h"
#include "joiner.h"
#include "knownlists.h"
#include "localfiles.h"
#include "queue.h"
#include "speakernames.h"
#include "transcriptsearch.h"
#include "unfinished.h"
#include "videolist.h"

class FilePicker;
class ModelStore;

// What the window shows and does: the choices, and one link at a time, which
// leads to a video or to a list of them. The user's own files can take its place.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool transcript READ transcript WRITE setTranscript NOTIFY optionsChanged)
    Q_PROPERTY(bool audio READ audio WRITE setAudio NOTIFY optionsChanged)
    Q_PROPERTY(bool video READ video WRITE setVideo NOTIFY optionsChanged)
    Q_PROPERTY(bool keepAudio READ keepAudio WRITE setKeepAudio NOTIFY optionsChanged)
    Q_PROPERTY(QString model READ model WRITE setModel NOTIFY optionsChanged)
    // The code of the language spoken; empty to go by the video. Not remembered,
    // because the next video may be in another.
    Q_PROPERTY(QString language READ language WRITE setLanguage NOTIFY optionsChanged)
    Q_PROPERTY(bool speakers READ speakers WRITE setSpeakers NOTIFY optionsChanged)
    Q_PROPERTY(bool markdown READ markdown WRITE setMarkdown NOTIFY optionsChanged)
    Q_PROPERTY(bool text READ text WRITE setText NOTIFY optionsChanged)
    Q_PROPERTY(bool subtitles READ subtitles WRITE setSubtitles NOTIFY optionsChanged)
    Q_PROPERTY(bool timestamps READ timestamps WRITE setTimestamps NOTIFY optionsChanged)
    Q_PROPERTY(int maxResolution READ maxResolution WRITE setMaxResolution NOTIFY optionsChanged)
    Q_PROPERTY(bool compatible READ compatible WRITE setCompatible NOTIFY optionsChanged)
    // The key of the browser profile whose YouTube login is used; empty for none.
    Q_PROPERTY(QString login READ login WRITE setLogin NOTIFY optionsChanged)
    // Those to choose from, as { key, label }; none before findLogins().
    Q_PROPERTY(QVariantList logins READ logins NOTIFY loginsChanged)
    // Nowhere when no browser is signed in, or as in LoginCheck::State.
    Q_PROPERTY(QString loginState READ loginState NOTIFY loginChecked)
    Q_PROPERTY(QString loginProblem READ loginProblem NOTIFY loginChecked)
    Q_PROPERTY(bool canStart READ canStart NOTIFY optionsChanged)
    Q_PROPERTY(QString outputDirectory READ outputDirectory NOTIFY optionsChanged)
    Q_PROPERTY(bool running READ running NOTIFY jobChanged)
    // One word per Job::Stage, which the window puts into the user's language.
    // With a list there are also Listing, Listed, and Pausing between two videos,
    // or Offline while the network is gone.
    Q_PROPERTY(QString stage READ stage NOTIFY jobChanged)
    Q_PROPERTY(double progress READ progress NOTIFY jobChanged)
    Q_PROPERTY(QString title READ title NOTIFY jobChanged)
    Q_PROPERTY(QString failure READ failure NOTIFY jobChanged)
    Q_PROPERTY(QStringList warnings READ warnings NOTIFY jobChanged)
    Q_PROPERTY(QStringList transcriptPaths READ transcriptPaths NOTIFY jobChanged)
    Q_PROPERTY(QString mediaPath READ mediaPath NOTIFY jobChanged)
    // The list a playlist or channel led to, or a folder, or several files; and
    // whether there is one.
    Q_PROPERTY(VideoList *list READ list CONSTANT)
    Q_PROPERTY(bool listed READ listed NOTIFY listChanged)
    // It is of the user's own files.
    Q_PROPERTY(bool listOfFiles READ listOfFiles NOTIFY listChanged)
    Q_PROPERTY(QString listTitle READ listTitle NOTIFY listChanged)
    // Loading it broke off, so there may be more than it shows.
    Q_PROPERTY(bool listIncomplete READ listIncomplete NOTIFY listChanged)
    // Where its videos go, inside the output directory.
    Q_PROPERTY(QString listFolder READ listFolder NOTIFY listChanged)
    // How the list is getting on, as { position, count, saved, skipped, failed, left, index };
    // the count is 0 before it was started, and left, in milliseconds, is -1 while unknown.
    Q_PROPERTY(QVariantMap listProgress READ listProgress NOTIFY jobChanged)
    // The latest list that didn't get to its end, as { title, done, count,
    // files, login }; empty when there is none. files tells that it is of one's
    // own, and login names the browser it used, which isn't chosen by itself.
    Q_PROPERTY(QVariantMap unfinished READ unfinished NOTIFY unfinishedChanged)
    // Changes when doneBefore() may have another answer.
    Q_PROPERTY(int historyRevision READ historyRevision NOTIFY historyChanged)
    Q_PROPERTY(TranscriptSearch *search READ search CONSTANT)
    Q_PROPERTY(Joiner *joiner READ joiner CONSTANT)
    // The voices in the transcript, as { name, share, sample }; for one of a list
    // after showVoices().
    Q_PROPERTY(QVariantList voices READ voices NOTIFY voicesChanged)
    // The video of the list they are from.
    Q_PROPERTY(QString voicesTitle READ voicesTitle NOTIFY voicesChanged)
    // Who talks most in that one, if they were named and may be in others too.
    Q_PROPERTY(QString mainName READ mainName NOTIFY voicesChanged)
    Q_PROPERTY(bool namingAll READ namingAll NOTIFY voicesChanged)
    // The speech models, as { key, megabytes, present, downloading }.
    Q_PROPERTY(QVariantList models READ models NOTIFY modelsChanged)
    Q_PROPERTY(double modelProgress READ modelProgress NOTIFY modelProgressChanged)
    // What the next transcript has to download first, or 0.
    Q_PROPERTY(int missingMegabytes READ missingMegabytes NOTIFY modelsChanged)

public:
    // Takes what it is handed as is; the picker may be null.
    Backend(Transcriber *transcriber, ModelStore *models, FilePicker *picker, const Job::Tools &tools = {},
            const QString &settingsFile = {}, QObject *parent = nullptr);

    bool transcript() const { return m_options.transcript; }
    // On whenever there is a transcript, which is made from it.
    bool audio() const { return m_options.wantsSound(); }
    bool video() const { return m_options.video; }
    bool keepAudio() const { return m_options.keepAudio; }
    QString model() const { return m_options.model; }
    QString language() const { return m_options.language; }
    bool speakers() const { return m_options.speakers; }
    bool markdown() const { return m_options.formats.testFlag(TranscriptFormat::Markdown); }
    bool text() const { return m_options.formats.testFlag(TranscriptFormat::Text); }
    bool subtitles() const { return m_options.formats.testFlag(TranscriptFormat::Subtitles); }
    bool timestamps() const { return m_options.timestamps; }
    int maxResolution() const { return m_options.maxResolution; }
    bool compatible() const { return m_options.compatible; }
    QString login() const { return m_options.login.key; }
    QVariantList logins() const;
    QString loginState() const;
    QString loginProblem() const { return m_loginCheck.problem(); }
    bool canStart() const { return m_options.wantsAnything(); }
    QString outputDirectory() const { return m_options.outputDirectory; }
    void setTranscript(bool on);
    void setAudio(bool on);
    void setVideo(bool on);
    void setKeepAudio(bool on);
    void setModel(const QString &key);
    void setLanguage(const QString &code);
    void setSpeakers(bool on);
    void setMarkdown(bool on) { setFormat(TranscriptFormat::Markdown, on); }
    void setText(bool on) { setFormat(TranscriptFormat::Text, on); }
    void setSubtitles(bool on) { setFormat(TranscriptFormat::Subtitles, on); }
    void setTimestamps(bool on);
    void setMaxResolution(int resolution);
    void setCompatible(bool on);
    // Not remembered: an account shouldn't be put to use unasked.
    void setLogin(const QString &key);

    bool running() const { return working() || (m_compared == Compared::UnderWay && (m_loadingShows || startsNext())); }
    QString stage() const;
    double progress() const { return m_queue.state() == Queue::Pausing ? -1 : job().progress(); }
    QString title() const;
    QString failure() const;
    // These are about a single video; a list has its folder instead.
    QStringList warnings() const { return listed() ? QStringList() : m_job.warnings(); }
    QStringList transcriptPaths() const { return listed() ? QStringList() : m_job.transcriptPaths(); }
    QString mediaPath() const { return listed() ? QString() : m_job.mediaPath(); }
    VideoList *list() { return &m_list; }
    bool listed() const { return !m_listUrl.isEmpty() || !m_listFiles.isEmpty(); }
    bool listOfFiles() const { return !m_listFiles.isEmpty() || isLocal(m_listUrl); }
    bool listIncomplete() const { return listed() && m_reader.failure().isEmpty() && !m_reader.gap().isEmpty(); }
    QString listTitle() const { return m_listFiles.isEmpty() ? m_reader.collection().title : tr("Chosen files"); }
    QString listFolder() const { return m_listFolder; }
    QVariantMap listProgress() const;
    QVariantMap unfinished() const { return m_unfinished; }
    int historyRevision() const { return m_history.revision(); }
    TranscriptSearch *search() { return &m_search; }
    Joiner *joiner() { return &m_joiner; }
    QVariantList voices() const;
    QString voicesTitle() const { return m_list.titleAt(m_voicesPlace); }
    QString mainName() const;
    bool namingAll() const { return !m_nameForAll.isEmpty(); }
    QVariantList models() const;
    double modelProgress() const;
    int missingMegabytes() const;

    // Looks for browsers that are signed in to YouTube. Only when asked: they
    // are nobody's business otherwise.
    Q_INVOKABLE void findLogins();
    // Starts what is ticked if the link's list is already here, or else looks
    // the link up. playlist is for one that isInPlaylist(): all of it is meant.
    // The list of chosen files goes with an empty link.
    Q_INVOKABLE void start(const QString &link, bool playlist = false);
    Q_INVOKABLE bool isListed(const QString &link, bool playlist) const;
    Q_INVOKABLE static bool isInPlaylist(const QString &link);
    // Whether that is the path of a file or folder rather than a link.
    Q_INVOKABLE static bool isLocal(const QString &link);
    // What was made of this video or file before, as { day, formats, folder };
    // the folder is empty when that is gone, and all of it when there is none.
    Q_INVOKABLE QVariantMap doneBefore(const QString &link) const;
    Q_INVOKABLE void openDoneBefore(const QString &link);
    // Whether that is the one video or file that was started last.
    Q_INVOKABLE bool isCurrent(const QString &link) const;
    // What was dropped, chosen or opened with the app: one link or file goes
    // into the link field, and of several files there is a list at once.
    Q_INVOKABLE void take(const QStringList &sources);
    Q_INVOKABLE void chooseFiles();
    // Goes on with the unfinished list, with the choices it was started with, or
    // forgets about it. What is saved stays either way.
    Q_INVOKABLE void resume();
    Q_INVOKABLE void dismissUnfinished();
    // Reads all of the list again.
    Q_INVOKABLE void reload();
    Q_INVOKABLE void cancel();
    // The transcript, or else the media, of a video in the list.
    Q_INVOKABLE void openVideo(int row);
    Q_INVOKABLE void chooseFolder();
    // The languages a model knows, as { code, name }, the user's own first.
    Q_INVOKABLE static QVariantList languages(const QString &model, const QString &own);
    // Makes the voices those of a video in the list.
    Q_INVOKABLE void showVoices(int row);
    // Names a voice in the files; two with one name become one.
    Q_INVOKABLE void nameVoice(int index, const QString &name);
    // Gives the mainName to the main voice of the list's other transcripts.
    Q_INVOKABLE void nameInAll();
    Q_INVOKABLE void downloadModel(const QString &key);
    Q_INVOKABLE void cancelModelDownload();
    Q_INVOKABLE void removeModel(const QString &key);
    Q_INVOKABLE void openTranscript();
    Q_INVOKABLE void openFolder();
    Q_INVOKABLE void copyTranscript();
    // The path with the home folder as "~", for showing.
    Q_INVOKABLE static QString shortPath(const QString &path) { return ::shortPath(path); }

signals:
    // This is to go into the link field. With playlist it is all of the one the
    // video is in that is meant.
    void taken(const QString &link, bool playlist = false);
    void optionsChanged();
    void jobChanged();
    void listChanged();
    void unfinishedChanged();
    void historyChanged();
    void voicesChanged();
    void modelsChanged();
    void modelProgressChanged();
    void loginsChanged();
    void loginChecked();
    void copied();
    void named();
    void namedInAll(int count);
    void problem(const QString &message);

private:
    // Whether the ticks go by what is in the list's folder.
    enum class Compared { No, UnderWay, Yes };
    struct Comparison;

    // Something is being got, or a list read from its site.
    bool working() const { return m_job.running() || m_second.running() || m_queue.running() || m_reader.running(); }
    // Someone wants the list started, which has to wait for its folder.
    bool startsNext() const { return m_startsNext || m_resuming; }
    // The one that is at it, or was last.
    const Job &job() const { return listed() ? *m_queue.job() : m_job; }
    // Reading the list is the last thing that happened, and it went wrong. There
    // may be videos to start all the same.
    bool listFailed() const { return m_queue.state() == Queue::Idle && !m_reader.failure().isEmpty(); }
    void readList(const QString &url, const QStringList &files = {}, bool anew = false);
    void startList(const QList<int> &places, const JobOptions &options, const std::shared_ptr<const SavedFiles> &justRead = {});
    // Takes note of what is in these folders, unless it did before.
    void learnFrom(const QStringList &folders);
    void findUnfinished();
    // Makes room for another link or list.
    void forgetList();
    void clearVoices();
    void nameNext();
    // Finds out what of the list is done. Until that is known none of it can be
    // started; loading tells to show it as such at once.
    void compareList(bool loading = false);
    void readListFolder();
    void compared(Comparison &found);
    void stopComparing();
    const History::Entry *historyOf(const QString &link) const;
    // Everything asked for has come to an end, one way or the other.
    void ended();
    void announce();
    void setFormat(TranscriptFormat format, bool on);
    // Changes a choice and remembers it for the next time.
    template <typename T> void choose(T &option, const T &value, const char *key);

    QSettings m_settings;
    ModelStore *m_models;
    FilePicker *m_picker;
    JobOptions m_options;
    Job m_job, m_second;
    Queue m_queue;
    CollectionReader m_reader;
    KnownLists m_known;
    LoginCheck m_loginCheck;
    QList<Login> m_logins;
    bool m_loginsSought = false;
    VideoList m_list;
    QString m_listUrl, m_listFolder;
    QStringList m_listFiles; // chosen, instead of an url
    // The list is for a link that led to a single video too.
    bool m_listOnRequest = false;
    History m_history;
    UnfinishedRuns m_runs;
    QString m_unfinishedKey;
    QVariantMap m_unfinished;
    TranscriptSearch m_search;
    Joiner m_joiner;
    SpeakerNames m_names;
    QList<Voice> m_voices;
    int m_voicesPlace = -1; // in the list
    // What nameInAll() still has to do.
    QString m_nameForAll;
    QList<QStringList> m_toName;
    int m_namedCount = 0;
    // Keeps the app alive while a job runs on after its window closed.
    std::unique_ptr<QEventLoopLocker> m_keepRunning;

    // Folders may hold thousands of transcripts, so they are read beside the
    // window. The history comes first, because the others go by it.
    QStringList m_toLearn;
    Compared m_compared = Compared::No;
    JobOptions m_comparedWith;
    // It takes long enough to be worth telling.
    bool m_loadingShows = false;
    QTimer m_patience;
    // What was asked for meanwhile: to start what is ticked, or to go on with this.
    bool m_startsNext = false;
    std::unique_ptr<Run> m_resuming;
    // Last, so that they have ended before anything else here is gone.
    Background m_learning, m_seeking, m_comparing;
};
