#include <QClipboard>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>
#include <signal.h>

#include "audio.h"
#include "backend.h"
#include "cli.h"
#include "folderpicker.h"
#include "job.h"
#include "markdown.h"
#include "modelstore.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Hands back what it was given, or waits to be cancelled.
class FakeTranscriber : public Transcriber {
public:
    Result run(const QString &, const std::vector<qint16> &pcm, const QString &language, const std::atomic<bool> &cancel,
               const std::function<void(double)> &progress) override {
        samples = pcm.size();
        hint = language;
        progress(0.5);
        while (wait && !cancel)
            QThread::msleep(5);
        Result result = answer;
        result.cancelled = cancel;
        return result;
    }

    Result answer{{"de", {{0, 2000, "Guten Tag."}, {2000, 4000, "Wie geht es?"}}, {}}, {}, false};
    std::atomic<bool> wait{false};
    std::atomic<size_t> samples{0};
    QString hint;
};

class FakePicker : public FolderPicker {
public:
    void choose(const QString &) override { emit chosen(answer); }
    QString answer;
};

// A yt-dlp that knows one video, a model that is already there, and a folder to
// save to. Its yt-dlp copies a real sound file, so ffmpeg has work to do.
struct Studio {
    QTemporaryDir dir;
    FakeTranscriber transcriber;
    std::unique_ptr<ModelStore> models;
    Job::Tools tools;
    QString out = dir.filePath("out");

    Studio() {
        QDir(dir.path()).mkpath("bin");
        QDir(dir.path()).mkpath("models");
        write(dir.filePath("models/model.gguf"), "model");
        models = std::make_unique<ModelStore>(ModelFile{"test-model", "model.gguf", {}, 5, {}}, dir.filePath("models"));
        tools.ytDlp = dir.filePath("bin/yt-dlp");
        QFile::copy(QFINDTESTDATA("fake-yt-dlp"), tools.ytDlp);
        QFile::setPermissions(tools.ytDlp, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        describe({});

        // One second of a tone, as a WAV file.
        QByteArray samples;
        for (int i = 0; i < kSampleRate; ++i) {
            const auto sample = qint16(8000 * std::sin(i * 0.17));
            samples.append(reinterpret_cast<const char *>(&sample), 2);
        }
        QByteArray wav;
        QDataStream header(&wav, QIODevice::WriteOnly);
        header.setByteOrder(QDataStream::LittleEndian);
        header.writeRawData("RIFF", 4);
        header << quint32(36 + samples.size());
        header.writeRawData("WAVEfmt ", 8);
        header << quint32(16) << quint16(1) << quint16(1) << quint32(kSampleRate) << quint32(kSampleRate * 2) << quint16(2)
               << quint16(16);
        header.writeRawData("data", 4);
        header << quint32(samples.size());
        write(dir.filePath("bin/sound.wav"), wav + samples);
    }

    // The video yt-dlp knows, with these details changed.
    void describe(const QJsonObject &changes) {
        QJsonObject info{{"_type", "video"},          {"id", "abc123"},        {"title", "Ein 100% gutes Gespräch"},
                         {"channel", "Der Kanal"},    {"language", "de-DE"},   {"upload_date", "20261201"},
                         {"duration", 4},             {"live_status", "not_live"},
                         {"webpage_url", "https://www.youtube.com/watch?v=abc123"}};
        for (auto it = changes.begin(); it != changes.end(); ++it)
            info[it.key()] = it.value();
        write(dir.filePath("bin/info.json"), QJsonDocument(info).toJson());
    }
    void touch(const QString &flag, const QByteArray &contents = {}) { write(dir.filePath("bin/" + flag), contents); }
    int calls() const { return lines(dir.filePath("bin/calls")); }
    QString saved(const QString &ending) const { return out + "/Ein 100% gutes Gespräch [abc123]" + ending; }
    QStringList files() const { return QDir(out).entryList(QDir::Files, QDir::Name); }

    JobOptions options() const {
        JobOptions options;
        options.url = "https://youtu.be/abc123";
        options.outputDirectory = out;
        return options;
    }
    std::unique_ptr<Job> job() { return std::make_unique<Job>(&transcriber, models.get(), tools); }
    // Runs a job to its end.
    std::unique_ptr<Job> finish(const JobOptions &options) {
        auto running = job();
        running->start(options);
        if (!QTest::qWaitFor([&] { return !running->running(); }, 10000))
            qWarning("the job never ended");
        return running;
    }
};

// Unfinished downloads that a job left behind.
QStringList leftovers() {
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/omatranscribe";
    return QDir(cache).entryList({"work-*"}, QDir::Dirs);
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class OmatranscribeTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        // Jobs hold the app open; here that would end a test's event loop.
        QCoreApplication::setQuitLockEnabled(false);
        QQuickStyle::setStyle("Material");
    }

    void linksAreRecognized() {
        QCOMPARE(normalizedUrl("  https://youtu.be/abc \n"), QString("https://youtu.be/abc"));
        QCOMPARE(normalizedUrl("youtu.be/abc"), QString("https://youtu.be/abc"));
        QCOMPARE(normalizedUrl("www.youtube.com/watch?v=abc&t=5"), QString("https://www.youtube.com/watch?v=abc&t=5"));
        for (const char *not_a_link : {"", "hello", "two words", "file:///etc/passwd", "--exec=rm", "https://", "get"})
            QVERIFY2(normalizedUrl(not_a_link).isEmpty(), not_a_link);
    }

    void fileNamesAreSafe() {
        VideoInfo video;
        video.id = "abc";
        video.title = "../AC/DC: \"Live\"? *Top*";
        QCOMPARE(fileBaseName(video), QString("AC - DC - Live Top [abc]"));
        video.title = "...";
        QCOMPARE(fileBaseName(video), QString("[abc]"));
        video.title = QString("🎬ä").repeated(200);
        const QString name = fileBaseName(video);
        QVERIFY(name.toUtf8().size() < 200);
        QCOMPARE(QString::fromUtf8(name.toUtf8()), name);
        QVERIFY(!name.contains(QChar::ReplacementCharacter));
    }

    void probeReadsAVideo() {
        const Probe probe = readProbe("{\"id\": \"x\", \"title\": \"T\", \"uploader\": \"U\", \"duration\": 61.5, \"language\": \"en-US\","
                                      "\"upload_date\": \"20240229\", \"webpage_url\": \"https://e.org/x\", \"chapters\": [{\"start_time\": 1.5, \"title\": \" A  b \"}]}");
        QCOMPARE(probe.problem, Probe::None);
        QCOMPARE(probe.video.channel, QString("U"));
        QCOMPARE(probe.video.durationMs, 61500);
        QCOMPARE(probe.video.language, QString("en"));
        QCOMPARE(probe.video.published, QString("2024-02-29"));
        QCOMPARE(probe.video.chapters.size(), 1);
        QCOMPARE(probe.video.chapters[0].startMs, 1500);
        QCOMPARE(probe.video.chapters[0].title, QString("A b"));
        QCOMPARE(readProbe("{\"_type\": \"playlist\", \"id\": \"x\"}").problem, Probe::Collection);
        QCOMPARE(readProbe("{\"id\": \"x\", \"live_status\": \"is_live\"}").problem, Probe::Live);
        QCOMPARE(readProbe("null").problem, Probe::Unreadable);
    }

    void markdownHasMetadataChaptersAndParagraphs() {
        VideoInfo video;
        video.title = "Say \"hi\": a talk";
        video.channel = "Kanal";
        video.url = "https://e.org/x";
        video.published = "2026-12-01";
        video.durationMs = 3723000;
        video.chapters = {{0, "Start"}, {10000, "Nobody speaks"}, {20000, "End"}};
        Transcript transcript;
        transcript.language = "de";
        transcript.segments = {{0, 2000, " Eins."}, {2100, 4000, "Zwei."}, {21000, 23000, "Drei."}};
        QCOMPARE(renderMarkdown(video, transcript, "m"), QString("---\n"
                                                                 "title: \"Say \\\"hi\\\": a talk\"\n"
                                                                 "channel: \"Kanal\"\n"
                                                                 "url: \"https://e.org/x\"\n"
                                                                 "published: 2026-12-01\n"
                                                                 "duration: \"01:02:03\"\n"
                                                                 "language: de\n"
                                                                 "model: m\n"
                                                                 "---\n\n"
                                                                 "## Start\n\n"
                                                                 "[00:00:00] Eins. Zwei.\n\n"
                                                                 "## End\n\n"
                                                                 "[00:00:21] Drei.\n"));
    }

    void markdownBreaksLongTalkIntoParagraphs() {
        const QString words = QString("wort ").repeated(20).trimmed(); // 99 characters
        auto paragraphs = [](const QList<Segment> &segments) {
            return int(renderMarkdown({}, {{}, segments, {}}, "m").count("\n["));
        };
        QList<Segment> sentences, endless, paused;
        for (int i = 0; i < 20; ++i) {
            sentences << Segment{i * 1000, i * 1000 + 1000, words + '.'};
            endless << Segment{i * 1000, i * 1000 + 1000, words};
        }
        QCOMPARE(paragraphs(sentences), 5); // after 4 sentences each
        QCOMPARE(paragraphs(endless), 2);   // after 1000 characters each
        paused = {{0, 1000, words + '.'}, {1000, 2000, words + '.'}, {5000, 6000, "Neu."}};
        QCOMPARE(paragraphs(paused), 2);
    }

    void cutsLandInSilence() {
        // Ten minutes of noise with half a second of silence every 25 seconds.
        std::vector<qint16> pcm(size_t(600) * kSampleRate);
        for (size_t i = 0; i < pcm.size(); ++i)
            pcm[i] = i % (25 * kSampleRate) < kSampleRate / 2 ? 0 : (i % 2 ? 9000 : -9000);
        const QList<qsizetype> cuts = quietCuts(pcm, 180);
        QCOMPARE(cuts.first(), 0);
        QCOMPARE(cuts.last(), qsizetype(pcm.size()));
        QCOMPARE(cuts.size(), 5);
        for (int i = 1; i + 1 < cuts.size(); ++i) {
            QCOMPARE(pcm[size_t(cuts[i])], qint16(0));
            QVERIFY(cuts[i] - cuts[i - 1] <= 180 * kSampleRate);
        }
        // A short rest isn't left on its own.
        pcm.resize(size_t(200) * kSampleRate);
        QCOMPARE(quietCuts(pcm, 180), (QList<qsizetype>{0, 200 * kSampleRate}));
        QCOMPARE(quietCuts({}, 180), (QList<qsizetype>{0, 0}));
    }

    void downloadsAskForTheRightStreams() {
        auto arguments = [](bool transcript, bool audio, bool video) {
            JobOptions options;
            options.transcript = transcript;
            options.audio = audio;
            options.video = video;
            options.outputDirectory = "/out";
            return Job::downloadArguments(options, "100% [x]", "/work", "/work/info.json");
        };
        // A transcript alone still needs the sound.
        for (const QStringList &sound : {arguments(true, false, false), arguments(false, true, false)}) {
            QVERIFY(sound.contains("ba/b") && sound.contains("-x"));
            QVERIFY(sound.contains("100%% [x].%(ext)s"));
        }
        QVERIFY(arguments(true, false, true).contains("bv+ba/b"));
        QVERIFY(arguments(false, true, true).contains("bv+ba/b"));
        QVERIFY(arguments(false, false, true).contains("bv/b"));
        QVERIFY(arguments(false, false, true).contains("100%% [x] (no sound).%(ext)s"));
        QVERIFY(arguments(true, true, false).contains("home:/out"));
        QVERIFY(arguments(true, true, false).contains("temp:/work"));
    }

    void ytDlpErrorsAreReadable() {
        QCOMPARE(Job::ytDlpError("WARNING: old\nERROR: [youtube] abc_-1: Video unavailable\n"), QString("Video unavailable"));
        QCOMPARE(Job::ytDlpError("ERROR: Unable to download: timed out"), QString("Unable to download: timed out"));
        QCOMPARE(Job::ytDlpError("a\nsomething odd\n"), QString("something odd"));
    }

    void jobSavesAudioAndTranscript() {
        Studio studio;
        const auto job = studio.finish(studio.options());
        QVERIFY2(job->stage() == Job::Done, qPrintable(job->failure()));
        QCOMPARE(job->mediaPath(), studio.saved(".opus"));
        QCOMPARE(job->transcriptPath(), studio.saved(".md"));
        QCOMPARE(studio.files().size(), 2);
        const QByteArray text = read(job->transcriptPath());
        QVERIFY(text.contains("model: test-model"));
        QVERIFY(text.contains("[00:00:00] Guten Tag. Wie geht es?"));
        // The sound reached the model as a second of 16 kHz mono, with the
        // language the video names.
        QCOMPARE(size_t(studio.transcriber.samples), size_t(kSampleRate));
        QCOMPARE(studio.transcriber.hint, QString("de"));
        QCOMPARE(leftovers(), QStringList());
    }

    void jobDiscardsOnlyItsOwnAudio() {
        Studio studio;
        JobOptions options = studio.options();
        options.keepAudio = false;
        auto job = studio.finish(options);
        QCOMPARE(job->stage(), Job::Done);
        QCOMPARE(job->mediaPath(), QString());
        QCOMPARE(studio.files().size(), 1);

        // Audio that was already there is used, not downloaded again, and stays.
        QVERIFY(QFile::copy(studio.dir.filePath("bin/sound.wav"), studio.saved(".opus")));
        const int calls = studio.calls();
        job = studio.finish(options);
        QCOMPARE(job->stage(), Job::Done);
        QCOMPARE(studio.calls(), calls + 1);
        QCOMPARE(job->mediaPath(), studio.saved(".opus"));
        QVERIFY(QFile::exists(studio.saved(".opus")));
        // And the first transcript wasn't replaced.
        QCOMPARE(job->transcriptPath(), studio.saved(" (2).md"));
        QVERIFY(QFile::exists(studio.saved(".md")));
    }

    void jobKeepsTheAudioWhenTranscribingFails() {
        Studio studio;
        studio.transcriber.answer = {{}, "out of memory", false};
        JobOptions options = studio.options();
        options.keepAudio = false;
        const auto job = studio.finish(options);
        QCOMPARE(job->stage(), Job::Failed);
        QVERIFY(job->failure().contains("out of memory"));
        QCOMPARE(studio.files(), QStringList{QFileInfo(studio.saved(".opus")).fileName()});
    }

    void jobSaysWhenNobodySpeaks() {
        Studio studio;
        studio.transcriber.answer = {};
        const auto job = studio.finish(studio.options());
        QCOMPARE(job->stage(), Job::Done);
        QCOMPARE(job->transcriptPath(), QString());
        QCOMPARE(job->warnings().size(), 1);

        studio.transcriber.answer = {{"de", {{0, 1000, "Ja."}}, {180000}}, {}, false};
        QVERIFY(studio.finish(studio.options())->warnings().value(0).contains("00:03:00"));
    }

    void jobDownloadsWithoutTranscribing() {
        Studio studio;
        JobOptions options = studio.options();
        options.transcript = false;
        options.audio = false;
        options.video = true;
        const auto job = studio.finish(options);
        QCOMPARE(job->stage(), Job::Done);
        QCOMPARE(job->mediaPath(), studio.saved(" (no sound).mkv"));
        QCOMPARE(studio.files().size(), 1);
        QCOMPARE(size_t(studio.transcriber.samples), size_t(0));
    }

    void jobExplainsWhatItCannotDo() {
        Studio studio;
        JobOptions options = studio.options();
        options.url = "not a link";
        QVERIFY(studio.finish(options)->failure().contains("isn't a link"));
        QCOMPARE(studio.calls(), 0);

        studio.describe({{"_type", "playlist"}});
        QVERIFY(studio.finish(studio.options())->failure().contains("playlist"));
        studio.describe({{"live_status", "is_live"}});
        QVERIFY(studio.finish(studio.options())->failure().contains("live stream"));
        studio.touch("error", "ERROR: [youtube] abc123: Private video\n");
        QCOMPARE(studio.finish(studio.options())->failure(), QString("Private video"));

        studio.tools.ytDlp = "/nowhere/yt-dlp";
        QVERIFY(studio.finish(studio.options())->failure().contains("yt-dlp"));
        options = studio.options();
        options.outputDirectory = "/proc/nowhere";
        studio.tools.ytDlp = "true";
        QVERIFY(studio.finish(options)->failure().contains("/proc/nowhere"));
        QCOMPARE(leftovers(), QStringList());
    }

    void jobStopsWhileDownloading() {
        Studio studio;
        studio.touch("hang");
        const auto job = studio.job();
        QSignalSpy ended(job.get(), &Job::ended);
        job->start(studio.options());
        QTRY_COMPARE(studio.calls(), 2);
        job->cancel();
        // Well before the 30 seconds it would sleep.
        QTRY_COMPARE_WITH_TIMEOUT(job->stage(), Job::Cancelled, 2000);
        QCOMPARE(ended.count(), 1);
        QCOMPARE(studio.files(), QStringList());
        QCOMPARE(leftovers(), QStringList());
    }

    void jobStopsWhileTranscribing() {
        Studio studio;
        studio.transcriber.wait = true;
        const auto job = studio.job();
        job->start(studio.options());
        QTRY_COMPARE(job->progress(), 0.5);
        QCOMPARE(job->stage(), Job::Transcribing);
        job->cancel();
        QTRY_COMPARE(job->stage(), Job::Cancelled);
        QVERIFY(!QFile::exists(studio.saved(".md")));

        // Going away in the middle of one doesn't hang or crash either.
        job->start(studio.options());
        QTRY_COMPARE(job->progress(), 0.5);
    }

    void modelIsDownloadedAndVerified() {
        QTemporaryDir dir;
        const QByteArray model = "a very small speech model";
        QVERIFY(write(dir.filePath("source"), model));
        const QByteArray hash = QCryptographicHash::hash(model, QCryptographicHash::Sha256).toHex();
        ModelFile file{"m", "m.gguf", QUrl::fromLocalFile(dir.filePath("source")), model.size(), hash};

        ModelStore store(file, dir.filePath("models"));
        QVERIFY(!store.isPresent());
        QSignalSpy finished(&store, &ModelStore::finished);
        store.download();
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(store.isPresent());
        QCOMPARE(read(store.path()), model);

        file.sha256 = "0000";
        ModelStore wrong(file, dir.filePath("other"));
        QSignalSpy failed(&wrong, &ModelStore::failed);
        wrong.download();
        QTRY_COMPARE(failed.count(), 1);
        QVERIFY(!wrong.isPresent());
        QCOMPARE(QDir(dir.filePath("other")).entryList(QDir::Files), QStringList());
    }

    void modelDownloadCarriesOn() {
        // A server that honors ranges, and records what was asked for.
        const QByteArray model = "0123456789abcdef";
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QByteArray asked;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *client = server.nextPendingConnection();
            connect(client, &QTcpSocket::readyRead, client, [&asked, client, model] {
                asked += client->readAll();
                if (!asked.endsWith("\r\n\r\n"))
                    return;
                const QByteArray rest = model.mid(6);
                client->write("HTTP/1.1 206 Partial Content\r\nContent-Length: " + QByteArray::number(rest.size())
                              + "\r\nConnection: close\r\n\r\n" + rest);
                client->disconnectFromHost();
            });
        });
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("m.gguf.part"), model.left(6)));
        ModelStore store({"m", "m.gguf", QUrl(QString("http://127.0.0.1:%1/m").arg(server.serverPort())), model.size(),
                          QCryptographicHash::hash(model, QCryptographicHash::Sha256).toHex()},
                         dir.path());
        QSignalSpy finished(&store, &ModelStore::finished);
        store.download();
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(asked.toLower().contains("range: bytes=6-"));
        QCOMPARE(read(store.path()), model);
    }

    void engineReportsABrokenModel() {
        // Loads the real library, so it also shows that the headers fit it.
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("broken.gguf"), "not a model"));
        EngineTranscriber engine;
        const std::atomic<bool> cancel{false};
        const auto result = engine.run(dir.filePath("broken.gguf"), std::vector<qint16>(kSampleRate), "de", cancel, [](double) {});
        QVERIFY(!result.error.isEmpty());
        QVERIFY(!result.cancelled);
    }

    void transcriptNeedsAudio() {
        Studio studio;
        Backend backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, studio.dir.filePath("settings.ini"));
        QVERIFY(backend.transcript() && backend.audio() && !backend.video() && backend.keepAudio());
        backend.setAudio(false);
        QVERIFY(backend.audio());
        backend.setTranscript(false);
        backend.setAudio(false);
        QVERIFY(!backend.audio() && !backend.canStart());
        backend.setTranscript(true);
        QVERIFY(backend.audio() && backend.canStart());
        // And what was picked before is back once the transcript is off again.
        backend.setTranscript(false);
        QVERIFY(!backend.audio());
    }

    void folderIsRemembered() {
        Studio studio;
        FakePicker picker;
        picker.answer = studio.out;
        const QString settings = studio.dir.filePath("settings.ini");
        {
            Backend backend(&studio.transcriber, studio.models.get(), &picker, studio.tools, settings);
            QCOMPARE(backend.outputDirectory(), JobOptions::defaultOutputDirectory());
            backend.chooseFolder();
            QCOMPARE(backend.outputDirectory(), studio.out);
        }
        Backend backend(&studio.transcriber, studio.models.get(), &picker, studio.tools, settings);
        QCOMPARE(backend.outputDirectory(), studio.out);
        QCOMPARE(Backend::shortPath(QDir::homePath() + "/x"), QString("~/x"));
        QCOMPARE(Backend::shortPath(QDir::homePath() + "x"), QDir::homePath() + "x");
    }

    void commandLineIsToldFromTheWindow() {
        QVERIFY(!isCommandLine({}));
        QVERIFY(!isCommandLine({"open"}));
        QVERIFY(!isCommandLine({"https://youtu.be/abc"}));
        QVERIFY(isCommandLine({"get", "https://youtu.be/abc"}));
        QVERIFY(isCommandLine({"--version"}));
        QVERIFY(isCommandLine({"gte"}));
    }

    void commandLineWorksWithoutADisplay() {
        Studio studio;
        QProcess process;
        auto run = [&](const QStringList &arguments) {
            process.start(OMATRANSCRIBE_BINARY, arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const char *display : {"QT_QPA_PLATFORM", "DISPLAY", "WAYLAND_DISPLAY"})
            environment.remove(display);
        environment.insert("PATH", studio.dir.filePath("bin") + ':' + environment.value("PATH"));
        environment.insert("XDG_CACHE_HOME", studio.dir.filePath("cache"));
        process.setProcessEnvironment(environment);

        QCOMPARE(run({"--version"}), 0);
        QCOMPARE(process.readAllStandardOutput(), QByteArray("omatranscribe " OMATRANSCRIBE_VERSION "\n"));
        QCOMPARE(run({"get", "--help"}), 0);
        QVERIFY(process.readAllStandardOutput().contains("--output-dir"));
        QCOMPARE(run({"gte"}), 2);
        QCOMPARE(run({"get"}), 2);
        QCOMPARE(run({"get", "youtu.be/abc123", "--no-transcript"}), 2);
        QCOMPARE(run({"get", "youtu.be/abc123", "--nonsense"}), 2);

        const QStringList audio{"get", "youtu.be/abc123", "--no-transcript", "--audio", "--output-dir", studio.out};
        process.readAllStandardOutput();
        QCOMPARE(run(audio), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()), studio.saved(".opus") + '\n');
        QCOMPARE(run(audio + QStringList{"--json"}), 0);
        const QJsonObject result = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        QCOMPARE(result.value("ok").toBool(), true);
        QCOMPARE(result.value("media").toString(), studio.saved(".opus"));
        QVERIFY(result.value("transcript").isNull());

        studio.touch("error", "ERROR: [youtube] abc123: Private video\n");
        QCOMPARE(run(audio + QStringList{"--json"}), 1);
        QCOMPARE(QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("error").toString(),
                 QString("Private video"));
        QVERIFY(process.readAllStandardError().contains("Private video"));

        // Ctrl+C clears up and says so.
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error")));
        QVERIFY(QFile::remove(studio.saved(".opus")));
        studio.touch("hang");
        const int calls = studio.calls();
        process.start(OMATRANSCRIBE_BINARY, audio);
        QTRY_COMPARE_WITH_TIMEOUT(studio.calls(), calls + 2, 10000);
        ::kill(pid_t(process.processId()), SIGINT);
        QVERIFY(process.waitForFinished(5000));
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 1);
        QVERIFY(process.readAllStandardError().contains("Stopped"));
        QCOMPARE(QDir(studio.dir.filePath("cache/omatranscribe")).entryList({"work-*"}, QDir::Dirs), QStringList());
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowTakesALinkToATranscript() {
        // A temp language and theme, so the test never depends on the desktop's.
        Studio studio;
        Translator translator(studio.dir.filePath("language"));
        QCoreApplication::installTranslator(&translator);
        Theme theme(studio.dir.path());
        FakePicker picker;
        picker.answer = studio.out;
        Backend backend(&studio.transcriber, studio.models.get(), &picker, studio.tools, studio.dir.filePath("settings.ini"));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("initialUrl", QString());
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto find = [&](const char *name) { return item(window->contentItem(), name); };
        auto click = [&](QQuickItem *target) {
            QTest::mouseClick(window, Qt::LeftButton, {}, target->mapToScene(target->boundingRect().center()).toPoint());
        };

        // A transcript by default, with the audio it needs ticked and fixed.
        auto *transcript = find("transcriptBox"), *audio = find("audioBox"), *video = find("videoBox");
        QVERIFY(transcript && audio && video);
        QVERIFY(transcript->property("checked").toBool());
        QVERIFY(audio->property("checked").toBool() && !audio->isEnabled());
        QVERIFY(!video->property("checked").toBool());
        QVERIFY(find("keepAudioBox")->isVisible());
        // Without one the audio is free to choose, by mouse and by key.
        click(transcript);
        QVERIFY(!backend.transcript() && audio->isEnabled() && audio->property("checked").toBool());
        QVERIFY(!find("keepAudioBox")->isVisible());
        click(audio);
        QVERIFY(!audio->property("checked").toBool());
        QTest::keyClick(window, Qt::Key_1, Qt::ControlModifier);
        QVERIFY(transcript->property("checked").toBool() && audio->property("checked").toBool() && !audio->isEnabled());

        // Nothing to start without a link; then paste, Enter, and done.
        auto *start = find("startButton");
        QVERIFY(!start->isEnabled());
        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QCOMPARE(backend.outputDirectory(), studio.out);
        auto *url = find("urlField");
        url->forceActiveFocus();
        url->setProperty("text", "https://youtu.be/abc123");
        QVERIFY(start->isEnabled());
        QCOMPARE(start->property("contentItem").value<QQuickItem *>()->property("color").value<QColor>(),
                 theme.accentForeground());
        studio.transcriber.wait = true;
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.stage(), QString("Transcribing"));
        QTRY_VERIFY(find("stopButton")->isVisible());
        QVERIFY(!start->isVisible() && !url->isEnabled());

        // Closing now asks, and dismissing the question changes nothing.
        auto *stop = window->findChild<QObject *>("stopDialog");
        QTest::keyClick(window, Qt::Key_W, Qt::ControlModifier);
        QTRY_VERIFY(stop->property("opened").toBool());
        QVERIFY(window->isVisible());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!stop->property("visible").toBool());
        QVERIFY(backend.running());

        studio.transcriber.wait = false;
        QTRY_COMPARE(backend.stage(), QString("Done"));
        QTRY_VERIFY(find("openButton")->isVisible());
        QCOMPARE(find("jobTitle")->property("text").toString(), QString("Ein 100% gutes Gespräch"));
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(QGuiApplication::clipboard()->text().contains("Guten Tag."));
        QCOMPARE(find("notice")->property("text").toString(), QString("Copied"));

        // A mistake is explained in the window.
        url->setProperty("text", "nonsense");
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(find("failure")->isVisible());
        QVERIFY(find("failure")->property("text").toString().contains("isn't a link"));

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, Qt::Key_F1);
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(OmatranscribeTests)
#include "omatranscribe_tests.moc"
