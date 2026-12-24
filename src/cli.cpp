#include "cli.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSocketNotifier>
#include <cstdio>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include "job.h"
#include "modelstore.h"
#include "speakernames.h"

namespace {

const char *const kHelp = R"(Omatranscribe downloads a video and turns what is said in it into text, on this machine.

Usage:
  omatranscribe [open] [URL]        Open the window, with the link filled in
  omatranscribe get URL [options]   Do it here, without a window
  omatranscribe speakers FILE...    List or name the speakers in transcripts
  omatranscribe models              List, download or remove the speech models

Options for get:
  --video               Save the video too
  --audio               Without a transcript, save the audio; add --video for both in one file
  --no-transcript       Don't transcribe; needs --audio or --video
  --discard-audio       Delete the audio once the transcript is written
  --output-dir DIR      Where to save (default: Downloads/Omatranscribe)
  --json                Print the result as one JSON object

  --format LIST         md, txt and srt, or several like "md,srt" (default: md)
  --no-timestamps       Leave the times out of md and txt
  --no-speakers         Don't tell the speakers apart
  --model NAME          whisper, the most complete, or parakeet, twice as fast
                        for 25 European languages (default: whisper)
  --language CODE       The language spoken, like "de" (default: from the video, or detected)

  --max-resolution N    Up to 720, 1080, 1440 or 2160, or "best" (default: 1080)
  --compatible          H.264 and AAC in MP4 (or M4A), which play everywhere,
                        rather than the smallest files

Without --json, get prints the path of each file it saved, the transcripts
first. Progress and errors go to stderr.

Naming speakers, in every file given:
  omatranscribe speakers talk.md
  omatranscribe speakers talk.md talk.srt --name "Speaker 1=Ada" --name "Speaker 3=Ada"
Two who get one name become one. Nothing is changed if a name isn't found.

Speech models:
  omatranscribe models download NAME...
  omatranscribe models remove NAME...
A transcript downloads those it needs by itself, once (up to 995 MB).

The exit code is 0 when it worked, 1 when it didn't, and 2 for a mistake in the
command.
)";

void print(FILE *stream, const QString &text) {
    std::fputs(text.toUtf8().constData(), stream);
    std::fflush(stream);
}

int mistake(const QString &message) {
    print(stderr, "omatranscribe: " + message + "\nSee omatranscribe --help\n");
    return 2;
}

int signalPipe[2];

// Only what is safe inside a signal handler: a byte that the event loop reads.
void onSignal(int) {
    const char byte = 1;
    [[maybe_unused]] const auto written = ::write(signalPipe[0], &byte, 1);
}

QString stageText(const Job &job) {
    switch (job.stage()) {
    case Job::LookingUp:
        return "Looking up the video";
    case Job::Downloading:
        return "Downloading";
    case Job::FetchingModel:
        return "Downloading the speech models, once";
    case Job::Preparing:
        return "Preparing the sound";
    case Job::Transcribing:
        return "Transcribing";
    case Job::FindingSpeakers:
        return "Telling the speakers apart";
    default:
        return {};
    }
}

QJsonObject resultObject(const Job &job) {
    const auto orNull = [](const QString &text) { return text.isEmpty() ? QJsonValue() : QJsonValue(text); };
    const bool ok = job.stage() == Job::Done;
    QJsonObject transcripts;
    for (const QString &path : job.transcriptPaths())
        transcripts.insert(QFileInfo(path).suffix(), path);
    QJsonArray speakers;
    const QStringList names = job.speakerNames();
    const QList<SpeakerSummary> voices = summarizeSpeakers(job.transcript());
    for (qsizetype i = 0; i < voices.size(); ++i)
        speakers << QJsonObject{{"name", names.value(i)},
                                {"seconds", double(voices[i].talkMs) / 1000},
                                {"sample", voices[i].sample}};
    return {{"ok", ok},
            {"error", ok ? QJsonValue() : job.stage() == Job::Cancelled ? QJsonValue("Stopped") : orNull(job.failure())},
            {"id", orNull(job.video().id)},
            {"title", orNull(job.video().title)},
            {"channel", orNull(job.video().channel)},
            {"url", orNull(job.video().url)},
            {"duration_seconds", double(job.video().durationMs) / 1000},
            {"language", orNull(job.language())},
            {"transcripts", transcripts},
            {"speakers", speakers},
            {"media", orNull(job.mediaPath())},
            {"warnings", QJsonArray::fromStringList(job.warnings())}};
}

int runJob(const JobOptions &options, bool json);

int get(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOptions({{"video", ""},
                       {"audio", ""},
                       {"no-transcript", ""},
                       {"discard-audio", ""},
                       {"json", ""},
                       {"output-dir", "", "dir"},
                       {"format", "", "list", "md"},
                       {"no-timestamps", ""},
                       {"no-speakers", ""},
                       {"model", "", "name", "whisper"},
                       {"language", "", "code"},
                       {"max-resolution", "", "lines", "1080"},
                       {"compatible", ""}});
    if (!parser.parse(QStringList{"get"} + arguments))
        return mistake(parser.errorText());
    if (parser.positionalArguments().size() != 1)
        return mistake("get takes one link");

    JobOptions options;
    options.url = parser.positionalArguments().constFirst();
    options.transcript = !parser.isSet("no-transcript");
    options.audio = parser.isSet("audio");
    options.video = parser.isSet("video");
    options.keepAudio = !parser.isSet("discard-audio");
    options.language = parser.value("language").toLower();
    options.timestamps = !parser.isSet("no-timestamps");
    options.speakers = !parser.isSet("no-speakers");
    options.compatible = parser.isSet("compatible");
    if (parser.isSet("output-dir"))
        options.outputDirectory = QDir(parser.value("output-dir")).absolutePath();

    options.model = parser.value("model").toLower();
    if (options.model != "whisper" && options.model != "parakeet")
        return mistake("--model takes whisper or parakeet");
    options.formats = {};
    for (const QString &name : parser.value("format").split(',')) {
        TranscriptFormat format;
        if (!formatOf('.' + name.trimmed(), &format))
            return mistake("--format takes md, txt and srt");
        options.formats |= format;
    }
    const QString resolution = parser.value("max-resolution");
    bool number = true;
    options.maxResolution = resolution == "best" ? 0 : resolution.toInt(&number);
    if (!number || (options.maxResolution < 144 && options.maxResolution != 0))
        return mistake("--max-resolution takes a number like 1080, or best");
    if (!options.wantsAnything())
        return mistake("--no-transcript needs --audio or --video");
    return runJob(options, parser.isSet("json"));
}

int runJob(const JobOptions &options, bool json) {
    EngineTranscriber transcriber;
    ModelStore models;
    Job job(&transcriber, &models, {});

    // Ctrl+C stops the download and clears up before leaving.
    QSocketNotifier *notifier = nullptr;
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, signalPipe) == 0) {
        notifier = new QSocketNotifier(signalPipe[1], QSocketNotifier::Read, &job);
        QObject::connect(notifier, &QSocketNotifier::activated, &job, [&job, notifier] {
            notifier->setEnabled(false);
            job.cancel();
        });
        struct sigaction action = {};
        action.sa_handler = onSignal;
        action.sa_flags = SA_RESTART;
        ::sigaction(SIGINT, &action, nullptr);
        ::sigaction(SIGTERM, &action, nullptr);
    }

    // On a terminal one line updates in place; in a log each stage gets one.
    const bool terminal = ::isatty(STDERR_FILENO);
    QString shown;
    QObject::connect(&job, &Job::changed, &job, [&] {
        QString line = stageText(job);
        if (terminal && job.progress() >= 0 && !line.isEmpty())
            line += QString(" %1 %").arg(int(job.progress() * 100));
        if (line == shown)
            return;
        shown = line;
        if (terminal)
            print(stderr, "\r\033[K" + line);
        else if (!line.isEmpty())
            print(stderr, line + '\n');
    });
    QObject::connect(&job, &Job::ended, &job, [&] {
        const bool ok = job.stage() == Job::Done;
        for (const QString &warning : job.warnings())
            print(stderr, "Note: " + warning + '\n');
        if (job.stage() == Job::Failed)
            print(stderr, "Failed: " + job.failure() + '\n');
        else if (job.stage() == Job::Cancelled)
            print(stderr, "Stopped\n");
        if (json)
            print(stdout, QString::fromUtf8(QJsonDocument(resultObject(job)).toJson()));
        else if (ok)
            for (const QString &path : job.transcriptPaths() + QStringList{job.mediaPath()})
                if (!path.isEmpty())
                    print(stdout, path + '\n');
        QCoreApplication::exit(ok ? 0 : 1);
    });
    // From inside the event loop, so a job that fails at once can still end it.
    QMetaObject::invokeMethod(&job, [&job, options] { job.start(options); }, Qt::QueuedConnection);
    return QCoreApplication::exec();
}

int speakers(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOption({"name", "", "old=new"});
    if (!parser.parse(QStringList{"speakers"} + arguments))
        return mistake(parser.errorText());
    const QStringList files = parser.positionalArguments();
    if (files.isEmpty())
        return mistake("speakers takes one or more transcripts");
    QHash<QString, QString> names;
    for (const QString &change : parser.values("name")) {
        const QString from = change.section('=', 0, 0).trimmed(), to = cleanName(change.section('=', 1));
        if (from.isEmpty() || to.isEmpty())
            return mistake("--name takes OLD=NEW");
        names.insert(from, to);
    }

    QSet<QString> found;
    QStringList texts, listed;
    for (const QString &path : files) {
        TranscriptFormat format;
        if (!formatOf(path, &format))
            return mistake("not a transcript: " + path);
        QString text;
        if (const QString problem = readText(path, &text); !problem.isEmpty()) {
            print(stderr, "Failed: " + path + ": " + problem + '\n');
            return 1;
        }
        // Only Markdown says who its speakers are.
        if (names.isEmpty() && format != TranscriptFormat::Markdown)
            return mistake("only a Markdown transcript lists its speakers");
        listed += speakersIn(text);
        texts << renameSpeakers(text, format, names, &found);
    }
    if (names.isEmpty()) {
        listed.removeDuplicates();
        for (const QString &name : std::as_const(listed))
            print(stdout, name + '\n');
        return 0;
    }
    for (auto it = names.begin(); it != names.end(); ++it) {
        if (!found.contains(it.key())) {
            print(stderr, "Failed: there is no speaker called \"" + it.key() + "\"\n");
            return 1;
        }
    }
    for (qsizetype i = 0; i < files.size(); ++i) {
        if (const QString problem = writeText(files[i], texts[i]); !problem.isEmpty()) {
            print(stderr, "Failed: " + files[i] + ": " + problem + '\n');
            return 1;
        }
    }
    return 0;
}

int models(const QStringList &arguments) {
    ModelStore store;
    const QString action = arguments.value(0);
    const QStringList keys = arguments.mid(1);
    for (const QString &key : keys)
        if (store.model(key).key.isEmpty())
            return mistake("no model is called " + key);
    if (action.isEmpty()) {
        for (const ModelFile &model : store.models())
            print(stdout, QString("%1  %2 MB  %3  %4\n")
                              .arg(model.key, -8)
                              .arg(qRound(double(model.size) / 1e6), 4)
                              .arg(store.isPresent(model.key) ? "installed" : "missing", -9)
                              .arg(model.name));
        return 0;
    }
    if ((action != "download" && action != "remove") || keys.isEmpty())
        return mistake("models takes nothing, or download or remove and a name");
    if (action == "remove") {
        for (const QString &key : keys) {
            if (!store.remove(key)) {
                print(stderr, "Failed: can't remove " + store.path(key) + '\n');
                return 1;
            }
        }
        return 0;
    }
    int shown = -1;
    QObject::connect(&store, &ModelStore::progressed, &store, [&](double fraction) {
        if (const int percent = int(fraction * 100); percent != shown && ::isatty(STDERR_FILENO))
            print(stderr, QString("\r\033[KDownloading %1 %").arg(shown = percent));
    });
    const char *const clear = ::isatty(STDERR_FILENO) ? "\r\033[K" : "";
    QObject::connect(&store, &ModelStore::finished, &store, [&] {
        print(stderr, clear);
        QCoreApplication::exit(0);
    });
    QObject::connect(&store, &ModelStore::failed, &store, [&](const QString &reason) {
        print(stderr, clear + ("Failed: " + reason + '\n'));
        QCoreApplication::exit(1);
    });
    QMetaObject::invokeMethod(&store, [&store, keys] { store.download(keys); }, Qt::QueuedConnection);
    return QCoreApplication::exec();
}

} // namespace

bool isCommandLine(const QStringList &arguments) {
    static const QStringList commands{"get", "speakers", "models", "help", "--help", "-h", "--version", "-v"};
    // An unknown word is a mistake to report, not a window to open.
    return !arguments.isEmpty()
        && (commands.contains(arguments[0]) || (arguments[0] != "open" && normalizedUrl(arguments[0]).isEmpty()));
}

int runCommandLine(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("omatranscribe");
    const QStringList arguments = app.arguments().mid(1);
    static const QHash<QString, int (*)(const QStringList &)> commands{{"get", get}, {"speakers", speakers}, {"models", models}};
    if (const auto command = commands.value(arguments[0])) {
        if (arguments.contains("--help") || arguments.contains("-h")) {
            print(stdout, kHelp);
            return 0;
        }
        return command(arguments.mid(1));
    }
    if (arguments[0] == "--version" || arguments[0] == "-v") {
        print(stdout, "omatranscribe " OMATRANSCRIBE_VERSION "\n");
        return 0;
    }
    if (arguments[0] == "help" || arguments[0] == "--help" || arguments[0] == "-h") {
        print(stdout, kHelp);
        return 0;
    }
    return mistake("unknown command: " + arguments[0]);
}
