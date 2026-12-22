#include "job.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <cstring>
#include <signal.h>

#include "audio.h"
#include "markdown.h"
#include "modelstore.h"

namespace {

// The user's own yt-dlp configuration could rename or convert what the app
// expects to find, so it is left out, and with it any runtime it names: YouTube
// needs one of these to be read at all.
const QStringList kYtDlpBasics{"--ignore-config", "--js-runtimes", "deno", "--js-runtimes", "node",
                               "--js-runtimes",   "quickjs",       "--no-playlist"};

// Videos that carry no sound say so in their name, so one downloaded without
// is never taken for one with it.
QString mediaBaseName(const JobOptions &options, const QString &baseName) {
    return options.video && !options.wantsSound() ? baseName + " (no sound)" : baseName;
}

} // namespace

QString JobOptions::defaultOutputDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/Omatranscribe";
}

Job::Job(Transcriber *transcriber, ModelStore *models, const Tools &tools, QObject *parent)
    : QObject(parent), m_transcriber(transcriber), m_models(models), m_tools(tools) {
    connect(m_models, &ModelStore::progress, this, [this](double fraction) {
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
    m_transcriptPath.clear();
    m_mediaPath.clear();
    m_language.clear();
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
    // A channel lists thousands of videos; one tells that it is a channel.
    const QStringList arguments =
        kYtDlpBasics + QStringList{"-J", "--flat-playlist", "--playlist-items", "1", "--", m_options.url};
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
        download();
    });
}

QString Job::baseName() const { return fileBaseName(m_video); }

QString Job::existingMedia(const QString &baseName) const {
    static const QStringList sound{"opus", "m4a", "mp3", "ogg", "aac", "flac", "wav"};
    static const QStringList picture{"mkv"};
    const QDir folder(m_options.outputDirectory);
    for (const QString &ending : m_options.video ? picture : sound)
        if (const QString file = mediaBaseName(m_options, baseName) + '.' + ending; folder.exists(file))
            return folder.filePath(file);
    return {};
}

QStringList Job::downloadArguments(const JobOptions &options, const QString &baseName, const QString &workDirectory,
                                   const QString &infoFile) {
    QStringList arguments = kYtDlpBasics;
    arguments << "--no-simulate" << "--quiet" << "--progress" << "--newline" << "--no-mtime" << "--embed-metadata"
              << "--progress-template"
              << "download:PROGRESS %(info.format_id)s %(progress.downloaded_bytes)s %(progress.total_bytes)s "
                 "%(progress.total_bytes_estimate)s"
              << "--print" << "after_move:FILE %(filepath)s"
              << "-P" << "home:" + options.outputDirectory << "-P" << "temp:" + workDirectory;

    // The streams as YouTube has them, in the best codec it offers and never
    // encoded again. Matroska holds every combination.
    if (!options.video)
        arguments << "-f" << "ba/b" << "-S" << "acodec" << "-x";
    else if (options.wantsSound())
        arguments << "-f" << "bv+ba/b" << "-S" << "res:1080,vcodec,acodec" << "--merge-output-format" << "mkv"
                  << "--remux-video" << "mkv";
    else
        arguments << "-f" << "bv/b" << "-S" << "res:1080,vcodec" << "--remux-video" << "mkv";

    // The title is a name here, not a template.
    arguments << "-o" << mediaBaseName(options, baseName).replace('%', "%%") + ".%(ext)s"
              << "--load-info-json" << infoFile;
    return arguments;
}

void Job::download() {
    if (const QString existing = existingMedia(baseName()); !existing.isEmpty()) {
        m_mediaPath = existing;
        m_reusedMedia = true;
        return fetchModel();
    }

    setStage(Downloading);
    struct Stream {
        double done = 0, total = 0;
    };
    auto streams = std::make_shared<QHash<QByteArray, Stream>>();
    run(
        m_tools.ytDlp, downloadArguments(m_options, baseName(), m_work->path(), m_work->filePath("info.json")),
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
    if (m_models->isPresent())
        return prepare();
    setStage(FetchingModel);
    m_models->download();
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

void Job::transcribe() {
    setStage(Transcribing);
    const QString language = m_options.language.isEmpty() ? m_video.language : m_options.language;
    auto result = std::make_shared<Transcriber::Result>();
    m_thread = QThread::create([this, result, language, model = m_models->path()] {
        *result = m_transcriber->run(model, m_pcm, language, m_cancel, [this](double fraction) {
            QMetaObject::invokeMethod(this, [this, fraction] { setProgress(fraction); }, Qt::QueuedConnection);
        });
    });
    connect(m_thread, &QThread::finished, this, [this, result] {
        m_thread->deleteLater();
        m_thread = nullptr;
        m_pcm = {};
        if (m_cancel || result->cancelled)
            end(Cancelled);
        else if (!result->error.isEmpty())
            fail(tr("Transcribing failed: %1").arg(result->error));
        else
            write(result->transcript);
    });
    m_thread->start();
}

void Job::write(const Transcript &transcript) {
    m_language = transcript.language;
    if (transcript.segments.isEmpty()) {
        // The sound stays even when it wasn't wanted: it's all there is.
        m_warnings << tr("There is no speech in this video, so there is no transcript.");
        return end(Done);
    }
    for (const qint64 gap : transcript.gapsMs)
        m_warnings << tr("Some words may be missing after %1.").arg(timestamp(gap));

    // An earlier transcript may have been edited since, so it is never replaced.
    const QDir folder(m_options.outputDirectory);
    QString name = baseName() + ".md";
    for (int copy = 2; folder.exists(name); ++copy)
        name = QString("%1 (%2).md").arg(baseName()).arg(copy);
    QSaveFile file(folder.filePath(name));
    file.setDirectWriteFallback(false);
    const QByteArray text = renderMarkdown(m_video, transcript, m_models->model().name).toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit())
        return fail(tr("Saving the transcript failed: %1").arg(file.errorString()));
    m_transcriptPath = folder.filePath(name);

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
    m_work.reset();
    setStage(stage);
    emit ended();
}
