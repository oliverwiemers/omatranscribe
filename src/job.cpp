#include "job.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>

#include "localfiles.h"
#include "modelstore.h"
#include "sound.h"
#include "speakernames.h"
#include "ytdlp.h"

namespace {

// Which of the streams as YouTube has them, never encoded again: those in the
// best codec, or in the one that plays everywhere. The original language comes
// before a dubbed one.
QStringList streamArguments(const JobOptions &options) {
    const QString sound = options.compatible ? "acodec:aac" : "acodec";
    if (!options.video)
        return {"-f", "ba/b", "-S", "lang," + sound};
    const QString resolution = options.maxResolution > 0 ? QString("res:%1").arg(options.maxResolution) : QString("res");
    const QString picture = options.compatible ? "vcodec:h264," + resolution : resolution + ",vcodec";
    return {"-f", options.wantsSound() ? "bv+ba/b" : "bv/b", "-S", "lang," + picture + ',' + sound};
}

} // namespace

QString JobOptions::defaultOutputDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/Omatranscribe";
}

QStringList JobOptions::models() const {
    if (!transcript)
        return {};
    return speakers ? QStringList{model, "speakers"} : QStringList{model};
}

JobOptions JobOptions::forFile() const {
    JobOptions options = *this;
    options.transcript = true;
    options.audio = options.video = options.keepAudio = false;
    options.login = {};
    return options;
}

Job::Job(Transcriber *transcriber, ModelStore *models, const Tools &tools, QObject *parent)
    : QObject(parent), m_transcriber(transcriber), m_models(models), m_tools(tools) {
    connect(m_models, &ModelStore::progressed, this, [this](double fraction) {
        if (m_stage == FetchingModel)
            setProgress(fraction);
    });
    connect(m_models, &ModelStore::finished, this, [this] {
        if (m_stage == FetchingModel)
            prepare();
    });
    connect(m_models, &ModelStore::failed, this, [this](const QString &reason) {
        if (m_stage == FetchingModel)
            fail(tr("Downloading the speech model failed: %1").arg(reason), true);
    });
}

Job::~Job() {
    m_cancel = true;
    if (m_sound)
        m_sound->stop();
    if (m_thread)
        m_thread->wait();
}

void Job::start(const JobOptions &options) {
    if (running())
        return;
    m_ahead = false;
    begin(options);
}

void Job::startAhead(const JobOptions &options) {
    if (running())
        return;
    m_ahead = true;
    begin(options);
}

void Job::goOn() {
    m_ahead = false;
    if (m_stage == Waiting)
        fetchModel();
}

void Job::begin(const JobOptions &options) {
    const QString file = localPath(options.url);
    m_options = file.isEmpty() ? options : options.forFile();
    m_options.url = file.isEmpty() ? normalizedUrl(options.url) : file;
    if (m_options.outputDirectory.isEmpty())
        m_options.outputDirectory = JobOptions::defaultOutputDirectory();
    m_video = {};
    m_transcript = {};
    m_transcriptPaths.clear();
    m_mediaPath.clear();
    m_failure.clear();
    m_warnings.clear();
    m_isCollection = false;
    m_isStuck = false;
    m_isOffline = false;
    m_wantsLogin = false;
    m_cancel = false;
    m_work.reset();
    setStage(file.isEmpty() ? LookingUp : Preparing);

    if (m_options.url.isEmpty())
        return fail(tr("That isn't a link, and there is no file of that name."));
    if (!file.isEmpty() && !QFileInfo::exists(file))
        return fail(tr("There is no file %1.").arg(shortPath(file)));
    if (QFileInfo(file).isDir()) {
        m_isCollection = true;
        return fail(tr("This is a folder, not a single file."));
    }
    if (!m_options.wantsAnything())
        return fail(tr("Pick a transcript, audio or video first."));
    if (m_options.transcript && m_models->model(m_options.model).key.isEmpty())
        return fail(tr("There is no speech model called %1.").arg(m_options.model), true);
    if ((file.isEmpty() && lacks(m_tools.ytDlp, "yt-dlp")) || lacks(m_tools.ffmpeg, "ffmpeg"))
        return;
    if (!QDir().mkpath(m_options.outputDirectory) || !QFileInfo(m_options.outputDirectory).isWritable())
        return fail(tr("Can't write to the folder %1.").arg(m_options.outputDirectory), true);

    if (!file.isEmpty())
        return lookAtFile();

    // Unfinished downloads live here, so nothing half done lands in the folder
    // and stopping leaves no trace.
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/omatranscribe";
    QDir().mkpath(cache);
    // One that was cut off, with the machine say, couldn't clear up.
    for (const QFileInfo &old : QDir(cache).entryInfoList({"work-*"}, QDir::Dirs))
        if (old.lastModified().daysTo(QDateTime::currentDateTime()) > 7)
            QDir(old.filePath()).removeRecursively();
    m_work = std::make_unique<QTemporaryDir>(cache + "/work-XXXXXX");
    if (!m_work->isValid())
        return fail(tr("Can't create the folder %1.").arg(cache), true);
    lookUp();
}

void Job::cancel() {
    if (!running() || m_cancel)
        return;
    m_cancel = true;
    if (m_stage == FetchingModel) {
        m_models->cancel();
        end(Cancelled);
    } else if (m_stage == Waiting) {
        end(Cancelled);
    } else {
        // The process or the thread notices, stops, and ends the job.
        m_command.stop();
        if (m_sound)
            m_sound->stop();
    }
}

void Job::run(const QString &program, const QStringList &arguments, Command::Finished finished, Command::Line onLine) {
    m_command.start(
        program, arguments,
        [this, finished](bool ok, const QByteArray &output, const QString &errors) {
            if (m_cancel)
                end(Cancelled);
            else
                finished(ok, output, errors);
        },
        onLine);
}

void Job::lookUp() {
    // A channel lists thousands of videos; one tells that it is a channel. With
    // the streams it is to pick, it also tells the resolution they come in.
    const QStringList arguments = ytDlpBasics() + loginArguments(m_options.login, m_options.url) + streamArguments(m_options)
        + QStringList{"-J", "--flat-playlist", "--playlist-items", "1", "--", m_options.url};
    run(m_tools.ytDlp, arguments, [this](bool ok, const QByteArray &output, const QString &errors) {
        // Without its login it would have looked the video up as anyone's.
        if (lostLogin(errors))
            return;
        if (!ok)
            return failedToLoad(errors);
        const Probe probe = readProbe(output);
        switch (probe.problem) {
        case Probe::Unreadable:
            return fail(tr("yt-dlp gave no details about this video."));
        case Probe::Collection:
            m_isCollection = true;
            return fail(tr("This is a playlist or a channel, not a single video."));
        case Probe::Live:
            return fail(tr("This is a live stream. Try again once it has ended."));
        case Probe::Silent:
        case Probe::None:
            break;
        }
        m_video = probe.video;
        QFile info(m_work->filePath("info.json"));
        if (!info.open(QIODevice::WriteOnly) || info.write(output) != output.size())
            return fail(info.errorString());
        info.close();
        chooseMedia();
    });
}

void Job::lookAtFile() {
    run(m_tools.ffprobe, ffprobeArguments(m_options.url), [this](bool, const QByteArray &output, const QString &errors) {
        const Probe probe = readFileProbe(output, m_options.url);
        if (probe.problem == Probe::Silent)
            return fail(tr("There is no sound in this file."));
        if (probe.problem != Probe::None)
            return fail(tr("This file can't be read as audio or video. %1").arg(errors.trimmed().section('\n', -1).section(": ", -1)).trimmed());
        m_video = probe.video;
        fetchModel();
    });
}

// What files of this video are called, without what comes after its id. YouTube
// shows the same video with changing titles, so the first one here sticks.
QString Job::baseName() const {
    const QString mark = '[' + fileId(m_video.id) + ']';
    for (const QString &file : QDir(m_options.outputDirectory).entryList(QDir::Files, QDir::Name)) {
        const qsizetype end = file.lastIndexOf(mark) + mark.size();
        if (file.contains(mark) && (file.mid(end, 1) == "." || file.mid(end, 2) == " ("))
            return file.left(end);
    }
    return fileBaseName(m_video.title, m_video.id);
}

QString Job::existingMedia(const QString &name) const {
    static const QStringList sound{"opus", "m4a", "mp3", "ogg", "aac", "flac", "wav"}, commonSound{"m4a", "mp3"};
    const QStringList endings = m_options.video ? QStringList{m_options.compatible ? "mp4" : "mkv"}
                                : m_options.compatible ? commonSound
                                                       : sound;
    const QDir folder(m_options.outputDirectory);
    for (const QString &ending : endings)
        if (const QString file = name + '.' + ending; folder.exists(file))
            return folder.filePath(file);
    return {};
}

// What an earlier job saved is used again rather than replaced, if it is what
// this one would get.
void Job::chooseMedia() {
    // Videos that carry no sound say so in their name, so one downloaded
    // without is never taken for one with it.
    const bool silent = m_options.video && !m_options.wantsSound();
    const QString name = baseName() + (silent ? " (no sound)" : "");
    const QString existing = existingMedia(name);
    if (existing.isEmpty() || !m_options.video || m_video.resolution <= 0)
        return useOrDownload(name);
    run(m_tools.ffprobe,
        {"-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height", "-of", "csv=p=0", existing},
        [this, name](bool, const QByteArray &output, const QString &) {
            const QList<QByteArray> size = output.trimmed().split(',');
            const int resolution = std::min(size.value(0).toInt(), size.value(1).toInt());
            // The same video in another resolution goes beside it.
            useOrDownload(resolution == m_video.resolution ? name : name + QString(" (%1p)").arg(m_video.resolution));
        });
}

void Job::useOrDownload(const QString &name) {
    m_mediaPath = existingMedia(name);
    if (m_mediaPath.isEmpty())
        download(name);
    else
        loaded();
}

QStringList Job::downloadArguments(const JobOptions &options, const QString &name, const QString &workDirectory,
                                   const QString &infoFile) {
    QStringList arguments = ytDlpBasics() + loginArguments(options.login, options.url) + streamArguments(options);
    arguments << "--no-simulate" << "--quiet" << "--progress" << "--newline" << "--no-mtime" << "--embed-metadata"
              << "--progress-template"
              << "download:PROGRESS %(info.format_id)s %(progress.downloaded_bytes)s %(progress.total_bytes)s "
                 "%(progress.total_bytes_estimate)s"
              << "--print" << "after_move:FILE %(filepath)s"
              << "-P" << "home:" + options.outputDirectory << "-P" << "temp:" + workDirectory;

    if (!options.video) {
        arguments << "-x";
    } else {
        // Matroska holds every combination of codecs.
        const QString container = options.compatible ? "mp4" : "mkv";
        if (options.wantsSound())
            arguments << "--merge-output-format" << container;
        arguments << "--remux-video" << container;
    }

    // Ten tries, over more than a minute, and each goes on where the last one got
    // to. What comes in pieces would be saved without those that still fail then,
    // and nobody could tell it from a whole one.
    arguments << "--retry-sleep" << "http:exp=1:10" << "--abort-on-unavailable-fragments";

    // The title is a name here, not a template. yt-dlp also puts in variables of the
    // environment, and has no way to write a "$" but as what an unknown field gives.
    arguments << "-o" << QString(name).replace('%', "%%").replace('$', "%(_|$)s") + ".%(ext)s"
              << "--load-info-json" << infoFile;
    return arguments;
}

void Job::download(const QString &name) {
    setStage(Downloading);
    struct Stream {
        double done = 0, total = 0;
    };
    auto streams = std::make_shared<QHash<QByteArray, Stream>>();
    // Audio that isn't to stay never gets to the folder, so none is left there
    // whatever happens in between.
    JobOptions options = m_options;
    if (options.discardsAudio()) {
        options.outputDirectory = m_work->filePath("sound");
        QDir().mkpath(options.outputDirectory);
    }
    run(
        m_tools.ytDlp, downloadArguments(options, name, m_work->path(), m_work->filePath("info.json")),
        [this](bool ok, const QByteArray &, const QString &errors) {
            if (!ok || m_mediaPath.isEmpty())
                return lostLogin(errors) ? void() : failedToLoad(errors);
            loaded();
        },
        [this, streams](const QByteArray &line) {
            if (line.startsWith("FILE ")) {
                m_mediaPath = QFile::decodeName(line.mid(5));
                return;
            }
            const QList<QByteArray> fields = line.split(' ');
            if (fields.size() != 5 || fields[0] != "PROGRESS")
                return;
            Stream &stream = (*streams)[fields[1]];
            stream.done = fields[2].toDouble();
            stream.total = std::max(fields[3].toDouble(), fields[4].toDouble());
            double done = 0, total = 0;
            for (const Stream &each : std::as_const(*streams)) {
                done += each.done;
                total += each.total;
            }
            // The sound arrives after the picture and adds to the total, which
            // must not make the bar run backwards.
            if (total > 0)
                setProgress(std::max(m_progress, std::min(1.0, done / total)));
        });
}

void Job::loaded() {
    if (!m_options.transcript)
        end(Done);
    else if (m_ahead)
        setStage(Waiting);
    else
        fetchModel();
}

void Job::fetchModel() {
    const QStringList missing = m_models->missing(m_options.models());
    if (missing.isEmpty())
        return prepare();
    setStage(FetchingModel);
    m_models->download(missing);
}

void Job::prepare() {
    setStage(Preparing);
    const QString media = isLocal(m_options.url) ? m_options.url : QFileInfo(m_mediaPath).absoluteFilePath();
    m_sound = std::make_unique<Sound>(m_tools.ffmpeg, media, m_video.durationMs);
    transcribe();
}

void Job::inBackground(std::function<void()> work, std::function<void()> then) {
    m_thread = QThread::create(std::move(work));
    connect(m_thread, &QThread::finished, this, [this, then = std::move(then)] {
        m_thread->deleteLater();
        m_thread = nullptr;
        if (m_cancel)
            end(Cancelled);
        else
            then();
    });
    m_thread->start();
}

Transcriber::Progress Job::progressFromThread(Stage stage) {
    return [this, stage](qsizetype samples) {
        QMetaObject::invokeMethod(
            this,
            [this, stage, fraction = m_sound->fraction(samples)] {
                // What is left can turn out to be more than it seemed.
                if (m_stage == stage)
                    setProgress(fraction < 0 ? -1 : std::max(m_progress, fraction));
            },
            Qt::QueuedConnection);
    };
}

void Job::transcribe() {
    const QString language = m_options.language.isEmpty() ? m_video.language : m_options.language;
    auto result = std::make_shared<Transcriber::Result>();
    inBackground(
        [this, result, language, model = m_models->path(m_options.model), progress = progressFromThread(Transcribing)] {
            m_sound->open();
            // What can't be read at all doesn't take a model to find out.
            if (!m_cancel && m_sound->error().isEmpty()) {
                QMetaObject::invokeMethod(
                    this,
                    [this] {
                        if (m_stage == Preparing)
                            setStage(Transcribing);
                    },
                    Qt::QueuedConnection);
                *result = m_transcriber->run(model, *m_sound, language, m_cancel, progress);
            }
            m_sound->close();
        },
        [this, result, language] {
            if (const QString problem = m_sound->error(); !problem.isEmpty())
                return fail(tr("Reading the sound failed: %1").arg(problem));
            if (result->foreignLanguage)
                return fail(tr("This speech model doesn't know the language of the video (%1). Whisper does.").arg(language));
            if (!result->error.isEmpty())
                return fail(tr("Transcribing failed: %1").arg(result->error));
            m_transcript = result->transcript;
            if (m_options.speakers && !m_transcript.segments.isEmpty())
                findSpeakers();
            else
                write();
        });
}

void Job::findSpeakers() {
    setStage(FindingSpeakers);
    auto voices = std::make_shared<Transcriber::Voices>();
    auto result = std::make_shared<Transcript>(m_transcript);
    inBackground(
        [this, voices, result, model = m_models->path("speakers"), progress = progressFromThread(FindingSpeakers)] {
            m_sound->open();
            *voices = m_transcriber->findSpeakers(model, *m_sound, m_cancel, progress);
            m_sound->close();
            if (const QString problem = m_sound->error(); !problem.isEmpty())
                voices->error = problem;
            *result = withSpeakers(*result, voices->turns);
        },
        [this, voices, result] {
            // The text is worth having without them.
            if (!voices->error.isEmpty())
                m_warnings << tr("The speakers couldn't be told apart: %1").arg(voices->error);
            else
                m_transcript = *result;
            write();
        });
}

QStringList Job::speakerNames() const {
    int count = 0;
    for (const Segment &segment : m_transcript.segments)
        count = std::max(count, segment.speaker);
    QStringList names;
    for (int number = 1; number <= count; ++number)
        names << tr("Speaker %1").arg(number);
    return names;
}

void Job::write() {
    if (m_transcript.segments.isEmpty()) {
        m_warnings << tr("There is no speech in it, so there is no transcript.");
        return end(Done);
    }
    emit saving();
    for (const qint64 gap : std::as_const(m_transcript.gapsMs))
        m_warnings << tr("Some words may be missing after %1.").arg(timestamp(gap));

    // An earlier transcript may have been edited since, so it is never
    // replaced. The files of one job have one name.
    const QDir folder(m_options.outputDirectory);
    const QString base = baseName();
    QString name = base;
    auto taken = [&] {
        return std::any_of(kTranscriptFormats.begin(), kTranscriptFormats.end(), [&](TranscriptFormat format) {
            return m_options.formats.testFlag(format) && folder.exists(name + '.' + fileEnding(format));
        });
    };
    for (int copy = 2; taken(); ++copy)
        name = QString("%1 (%2)").arg(base).arg(copy);
    const TranscriptStyle style{m_models->model(m_options.model).name, speakerNames(), m_options.timestamps};
    for (const TranscriptFormat format : kTranscriptFormats) {
        if (!m_options.formats.testFlag(format))
            continue;
        const QString path = folder.filePath(name + '.' + fileEnding(format));
        if (const QString problem = writeText(path, render(format, m_video, m_transcript, style)); !problem.isEmpty())
            return fail(tr("Saving the transcript failed: %1").arg(problem));
        m_transcriptPaths << path;
    }

    end(Done);
}

void Job::setStage(Stage stage) {
    m_stage = stage;
    m_progress = -1;
    emit changed();
}

void Job::setProgress(double progress) {
    if (!running())
        return;
    m_progress = progress;
    emit changed();
}

void Job::fail(const QString &reason, bool stuck) {
    m_failure = reason;
    m_isStuck = stuck;
    end(Failed);
}

bool Job::lacks(const QString &program, const QString &name) {
    if (!QStandardPaths::findExecutable(program).isEmpty())
        return false;
    fail(tr("%1 isn't installed.").arg(name), true);
    return true;
}

bool Job::lostLogin(const QString &errors) {
    const QString problem = loginProblem(m_options.login, errors);
    if (problem.isEmpty())
        return false;
    fail(problem, true);
    return true;
}

void Job::failedToLoad(const QString &errors) {
    m_wantsLogin = !m_options.login && ::wantsLogin(m_options.url, errors);
    m_isOffline = ytDlpIsOffline(errors);
    const QString reason = ytDlpError(errors);
    const bool stuck = ytDlpIsStuck(errors);
    if (ytDlpMissesAPiece(errors) && !m_isOffline && !stuck)
        return fail(tr("A piece of this video is missing, so it wasn't saved. %1").arg(reason));
    fail(reason, stuck);
}

void Job::end(Stage stage) {
    m_sound.reset();
    // Audio that wasn't to stay does so all the same when it's all there is.
    if (m_work && m_mediaPath.startsWith(m_work->path())) {
        const QString sound = m_mediaPath, kept = QDir(m_options.outputDirectory).filePath(QFileInfo(sound).fileName());
        m_mediaPath.clear();
        if (stage != Cancelled && m_transcriptPaths.isEmpty() && QFile::rename(sound, kept))
            m_mediaPath = kept;
    }
    m_work.reset();
    setStage(stage);
    emit ended();
}
