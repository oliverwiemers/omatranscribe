#include "cli.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QSocketNotifier>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#include "collection.h"
#include "history.h"
#include "job.h"
#include "knownlists.h"
#include "library.h"
#include "localfiles.h"
#include "modelstore.h"
#include "queue.h"
#include "speakernames.h"

namespace {

const char *const kHelp = R"(Omatranscribe turns what is said in a video into text, on this machine. It downloads
the video from a link, or takes a file of your own.

Usage:
)"
#ifdef OMATRANSCRIBE_GUI
R"(  omatranscribe [open] [URL|FILE]   Open the window, with the link or file filled in
)"
#endif
R"(  omatranscribe get URL|FILE... [options]
                                    Do it here, without a window
  omatranscribe list URL|FOLDER     Show the videos of a playlist or channel, or the
                                    audio and video files in a folder
  omatranscribe browsers            Show the browsers that are signed in to YouTube
  omatranscribe speakers FILE...    List or name the speakers in transcripts
  omatranscribe search WORDS...     Find where something is said, in all transcripts
  omatranscribe join FOLDER         Put the transcripts of a folder into one file
  omatranscribe models              List, download or remove the speech models
  omatranscribe skill [install]     Print the skill that shows coding agents how to
                                    use this, or install it for them

Options for get:
  --video               Save the video too
  --audio               Without a transcript, save the audio; add --video for both in one file
  --no-transcript       Don't transcribe; needs --audio or --video
  --discard-audio       Delete the audio once the transcript is written
  --output-dir DIR      Where to save (default: Downloads/Omatranscribe)
  --json                Print the result as one JSON object
  --browser NAME        Use the YouTube login of this browser; see below

  --format LIST         md, txt and srt, or several like "md,srt" (default: md)
  --no-timestamps       Leave the times out of md and txt
  --no-speakers         Don't tell the speakers apart
  --model NAME          whisper, the most complete, or parakeet, twice as fast
                        for 25 European languages (default: whisper)
  --language CODE       The language spoken, like "de" (default: from the video, or detected)

  --max-resolution N    Up to 720, 1080, 1440 or 2160, or "best" (default: 1080)
  --compatible          H.264 and AAC in MP4 (or M4A), which play everywhere,
                        rather than the smallest files

  --at-once N           Transcribe up to 4 of a list at a time, and load five more
                        in the meantime (default: 1, and one more). Each takes a
                        speech model of its own into memory. On a Mac with an M4,
                        two take a fifth less time with Parakeet and hardly less
                        with Whisper, and more than two are no better
  --faster              With --browser, start a video every 5 seconds; see below

Without --json, get prints the path of each file it saved, the transcripts
first. Progress and errors go to stderr.

Playlists and channels:
  omatranscribe list URL [--items LIST] [--reload] [--json]
  omatranscribe get URL --items 1-10,15
  omatranscribe get URL --all [--again] [--reload]
The numbers are those that list shows; a channel starts with its newest video.
Each playlist or channel gets a folder of its own inside --output-dir, with an
index.md that links every transcript in it. Videos that are already there are
skipped, so the same command goes on where it stopped. One that fails doesn't
stop the others. If the list itself breaks off while it is read, the videos that
were found are shown or fetched, and the exit code is 1. After the first 20 it
starts one every 15 seconds at most, or YouTube would block it. A link to a
channel's /videos, /streams or /shorts means only those. A link to a video
inside a playlist means that video, or with --items or --all the playlist.
What was done before is remembered, wherever its files are now: a video whose
transcript was moved, deleted or saved to another folder is left out too. --again
takes those as well. With --json, list says for each video in which formats it
was "done". A link to one video always means that one.
The list of a channel is remembered too, and only what is new is asked for. All
of it is read again once a week, or with --reload: only then does it show which
of the older videos were deleted or renamed.

Your own files:
  omatranscribe get interview.m4a talk.mp4
  omatranscribe list ~/Recordings
  omatranscribe get ~/Recordings --all
Anything ffmpeg can read. They are only read, never changed, and the transcripts
go to --output-dir like all others. A folder is a list like a playlist, with the
folders inside it. Files are recognized by what is in them, so one that was
renamed or moved since isn't transcribed again.

With a YouTube login:
  omatranscribe browsers
  omatranscribe get URL --browser firefox
  omatranscribe list URL --browser "brave:Default"
For what YouTube shows only to you, to members, or to those old enough, like
https://www.youtube.com/playlist?list=WL, which is "Watch later". browsers
shows the names to use. The login is read from the browser each time and not
kept, and other sites never get it. YouTube can suspend an account that
downloads a lot, so with one a list starts a video every 10 seconds at most.
--faster makes that 5, which is more than YouTube may like: the account is yours
to risk.

Naming speakers, in every file given:
  omatranscribe speakers talk.md
  omatranscribe speakers talk.md talk.srt --name "Speaker 1=Ada" --name "Speaker 3=Ada"
  omatranscribe speakers *.md *.srt --main Ada
Two who get one name become one. Nothing is changed if a name isn't found.
--main names whoever says at least twice as much as any other speaker of a
transcript, unless they have a name already, and prints the files it changed.
It goes by the Markdown file and takes along those beside it with the same name.

Searching:
  omatranscribe search churn rate
  omatranscribe search "churn rate" --json
  omatranscribe search price --in ~/Downloads/Omatranscribe/CHANNEL
Finds the paragraphs that have all of these words, or a phrase as it is when it is
in quotes. Words are found from their beginning. Each is one line: the link that
starts the video there or the path of the transcript, the time, the title and the
text. It looks through Downloads/Omatranscribe, or --in DIR, and the folders of
the lists in it. --limit N shows more or fewer than 50.

One file for all, for services that don't take many:
  omatranscribe join ~/Downloads/Omatranscribe/CHANNEL
  omatranscribe join ~/Downloads/Omatranscribe/CHANNEL --max-tokens 100000
Writes "NAME - complete.md" into the folder, or several parts with --max-tokens,
and prints their paths. Run again, it replaces those. --no-timestamps leaves the
times out. Agents that can read files are better off with the index.md.

Speech models:
  omatranscribe models download NAME...
  omatranscribe models remove NAME...
A transcript downloads those it needs by itself, once (up to 995 MB).

For other programs:
  --models-dir DIR      Keep the speech models in this folder, for every command.
                        The variable OMATRANSCRIBE_MODELS does the same
  --progress json       With get, list and models: report on stderr as one JSON
                        object per line. Its "event" is listing, models, stage,
                        video, note or error

The exit code is 0 when all of it worked, 1 when something didn't, and 2 for a
mistake in the command.
)";

void print(FILE *stream, const QString &text) {
    std::fputs(text.toUtf8().constData(), stream);
    std::fflush(stream);
}

// With --progress json stderr is for a program: one object on each line.
bool jsonProgress = false;

void send(const QString &event, QJsonObject fields) {
    fields.insert("event", event);
    print(stderr, QString::fromUtf8(QJsonDocument(fields).toJson(QJsonDocument::Compact)) + '\n');
    // The program that asked is gone, so nobody waits for the rest.
    static bool alone = false;
    if (!alone && std::ferror(stderr)) {
        alone = true;
        ::raise(SIGTERM);
    }
}

int mistake(const QString &message) {
    if (jsonProgress)
        send("error", {{"message", message}});
    else
        print(stderr, "omatranscribe: " + message + "\nSee omatranscribe --help\n");
    return 2;
}

int signalPipe[2];

// Only what is safe inside a signal handler: a byte that the event loop reads.
void onSignal(int) {
    const char byte = 1;
    [[maybe_unused]] const auto written = ::write(signalPipe[0], &byte, 1);
}

// Calls stop at the first Ctrl+C, so that it clears up before leaving.
void onInterrupt(QObject *context, std::function<void()> stop) {
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, signalPipe) != 0)
        return;
    auto *notifier = new QSocketNotifier(signalPipe[1], QSocketNotifier::Read, context);
    QObject::connect(notifier, &QSocketNotifier::activated, context, [notifier, stop = std::move(stop)] {
        notifier->setEnabled(false);
        stop();
    });
    struct sigaction action = {};
    action.sa_handler = onSignal;
    action.sa_flags = SA_RESTART;
    ::sigaction(SIGINT, &action, nullptr);
    ::sigaction(SIGTERM, &action, nullptr);
}

QJsonValue orNull(const QString &text) { return text.isEmpty() ? QJsonValue() : QJsonValue(text); }

// 0 to 1, or nothing while that isn't known.
QJsonValue share(double progress) { return progress < 0 ? QJsonValue() : QJsonValue(std::round(progress * 1000) / 1000); }

// What is said on stderr. For someone at a terminal one line updates in place,
// in a log each new text gets one, and with --progress json each is an event.
class ProgressLine {
public:
    ProgressLine() {
        m_timer.setSingleShot(true);
        QObject::connect(&m_timer, &QTimer::timeout, &m_timer, [this] { flush(); });
    }
    void show(const QString &text, double progress = -1) {
        if (jsonProgress)
            return;
        QString line = text;
        if (m_terminal && progress >= 0 && !line.isEmpty())
            line += QString(" %1 %").arg(int(progress * 100));
        if (line == m_shown)
            return;
        m_shown = line;
        if (m_terminal)
            print(stderr, "\r\033[K" + line);
        else if (!line.isEmpty())
            print(stderr, line + '\n');
    }
    // A line of its own, which stays.
    void note(const QString &text) {
        if (jsonProgress)
            return send("note", {{"message", text}});
        show({});
        print(stderr, text + '\n');
    }
    void warning(const QString &text) { note(jsonProgress ? text : "Note: " + text); }
    // Why it didn't work.
    void failure(const QString &message, const QString &shown) {
        if (jsonProgress)
            event("error", {{"message", message}});
        else
            note(shown);
    }

    // The events below are only for --progress json.
    void listing(qsizetype count) { progress("listing", {}, "listing", {{"count", double(count)}}); }
    void model(const ModelStore &models) {
        const QString key = models.downloading();
        const double done = models.modelProgress();
        const QJsonObject fields{{"name", models.model(key).name}, {"progress", share(done)}};
        // The end of one isn't held back.
        if (done >= 1)
            event("models", fields);
        else
            progress("models", key, "models", fields);
    }
    void stage(int index, int total, const QString &id, const QString &title, const QString &name, double done) {
        progress("video " + QString::number(index), name, "stage",
                 {{"index", index}, {"total", total}, {"id", orNull(id)}, {"title", orNull(title)}, {"stage", name}, {"progress", share(done)}});
    }
    // result is as get --json has it.
    void video(int index, int total, const QJsonObject &result, const QStringList &files) {
        event("video", {{"index", index}, {"total", total}, {"id", result.value("id")}, {"title", result.value("title")},
                        {"status", result.value("status")}, {"error", result.value("error")},
                        {"files", QJsonArray::fromStringList(files)}});
    }
    // Waiting is said once, not as often as anything changes meanwhile.
    void waiting(const QString &text) {
        if (jsonProgress && text != m_waiting)
            note(text);
        m_waiting = text;
    }
    // Sends what was held back.
    void flush() {
        m_timer.stop();
        for (Told &told : m_told) {
            if (told.held.isEmpty())
                continue;
            told.sent = std::exchange(told.held, {});
            send(told.event, told.sent);
            told.since.start();
        }
    }

private:
    // How far something is, as last told.
    struct Told {
        QString part, event;
        QJsonObject sent, held;
        QElapsedTimer since;
    };

    // Something that happened, which makes how far it was before old news.
    void event(const QString &name, const QJsonObject &fields) {
        if (!jsonProgress)
            return;
        m_timer.stop();
        m_told.clear();
        send(name, fields);
    }
    // How far something is, and at which part of it. Of one and the same there
    // are about five a second at most, and the latest waits for its turn.
    void progress(const QString &of, const QString &part, const QString &event, const QJsonObject &fields) {
        if (!jsonProgress)
            return;
        m_waiting.clear();
        constexpr int between = 200;
        Told &told = m_told[of];
        const bool same = told.part == part && !told.sent.isEmpty();
        told.held = {};
        // Nothing new isn't news, and takes back what was held.
        if (same && told.sent == fields)
            return;
        if (same && told.since.elapsed() < between) {
            told.event = event;
            told.held = fields;
            if (!m_timer.isActive())
                m_timer.start(between - int(told.since.elapsed()));
            return;
        }
        told.part = part;
        send(event, fields);
        told.sent = fields;
        told.since.start();
    }

    const bool m_terminal = ::isatty(STDERR_FILENO);
    QString m_shown, m_waiting;
    QHash<QString, Told> m_told; // by what it is about
    QTimer m_timer;
};

// As --progress json names them; nothing for those it leaves out.
QString stageName(const Job &job) {
    switch (job.stage()) {
    case Job::LookingUp:
        return "looking";
    case Job::Downloading:
        return "downloading";
    case Job::Preparing:
        // A file of one's own is in this stage before it was looked at.
        return job.video().id.isEmpty() ? "looking" : "transcribing";
    case Job::Transcribing:
        return "transcribing";
    case Job::FindingSpeakers:
        return "speakers";
    default:
        return {};
    }
}

// The transcripts first.
QStringList savedBy(const Job &job) {
    QStringList files = job.transcriptPaths();
    if (!job.mediaPath().isEmpty())
        files << job.mediaPath();
    return files;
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

// One's own files have no link, but a path.
QJsonValue linkOrNull(const QString &url) { return isLocal(url) ? QJsonValue() : orNull(url); }

QJsonObject byEnding(const QStringList &paths) {
    QJsonObject files;
    for (const QString &path : paths)
        files.insert(QFileInfo(path).suffix(), path);
    return files;
}

QJsonObject resultObject(const Job &job) {
    const bool ok = job.stage() == Job::Done;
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
            {"url", linkOrNull(job.video().url)},
            {"file", orNull(localPath(job.video().url))},
            {"duration_seconds", double(job.video().durationMs) / 1000},
            {"language", orNull(job.language())},
            {"transcripts", byEnding(job.transcriptPaths())},
            {"speakers", speakers},
            {"media", orNull(job.mediaPath())},
            {"warnings", QJsonArray::fromStringList(job.warnings())}};
}

// The numbers in "1-10,15,20-", as the first and last of each part.
class Items {
public:
    static constexpr int kNoEnd = 1 << 30;

    bool read(const QString &text) {
        static const QRegularExpression part("^\\s*(\\d{1,6})(?:\\s*(-)\\s*(\\d{1,6})?)?\\s*$");
        for (const QString &each : text.split(',')) {
            const QRegularExpressionMatch match = part.match(each);
            const int from = match.captured(1).toInt();
            const int to = match.captured(2).isEmpty() ? from : match.captured(3).isEmpty() ? kNoEnd : match.captured(3).toInt();
            if (!match.hasMatch() || from < 1 || to < from)
                return false;
            m_parts << qMakePair(from, to);
        }
        return true;
    }
    bool contains(int number) const {
        return std::any_of(m_parts.begin(), m_parts.end(),
                           [&](const auto &part) { return number >= part.first && number <= part.second; });
    }
    // How much of the list has to be read for them; 0 for all.
    int most() const {
        int last = 0;
        for (const auto &part : m_parts)
            last = std::max(last, part.second);
        return last == kNoEnd ? 0 : last;
    }

private:
    QList<QPair<int, int>> m_parts;
};

QString obstacleText(ListedVideo::Obstacle obstacle) {
    switch (obstacle) {
    case ListedVideo::Live:
        return "Still live";
    case ListedVideo::Upcoming:
        return "Not out yet";
    case ListedVideo::Gone:
        return "Private or deleted";
    case ListedVideo::Private:
        return "Private";
    case ListedVideo::Members:
        return "Members only";
    case ListedVideo::Silent:
        return "No sound in it";
    case ListedVideo::None:
        break;
    }
    return {};
}

// What is wrong with a list, or nothing. Half of one is no success, though its
// videos are good.
QString listProblem(const CollectionReader &reader) {
    if (reader.stopped())
        return "Stopped";
    return !reader.failure().isEmpty() ? reader.failure() : reader.gap().isEmpty() ? QString() : "The list is incomplete: " + reader.gap();
}

// Whether another try may find more: not of a page that has no videos, nor of a
// folder without any.
bool isIncomplete(const CollectionReader &reader) { return reader.stopped() || !reader.gap().isEmpty(); }

// A whole channel is only asked for what is new since it was last read, as in the
// window. A link to one of its tabs, or to its front page, means that alone here,
// and is read as it is.
void startList(CollectionReader *reader, const QString &url, const Login &login, int most, bool anew) {
    static const KnownLists lists;
    const QString channel = channelOf(url);
    if (!channel.isEmpty() && QUrl(url).path(QUrl::FullyEncoded).section('/', 0, -1, QString::SectionSkipEmpty) == channel.mid(1))
        reader->startWhole(url, login, &lists, anew, anew ? 0 : most);
    else
        reader->start(url, login, most);
}

const char *const kLoginHint = " It may work with a login: add --browser NAME. omatranscribe browsers shows the names.";

// The login that --browser asks for, or what is wrong with that.
QString readLogin(const QCommandLineParser &parser, Login *login) {
    if (!parser.isSet("browser"))
        return {};
    const QList<Login> logins = findLogins();
    *login = loginNamed(logins, parser.value("browser"));
    if (*login)
        return {};
    QStringList names;
    for (const Login &each : logins)
        names << '"' + each.key + '"';
    return names.isEmpty() ? QString("no browser here is signed in to YouTube")
                           : "--browser takes one that is signed in to YouTube: " + names.join(", ");
}

int runJob(const JobOptions &options, bool json);
// How a list is done, other than what is made of each of its videos.
struct ListOptions {
    bool again = false, anew = false, faster = false;
    int atOnce = 1;
};
int runQueue(const JobOptions &options, const QStringList &links, const Items &items, const ListOptions &how, bool json);

int get(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOptions({{"video", ""},
                       {"audio", ""},
                       {"no-transcript", ""},
                       {"discard-audio", ""},
                       {"json", ""},
                       {"items", "", "list"},
                       {"all", ""},
                       {"again", ""},
                       {"reload", ""},
                       {"browser", "", "name"},
                       {"output-dir", "", "dir"},
                       {"format", "", "list", "md"},
                       {"no-timestamps", ""},
                       {"no-speakers", ""},
                       {"model", "", "name", "whisper"},
                       {"language", "", "code"},
                       {"max-resolution", "", "lines", "1080"},
                       {"compatible", ""},
                       {"at-once", "", "number", "1"},
                       {"faster", ""}});
    if (!parser.parse(QStringList{"get"} + arguments))
        return mistake(parser.errorText());
    // Files by their full path. What is neither a link nor a file fails later,
    // without the others.
    QStringList links;
    for (const QString &argument : parser.positionalArguments())
        links << (sourceIn(argument).isEmpty() ? argument : sourceIn(argument));
    if (links.isEmpty())
        return mistake("get takes a link or a file");
    const bool many = parser.isSet("items") || parser.isSet("all");
    if (many && links.size() > 1)
        return mistake("--items and --all take one playlist, channel or folder");
    if (parser.isSet("again") && !many)
        return mistake("--again goes with --items or --all; a single one is done again anyway");
    if (parser.isSet("reload") && !many)
        return mistake("--reload goes with --items or --all");
    if (parser.isSet("faster") && !parser.isSet("browser"))
        return mistake("--faster goes with --browser; YouTube blocks who asks faster without a login");
    ListOptions how{parser.isSet("again"), parser.isSet("reload"), parser.isSet("faster")};
    how.atOnce = parser.value("at-once").toInt();
    if (how.atOnce < 1 || how.atOnce > 4)
        return mistake("--at-once takes a number from 1 to 4");
    Items items;
    if (many && !items.read(parser.isSet("items") ? parser.value("items") : "1-"))
        return mistake("--items takes numbers like 1-10,15");

    JobOptions options;
    options.url = links.constFirst();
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
    if (!options.transcript && std::any_of(links.begin(), links.end(), isLocal))
        return mistake("a transcript is all there is to get of your own files, so leave out --no-transcript");
    if (const QString problem = readLogin(parser, &options.login); !problem.isEmpty())
        return mistake(problem);
    if (many || links.size() > 1)
        return runQueue(options, links, items, how, parser.isSet("json"));
    return runJob(options, parser.isSet("json"));
}

int runJob(const JobOptions &options, bool json) {
    EngineTranscriber transcriber;
    ModelStore models;
    Job job(&transcriber, &models, {});

    onInterrupt(&job, [&job] { job.cancel(); });
    ProgressLine line;
    const auto stage = [&](const QString &name, double progress) {
        line.stage(1, 1, job.video().id, job.video().title, name, progress);
    };
    QObject::connect(&job, &Job::changed, &job, [&] {
        line.show(stageText(job), job.progress());
        if (const QString name = stageName(job); !name.isEmpty())
            stage(name, job.progress());
    });
    QObject::connect(&job, &Job::saving, &job, [&] { stage("saving", -1); });
    QObject::connect(&models, &ModelStore::progressed, &job, [&] { line.model(models); });
    QObject::connect(&job, &Job::ended, &job, [&] {
        const bool ok = job.stage() == Job::Done;
        History().add(job);
        for (const QString &warning : job.warnings())
            line.warning(warning);
        QJsonObject result = resultObject(job);
        result.insert("status", ok ? "saved" : "failed");
        line.video(1, 1, result, savedBy(job));
        if (job.stage() == Job::Failed) {
            const QString hint = job.isCollection() ? " Add --items 1-10, or --all for everything. omatranscribe list shows it."
                                 : job.wantsLogin() ? kLoginHint
                                                    : "";
            if (!jsonProgress)
                line.note("Failed: " + job.failure() + hint);
            else if (!hint.isEmpty())
                line.note(hint.trimmed());
        } else if (job.stage() == Job::Cancelled) {
            line.failure("Stopped", "Stopped");
        }
        if (json)
            print(stdout, QString::fromUtf8(QJsonDocument(resultObject(job)).toJson()));
        else if (ok)
            for (const QString &path : savedBy(job))
                print(stdout, path + '\n');
        QCoreApplication::exit(ok ? 0 : 1);
    });
    // From inside the event loop, so a job that fails at once can still end it.
    QMetaObject::invokeMethod(&job, [&job, options] { job.start(options); }, Qt::QueuedConnection);
    return QCoreApplication::exec();
}

// Knows what lies in the folder that is saved to, also from before there was a
// history.
History historyWith(const QString &outputDirectory) {
    History history;
    history.learnFrom(outputDirectory.isEmpty() ? JobOptions::defaultOutputDirectory() : outputDirectory);
    return history;
}

int runQueue(const JobOptions &options, const QStringList &links, const Items &items, const ListOptions &how, bool json) {
    // Only one list leaves out what was done before. The others just add to it.
    History history = links.size() == 1 && !how.again ? historyWith(options.outputDirectory) : History();
    EngineTranscriber transcriber;
    ModelStore models;
    // What is loaded ahead fills the gaps that short videos and the pauses for
    // the site make, where several are transcribed at a time.
    std::vector<std::unique_ptr<Job>> owned;
    QList<Job *> jobs;
    for (int i = 0; i < how.atOnce + (how.atOnce > 1 ? 5 : 1); ++i) {
        owned.push_back(std::make_unique<Job>(&transcriber, &models, Job::Tools{}));
        jobs << owned.back().get();
    }
    Queue queue(jobs, how.atOnce);
    if (how.faster)
        queue.setPace(Queue::kAnyonesPace, Queue::kFasterPace);
    CollectionReader reader("yt-dlp");
    ProgressLine line;
    QJsonArray results;
    Collection collection;
    bool wantedLogin = false; // one of the videos
    // The number of each video among those asked for, by its place in the list.
    QHash<int, int> numbers;
    const auto tell = [&](int place, const QJsonObject &result, const QStringList &files) {
        line.video(numbers.value(place), int(numbers.size()), result, files);
    };
    onInterrupt(&queue, [&] {
        if (reader.running())
            reader.stop();
        else
            queue.cancel();
    });

    const auto finish = [&](const QString &problem) {
        const QString failure = problem.isEmpty() ? listProblem(reader) : problem;
        line.show({});
        if (json) {
            const bool many = !collection.id.isEmpty();
            const QJsonObject result{{"ok", failure.isEmpty() && queue.failed() == 0},
                                     {"error", orNull(failure)},
                                     {"incomplete", isIncomplete(reader)},
                                     {"title", orNull(collection.title)},
                                     {"channel", orNull(collection.channel)},
                                     {"url", linkOrNull(collection.url)},
                                     {"folder", many ? orNull(queue.folder()) : QJsonValue()},
                                     {"index", orNull(queue.indexPath())},
                                     {"videos", results}};
            print(stdout, QString::fromUtf8(QJsonDocument(result).toJson()));
        } else if (!queue.indexPath().isEmpty()) {
            print(stdout, queue.indexPath() + '\n');
        }
        if (queue.count() > 0)
            line.note(QString("Saved %1, %2 were already there, %3 failed")
                          .arg(queue.saved()).arg(queue.skipped()).arg(queue.failed()));
        if (!failure.isEmpty())
            line.failure(failure, failure == "Stopped" ? failure : "Failed: " + failure);
        if (wantedLogin || reader.wantsLogin())
            line.note(QString(kLoginHint).trimmed());
        QCoreApplication::exit(failure.isEmpty() && queue.failed() == 0 ? 0 : 1);
    };
    // What the list knows, for videos that never got looked up.
    const auto entry = [&](int place, const char *status, const QString &error = {}) {
        const ListedVideo &video = collection.videos[place];
        return QJsonObject{{"status", status},      {"ok", error.isEmpty()},       {"error", orNull(error)},
                           {"id", orNull(video.id)}, {"title", orNull(video.title)}, {"url", linkOrNull(video.url)},
                           {"file", orNull(localPath(video.url))}};
    };

    const auto begin = [&] {
        QList<int> places;
        int before = 0;
        const QString parent = options.outputDirectory.isEmpty() ? JobOptions::defaultOutputDirectory() : options.outputDirectory;
        const SavedFiles files(SavedFiles::folderFor(parent, collection));
        history.learn(files);
        for (int place = 0; place < collection.videos.size(); ++place)
            if (links.size() > 1 || items.contains(place + 1))
                numbers.insert(place, int(numbers.size()) + 1);
        for (int place = 0; place < collection.videos.size(); ++place) {
            const ListedVideo &video = collection.videos[place];
            if (links.size() == 1 && !items.contains(place + 1))
                continue;
            const History::Entry *entryBefore = links.size() == 1 && !how.again ? history.find(video) : nullptr;
            if (entryBefore && entryBefore->covers(options, video) && files.missing(options, video).wantsAnything()) {
                const QMap<Kind, QString> there = entryBefore->present();
                QStringList transcripts;
                QString media;
                for (auto it = there.begin(); it != there.end(); ++it) {
                    if (it.key() < Kind::Sound)
                        transcripts << it.value();
                    else
                        media = it.value();
                }
                QJsonObject result = entry(place, "done_before");
                result.insert("transcripts", byEnding(transcripts));
                result.insert("media", orNull(media));
                results << result;
                tell(place, result, media.isEmpty() ? transcripts : transcripts + QStringList{media});
                ++before;
                continue;
            }
            if (video.canGet(bool(options.login))) {
                places << place;
                continue;
            }
            const QString reason = obstacleText(video.obstacle);
            if (!jsonProgress)
                line.note("Left out: " + video.title + " (" + reason.toLower() + ')');
            results << entry(place, "unavailable", reason);
            tell(place, results.last().toObject(), {});
        }
        if (before > 0)
            line.note(QString("Left out %1 that were done before and are not in this folder. --again takes them too").arg(before));
        if (places.isEmpty() && results.isEmpty())
            return finish(!reader.gap().isEmpty() ? QString() : QString("The list has only %1 videos.").arg(collection.videos.size()));
        queue.start(options, collection, places);
    };

    QObject::connect(&reader, &CollectionReader::grew, &queue, [&] {
        // In a log, one line that it is at it is enough.
        line.show("Reading the list" + (::isatty(STDERR_FILENO) ? QString(": %1").arg(reader.collection().videos.size()) : QString()));
        line.listing(reader.collection().videos.size());
    });
    QObject::connect(&reader, &CollectionReader::ended, &queue, [&] {
        collection = reader.collection();
        line.flush();
        if (reader.stopped() || !reader.failure().isEmpty())
            return finish(listProblem(reader));
        // The videos that were found are as good as ever, and the same command
        // gets the others later. Said now too, because the end can be hours away.
        if (!reader.gap().isEmpty())
            line.note(listProblem(reader) + QString("\nGoing on with the %1 videos that were found").arg(collection.videos.size()));
        begin();
    });
    // One whose turn it isn't yet is nobody's business. Of several there is room
    // for the first in a terminal, while the events tell of all.
    const auto showOne = [&](const Job *job) {
        const int place = queue.placeOf(job);
        if (place < 0 || !job->running())
            return;
        const ListedVideo &listed = collection.videos[place];
        // Until it was looked up, the list knows which it is.
        const QString id = job->video().id.isEmpty() ? listed.id : job->video().id;
        const QString title = job->video().title.isEmpty() ? listed.title : job->video().title;
        if (job == queue.job())
            line.show(QString("[%1/%2] ").arg(queue.position() + 1).arg(queue.count()) + (title.isEmpty() ? "" : title + ": ")
                          + stageText(*job), job->progress());
        if (const QString name = stageName(*job); !name.isEmpty())
            line.stage(numbers.value(place), int(numbers.size()), id, title, name, job->progress());
    };
    const auto show = [&] {
        if (queue.state() == Queue::Pausing) {
            const QString why = queue.isOffline() ? "No connection, trying again soon" : "Waiting a moment, so the site doesn't block";
            line.show(QString("[%1/%2] ").arg(queue.position() + 1).arg(queue.count()) + why);
            line.waiting(why);
        } else if (queue.running()) {
            for (const Job *each : queue.jobs())
                showOne(each);
        }
    };
    for (const Job *each : jobs) {
        QObject::connect(each, &Job::changed, &queue, [&, each] { showOne(each); });
        QObject::connect(each, &Job::saving, &queue, [&, each] {
            line.stage(numbers.value(queue.placeOf(each)), int(numbers.size()), each->video().id, each->video().title, "saving", -1);
        });
    }
    QObject::connect(&models, &ModelStore::progressed, &queue, [&] { line.model(models); });
    QObject::connect(&queue, &Queue::changed, &queue, show);
    QObject::connect(&queue, &Queue::skippedOne, &queue, [&](int place, const QStringList &transcripts, const QString &media) {
        QJsonObject result = entry(place, "present");
        result.insert("transcripts", byEnding(transcripts));
        result.insert("media", orNull(media));
        results << result;
        tell(place, result, media.isEmpty() ? transcripts : transcripts + QStringList{media});
    });
    QObject::connect(&queue, &Queue::finishedOne, &queue, [&](int place) {
        const Job &job = *queue.job();
        const bool ok = job.stage() == Job::Done;
        history.add(job, collection.videos[place].url);
        QJsonObject result = resultObject(job);
        const QJsonObject listed = entry(place, ok ? "saved" : "failed");
        for (const char *key : {"status", "id", "title", "url", "file"})
            if (result.value(QLatin1String(key)).isUndefined() || result.value(QLatin1String(key)).isNull())
                result.insert(QLatin1String(key), listed.value(QLatin1String(key)));
        results << result;
        const QString title = result.value("title").toString(collection.videos[place].url);
        for (const QString &warning : job.warnings())
            line.warning(title + ": " + warning);
        tell(place, result, savedBy(job));
        wantedLogin = wantedLogin || job.wantsLogin();
        if (!ok && !jsonProgress)
            line.note("Failed: " + title + ": " + job.failure());
        if (ok && !json)
            for (const QString &path : savedBy(job))
                print(stdout, path + '\n');
    });
    QObject::connect(&queue, &Queue::ended, &queue, [&] {
        finish(queue.state() == Queue::Cancelled ? "Stopped" : queue.failure());
    });

    QMetaObject::invokeMethod(&queue, [&] {
        if (links.size() == 1) {
            const QString url = sourceIn(links.constFirst());
            return url.isEmpty() ? finish("That isn't a link, a file or a folder.") : startList(&reader, url, options.login, items.most(), how.anew);
        }
        QSet<QString> known;
        collection.sections << QString();
        for (const QString &link : links) {
            const QString url = sourceIn(link), id = isLocal(url) ? contentId(url) : youTubeId(url);
            if (const QString key = id.isEmpty() ? link : id; !known.contains(key)) {
                known << key;
                // One that isn't a link fails by itself, without the others.
                collection.videos << ListedVideo{id, isLocal(url) ? QFileInfo(url).completeBaseName() : QString(), url.isEmpty() ? link : url, 0, 0, ListedVideo::None};
            }
        }
        begin();
    }, Qt::QueuedConnection);
    return QCoreApplication::exec();
}

// The formats something was saved in before.
QJsonArray doneIn(const History::Entry *entry) {
    QJsonArray names;
    for (const Kind kind : kKinds)
        if (entry && entry->kinds.testFlag(kind))
            names << kindName(kind);
    return names;
}

int list(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOptions({{"items", "", "list", "1-"}, {"browser", "", "name"}, {"reload", ""}, {"json", ""}});
    if (!parser.parse(QStringList{"list"} + arguments))
        return mistake(parser.errorText());
    const QString url = sourceIn(parser.positionalArguments().value(0));
    if (parser.positionalArguments().size() != 1 || url.isEmpty())
        return mistake("list takes one link or folder");
    Items items;
    if (!items.read(parser.value("items")))
        return mistake("--items takes numbers like 1-10,15");
    Login login;
    if (const QString problem = readLogin(parser, &login); !problem.isEmpty())
        return mistake(problem);

    CollectionReader reader("yt-dlp");
    onInterrupt(&reader, [&] { reader.stop(); });
    const bool json = parser.isSet("json");
    // Only --json tells what was done before, and with many transcripts it takes
    // seconds to find out.
    const History history = json ? historyWith({}) : History();
    QJsonArray videos;
    ProgressLine line;
    int shown = 0;
    // A big channel takes a while, so each is shown as it comes.
    QObject::connect(&reader, &CollectionReader::grew, &reader, [&] {
        // Stopped while it looks for what is new, it has the list as it was. That
        // isn't what Ctrl+C asks for.
        if (reader.stopped())
            return;
        const Collection &collection = reader.collection();
        line.listing(collection.videos.size());
        for (; shown < collection.videos.size(); ++shown) {
            const ListedVideo &video = collection.videos[shown];
            const int number = shown + 1;
            if (!items.contains(number))
                continue;
            // A members' video stays marked: a login doesn't make one a member.
            const QString obstacle = obstacleText(video.obstacle);
            if (json)
                videos << QJsonObject{{"number", number},
                                      {"id", video.id},
                                      {"title", orNull(video.title)},
                                      {"url", linkOrNull(video.url)},
                                      {"file", orNull(localPath(video.url))},
                                      {"duration_seconds", video.durationMs > 0 ? QJsonValue(double(video.durationMs) / 1000) : QJsonValue()},
                                      {"section", orNull(collection.sections.value(video.section))},
                                      {"done", doneIn(history.find(video))},
                                      {"unavailable", video.canGet(bool(login)) ? QJsonValue() : orNull(obstacle)},
                                      {"members_only", video.obstacle == ListedVideo::Members}};
            else
                print(stdout, QStringList{QString::number(number), video.durationMs > 0 ? timestamp(video.durationMs) : "-",
                                          video.url, video.title + (obstacle.isEmpty() ? "" : " (" + obstacle.toLower() + ')')}
                                      .join('\t') + '\n');
        }
    });
    QObject::connect(&reader, &CollectionReader::ended, &reader, [&] {
        const Collection &collection = reader.collection();
        const QString failure = listProblem(reader);
        line.flush();
        if (json)
            print(stdout, QString::fromUtf8(QJsonDocument(QJsonObject{{"ok", failure.isEmpty()},
                                                                      {"error", orNull(failure)},
                                                                      {"incomplete", isIncomplete(reader)},
                                                                      {"id", orNull(collection.id)},
                                                                      {"title", orNull(collection.title)},
                                                                      {"channel", orNull(collection.channel)},
                                                                      {"url", linkOrNull(collection.url)},
                                                                      {"videos", videos}}).toJson()));
        if (!failure.isEmpty()) {
            const QString hint = reader.wantsLogin() ? kLoginHint : "";
            line.failure(failure, (reader.stopped() ? "" : "Failed: ") + failure + (jsonProgress ? QString() : hint));
            if (jsonProgress && !hint.isEmpty())
                line.note(hint.trimmed());
        }
        QCoreApplication::exit(failure.isEmpty() ? 0 : 1);
    });
    QMetaObject::invokeMethod(&reader, [&] { startList(&reader, url, login, items.most(), parser.isSet("reload")); }, Qt::QueuedConnection);
    return QCoreApplication::exec();
}

int browsers(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOption({"json", ""});
    if (!parser.parse(QStringList{"browsers"} + arguments))
        return mistake(parser.errorText());
    if (!parser.positionalArguments().isEmpty())
        return mistake("browsers takes nothing");
    const QList<Login> logins = findLogins();
    QJsonArray list;
    for (const Login &login : logins) {
        list << QJsonObject{{"name", login.key}, {"browser", login.browser}, {"profile", login.profile}};
        if (!parser.isSet("json"))
            print(stdout, login.key + '\t' + login.browser + '\t' + login.profile + '\n');
    }
    if (parser.isSet("json"))
        print(stdout, QString::fromUtf8(QJsonDocument(list).toJson()));
    else if (logins.isEmpty())
        print(stderr, "No browser here is signed in to YouTube\n");
    return 0;
}

// The files of one transcript differ only in their endings.
int nameMain(const QStringList &files, const QString &name) {
    QMap<QString, QStringList> transcripts;
    for (const TranscriptFormat wanted : kTranscriptFormats) {
        for (const QString &path : files) {
            TranscriptFormat format;
            if (!formatOf(path, &format))
                return mistake("not a transcript: " + path);
            if (format == wanted)
                transcripts[path.section('.', 0, -2)] << path;
        }
    }
    for (const QStringList &paths : std::as_const(transcripts)) {
        bool named = false;
        if (const QString problem = nameMainVoice(paths, name, &named); !problem.isEmpty()) {
            print(stderr, "Failed: " + paths.first() + ": " + problem + '\n');
            return 1;
        }
        if (named)
            print(stdout, paths.join('\n') + '\n');
    }
    return 0;
}

int speakers(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOptions({{"name", "", "old=new"}, {"main", "", "name"}});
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
    if (parser.isSet("main")) {
        if (!names.isEmpty() || cleanName(parser.value("main")).isEmpty())
            return mistake("--main takes a name, and goes without --name");
        return nameMain(files, parser.value("main"));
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

int search(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOptions({{"in", "", "dir", JobOptions::defaultOutputDirectory()}, {"limit", "", "count", "50"}, {"json", ""}});
    if (!parser.parse(QStringList{"search"} + arguments))
        return mistake(parser.errorText());
    QStringList words;
    // The shell takes the quotes off a phrase, but leaves it in one piece.
    for (const QString &argument : parser.positionalArguments())
        words << (argument.contains(' ') && !argument.contains('"') ? '"' + argument + '"' : argument);
    const SearchTerms terms(words.join(' '));
    bool number = false;
    const int limit = parser.value("limit").toInt(&number);
    if (terms.isEmpty())
        return mistake("search takes words to look for");
    if (!number || limit < 1)
        return mistake("--limit takes a number like 50");
    const QString folder = QDir(parser.value("in")).absolutePath();
    if (!QDir(folder).exists())
        return mistake("there is no folder " + folder);

    const std::atomic<bool> cancel{false};
    const QList<Found> found = searchTranscripts(folder, terms, cancel, limit);
    const bool json = parser.isSet("json");
    QJsonArray results;
    int shown = 0, all = 0;
    for (const Found &each : found) {
        const SavedTranscript &transcript = each.transcript;
        QJsonArray passages;
        all += int(each.count);
        for (const Passage &passage : each.passages) {
            if (shown == limit)
                break;
            ++shown;
            const QString link = linkAt(transcript.url, passage.timeMs);
            if (json)
                passages << QJsonObject{{"seconds", passage.timeMs < 0 ? QJsonValue() : QJsonValue(double(passage.timeMs) / 1000)},
                                        {"speaker", orNull(passage.speaker)},
                                        {"text", passage.text},
                                        {"link", orNull(link)}};
            else
                print(stdout, QStringList{link.isEmpty() ? transcript.path : link, passage.timeMs < 0 ? "-" : timestamp(passage.timeMs),
                                          transcript.title, terms.excerpt(passage.text, 200)}.join('\t') + '\n');
        }
        if (!passages.isEmpty())
            results << QJsonObject{{"title", transcript.title},
                                   {"channel", orNull(transcript.channel)},
                                   {"published", orNull(transcript.published)},
                                   {"url", linkOrNull(transcript.url)},
                                   {"transcript", transcript.path},
                                   {"passages", passages}};
    }
    if (json)
        print(stdout, QString::fromUtf8(QJsonDocument(QJsonObject{{"passages", all}, {"shown", shown}, {"transcripts", results}}).toJson()));
    else if (all == 0)
        print(stderr, "Nobody says that\n");
    else if (shown < all)
        print(stderr, QString("%1 of %2 passages. --limit N shows more\n").arg(shown).arg(all));
    return 0;
}

int join(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.addOptions({{"max-tokens", "", "count", "0"}, {"no-timestamps", ""}, {"json", ""}});
    if (!parser.parse(QStringList{"join"} + arguments))
        return mistake(parser.errorText());
    bool number = false;
    const qint64 most = parser.value("max-tokens").toLongLong(&number);
    if (!number || (parser.isSet("max-tokens") && most < 1000))
        return mistake("--max-tokens takes a number of at least 1000");
    const QString folder = QDir(parser.positionalArguments().value(0)).absolutePath();
    if (parser.positionalArguments().size() != 1 || !QDir(folder).exists())
        return mistake("join takes one folder");
    const Compilation compilation(folder, !parser.isSet("no-timestamps"));
    QStringList paths;
    const QString problem = compilation.transcripts() == 0 ? QString("there are no transcripts in " + folder) : compilation.write(most, &paths);
    if (parser.isSet("json"))
        print(stdout, QString::fromUtf8(QJsonDocument(QJsonObject{{"ok", problem.isEmpty()},
                                                                  {"error", orNull(problem)},
                                                                  {"transcripts", compilation.transcripts()},
                                                                  {"tokens", double(compilation.tokens())},
                                                                  {"files", QJsonArray::fromStringList(paths)}}).toJson()));
    else if (problem.isEmpty())
        print(stdout, paths.join('\n') + '\n');
    print(stderr, problem.isEmpty() ? QString("%1 transcripts, about %2 tokens\n").arg(compilation.transcripts()).arg(compilation.tokens())
                                    : "Failed: " + problem + '\n');
    return problem.isEmpty() ? 0 : 1;
}

// One copy for every agent that looks in ~/.agents, linked for Claude Code, as
// Hype does it.
int skill(const QStringList &arguments) {
    QFile bundled(":/skill.md");
    if (!bundled.open(QIODevice::ReadOnly))
        return 1;
    const QString text = QString::fromUtf8(bundled.readAll());
    if (arguments.isEmpty()) {
        print(stdout, text);
        return 0;
    }
    if (arguments != QStringList{"install"})
        return mistake("skill takes nothing, or install");
    const auto fail = [](const QString &problem) {
        print(stderr, "Failed: " + problem + '\n');
        return 1;
    };
    const QDir home = QDir::home();
    const QString folder = home.filePath(".agents/skills/omatranscribe"), path = folder + "/SKILL.md";
    if (!home.mkpath(folder))
        return fail("can't create " + folder);
    if (const QString problem = writeText(path, text); !problem.isEmpty())
        return fail(path + ": " + problem);
    print(stdout, path + '\n');
    if (!home.exists(".claude"))
        return 0;
    const QString link = home.filePath(".claude/skills/omatranscribe"), target = "../../.agents/skills/omatranscribe";
    const QFileInfo existing(link);
    // Someone's own skill of that name stays.
    if (existing.isSymLink() ? QFile::symLinkTarget(link) != folder : existing.exists())
        return fail(link + " is something else, so it was left alone");
    if (!existing.isSymLink() && !(home.mkpath(".claude/skills") && QFile::link(target, link)))
        return fail("can't create " + link);
    print(stdout, link + '\n');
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
    ProgressLine line;
    if (action == "remove") {
        for (const QString &key : keys) {
            if (!store.remove(key)) {
                const QString problem = "can't remove " + store.path(key);
                line.failure(problem, "Failed: " + problem);
                return 1;
            }
        }
        return 0;
    }
    int shown = -1;
    QObject::connect(&store, &ModelStore::progressed, &store, [&](double fraction) {
        line.model(store);
        if (const int percent = int(fraction * 100); percent != shown && !jsonProgress && ::isatty(STDERR_FILENO))
            print(stderr, QString("\r\033[KDownloading %1 %").arg(shown = percent));
    });
    const char *const clear = ::isatty(STDERR_FILENO) && !jsonProgress ? "\r\033[K" : "";
    QObject::connect(&store, &ModelStore::finished, &store, [&] {
        print(stderr, clear);
        line.flush();
        QCoreApplication::exit(0);
    });
    QObject::connect(&store, &ModelStore::failed, &store, [&](const QString &reason) {
        line.failure(reason, clear + ("Failed: " + reason));
        QCoreApplication::exit(1);
    });
    QMetaObject::invokeMethod(&store, [&store, keys] { store.download(keys); }, Qt::QueuedConnection);
    return QCoreApplication::exec();
}

// The options that go with a command, anywhere before "--". Returns what is
// wrong with them.
QString takeCommonOptions(QStringList *arguments) {
    for (qsizetype i = 0; i < arguments->size() && arguments->at(i) != "--";) {
        const QString argument = arguments->at(i), name = argument.section('=', 0, 0);
        if (name != "--models-dir" && name != "--progress") {
            ++i;
            continue;
        }
        arguments->removeAt(i);
        const QString value = argument.contains('=') ? argument.section('=', 1) : i < arguments->size() ? arguments->takeAt(i) : QString();
        if (name == "--progress") {
            if (value != "json")
                return "--progress takes json";
            jsonProgress = true;
            // To hear of it and clear up when the program that reads this is gone.
            ::signal(SIGPIPE, SIG_IGN);
        } else if (value.isEmpty()) {
            return "--models-dir takes a folder";
        } else {
            // Where every ModelStore looks.
            qputenv("OMATRANSCRIBE_MODELS", QFile::encodeName(QDir(value).absolutePath()));
        }
    }
    return {};
}

#ifdef Q_OS_MACOS
// An app that was started from the Finder or the Dock has a PATH without
// Homebrew, where yt-dlp, ffmpeg and deno or node are, also for yt-dlp itself.
void addHomebrewToPath() {
    QStringList path = qEnvironmentVariable("PATH").split(':', Qt::SkipEmptyParts);
    for (const char *folder : {"/opt/homebrew/bin", "/usr/local/bin"})
        if (!path.contains(folder))
            path << folder;
    qputenv("PATH", QFile::encodeName(path.join(':')));
}
#endif

} // namespace

bool isCommandLine(const QStringList &arguments) {
    static const QStringList commands{"get", "list", "browsers", "speakers", "search", "join", "models", "skill", "help", "--help", "-h", "--version", "-v"};
    // An unknown word is a mistake to report, not a window to open.
    return !arguments.isEmpty()
        && (commands.contains(arguments[0]) || (arguments[0] != "open" && sourceIn(arguments[0]).isEmpty()));
}

int runCommandLine(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("omatranscribe");
#ifdef Q_OS_MACOS
    addHomebrewToPath();
#endif
    QStringList arguments = app.arguments().mid(1);
    if (const QString problem = takeCommonOptions(&arguments); !problem.isEmpty())
        return mistake(problem);
    // Only without a window does it get here with no command.
    if (arguments.isEmpty()) {
        print(stdout, kHelp);
        return 0;
    }
    if (jsonProgress && arguments[0] != "get" && arguments[0] != "list" && arguments[0] != "models")
        return mistake("--progress goes with get, list and models");
    static const QHash<QString, int (*)(const QStringList &)> commands{
        {"get", get},       {"list", list}, {"browsers", browsers}, {"speakers", speakers},
        {"search", search}, {"join", join}, {"models", models},     {"skill", skill}};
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
