#include "job.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <cstring>
#include <signal.h>

#include "audio.h"
#include "modelstore.h"
#include "speakernames.h"

namespace {

// The user's own yt-dlp configuration could rename or convert what the app
// expects to find, so it is left out, and with it any runtime it names: YouTube
// needs one of these to be read at all.
const QStringList kYtDlpBasics{"--ignore-config", "--js-runtimes", "deno", "--js-runtimes", "node",
                               "--js-runtimes",   "quickjs",       "--no-playlist"};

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
            fail(tr("Downloading the speech model failed: %1").arg(reason));
    });
}

Job::~Job() {
    m_cancel = true;
    stopProcess();
    if (m_process) {
        m_process->disconnect(this);
        if (!m_process->waitForFinished(2000))
            m_process->kill();
    }
    if (m_thread)
        m_thread->wait();
}

void Job::start(const JobOptions &options) {
    if (running())
        return;
    m_options = options;
    m_options.url = normalizedUrl(options.url);
    if (m_options.outputDirectory.isEmpty())
        m_options.outputDirectory = JobOptions::defaultOutputDirectory();
    m_video = {};
    m_transcript = {};
    m_transcriptPaths.clear();
    m_mediaPath.clear();
    m_failure.clear();
    m_warnings.clear();
    m_reusedMedia = false;
    m_cancel = false;
    m_work.reset();
    setStage(LookingUp);

    if (m_options.url.isEmpty())
        return fail(tr("That isn't a link. Paste the address of a video."));
    if (!m_options.wantsAnything())
        return fail(tr("Pick a transcript, audio or video first."));
    if (m_options.transcript && m_models->model(m_options.model).key.isEmpty())
        return fail(tr("There is no speech model called %1.").arg(m_options.model));
    if (QStandardPaths::findExecutable(m_tools.ytDlp).isEmpty())
        return fail(tr("%1 isn't installed.").arg("yt-dlp"));
    if (QStandardPaths::findExecutable(m_tools.ffmpeg).isEmpty())
        return fail(tr("%1 isn't installed.").arg("ffmpeg"));
    if (!QDir().mkpath(m_options.outputDirectory) || !QFileInfo(m_options.outputDirectory).isWritable())
        return fail(tr("Can't write to the folder %1.").arg(m_options.outputDirectory));

    // Unfinished downloads live here, so nothing half done lands in the folder
    // and stopping leaves no trace.
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/omatranscribe";
    QDir().mkpath(cache);
    m_work = std::make_unique<QTemporaryDir>(cache + "/work-XXXXXX");
    if (!m_work->isValid())
        return fail(tr("Can't create the folder %1.").arg(cache));
    lookUp();
}

void Job::cancel() {
    if (!running() || m_cancel)
        return;
    m_cancel = true;
    if (m_stage == FetchingModel) {
        m_models->cancel();
        end(Cancelled);
    } else {
        // The process or the thread notices, stops, and ends the job.
        stopProcess();
    }
}

void Job::stopProcess() {
    if (!m_process || m_process->state() == QProcess::NotRunning)
        return;
    // yt-dlp starts ffmpeg, so the signal goes to its whole session. One that
    // doesn't take the hint is killed.
    const auto pid = pid_t(m_process->processId());
    if (pid <= 0)
        return;
    ::kill(-pid, SIGTERM);
    QTimer::singleShot(3000, m_process, [process = m_process.data(), pid] {
        if (process->state() != QProcess::NotRunning)
            ::kill(-pid, SIGKILL);
    });
}

void Job::run(const QString &program, const QStringList &arguments, Finished finished,
              std::function<void(const QByteArray &)> onLine) {
    auto *process = new QProcess(this);
    m_process = process;
    // A session of its own: Ctrl+C in a terminal reaches the app alone, which
    // then stops everything in order.
    QProcess::UnixProcessParameters parameters;
    parameters.flags = QProcess::UnixProcessFlag::CreateNewSession;
    process->setUnixProcessParameters(parameters);
    process->setStandardInputFile(QProcess::nullDevice());

    if (onLine) {
        connect(process, &QProcess::readyReadStandardOutput, this, [process, onLine] {
            while (process->canReadLine())
                onLine(process->readLine().trimmed());
        });
    }
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        // Every other error is followed by finished().
        if (error != QProcess::FailedToStart)
            return;
        process->deleteLater();
        fail(process->errorString());
    });
    connect(process, &QProcess::finished, this, [this, process, finished, onLine](int code, QProcess::ExitStatus status) {
        process->deleteLater();
        if (onLine)
            while (process->canReadLine())
                onLine(process->readLine().trimmed());
        if (m_cancel)
            return end(Cancelled);
        finished(status == QProcess::NormalExit && code == 0, process->readAllStandardOutput(),
                 QString::fromUtf8(process->readAllStandardError()));
    });
    process->start(program, arguments);
}

QString Job::ytDlpError(const QString &output) {
    static const QRegularExpression prefix("^ERROR: (?:\\[[^\\]]+\\]\\s*)?(?:[\\w-]+: )?");
    QString reason;
    for (const QString &line : output.split('\n', Qt::SkipEmptyParts))
        if (line.startsWith("ERROR: "))
            reason = line.trimmed().remove(prefix);
    return reason.isEmpty() ? output.trimmed().section('\n', -1) : reason;
}

void Job::lookUp() {
    // A channel lists thousands of videos; one tells that it is a channel. With
    // the streams it is to pick, it also tells the resolution they come in.
    const QStringList arguments = kYtDlpBasics + streamArguments(m_options)
        + QStringList{"-J", "--flat-playlist", "--playlist-items", "1", "--", m_options.url};
    run(m_tools.ytDlp, arguments, [this](bool ok, const QByteArray &output, const QString &errors) {
        if (!ok)
            return fail(ytDlpError(errors));
        const Probe probe = readProbe(output);
        switch (probe.problem) {
        case Probe::Unreadable:
            return fail(tr("yt-dlp gave no details about this video."));
        case Probe::Collection:
            return fail(tr("This is a playlist or a channel. For now, paste the link of a single video."));
        case Probe::Live:
            return fail(tr("This is a live stream. Try again once it has ended."));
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
    const QString name = fileBaseName(m_video) + (silent ? " (no sound)" : "");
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
    m_reusedMedia = !m_mediaPath.isEmpty();
    if (m_reusedMedia)
        fetchModel();
    else
        download(name);
}

QStringList Job::downloadArguments(const JobOptions &options, const QString &name, const QString &workDirectory,
                                   const QString &infoFile) {
    QStringList arguments = kYtDlpBasics + streamArguments(options);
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

    // The title is a name here, not a template.
    arguments << "-o" << QString(name).replace('%', "%%") + ".%(ext)s"
              << "--load-info-json" << infoFile;
    return arguments;
}

void Job::download(const QString &name) {
    setStage(Downloading);
    struct Stream {
        double done = 0, total = 0;
    };
    auto streams = std::make_shared<QHash<QByteArray, Stream>>();
    run(
        m_tools.ytDlp, downloadArguments(m_options, name, m_work->path(), m_work->filePath("info.json")),
        [this](bool ok, const QByteArray &, const QString &errors) {
            if (!ok || m_mediaPath.isEmpty())
                return fail(ytDlpError(errors));
            fetchModel();
        },
        [this, streams](const QByteArray &line) {
            if (line.startsWith("FILE ")) {
                m_mediaPath = QString::fromUtf8(line.mid(5));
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

void Job::fetchModel() {
    if (!m_options.transcript)
        return end(Done);
    const QStringList missing = m_models->missing(m_options.models());
    if (missing.isEmpty())
        return prepare();
    setStage(FetchingModel);
    m_models->download(missing);
}

void Job::prepare() {
    setStage(Preparing);
    run(m_tools.ffmpeg,
        {"-nostdin", "-v", "error", "-i", QFileInfo(m_mediaPath).absoluteFilePath(), "-map", "0:a:0", "-ac", "1", "-ar",
         QString::number(kSampleRate), "-f", "s16le", "-"},
        [this](bool ok, const QByteArray &output, const QString &errors) {
            if (!ok)
                return fail(tr("Reading the sound failed: %1").arg(errors.trimmed().section('\n', -1)));
            m_pcm.resize(size_t(output.size()) / sizeof(qint16));
            std::memcpy(m_pcm.data(), output.constData(), m_pcm.size() * sizeof(qint16));
            transcribe();
        });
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

Transcriber::Progress Job::progressFromThread() {
    return [this, stage = m_stage](double fraction) {
        QMetaObject::invokeMethod(
            this,
            [this, stage, fraction] {
                if (m_stage == stage)
                    setProgress(fraction);
            },
            Qt::QueuedConnection);
    };
}

void Job::transcribe() {
    setStage(Transcribing);
    const QString language = m_options.language.isEmpty() ? m_video.language : m_options.language;
    auto result = std::make_shared<Transcriber::Result>();
    inBackground(
        [this, result, language, model = m_models->path(m_options.model), progress = progressFromThread()] {
            *result = m_transcriber->run(model, m_pcm, language, m_cancel, progress);
        },
        [this, result, language] {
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
        [this, voices, result, model = m_models->path("speakers"), progress = progressFromThread()] {
            *voices = m_transcriber->findSpeakers(model, m_pcm, m_cancel, progress);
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
        // The sound stays even when it wasn't wanted: it's all there is.
        m_warnings << tr("There is no speech in this video, so there is no transcript.");
        return end(Done);
    }
    for (const qint64 gap : std::as_const(m_transcript.gapsMs))
        m_warnings << tr("Some words may be missing after %1.").arg(timestamp(gap));

    // An earlier transcript may have been edited since, so it is never
    // replaced. The files of one job have one name.
    const QDir folder(m_options.outputDirectory);
    const QString base = fileBaseName(m_video);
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

    // Only what this job downloaded; an older file was there to stay.
    if (m_options.discardsAudio() && !m_reusedMedia && QFile::remove(m_mediaPath))
        m_mediaPath.clear();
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

void Job::fail(const QString &reason) {
    m_failure = reason;
    end(Failed);
}

void Job::end(Stage stage) {
    m_pcm = {};
    m_work.reset();
    setStage(stage);
    emit ended();
}
