#include "backend.h"

#include <QClipboard>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocale>
#include <QMetaEnum>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QWindow>
#include <algorithm>

#include "filepicker.h"
#include "languages.h"
#include "modelstore.h"
#include "savedfiles.h"

namespace {

// How long the window waits before it says that it is loading. Most folders are
// read by then, and nothing flickers.
constexpr int kPatienceMs = 300;

// It was done since the list was started, also if it isn't in its folder anymore.
bool wasDone(const History &history, const Run &run, const ListedVideo &video) {
    const History::Entry *entry = history.find(video);
    return entry && entry->when >= run.started && entry->covers(run.options, video);
}

} // namespace

// What reading the list's folder came to.
struct Backend::Comparison {
    QString folder;
    std::shared_ptr<const SavedFiles> files; // none when there is nothing to look for
    History history;
};

Backend::Backend(Transcriber *transcriber, ModelStore *models, FilePicker *picker, const Job::Tools &tools,
                 const QString &settingsFile, QObject *parent)
    : QObject(parent),
      m_settings(settingsFile.isEmpty()
                     ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/omatranscribe/settings.ini"
                     : settingsFile,
                 QSettings::IniFormat),
      m_models(models), m_picker(picker), m_job(transcriber, models, tools), m_second(transcriber, models, tools),
      m_queue(&m_job, &m_second), m_reader(tools.ytDlp),
      m_known(settingsFile.isEmpty() ? QString() : QFileInfo(settingsFile).path() + "/lists"), m_loginCheck(tools.ytDlp),
      m_history(settingsFile.isEmpty() ? QString() : QFileInfo(settingsFile).path() + "/history.jsonl"),
      m_runs(settingsFile.isEmpty() ? QString() : QFileInfo(settingsFile).path() + "/unfinished") {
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
    m_options.keepAudio = m_settings.value("keepAudio", m_options.keepAudio).toBool();
    m_list.setFinished(VideoList::Finished(std::clamp(m_settings.value("finishedVideos").toInt(), 0, int(VideoList::Hidden))));
    connect(&m_list, &VideoList::finishedChanged, this, [this] { m_settings.setValue("finishedVideos", int(m_list.finished())); });

    connect(this, &Backend::optionsChanged, this, &Backend::modelsChanged);
    connect(this, &Backend::optionsChanged, this, [this] { compareList(); });
    m_patience.setSingleShot(true);
    m_patience.setInterval(kPatienceMs);
    connect(&m_patience, &QTimer::timeout, this, [this] {
        m_loadingShows = true;
        emit jobChanged();
    });
    m_search.setFolder(m_options.outputDirectory);
    connect(this, &Backend::optionsChanged, this, [this] { m_search.setFolder(m_options.outputDirectory); });
    connect(&m_joiner, &Joiner::failed, this, [this](const QString &reason) { emit problem(tr("Saving failed: %1").arg(reason)); });
    connect(m_models, &ModelStore::changed, this, &Backend::modelsChanged);
    connect(m_models, &ModelStore::progressed, this, &Backend::modelProgressChanged);
    connect(m_models, &ModelStore::failed, this, [this](const QString &reason) {
        // A job says so itself.
        if (!running())
            emit problem(reason);
    });
    for (Job *each : {&m_job, &m_second})
        connect(each, &Job::changed, this, [this, each] {
            if (each == &job())
                emit jobChanged();
        });
    connect(&m_job, &Job::ended, this, [this] {
        // One of a list; the queue tells about those.
        if (listed())
            return;
        if (m_job.isCollection())
            return readList(m_job.options().url);
        m_history.add(m_job);
        emit historyChanged();
        m_names = SpeakerNames(m_job.transcriptPaths(), m_job.speakerNames());
        for (const SpeakerSummary &speaker : summarizeSpeakers(m_job.transcript()))
            m_voices << Voice{{}, speaker.talkMs, speaker.sample};
        emit voicesChanged();
        ended();
    });

    connect(&m_loginCheck, &LoginCheck::changed, this, &Backend::loginChecked);
    connect(&m_reader, &CollectionReader::grew, this, [this] {
        const bool first = m_list.total() == 0;
        m_list.grow(m_reader.collection());
        if (first)
            emit listChanged();
    });
    connect(&m_reader, &CollectionReader::ended, this, [this] {
        compareList(true);
        // Whether something is missing from it is known before its folder is read,
        // and holds for whoever doesn't wait for that.
        emit listChanged();
        emit jobChanged();
        m_keepRunning.reset();
    });

    connect(&m_queue, &Queue::changed, this, &Backend::jobChanged);
    connect(&m_queue, &Queue::started, this, [this](int place) { m_list.setState(place, VideoList::Working); });
    connect(&m_queue, &Queue::skippedOne, this, [this](int place) { m_list.setState(place, VideoList::There); });
    connect(&m_queue, &Queue::finishedOne, this, [this](int place) {
        m_list.setTitle(place, job().video().title);
        if (job().stage() == Job::Done) {
            const ListedVideo &video = m_queue.collection().videos[place];
            m_history.add(job(), video.url);
            if (const History::Entry *entry = m_history.find(video))
                m_list.setKinds(place, entry->kinds);
            if (job().transcriptPaths().value(0).endsWith(".md"))
                m_list.setSpeakers(place, int(job().speakerNames().size()));
            m_list.setState(place, VideoList::There, job().warnings().join(' '));
        } else
            m_list.setState(place, VideoList::Failed, job().failure());
    });
    connect(&m_queue, &Queue::ended, this, [this] {
        // The one it was stopped at.
        if (m_queue.state() == Queue::Cancelled && m_list.currentRow() >= 0)
            m_list.setState(m_list.placeOf(m_list.currentRow()), VideoList::Open);
        m_runs.end(m_queue.state() == Queue::Done);
        findUnfinished();
        ended();
    });
    if (m_picker) {
        connect(m_picker, &FilePicker::filesChosen, this, &Backend::take);
        connect(m_picker, &FilePicker::folderChosen, this, [this](const QString &folder) {
            m_options.outputDirectory = folder;
            m_settings.setValue("outputDirectory", folder);
            learnFrom({folder});
            emit optionsChanged();
        });
        connect(m_picker, &FilePicker::failed, this, &Backend::problem);
    }
    learnFrom({JobOptions::defaultOutputDirectory(), m_options.outputDirectory});
}

// The window doesn't wait for this: the first time it looks at every file there is.
void Backend::learnFrom(const QStringList &folders) {
    // What it is at already is still to be learned if it is told to stop.
    m_toLearn += folders;
    m_toLearn.removeDuplicates();
    auto history = std::make_shared<History>(m_history);
    m_learning.start(
        [history, folders = m_toLearn](const std::atomic<bool> &cancel) {
            history->refresh();
            for (const QString &folder : folders)
                history->learnFrom(folder, &cancel);
        },
        [this, history] {
            m_toLearn.clear();
            m_history.takeOver(std::move(*history));
            emit historyChanged();
            findUnfinished();
            if (m_compared == Compared::UnderWay)
                readListFolder();
        });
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

template <typename T> void Backend::choose(T &option, const T &value, const char *key) {
    option = value;
    m_settings.setValue(key, value);
    emit optionsChanged();
}

void Backend::setKeepAudio(bool on) { choose(m_options.keepAudio, on, "keepAudio"); }

void Backend::setModel(const QString &key) {
    const QList<Language> known = languagesOf(key, {});
    if (std::none_of(known.begin(), known.end(), [this](const Language &each) { return each.code == m_options.language; }))
        m_options.language.clear();
    choose(m_options.model, key, "model");
}

void Backend::setLanguage(const QString &code) {
    m_options.language = code;
    emit optionsChanged();
}

QVariantList Backend::languages(const QString &model, const QString &own) {
    QVariantList list;
    for (const Language &language : languagesOf(model, own.section('-', 0, 0)))
        list << QVariantMap{{"code", language.code}, {"name", language.name}};
    return list;
}

void Backend::setSpeakers(bool on) { choose(m_options.speakers, on, "speakers"); }
void Backend::setTimestamps(bool on) { choose(m_options.timestamps, on, "timestamps"); }
void Backend::setMaxResolution(int resolution) { choose(m_options.maxResolution, resolution, "maxResolution"); }
void Backend::setCompatible(bool on) { choose(m_options.compatible, on, "compatible"); }

void Backend::setLogin(const QString &key) {
    m_options.login = loginNamed(m_logins, key);
    // Also when it is the same one: choosing it again is how to try again.
    m_loginCheck.start(m_options.login);
    emit optionsChanged();
}

QVariantList Backend::logins() const {
    QVariantList list;
    for (const Login &login : m_logins)
        list << QVariantMap{{"key", login.key}, {"label", login.label()}};
    return list;
}

QString Backend::loginState() const {
    if (m_loginsSought && m_logins.isEmpty())
        return "Nowhere";
    return QString::fromLatin1(QMetaEnum::fromType<LoginCheck::State>().valueToKey(m_loginCheck.state()));
}

void Backend::findLogins() {
    if (running())
        return;
    m_logins = ::findLogins();
    m_loginsSought = true;
    // The same profile may go by another key now, or be signed out.
    if (m_options.login) {
        const QString cookies = m_options.login.cookies;
        const auto same = std::find_if(m_logins.begin(), m_logins.end(), [&](const Login &login) { return login.cookies == cookies; });
        if (same == m_logins.end())
            setLogin({});
        else
            m_options.login = *same;
        emit optionsChanged();
    }
    emit loginsChanged();
    emit loginChecked();
}

void Backend::setFormat(TranscriptFormat format, bool on) {
    m_options.formats.setFlag(format, on);
    m_settings.setValue("formats", m_options.formats.toInt());
    emit optionsChanged();
}

QString Backend::stage() const {
    if (listed()) {
        if (m_reader.running() || (m_compared == Compared::UnderWay && m_loadingShows))
            return "Listing";
        if (listFailed())
            return m_reader.stopped() ? "Cancelled" : "Failed";
        switch (m_queue.state()) {
        case Queue::Idle:
            return "Listed";
        case Queue::Working:
            // Between two, the job still says how the last one ended.
            if (!job().running())
                return listOfFiles() ? "Preparing" : "LookingUp";
            break;
        case Queue::Pausing:
            return m_queue.isOffline() ? "Offline" : "Pausing";
        case Queue::Done:
            return "Done";
        case Queue::Failed:
            return "Failed";
        case Queue::Cancelled:
            return "Cancelled";
        }
    }
    return QString::fromLatin1(QMetaEnum::fromType<Job::Stage>().valueToKey(job().stage()));
}

QString Backend::title() const {
    if (!listed())
        return m_job.video().title;
    if (!m_queue.running())
        return listTitle();
    const ListedVideo video = m_queue.collection().videos.value(m_queue.place());
    return job().running() && !job().video().title.isEmpty() ? job().video().title
        : video.title.isEmpty()                              ? video.url
                                                             : video.title;
}

QString Backend::failure() const {
    const bool ofList = listed() && listFailed();
    const QString reason = ofList ? m_reader.failure() : listed() ? m_queue.failure() : m_job.failure();
    if (reason.isEmpty() || !(ofList ? m_reader.wantsLogin() : job().wantsLogin()))
        return reason;
    return reason + (reason.endsWith('.') ? " " : ". ")
        + tr("It may work with a login: choose a browser that is signed in to YouTube.");
}

QVariantMap Backend::listProgress() const {
    // While it is looked at again it isn't on its way.
    const bool loads = m_compared == Compared::UnderWay && m_loadingShows && !startsNext();
    return {{"position", m_queue.position()},
            {"count", listed() && !loads ? m_queue.count() : 0},
            {"saved", m_queue.saved()},
            {"skipped", m_queue.skipped()},
            {"failed", m_queue.failed()},
            {"left", m_queue.leftMs()},
            {"index", m_queue.indexPath()}};
}

QVariantList Backend::voices() const {
    qint64 total = 0;
    for (const Voice &voice : m_voices)
        total += voice.talk;
    QVariantList list;
    for (qsizetype i = 0; i < m_voices.size(); ++i)
        list << QVariantMap{{"name", m_names.names().value(i)},
                            {"share", total > 0 ? double(m_voices[i].talk) / double(total) : 0},
                            {"sample", m_voices[i].sample}};
    return list;
}

void Backend::clearVoices() {
    m_names = {};
    m_voices.clear();
    m_voicesPlace = -1;
    emit voicesChanged();
}

void Backend::showVoices(int row) {
    clearVoices();
    const int place = m_list.placeOf(row);
    if (place < 0)
        return;
    // Only the Markdown one tells who is in it.
    const QStringList paths = SavedFiles(m_listFolder).transcripts(m_reader.collection().videos[place]);
    if (!paths.value(0).endsWith(".md"))
        return;
    QString text;
    if (const QString reason = readText(paths.first(), &text); !reason.isEmpty()) {
        emit problem(reason);
        return;
    }
    m_voices = voicesIn(text);
    QStringList names;
    for (const Voice &voice : std::as_const(m_voices))
        names << voice.name;
    m_names = SpeakerNames(paths, names);
    m_voicesPlace = place;
    emit voicesChanged();
}

QString Backend::mainName() const {
    // Two of the voices may be one person by now.
    QList<Voice> people;
    for (qsizetype i = 0; i < m_voices.size(); ++i) {
        const QString name = m_names.names().value(i);
        const auto known = std::find_if(people.begin(), people.end(), [&](const Voice &each) { return each.name == name; });
        if (known == people.end())
            people << Voice{name, m_voices[i].talk, {}};
        else
            known->talk += m_voices[i].talk;
    }
    const int main = mainVoice(people);
    if (m_voicesPlace < 0 || main < 0 || isUnnamed(people[main].name))
        return {};
    const QList<int> places = m_list.withSpeakers();
    const bool alone = std::all_of(places.begin(), places.end(), [this](int place) { return place == m_voicesPlace; });
    return alone ? QString() : people[main].name;
}

void Backend::nameInAll() {
    if (namingAll() || mainName().isEmpty())
        return;
    const SavedFiles files(m_listFolder);
    for (const int place : m_list.withSpeakers())
        if (place != m_voicesPlace)
            m_toName << files.transcripts(m_reader.collection().videos[place]);
    m_nameForAll = mainName();
    m_namedCount = 0;
    emit voicesChanged();
    nameNext();
}

// One at a time, because there may be hundreds and the window is in use.
void Backend::nameNext() {
    QString reason;
    if (!m_toName.isEmpty()) {
        bool done = false;
        reason = nameMainVoice(m_toName.takeFirst(), m_nameForAll, &done);
        m_namedCount += done;
        if (reason.isEmpty())
            return QTimer::singleShot(0, this, &Backend::nameNext);
        m_toName.clear();
    }
    m_nameForAll.clear();
    emit voicesChanged();
    if (reason.isEmpty())
        emit namedInAll(m_namedCount);
    else
        emit problem(tr("Saving the transcript failed: %1").arg(reason));
}

void Backend::nameVoice(int index, const QString &name) {
    const QStringList before = m_names.names();
    if (const QString reason = m_names.rename(index, name); !reason.isEmpty())
        emit problem(tr("Saving the transcript failed: %1").arg(reason));
    else if (m_names.names() != before) {
        const QStringList now = m_names.names();
        m_list.setSpeakers(m_voicesPlace, int(QSet<QString>(now.begin(), now.end()).size()));
        // It may have been read just before.
        if (m_compared == Compared::UnderWay)
            readListFolder();
        emit named();
    }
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

bool Backend::isInPlaylist(const QString &link) { return ::isInPlaylist(normalizedUrl(link)); }

bool Backend::isLocal(const QString &link) { return ::isLocal(link); }

bool Backend::isListed(const QString &link, bool playlist) const {
    if (!listed() || m_list.total() == 0)
        return false;
    if (!m_listFiles.isEmpty())
        return link.trimmed().isEmpty();
    return (isLocal(link) ? localPath(link) : normalizedUrl(link)) == m_listUrl && (playlist || !m_listOnRequest);
}

const History::Entry *Backend::historyOf(const QString &link) const {
    const QString path = localPath(link);
    if (path.isEmpty())
        return m_history.find({}, normalizedUrl(link));
    return m_history.find(contentId(path), path);
}

QVariantMap Backend::doneBefore(const QString &link) const {
    const History::Entry *entry = historyOf(link);
    if (!entry)
        return {};
    const QMap<Kind, QString> files = entry->present();
    return {{"day", QLocale().toString(entry->when.date(), QLocale::ShortFormat)},
            {"formats", VideoList::labelOf(entry->kinds)},
            {"folder", files.isEmpty() ? QString() : ::shortPath(QFileInfo(files.first()).path())}};
}

bool Backend::isCurrent(const QString &link) const {
    return (isLocal(link) ? localPath(link) : normalizedUrl(link)) == m_job.options().url;
}

void Backend::openDoneBefore(const QString &link) {
    const History::Entry *entry = historyOf(link);
    if (const QMap<Kind, QString> files = entry ? entry->present() : QMap<Kind, QString>(); !files.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(files.first()));
}

void Backend::take(const QStringList &sources) {
    if (running())
        return;
    QStringList files;
    for (const QString &source : sources)
        if (const QString path = localPath(source); !path.isEmpty())
            files << path;
    if (files.size() > 1) {
        emit taken({});
        clearVoices();
        forgetList();
        m_keepRunning = std::make_unique<QEventLoopLocker>();
        return readList({}, files);
    }
    const QString link = files.isEmpty() ? normalizedUrl(sources.value(0)) : shortPath(files.first());
    if (link.isEmpty())
        return;
    emit taken(link);
    // What is in a folder can be shown right away, unlike with a link.
    if (QFileInfo(files.value(0)).isDir())
        start(link);
}

void Backend::start(const QString &link, bool playlist) {
    if (running())
        return;
    // Someone who signed out since would be taken for anyone, without a word.
    if (const Login login = m_options.login; login && !isLocal(link) && !link.trimmed().isEmpty()) {
        findLogins();
        if (!m_options.login) {
            emit problem(tr("The login from %1 couldn't be read.").arg(login.browser));
            return;
        }
    }
    clearVoices();
    if (isListed(link, playlist)) {
        if (m_compared == Compared::Yes) {
            if (m_list.ticked() > 0)
                startList(m_list.tickedPlaces(), m_options);
            return;
        }
        // Some of what is ticked may be done.
        if (m_compared == Compared::No)
            compareList();
        m_startsNext = true;
        emit jobChanged();
        return;
    }
    // Copied files, pasted.
    if (const QStringList lines = link.split('\n', Qt::SkipEmptyParts); lines.size() > 1 && std::all_of(lines.begin(), lines.end(), ::isLocal))
        return take(lines);
    m_keepRunning = std::make_unique<QEventLoopLocker>();
    forgetList();
    m_listOnRequest = playlist && isInPlaylist(link);
    emit listChanged();
    // That a channel is a list needn't be looked up.
    if (m_listOnRequest || !channelOf(normalizedUrl(link)).isEmpty())
        return readList(normalizedUrl(link));
    JobOptions options = m_options;
    options.url = link;
    m_job.start(options);
}

void Backend::startList(const QList<int> &places, const JobOptions &options, const std::shared_ptr<const SavedFiles> &justRead) {
    // That may be this one, and it looks again when this has ended.
    m_seeking.cancel();
    m_unfinishedKey.clear();
    m_unfinished.clear();
    emit unfinishedChanged();
    Run run{m_listUrl, m_listOnRequest, m_listFiles, m_reader.collection(), places, options, options.login.browser, QDateTime::currentDateTime()};
    run.options.login = {};
    m_runs.begin(run);
    m_keepRunning = std::make_unique<QEventLoopLocker>();
    m_queue.start(options, m_reader.collection(), places, justRead);
}

void Backend::findUnfinished() {
    // It gets here again once the history knows what was done.
    if (!m_toLearn.isEmpty())
        return;
    struct Found {
        QString key;
        QVariantMap latest;
        QStringList complete;
    };
    auto found = std::make_shared<Found>();
    const QDateTime now = QDateTime::currentDateTime();
    m_seeking.start(
        [found, folder = m_runs.folder(), history = m_history, chosen = tr("Chosen files")](const std::atomic<bool> &cancel) {
            const UnfinishedRuns runs(folder);
            Run run;
            QString key;
            while (!cancel && runs.newest(&run, &key, found->complete)) {
                const SavedFiles files(SavedFiles::folderFor(run.options.outputDirectory, run.collection), &cancel);
                const auto done = std::count_if(run.places.begin(), run.places.end(), [&](int place) {
                    const ListedVideo &video = run.collection.videos[place];
                    return !files.missing(run.options, video).wantsAnything() || wasDone(history, run, video);
                });
                // Someone got the rest in another way.
                if (done == run.places.size()) {
                    found->complete << key;
                    continue;
                }
                found->key = key;
                found->latest = {{"title", run.files.isEmpty() ? run.collection.title : chosen},
                                 {"done", int(done)},
                                 {"count", int(run.places.size())},
                                 {"files", !run.files.isEmpty() || ::isLocal(run.url)},
                                 {"login", run.login}};
                break;
            }
        },
        [this, found, now] {
            for (const QString &key : std::as_const(found->complete))
                m_runs.remove(key, now);
            m_unfinishedKey = found->key;
            m_unfinished = found->latest;
            emit unfinishedChanged();
        });
}

void Backend::resume() {
    Run run;
    if (running() || m_unfinishedKey.isEmpty())
        return;
    // Another window may have taken it on by now.
    if (QString key; !m_runs.newest(&run, &key) || key != m_unfinishedKey)
        return findUnfinished();
    clearVoices();
    forgetList();
    run.options.login = m_options.login;
    m_options = run.options;
    m_listUrl = run.url;
    m_listFiles = run.files;
    m_listOnRequest = run.playlist;
    emit taken(run.files.isEmpty() ? isLocal(run.url) ? shortPath(run.url) : run.url : QString(), run.playlist);
    m_reader.restore(run.collection);
    m_list.tick(run.places);
    emit optionsChanged();
    // It goes on in compared().
    m_resuming = std::make_unique<Run>(run);
    emit jobChanged();
}

void Backend::dismissUnfinished() {
    m_runs.remove(m_unfinishedKey);
    m_unfinishedKey.clear();
    findUnfinished();
    // There may be another to show in its place, but this one can't stay for long.
    QTimer::singleShot(kPatienceMs, this, [this] {
        if (m_unfinishedKey.isEmpty() && !m_unfinished.isEmpty()) {
            m_unfinished.clear();
            emit unfinishedChanged();
        }
    });
}

void Backend::forgetList() {
    stopComparing();
    m_listUrl.clear();
    m_listFiles.clear();
    m_listFolder.clear();
    m_list.clear();
    m_listOnRequest = false;
    m_queue.reset();
}

void Backend::reload() {
    if (running() || !listed())
        return;
    m_keepRunning = std::make_unique<QEventLoopLocker>();
    m_queue.reset();
    clearVoices();
    m_list.clear();
    readList(m_listUrl, m_listFiles, true);
}

void Backend::readList(const QString &url, const QStringList &files, bool anew) {
    stopComparing();
    m_listUrl = url;
    m_listFiles = files;
    if (files.isEmpty())
        m_reader.startWhole(url, m_options.login, &m_known, anew);
    else
        m_reader.startFiles(files);
    emit listChanged();
    emit jobChanged();
}

void Backend::compareList(bool loading) {
    // What was started, or is about to be, goes by the choices of then.
    if (!listed() || working() || startsNext())
        return;
    m_compared = Compared::UnderWay;
    m_comparedWith = m_options;
    m_loadingShows = m_loadingShows || loading;
    if (!m_loadingShows && !m_patience.isActive())
        m_patience.start();
    readListFolder();
}

void Backend::readListFolder() {
    // It gets here again once the history knows what was done.
    if (!m_toLearn.isEmpty())
        return m_comparing.cancel();
    auto found = std::make_shared<Comparison>();
    found->history = m_history;
    m_comparing.start(
        [found, options = m_comparedWith, collection = m_reader.collection()](const std::atomic<bool> &cancel) {
            found->folder = SavedFiles::folderFor(options.outputDirectory, collection);
            if (collection.videos.isEmpty() || !options.wantsAnything())
                return;
            found->files = std::make_shared<const SavedFiles>(found->folder, &cancel);
            if (!cancel)
                found->history.learn(*found->files);
        },
        [this, found] { compared(*found); });
}

void Backend::compared(Comparison &found) {
    const bool startsNext = m_startsNext;
    const std::unique_ptr<Run> resuming = std::move(m_resuming);
    stopComparing();
    m_compared = Compared::Yes;
    m_history.takeOver(std::move(found.history));
    m_listFolder = found.folder;
    if (found.files)
        m_list.compare(m_reader.collection(), m_comparedWith, *found.files, &m_history);
    if (resuming) {
        // What is done counts as part of it, but not what it takes a login for,
        // nor what someone took out of the folder meanwhile.
        QList<int> places;
        for (const int place : std::as_const(resuming->places)) {
            const ListedVideo &video = resuming->collection.videos[place];
            if (video.canGet(bool(m_comparedWith.login))
                && (!found.files->missing(m_comparedWith, video).wantsAnything() || !wasDone(m_history, *resuming, video)))
                places << place;
        }
        m_list.tick(places);
        // The folder was read for this, so the queue needn't do it again.
        startList(places, m_comparedWith, found.files);
    } else if (startsNext && m_list.ticked() > 0) {
        startList(m_list.tickedPlaces(), m_comparedWith, found.files);
    }
    emit listChanged();
    emit historyChanged();
    emit jobChanged();
}

// Whatever comes of what it is at is of no use anymore.
void Backend::stopComparing() {
    m_comparing.cancel();
    m_patience.stop();
    m_compared = Compared::No;
    m_loadingShows = m_startsNext = false;
    m_resuming.reset();
}

void Backend::cancel() {
    if (m_reader.running())
        m_reader.stop();
    else if (m_compared == Compared::UnderWay) {
        // The list stays, and a start looks at the folder first.
        stopComparing();
        emit jobChanged();
    } else if (m_queue.running())
        m_queue.cancel();
    else
        m_job.cancel();
}

void Backend::openVideo(int row) {
    const Collection &collection = m_reader.collection();
    const int place = m_list.placeOf(row);
    if (place < 0)
        return;
    const SavedFiles files(m_listFolder);
    const ListedVideo &video = collection.videos[place];
    if (const QString path = files.transcripts(video).value(0, files.media(video)); path.isEmpty())
        openDoneBefore(video.url);
    else
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void Backend::ended() {
    announce();
    m_keepRunning.reset();
}

void Backend::chooseFolder() {
    if (m_picker)
        m_picker->chooseFolder(m_options.outputDirectory);
}

void Backend::chooseFiles() {
    if (m_picker && !running())
        m_picker->chooseFiles();
}

void Backend::openTranscript() {
    // A list's transcripts are all in its index.
    const QString path = listed() ? m_queue.indexPath() : transcriptPaths().value(0);
    if (!path.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void Backend::openFolder() {
    QString folder = outputDirectory();
    if (listed())
        folder = QDir(m_listFolder).exists() ? m_listFolder : folder;
    else if (m_job.stage() == Job::Done)
        folder = m_job.options().outputDirectory;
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

// Someone who closed the window, or looks at another, learns how it went.
void Backend::announce() {
    const QWindowList windows = QGuiApplication::allWindows();
    const bool seen = std::any_of(windows.begin(), windows.end(), [](QWindow *window) { return window->isActive(); });
    const QString how = stage();
    if (seen || how == "Cancelled" || QGuiApplication::platformName() == "offscreen")
        return;
    const bool failed = how == "Failed";
    const QString folder = listed() ? m_queue.folder() : m_job.options().outputDirectory;
    QStringList lines{failed ? failure() : tr("Saved to %1").arg(shortPath(folder))};
    if (listed() && m_queue.failed() > 0)
        lines.prepend(tr("%Ln didn't work", "", m_queue.failed()));
    QDBusMessage message = QDBusMessage::createMethodCall("org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                                          "org.freedesktop.Notifications", "Notify");
    message << QString("Omatranscribe") << uint(0) << QString("omatranscribe")
            << (failed ? tr("That didn't work") : title())
            << lines.join('\n').toHtmlEscaped()
            << QStringList() << QVariantMap() << -1;
    QDBusConnection::sessionBus().send(message);
}
