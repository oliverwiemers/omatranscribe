#include "cli.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSocketNotifier>
#include <cstdio>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include "job.h"
#include "modelstore.h"

namespace {

const char *const kHelp = R"(Omatranscribe downloads a video and turns what is said in it into text, on this machine.

Usage:
  omatranscribe [open] [URL]        Open the window, with the link filled in
  omatranscribe get URL [options]   Do it here, without a window

Options for get:
  --video               Save the video too (up to 1080p, Matroska)
  --audio               Without a transcript, save the audio; add --video for both in one file
  --no-transcript       Don't transcribe; needs --audio or --video
  --discard-audio       Delete the audio once the transcript is written
  --output-dir DIR      Where to save (default: Downloads/Omatranscribe)
  --language CODE       The language spoken, like "de" (default: from the video, or detected)
  --json                Print the result as one JSON object

Without --json, get prints the path of each file it saved, the transcript first.
Progress and errors go to stderr. The exit code is 0 when it worked, 1 when it
didn't, and 2 for a mistake in the command.

The first transcript downloads the speech model once (886 MB).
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
        return "Downloading the speech model, once";
    case Job::Preparing:
        return "Preparing the sound";
    case Job::Transcribing:
        return "Transcribing";
    default:
        return {};
    }
}

QJsonObject resultObject(const Job &job) {
    const auto orNull = [](const QString &text) { return text.isEmpty() ? QJsonValue() : QJsonValue(text); };
    const bool ok = job.stage() == Job::Done;
    return {{"ok", ok},
            {"error", ok ? QJsonValue() : job.stage() == Job::Cancelled ? QJsonValue("Stopped") : orNull(job.failure())},
            {"id", orNull(job.video().id)},
            {"title", orNull(job.video().title)},
            {"channel", orNull(job.video().channel)},
            {"url", orNull(job.video().url)},
            {"duration_seconds", double(job.video().durationMs) / 1000},
            {"language", orNull(job.language())},
            {"transcript", orNull(job.transcriptPath())},
            {"media", orNull(job.mediaPath())},
            {"warnings", QJsonArray::fromStringList(job.warnings())}};
}

int get(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOptions({{"video", ""},
                       {"audio", ""},
                       {"no-transcript", ""},
                       {"discard-audio", ""},
                       {"json", ""},
                       {"output-dir", "", "dir"},
                       {"language", "", "code"}});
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
    if (parser.isSet("output-dir"))
        options.outputDirectory = QDir(parser.value("output-dir")).absolutePath();
    if (!options.wantsAnything())
        return mistake("--no-transcript needs --audio or --video");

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
        if (parser.isSet("json"))
            print(stdout, QString::fromUtf8(QJsonDocument(resultObject(job)).toJson()));
        else if (ok)
            for (const QString &path : {job.transcriptPath(), job.mediaPath()})
                if (!path.isEmpty())
                    print(stdout, path + '\n');
        QCoreApplication::exit(ok ? 0 : 1);
    });
    // From inside the event loop, so a job that fails at once can still end it.
    QMetaObject::invokeMethod(&job, [&job, options] { job.start(options); }, Qt::QueuedConnection);
    return QCoreApplication::exec();
}

} // namespace

bool isCommandLine(const QStringList &arguments) {
    static const QStringList commands{"get", "help", "--help", "-h", "--version", "-v"};
    // An unknown word is a mistake to report, not a window to open.
    return !arguments.isEmpty()
        && (commands.contains(arguments[0]) || (arguments[0] != "open" && normalizedUrl(arguments[0]).isEmpty()));
}

int runCommandLine(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("omatranscribe");
    const QStringList arguments = app.arguments().mid(1);
    if (arguments[0] == "get") {
        if (arguments.contains("--help") || arguments.contains("-h")) {
            print(stdout, kHelp);
            return 0;
        }
        return get(arguments.mid(1));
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
