#include <QAbstractItemModelTester>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QMimeData>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <signal.h>
#include <sqlite3.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#include "audio.h"
#include "backend.h"
#include "cli.h"
#include "collection.h"
#include "filepicker.h"
#include "history.h"
#include "job.h"
#include "knownlists.h"
#include "languages.h"
#include "library.h"
#include "localfiles.h"
#include "logins.h"
#include "modelstore.h"
#include "queue.h"
#include "render.h"
#include "savedfiles.h"
#include "sound.h"
#include "speakernames.h"
#include "theme.h"
#include "translator.h"
#include "unfinished.h"
#include "videolist.h"
#include "ytdlp.h"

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

// Up to so many samples of what is left of it.
std::vector<qint16> samplesOf(Sound &sound, size_t most = size_t(1) << 30, size_t step = 100000) {
    std::vector<qint16> samples;
    for (size_t before = 1; before != samples.size() && samples.size() < most;) {
        before = samples.size();
        sound.read(&samples, std::min(step, most - before));
    }
    return samples;
}

// Hands back what it was given, or waits to be cancelled. Like the real one it
// takes in the sound, in small steps.
class FakeTranscriber : public Transcriber {
public:
    Result run(const QString &path, Sound &sound, const QString &language, const std::atomic<bool> &cancel,
               const Progress &progress) override {
        samples = samplesOf(sound).size();
        model = QFileInfo(path).fileName();
        hint = language;
        progress(qsizetype(samples / 2));
        while (wait && !cancel)
            QThread::msleep(5);
        Result result = answer;
        result.cancelled = cancel;
        return result;
    }

    Voices findSpeakers(const QString &, Sound &sound, const std::atomic<bool> &cancel, const Progress &progress) override {
        ++searches;
        samplesForVoices = samplesOf(sound).size();
        progress(qsizetype(samplesForVoices / 2));
        while (waitForVoices && !cancel)
            QThread::msleep(5);
        Voices result = voices;
        result.cancelled = cancel;
        return result;
    }

    Result answer{{"de", {{0, 2000, "Guten Tag.", 0, {}}, {2000, 4000, "Wie geht es?", 0, {}}}, {}}, {}, false, false};
    Voices voices;
    std::atomic<bool> waitForVoices{false};
    std::atomic<int> searches{0};
    QString model;
    std::atomic<bool> wait{false};
    std::atomic<size_t> samples{0}, samplesForVoices{0};
    QString hint;
};

class FakePicker : public FilePicker {
public:
    void chooseFolder(const QString &) override { emit folderChosen(answer); }
    void chooseFiles() override { emit filesChosen(files); }
    QString answer;
    QStringList files;
};

// A line of yt-dlp's list: a video of a channel's tab, or of a playlist.
QByteArray listed(const QString &id, const QString &title, const QJsonObject &changes = {}) {
    QJsonObject entry{{"_type", "url"},
                      {"ie_key", "Youtube"},
                      {"id", id},
                      {"title", title},
                      {"duration", 60},
                      {"webpage_url", "https://www.youtube.com/watch?v=" + id},
                      {"playlist_id", "PL1"},
                      {"playlist_title", "Kurs: Teil/1"},
                      {"playlist_channel", "Der Kanal"},
                      {"playlist_channel_id", "UC1"},
                      {"playlist_uploader_id", "@kanal"},
                      {"playlist_webpage_url", "https://www.youtube.com/playlist?list=PL1"}};
    for (auto it = changes.begin(); it != changes.end(); ++it)
        entry[it.key()] = it.value();
    return QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
}

QJsonObject onTab(const QString &tab) {
    return {{"playlist_id", "UC1"}, {"playlist_title", "Der Kanal - " + tab}, {"playlist_webpage_url", "https://www.youtube.com/@kanal/" + tab}};
}

Collection course(const QStringList &ids) {
    Collection collection;
    for (const QString &id : ids)
        collection.add(listed(id, "Video " + id));
    return collection;
}

// Has the list tell what of it is there, or was done before.
void lookFor(VideoList &list, const Collection &collection, const JobOptions &options, History *history = nullptr) {
    const SavedFiles files(SavedFiles::folderFor(options.outputDirectory, collection));
    if (history)
        history->learn(files);
    list.compare(collection, options, files, history);
}

// Where a model that has the whole sound would cut it, one piece after another.
QList<qsizetype> wholeCuts(const std::vector<qint16> &pcm, int pieceSeconds) {
    constexpr qsizetype window = kSampleRate / 5, step = kSampleRate / 20;
    const qsizetype size = qsizetype(pcm.size()), piece = qsizetype(pieceSeconds) * kSampleRate;
    QList<qsizetype> cuts{0};
    while (size - cuts.last() > piece + piece / 6) {
        const qsizetype end = cuts.last() + piece;
        qsizetype best = end;
        double quietest = std::numeric_limits<double>::max();
        for (qsizetype start = end - piece / 9; start + window <= end; start += step) {
            double energy = 0;
            for (qsizetype i = start; i < start + window; ++i)
                energy += double(pcm[size_t(i)]) * pcm[size_t(i)];
            if (energy < quietest) {
                quietest = energy;
                best = start + window / 2;
            }
        }
        cuts << best;
    }
    return cuts << size;
}

// The same as the engine does it, with no more in hand than it takes.
QList<qsizetype> piecewiseCuts(const std::vector<qint16> &pcm, int pieceSeconds) {
    QList<qsizetype> cuts{0};
    do {
        const qsizetype seen = std::min(qsizetype(pcm.size()), cuts.last() + longestPiece(pieceSeconds) + 1);
        cuts << cuts.last() + nextPiece({pcm.begin() + cuts.last(), pcm.begin() + seen}, pieceSeconds);
    } while (cuts.last() < qsizetype(pcm.size()));
    return cuts;
}

// Half an hour, much more than is loaded ahead.
constexpr size_t kLong = size_t(1800) * kSampleRate;

// A file that holds nothing but samples, and ffmpegs that make something of it.
struct Recording {
    QTemporaryDir dir;
    QString path = dir.filePath("sound");
    std::vector<qint16> samples;

    explicit Recording(size_t size) : samples(size) {
        for (size_t i = 0; i < size; ++i)
            samples[i] = qint16(i * 31 + i / 65536);
        write(path, QByteArray(reinterpret_cast<const char *>(samples.data()), qsizetype(size * sizeof(qint16))));
    }
    // Its fifth argument is the file. It counts its runs.
    QString ffmpeg(const QByteArray &script) const {
        const QString program = dir.filePath("ffmpeg");
        write(program, "#!/bin/bash\necho x >> \"$0.runs\"\n" + script + '\n');
        QFile::setPermissions(program, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        return program;
    }
    int count(const QString &what) const { return lines(dir.filePath("ffmpeg." + what)); }
};

const VideoInfo kTalk{"x", "Say \"hi\": a talk", "Kanal", "https://e.org/x", "2026-12-01", "de", 3723000, 0,
                      {{0, "Start"}, {10000, "Nobody speaks"}, {20000, "End"}}};

QString spoken(const Transcript &transcript, TranscriptFormat format = TranscriptFormat::Text, bool timestamps = false) {
    return render(format, {}, transcript, {"m", {"A", "B", "C"}, timestamps});
}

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
        write(dir.filePath("models/fast.gguf"), "fast");
        write(dir.filePath("models/voices.gguf"), "voices");
        models = std::make_unique<ModelStore>(QList<ModelFile>{{"whisper", "test-model", "model.gguf", {}, 5, {}},
                                                               {"parakeet", "fast-model", "fast.gguf", {}, 4, {}},
                                                               {"speakers", "voices", "voices.gguf", {}, 6, {}}},
                                              dir.filePath("models"));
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

    // Makes the link one to a playlist of these.
    void list(const QStringList &ids) {
        QByteArray lines;
        for (const QString &id : ids)
            lines += listed(id, "Video " + id);
        touch("list.jsonl", lines);
    }
    QString folder() const { return out + "/Kurs - Teil - 1 [PL1]"; }
    bool has(const QString &id, const QString &ending) const {
        return QFile::exists(folder() + "/Ein 100% gutes Gespräch [" + id + ']' + ending);
    }

    // A sound file of the user's own, unlike any with another name; its path.
    QString record(const QString &name) const {
        const QString path = dir.filePath("own/" + name);
        QDir().mkpath(QFileInfo(path).path());
        QByteArray sound = read(dir.filePath("bin/sound.wav"));
        sound.replace(1000, 32, QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256));
        write(path, sound);
        return path;
    }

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

// A transcript of one of the videos in a list, as far as anyone looks into it.
bool transcribed(const QString &folder, const QString &id) {
    return QDir().mkpath(folder)
        && write(folder + "/Video " + id + " [" + id + "].md",
                 "---\ntitle: \"Video " + id.toUtf8() + "\"\nurl: \"https://www.youtube.com/watch?v=" + id.toUtf8() + "\"\n---\n");
}

// Holds up whoever opens a file, for as long as wanted: the kernel has them wait
// until the lease on it is given back, or for 45 seconds.
class Brake {
public:
    explicit Brake(const QString &path) : m_file(::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC)) {
        signal(SIGIO, SIG_IGN); // which tells that someone waits
        m_works = fcntl(m_file, F_SETLEASE, F_WRLCK) == 0;
    }
    ~Brake() { ::close(m_file); }
    // Not every file system has leases.
    bool works() const { return m_works; }
    bool holds() const { return fcntl(m_file, F_GETLEASE) != F_WRLCK; }
    void release() const { fcntl(m_file, F_SETLEASE, F_UNLCK); }

private:
    int m_file;
    bool m_works;
};

// A job on this recording with such an ffmpeg.
std::unique_ptr<Job> jobOn(Studio &studio, const Recording &recording, const QByteArray &script) {
    studio.tools.ffmpeg = recording.ffmpeg(script);
    studio.touch("sound.wav", read(recording.path));
    return studio.job();
}

// A home with browsers in it, for as long as this lives.
struct Browsers {
    QTemporaryDir home;
    QByteArray homeBefore = qgetenv("HOME"), desktopBefore = qgetenv("XDG_CURRENT_DESKTOP");
    const qint64 later = QDateTime::currentSecsSinceEpoch() + 1000;
    const QStringList login{"LOGIN_INFO", "SAPISID", "PREF"};

    Browsers() {
        qputenv("HOME", home.path().toUtf8());
        qputenv("XDG_CURRENT_DESKTOP", "Hyprland");
    }
    ~Browsers() {
        qputenv("HOME", homeBefore);
        qputenv("XDG_CURRENT_DESKTOP", desktopBefore);
    }
    static QString config(const QString &path) {
        return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + '/' + path;
    }
    static void execute(const QString &path, const QString &statements) {
        QDir().mkpath(QFileInfo(path).path());
        sqlite3 *database = nullptr;
        sqlite3_open(path.toUtf8(), &database);
        char *problem = nullptr;
        if (sqlite3_exec(database, statements.toUtf8(), nullptr, nullptr, &problem) != SQLITE_OK)
            qWarning("%s", problem);
        sqlite3_close(database);
    }
    // Its times are in microseconds since 1601.
    void chromium(const QString &profile, const QStringList &names, const QString &version = "v11", qint64 expires = 0) const {
        QString statements = "CREATE TABLE cookies(host_key TEXT, name TEXT, encrypted_value BLOB, expires_utc INTEGER);";
        for (const QString &name : names)
            statements += QString("INSERT INTO cookies VALUES('.youtube.com', '%1', CAST('%2secret' AS BLOB), %3);")
                              .arg(name, version).arg(expires ? (expires + 11644473600) * 1000000 : 0);
        execute(config(profile) + "/Cookies", statements);
    }
    void firefox(const QString &folder, const QStringList &names, const QString &attributes = {}, int schema = 17, qint64 expiry = 0) const {
        QString statements = QString("CREATE TABLE IF NOT EXISTS moz_cookies(originAttributes TEXT, name TEXT, value TEXT, host TEXT, "
                                     "expiry INTEGER); PRAGMA user_version = %1;").arg(schema);
        expiry = expiry ? expiry : later;
        for (const QString &name : names)
            statements += QString("INSERT INTO moz_cookies VALUES('%1', '%2', 'secret', '.youtube.com', %3);")
                              .arg(attributes, name).arg(schema >= 16 ? expiry * 1000 : expiry);
        execute(folder + "/cookies.sqlite", statements);
    }
};

// What would be opened on the desktop, for as long as this lives.
class OpenedUrls : public QObject {
    Q_OBJECT

public:
    OpenedUrls() {
        for (const char *scheme : {"https", "file"})
            QDesktopServices::setUrlHandler(scheme, this, "open");
    }
    ~OpenedUrls() override {
        for (const char *scheme : {"https", "file"})
            QDesktopServices::unsetUrlHandler(scheme);
    }
    Q_INVOKABLE void open(const QUrl &url) { urls << url.toString(); }
    QStringList urls;
};

const Login kLogin{"firefox", "Firefox", "default", "firefox:/profile::none"};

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

// The window with a studio behind it, which knows nothing of the desktop's
// language and theme.
struct Window {
    Studio studio;
    FakePicker picker;
    Translator translator{studio.dir.filePath("language")};
    Theme theme{studio.dir.path()};
    Backend backend{&studio.transcriber, studio.models.get(), &picker, studio.tools, studio.dir.filePath("settings.ini")};
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;

    Window() {
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        if (window && QTest::qWaitForWindowExposed(window)) {
            window->requestActivate();
            (void)QTest::qWaitForWindowActive(window);
        }
    }
    ~Window() { QCoreApplication::removeTranslator(&translator); }

    QQuickItem *find(const char *name) const { return item(window->contentItem(), name); }
    QString text(const char *name) const { return find(name)->property("text").toString(); }
    void click(QQuickItem *target) const {
        QTest::mouseClick(window, Qt::LeftButton, {}, target->mapToScene(target->boundingRect().center()).toPoint());
    }
    // Drags these over the window, and drops them if it takes them.
    Qt::DropAction drop(const QList<QUrl> &urls, bool *hinted = nullptr) const {
        QMimeData data;
        data.setText("text");
        if (!urls.isEmpty())
            data.setUrls(urls);
        const QPointF at(100, 100);
        QDragEnterEvent enter(at, Qt::MoveAction | Qt::CopyAction, &data, Qt::LeftButton, {});
        QCoreApplication::sendEvent(window, &enter);
        if (hinted)
            *hinted = find("dropHint")->isVisible();
        if (!enter.isAccepted()) {
            QDragLeaveEvent leave;
            QCoreApplication::sendEvent(window, &leave);
            return Qt::IgnoreAction;
        }
        QDropEvent drop(at, Qt::MoveAction | Qt::CopyAction, &data, Qt::LeftButton, {});
        QCoreApplication::sendEvent(window, &drop);
        return drop.isAccepted() ? drop.dropAction() : Qt::IgnoreAction;
    }
};

} // namespace

class OmatranscribeTests : public QObject {
    Q_OBJECT

    // Nothing here is to read or write what whoever runs this has at home.
    QTemporaryDir m_home;

private slots:
    void initTestCase() {
        QVERIFY(m_home.isValid());
        qputenv("HOME", m_home.path().toUtf8());
        for (const char *place : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME"})
            qunsetenv(place);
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
        QCOMPARE(fileBaseName(video.title, video.id), QString("AC - DC - Live Top [abc]"));
        video.title = "...";
        QCOMPARE(fileBaseName(video.title, video.id), QString("[abc]"));
        // Some ids start with a dash, which is part of them.
        QCOMPARE(fileBaseName("-- .hidden", "-7rurBIgjgw"), QString("hidden [-7rurBIgjgw]"));
        video.title = QString("🎬ä").repeated(200);
        const QString name = fileBaseName(video.title, video.id);
        QVERIFY(name.toUtf8().size() < 200);
        QCOMPARE(QString::fromUtf8(name.toUtf8()), name);
        QVERIFY(!name.contains(QChar::ReplacementCharacter));
    }

    void filesAreRecognized() {
        const QString home = QDir::homePath();
        QCOMPARE(localPath(" /a/b c.mp3\n"), QString("/a/b c.mp3"));
        QCOMPARE(localPath("~/x/"), home + "/x");
        QCOMPARE(localPath("~"), home);
        QCOMPARE(localPath("file:///a/100%25%20%231%3F.mp3"), QString("/a/100% #1?.mp3"));
        for (const char *not_a_path : {"", "talk.mp3", "~x/talk.mp3", "https://youtu.be/abc", "youtu.be/abc"})
            QVERIFY2(localPath(not_a_path).isEmpty(), not_a_path);
        QCOMPARE(shortPath(home + "/x"), QString("~/x"));
        QCOMPARE(shortPath(home + "x"), home + "x");

        // On the command line one from the current folder will do, if it is there.
        const Studio studio;
        const QString talk = studio.record("a.b/talk.mp3"), before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(studio.dir.filePath("own")));
        QCOMPARE(QFileInfo(sourceIn("a.b/talk.mp3")).canonicalFilePath(), QFileInfo(talk).canonicalFilePath());
        QCOMPARE(sourceIn("a.b/other.mp3"), QString("https://a.b/other.mp3"));
        QCOMPARE(sourceIn("talk.mp3"), QString());
        QVERIFY(!isCommandLine({"a.b/talk.mp3"}) && !isCommandLine({"/a/talk.mp3"}) && isCommandLine({"talk.mp3"}));
        QVERIFY(QDir::setCurrent(before));

        QVERIFY(looksLikeMedia("/a/B.MP3") && looksLikeMedia("a.m4b") && !looksLikeMedia("a.ts") && !looksLikeMedia("mp3"));
    }

    void filesAreKnownByWhatIsInThem() {
        const Studio studio;
        const QString one = studio.record("one.wav"), two = studio.record("two.wav");
        const QString id = contentId(one);
        QCOMPARE(id.size(), 10);
        QVERIFY(id != contentId(two));
        QVERIFY(QFile::rename(one, studio.dir.filePath("own/renamed.wav")));
        QCOMPARE(contentId(studio.dir.filePath("own/renamed.wav")), id);
        QCOMPARE(contentId(one), QString());
        QCOMPARE(contentId(studio.dir.path()), QString());

        // Big ones that begin and end alike, as the tracks of one recording do.
        QByteArray track(8 << 20, '\0');
        write(one, track);
        const QString silent = contentId(one);
        track.replace(3 << 20, 1 << 20, QByteArray(1 << 20, 'x'));
        write(one, track);
        QVERIFY(contentId(one) != silent);
        QVERIFY(folderId("/a") != folderId("/b"));
    }

    void probeReadsAFile() {
        const Studio studio;
        const QString path = studio.record("Folge 1.2.wav");
        const Probe probe = readFileProbe(R"({"streams": [{"codec_type": "video"}, {"codec_type": "audio"}], "format": {"duration": "61.5"},
            "chapters": [{"start_time": "0.000000", "tags": {"title": "Anfang"}}, {"start_time": "5.5"}, {"start_time": "9.5", "tags": {"title": "Ende"}}]})", path);
        QCOMPARE(probe.problem, Probe::None);
        QCOMPARE(probe.video.title, QString("Folge 1.2"));
        QCOMPARE(probe.video.url, path);
        QCOMPARE(probe.video.durationMs, 61500);
        QCOMPARE(probe.video.chapters.size(), 2);
        QCOMPARE(probe.video.chapters[1].startMs, 9500);
        QCOMPARE(readFileProbe(R"({"streams": [{"codec_type": "video"}]})", path).problem, Probe::Silent);
        QCOMPARE(readFileProbe("{}", path).problem, Probe::Unreadable);
        QCOMPARE(readFileProbe(R"({"streams": [{"codec_type": "audio"}]})", "/nowhere.wav").problem, Probe::Unreadable);
    }

    void filesAreReadAsFfprobeReadsThem() {
        const Studio studio;
        const auto path = [&](const QString &name) { return studio.dir.filePath("own/" + name); };
        const QByteArray sound = read(studio.record("sound.wav"));
        QVERIFY(write(path("notes.txt"), ";FFMETADATA1\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=257\ntitle=Anfang  \u00e4\n"
                                         "[CHAPTER]\nTIMEBASE=1/1000\nSTART=257\nEND=500\n"
                                         "[CHAPTER]\nTIMEBASE=1/1000\nSTART=500\nEND=1001\ntitle=Ende\n"));
        const auto convert = [&](const QStringList &arguments, const QString &name) {
            return QProcess::execute("ffmpeg", QStringList{"-v", "error", "-y"} + arguments + QStringList{path(name)}) == 0;
        };
        QVERIFY(convert({"-i", path("sound.wav"), "-i", path("notes.txt"), "-map_metadata", "1", "-c:a", "flac"}, "chapters.mka"));
        QVERIFY(convert({"-i", path("sound.wav"), "-t", "0.7", "-c:a", "aac"}, "sound.m4a"));
        QVERIFY(convert({"-f", "lavfi", "-i", "color=s=64x64:d=0.3", "-c:v", "mpeg4"}, "silent.mp4"));
        const QByteArray m4a = read(path("sound.m4a"));
        QVERIFY(write(path("cut.m4a"), m4a.left(m4a.size() / 2)) && write(path("cut.wav"), sound.left(sound.size() / 2)));
        QVERIFY(write(path("misnamed.mp3"), m4a) && write(path("empty.mp3"), "") && write(path("words.mp3"), "nothing"));
        // It says it is GSM in stereo, which there is no decoder for.
        QVERIFY(write(path("wrong.wav"), QByteArray(sound).replace(20, 4, QByteArray("\x31\0\2\0", 4))));

        const std::atomic<bool> goOn{false}, cancelled{true};
        QHash<QString, Probe> files;
        for (const QString &name : QDir(path("")).entryList(QDir::Files) + QStringList{"missing.mp3"}) {
            QProcess ffprobe;
            ffprobe.start("ffprobe", ffprobeArguments(path(name)));
            QVERIFY(ffprobe.waitForFinished());
            const Probe theirs = readFileProbe(ffprobe.readAllStandardOutput(), path(name)), ours = readFile(path(name), goOn);
            const auto all = [](const Probe &probe) {
                QStringList text{QString::number(probe.problem), probe.video.id, probe.video.title, probe.video.url, QString::number(probe.video.durationMs)};
                for (const Chapter &chapter : probe.video.chapters)
                    text << QString::number(chapter.startMs) + ' ' + chapter.title;
                return text;
            };
            QCOMPARE(all(ours), all(theirs));
            files[name] = ours;
        }
        QCOMPARE(files["sound.wav"].problem, Probe::None);
        QCOMPARE(files["sound.wav"].video.durationMs, 1000);
        QCOMPARE(files["chapters.mka"].video.chapters.size(), 2);
        QCOMPARE(files["chapters.mka"].video.chapters[1].startMs, 500);
        QCOMPARE(files["misnamed.mp3"].problem, Probe::None);
        QCOMPARE(files["silent.mp4"].problem, Probe::Silent);
        for (const char *name : {"cut.m4a", "empty.mp3", "words.mp3", "wrong.wav", "missing.mp3"})
            QCOMPARE(files[name].problem, Probe::Unreadable);
        QCOMPARE(readFile(path("sound.wav"), cancelled).problem, Probe::Unreadable);
    }

    void filesLeadNowhereElse() {
        const Studio studio;
        const auto path = [&](const QString &name) { return studio.dir.filePath("own/" + name); };
        const QByteArray sound = read(studio.record("sound.wav"));
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QByteArray site = "http://127.0.0.1:" + QByteArray::number(server.serverPort()) + '/';
        const QByteArray list = "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,\n%1\n#EXT-X-ENDLIST\n";
        QVERIFY(write(path("here.m3u8"), QByteArray(list).replace("%1", "sound.wav")));
        QVERIFY(write(path("web.m3u8"), QByteArray(list).replace("%1", site + "a.ts")));
        QVERIFY(write(path("web.mp3"), QByteArray(list).replace("%1", site + "b.ts")));
        QVERIFY(write(path("joined.wav"), "ffconcat version 1.0\nfile sound.wav\n"));
        QVERIFY(write(path("locked.wav"), sound) && QFile::setPermissions(path("locked.wav"), {}));
        // Neither of these ever ends.
        QCOMPARE(::mkfifo(path("pipe.wav").toUtf8(), 0600), 0);
        QVERIFY(QFile::link("/dev/zero", path("zero.wav")));

        const QStringList names{"here.m3u8", "web.m3u8", "web.mp3", "joined.wav", "locked.wav", "pipe.wav", "zero.wav", "sound.wav"};
        QStringList paths;
        for (const QString &name : names)
            paths << path(name);
        CollectionReader reader(studio.tools.ytDlp);
        QSignalSpy ended(&reader, &CollectionReader::ended);
        reader.startFiles(paths);
        QTRY_COMPARE(ended.count(), 1);
        QCOMPARE(reader.collection().videos.size(), names.size());
        for (const ListedVideo &file : reader.collection().videos)
            QCOMPARE(file.obstacle, file.url == paths.last() ? ListedVideo::None : ListedVideo::Silent);
        QVERIFY(!server.waitForNewConnection(0));
        QCOMPARE(contentId(path("pipe.wav")), QString());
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

    void sentencesEndWhereTheyShould() {
        for (const char *whole : {"Ja.", "Ist das so?", "\"Nein!\"", "Es war 2026.", "そうです。", "Ende.)"})
            QVERIFY2(endsSentence(QString::fromUtf8(whole)), whole);
        for (const char *open : {"", "und", "Am 14.", "z. B.", "Frau Dr.", "(vgl."})
            QVERIFY2(!endsSentence(QString::fromUtf8(open)), open);

        const QList<Segment> parts = sentences({{0, 100, "Am "}, {100, 200, "3. "}, {200, 300, "Mai. "}, {300, 400, "Und "},
                                                {3000, 3100, "dann?"}});
        QCOMPARE(parts.size(), 3); // the last two apart for the pause
        QCOMPARE(parts[0].text, QString("Am 3. Mai."));
        QCOMPARE(parts[0].endMs, 300);
        QCOMPARE(parts[2].startMs, 3000);
    }

    void wordsGetTimesFromTheirSegment() {
        const QList<Word> words = wordsOf({1000, 2000, "ab cdefg h", 0, {}});
        QCOMPARE(words.size(), 3);
        QCOMPARE(words[0].startMs, 1000);
        QCOMPARE(words[1].startMs, 1300);
        QCOMPARE(words[2].endMs, 2000);
        // Scripts that write no spaces still have places to break.
        QVERIFY(wordsOf({0, 1000, QString::fromUtf8("今日は天気がいいです"), 0, {}}).size() > 5);
    }

    void speakersGetWholeSentences() {
        // The voices change a word too late and too early, and one butts in.
        QList<Word> words;
        qint64 at = 0;
        for (const QString &word : QString("Wie sehen Sie das? Ich sehe das ganz anders als Sie. Warum?").split(' ')) {
            words << Word{at, at + 400, word + ' '};
            at += 400;
        }
        const Transcript transcript{"de", sentences(words), {}};
        const QList<SpeakerTurn> turns{{0, 1300, 7}, {1300, 4500, 3}, {2400, 2600, 5}, {4500, 4800, 7}};
        const Transcript result = withSpeakers(transcript, turns);
        QCOMPARE(spoken(result), QString("A: Wie sehen Sie das?\n\nB: Ich sehe das ganz anders als Sie.\n\nA: Warum?\n"));
        QCOMPARE(result.language, QString("de"));

        const QList<SpeakerSummary> speakers = summarizeSpeakers(result);
        QCOMPARE(speakers.size(), 2);
        QCOMPARE(speakers[0].talkMs, 2000);
        QCOMPARE(speakers[1].sample, QString("Ich sehe das ganz anders als Sie."));

        // With one voice, or none, there is nobody to tell apart.
        QCOMPARE(spoken(withSpeakers(transcript, {{0, 5000, 2}})), spoken(transcript));
        QCOMPARE(spoken(withSpeakers(transcript, {})), spoken(transcript));
        QVERIFY(summarizeSpeakers(transcript).isEmpty());
        QCOMPARE(withSpeakers({}, turns).segments.size(), 0);
    }

    void speakersCanChangeInsideASentence() {
        // Text without punctuation is one endless sentence.
        const Transcript transcript{"de", {{0, 4000, "eins zwei drei vier fünf sechs", 0, {}}, {4000, 8000, "ab bc cd de ef fg", 0, {}}}, {}};
        const Transcript result = withSpeakers(transcript, {{0, 4000, 1}, {4000, 8000, 2}});
        QCOMPARE(spoken(result), QString("A: eins zwei drei vier fünf sechs\n\nB: ab bc cd de ef fg\n"));
    }

    void markdownHasMetadataChaptersAndParagraphs() {
        Transcript transcript{"de", {{0, 2000, " Eins.", 0, {}}, {2100, 4000, "Zwei.", 0, {}}, {21000, 23000, "Drei.", 0, {}}}, {}};
        const QString head = "---\n"
                             "title: \"Say \\\"hi\\\": a talk\"\n"
                             "channel: \"Kanal\"\n"
                             "url: \"https://e.org/x\"\n"
                             "published: 2026-12-01\n"
                             "duration: \"01:02:03\"\n"
                             "language: de\n"
                             "model: m\n";
        const auto markdown = [&](bool timestamps, const QStringList &names) {
            return render(TranscriptFormat::Markdown, kTalk, transcript, {"m", names, timestamps});
        };
        QCOMPARE(markdown(true, {}), head + "---\n\n## Start\n\n[00:00:00] Eins. Zwei.\n\n## End\n\n[00:00:21] Drei.\n");
        QCOMPARE(markdown(false, {}), head + "---\n\n## Start\n\nEins. Zwei.\n\n## End\n\nDrei.\n");

        // A chapter introduces its first speaker even if they just talked.
        transcript.segments[0].speaker = 1;
        transcript.segments[1].speaker = transcript.segments[2].speaker = 2;
        const QString speakers = "speakers:\n  - \"Ada\"\n  - \"Bo\"\n---\n\n";
        QCOMPARE(markdown(true, {"Ada", "Bo"}),
                 head + speakers + "## Start\n\n**Ada** [00:00:00]\nEins.\n\n**Bo** [00:00:02]\nZwei.\n\n## End\n\n**Bo** [00:00:21]\nDrei.\n");
        QCOMPARE(markdown(false, {"Ada", "Bo"}),
                 head + speakers + "## Start\n\n**Ada**\nEins.\n\n**Bo**\nZwei.\n\n## End\n\n**Bo**\nDrei.\n");

        QCOMPARE(render(TranscriptFormat::Text, kTalk, transcript, {"m", {"Ada", "Bo"}, true}),
                 QString("Start\n\n[00:00:00] Ada: Eins.\n\n[00:00:02] Bo: Zwei.\n\n\nEnd\n\n[00:00:21] Bo: Drei.\n"));
    }

    void subtitlesAreShortEnoughToRead() {
        // Timestamps off is for the others; subtitles are nothing without.
        const Transcript talk{"de", {{0, 100, "Ja.", 1, {}}, {5000, 6000, "Und nun?", 1, {}}, {6000, 7000, "Gut.", 2, {}}}, {}};
        QCOMPARE(spoken(talk, TranscriptFormat::Subtitles),
                 QString("1\n00:00:00,000 --> 00:00:01,000\nA: Ja.\n\n"
                         "2\n00:00:05,000 --> 00:00:06,000\nUnd nun?\n\n"
                         "3\n00:00:06,000 --> 00:00:07,000\nB: Gut.\n"));

        // A long passage is shared out evenly, without gaps or overlaps.
        const QString words = QString("wort ").repeated(60).trimmed();
        for (const QString &text : {words, QString::fromUtf8("字").repeated(300)}) {
            const QString out = spoken({"", {{3600000, 3624000, text, 0, {}}}, {}}, TranscriptFormat::Subtitles);
            const QStringList cues = out.trimmed().split("\n\n");
            QCOMPARE(cues.size(), 4);
            QVERIFY(cues[0].startsWith("1\n01:00:00,000 --> 01:00:0"));
            QString end, joined;
            for (const QString &cue : cues) {
                const QStringList lines = cue.split('\n');
                QVERIFY(lines.size() <= 4);
                for (const QString &line : lines.mid(2))
                    QVERIFY(line.size() <= (text == words ? 45 : 84));
                if (!end.isEmpty())
                    QCOMPARE(lines[1].left(12), end);
                end = lines[1].right(12);
                joined += lines.mid(2).join(' ') + (text == words ? " " : "");
            }
            QCOMPARE(end, QString("01:00:24,000"));
            QCOMPARE(joined.trimmed(), text);
        }
    }

    void speakersAreRenamedInTheFiles() {
        const Transcript transcript{"", {{0, 2000, "Eins.", 1, {}}, {2000, 4000, "Zwei.", 2, {}}, {4000, 6000, "Drei.", 3, {}},
                                         {6000, 8000, "Vier: fünf.", 1, {}}}, {}};
        const auto renamed = [&](TranscriptFormat format, const QHash<QString, QString> &names, bool timestamps = true) {
            return renameSpeakers(spoken(transcript, format, timestamps), format, names);
        };
        const QString markdown = renamed(TranscriptFormat::Markdown, {{"A", "Ada"}});
        QCOMPARE(speakersIn(markdown), (QStringList{"Ada", "B", "C"}));
        QCOMPARE(markdown.count("**Ada**"), 2);
        QVERIFY(markdown.contains("**Ada** [00:00:06]\nVier: fünf.\n"));
        QCOMPARE(renamed(TranscriptFormat::Markdown, {}), spoken(transcript, TranscriptFormat::Markdown, true));

        // Two with one name are one, in the list too, and talk on.
        const QString merged = renamed(TranscriptFormat::Markdown, {{"C", "B"}});
        QCOMPARE(speakersIn(merged), (QStringList{"A", "B"}));
        QVERIFY(merged.contains("**B** [00:00:02]\nZwei. Drei.\n\n**A** [00:00:06]"));
        QCOMPARE(renamed(TranscriptFormat::Text, {{"C", "B"}}),
                 QString("[00:00:00] A: Eins.\n\n[00:00:02] B: Zwei. Drei.\n\n[00:00:06] A: Vier: fünf.\n"));
        QCOMPARE(renamed(TranscriptFormat::Text, {{"A", "B"}, {"B", "A"}, {"C", "B"}}, false),
                 QString("B: Eins.\n\nA: Zwei.\n\nB: Drei. Vier: fünf.\n"));
        const QString subtitles = renamed(TranscriptFormat::Subtitles, {{"C", "B"}});
        QVERIFY(subtitles.contains("\nB: Zwei.\n") && subtitles.contains("\nDrei.\n") && subtitles.contains("\nA: Vier: fünf."));

        // A long turn keeps its paragraph and its time.
        const QString lengthy = QString("Wort ").repeated(80).trimmed() + '.';
        QCOMPARE(renameSpeakers("[00:00:02] B: " + lengthy + "\n\n[00:00:44] C: " + lengthy + '\n', TranscriptFormat::Text, {{"C", "B"}}),
                 "[00:00:02] B: " + lengthy + "\n\n[00:00:44] " + lengthy + '\n');

        QCOMPARE(cleanName(" Dr. *Ada*:\n[x] "), QString("Dr. Ada x"));
        QSet<QString> found;
        renameSpeakers(spoken(transcript), TranscriptFormat::Text, {{"A", "X"}, {"Z", "Y"}}, &found);
        QCOMPARE(found, QSet<QString>{"A"});
    }

    void aMergeCanBeTakenBack() {
        QTemporaryDir dir;
        const Transcript transcript{"", {{0, 2000, "Eins.", 1, {}}, {2000, 4000, "Zwei.", 2, {}}, {4000, 6000, "Drei.", 3, {}}}, {}};
        const QString markdown = dir.filePath("t.md"), text = dir.filePath("t.txt");
        const QByteArray original = spoken(transcript, TranscriptFormat::Markdown, true).toUtf8();
        QVERIFY(write(markdown, original) && write(text, spoken(transcript).toUtf8()));

        SpeakerNames names({markdown, text}, {"A", "B", "C"});
        QCOMPARE(names.rename(2, "B"), QString());
        QCOMPARE(names.names(), (QStringList{"A", "B", "B"}));
        QCOMPARE(read(text), QByteArray("A: Eins.\n\nB: Zwei. Drei.\n"));
        QCOMPARE(names.rename(2, " "), QString());
        QCOMPARE(read(markdown), original);
        QCOMPARE(names.rename(0, "Ada"), QString());
        QCOMPARE(names.rename(1, "Ada"), QString());
        QCOMPARE(read(text), QByteArray("Ada: Eins. Zwei.\n\nC: Drei.\n"));

        // What someone wrote into a file since is kept, so the two stay one.
        QVERIFY(write(text, "Ada: Eins. Zwei! Neu.\n\nC: Drei.\n"));
        QCOMPARE(names.rename(1, "Bo"), QString());
        QCOMPARE(read(text), QByteArray("Bo: Eins. Zwei! Neu.\n\nC: Drei.\n"));
        QCOMPARE(names.names(), (QStringList{"Bo", "Bo", "C"}));

        QVERIFY(QFile::remove(text));
        QVERIFY(!names.rename(0, "X").isEmpty());
        QCOMPARE(names.names(), (QStringList{"Bo", "Bo", "C"}));
    }

    void theMainVoiceIsNamed() {
        QTemporaryDir dir;
        const QString chat(30, 'x');
        const Transcript talk{"", {{0, 9000, chat + ' ' + chat + " eins.", 2, {}}, {9000, 9500, "Ja.", 1, {}},
                                   {9500, 20000, chat + chat + " zwei.", 2, {}}, {20000, 21000, "Gut, dann bis morgen.", 3, {}}}, {}};
        const auto styled = [&](TranscriptFormat format, const QStringList &names, bool timestamps = true) {
            return render(format, kTalk, talk, {"m", names, timestamps});
        };
        const QStringList unnamed{"Sprecher 1", "Sprecher 2", "Sprecher 3"};
        for (const bool timestamps : {true, false}) {
            const QList<Voice> voices = voicesIn(styled(TranscriptFormat::Markdown, unnamed, timestamps));
            QCOMPARE(voices.size(), 3);
            QCOMPARE(voices[0].name, unnamed[0]);
            QCOMPARE(voices[0].sample, QString("Ja."));
            QCOMPARE(voices[1].sample, chat + ' ' + chat + " eins.");
            QCOMPARE(voices[0].talk, 3);
            QVERIFY(voices[1].talk > 130 && voices[1].talk < 140);
            QCOMPARE(mainVoice(voices), 1);
        }
        QVERIFY(voicesIn("# Nothing\n\nin here").isEmpty());
        QCOMPARE(mainVoice({}), -1);
        QCOMPARE(mainVoice({{"A", 100, {}}, {"B", 51, {}}}), -1);
        QCOMPARE(mainVoice({{"A", 50, {}}, {"B", 100, {}}}), 1);
        QVERIFY(isUnnamed("Speaker 1") && isUnnamed("話者 12") && !isUnnamed("Ada") && !isUnnamed("Ada Lovelace"));

        const QString markdown = dir.filePath("t.md"), subtitles = dir.filePath("t.srt");
        bool named = false;
        const auto name = [&](const QStringList &names, const QString &to) {
            return write(markdown, styled(TranscriptFormat::Markdown, names).toUtf8())
                && write(subtitles, styled(TranscriptFormat::Subtitles, names).toUtf8())
                && nameMainVoice({markdown, subtitles}, to, &named).isEmpty() && named;
        };
        QVERIFY(name(unnamed, "Ada"));
        QCOMPARE(speakersIn(read(markdown)), (QStringList{"Sprecher 1", "Ada", "Sprecher 3"}));
        QVERIFY(read(subtitles).contains("Ada: ") && !read(subtitles).contains("Sprecher 2"));
        // One who is known stays who they are, and nobody is there twice.
        QVERIFY(!name({"Sprecher 1", "Bo", "Sprecher 3"}, "Ada"));
        QCOMPARE(speakersIn(read(markdown)).value(1), QString("Bo"));
        QVERIFY(!name({"Ada", "Sprecher 2", "Sprecher 3"}, "Ada"));
        QVERIFY(!name(unnamed, " * "));
        // Only a Markdown file tells how much each one says.
        QVERIFY(nameMainVoice({subtitles}, "Ada", &named).isEmpty() && !named);
        QVERIFY(!nameMainVoice({dir.filePath("none.md")}, "Ada", &named).isEmpty() && !named);
    }

    void languagesAreThoseOfTheModel() {
        const QList<Language> whisper = languagesOf("whisper", "de"), parakeet = languagesOf("parakeet", "ja");
        QCOMPARE(whisper.size(), 100);
        QCOMPARE(parakeet.size(), 25);
        QCOMPARE(whisper[0].name, QString("Deutsch"));
        QCOMPARE(whisper[1].code, QString("en"));
        QCOMPARE(parakeet[0].name, QString("English"));
        QSet<QString> names;
        for (const Language &language : whisper) {
            names << language.name;
            // A code for a name would mean that Qt doesn't know the language.
            QVERIFY2(language.name.size() > 1 && language.name.toLower() != language.code, qPrintable(language.code));
        }
        QCOMPARE(names.size(), 100);
    }

    void markdownBreaksLongTalkIntoParagraphs() {
        const QString words = QString("wort ").repeated(20).trimmed(); // 99 characters
        auto paragraphs = [](const QList<Segment> &segments) {
            return int(render(TranscriptFormat::Markdown, {}, {{}, segments, {}}, {"m", {}, true}).count("\n["));
        };
        QList<Segment> sentences, endless, paused;
        for (int i = 0; i < 20; ++i) {
            sentences << Segment{i * 1000, i * 1000 + 1000, words + '.', 0, {}};
            endless << Segment{i * 1000, i * 1000 + 1000, words, 0, {}};
        }
        QCOMPARE(paragraphs(sentences), 5); // after 4 sentences each
        QCOMPARE(paragraphs(endless), 2);   // after 1000 characters each
        paused = {{0, 1000, words + '.', 0, {}}, {1000, 2000, words + '.', 0, {}}, {5000, 6000, "Neu.", 0, {}}};
        QCOMPARE(paragraphs(paused), 2);
    }

    void cutsLandInSilence() {
        // Ten minutes of noise with half a second of silence every 25 seconds.
        std::vector<qint16> pcm(size_t(600) * kSampleRate);
        for (size_t i = 0; i < pcm.size(); ++i)
            pcm[i] = i % (25 * kSampleRate) < kSampleRate / 2 ? 0 : (i % 2 ? 9000 : -9000);
        const QList<qsizetype> cuts = piecewiseCuts(pcm, 180);
        QCOMPARE(cuts.first(), 0);
        QCOMPARE(cuts.last(), qsizetype(pcm.size()));
        QCOMPARE(cuts.size(), 5);
        for (int i = 1; i + 1 < cuts.size(); ++i) {
            QCOMPARE(pcm[size_t(cuts[i])], qint16(0));
            QVERIFY(cuts[i] - cuts[i - 1] <= 180 * kSampleRate);
        }
        // A short rest isn't left on its own.
        pcm.resize(size_t(200) * kSampleRate);
        QCOMPARE(piecewiseCuts(pcm, 180), (QList<qsizetype>{0, 200 * kSampleRate}));
        QCOMPARE(piecewiseCuts({}, 180), (QList<qsizetype>{0, 0}));
    }

    void cutsAreThoseOfTheWhole() {
        // Whoever sees only a little ahead cuts where one who has it all would.
        // Around the lengths at which there is one piece more, too.
        std::vector<qint16> pcm(size_t(100) * kSampleRate);
        quint32 noise = 1;
        for (size_t i = 0; i < pcm.size(); ++i) {
            noise = noise * 1664525 + 1013904223;
            pcm[i] = qint16(int(noise >> 16) % (1 + int(i / 3000 * 7919 % 5000)));
        }
        const qsizetype longest = longestPiece(9);
        QCOMPARE(longest, qsizetype(9 * kSampleRate + 9 * kSampleRate / 6));
        for (const qsizetype size : {qsizetype(1), longest - 1, longest, longest + 1, 2 * longest, 5 * longest + 7, qsizetype(pcm.size())}) {
            const std::vector<qint16> part(pcm.begin(), pcm.begin() + size);
            QCOMPARE(piecewiseCuts(part, 9), wholeCuts(part, 9));
        }
        QVERIFY(piecewiseCuts(pcm, 9).size() > 10);
    }

    void soundIsReadWhileItComes() {
        Recording recording(kLong);
        Sound sound(recording.ffmpeg("cat \"$5\"; echo x >> \"$0.done\""), recording.path, 0);
        sound.open();
        QVERIFY(sound.error().isEmpty());
        // Far more than it loads ahead, so ffmpeg can't be done with it.
        QVERIFY(!QTest::qWaitFor([&] { return recording.count("done") > 0; }, 500));
        QVERIFY(samplesOf(sound, size_t(1) << 30, 77777) == recording.samples);
        QVERIFY(sound.error().isEmpty());
        QCOMPARE(recording.count("done"), 1);
        // From the beginning again, and given up halfway.
        sound.open();
        QVERIFY(samplesOf(sound, 50000) == std::vector<qint16>(recording.samples.begin(), recording.samples.begin() + 50000));
        sound.open();
        QVERIFY(samplesOf(sound) == recording.samples);
        QCOMPARE(recording.count("runs"), 3);
    }

    void shortSoundIsReadOnce() {
        for (const size_t size : {size_t(0), size_t(320), size_t(210) * kSampleRate}) {
            Recording recording(size);
            Sound sound(recording.ffmpeg("cat \"$5\""), recording.path, 0);
            for (int time = 0; time < 2; ++time) {
                sound.open();
                QVERIFY(samplesOf(sound) == recording.samples);
                QVERIFY(sound.error().isEmpty());
                QCOMPARE(sound.fraction(qsizetype(size)), 1.0);
                sound.close();
            }
            QCOMPARE(recording.count("runs"), 1);
        }
    }

    void soundThatBreaksOffSaysSo() {
        const auto problem = [](Recording &recording, const QByteArray &script) {
            Sound sound(recording.ffmpeg(script), recording.path, 0);
            sound.open();
            samplesOf(sound);
            return sound.error();
        };
        Recording recording(kLong);
        QCOMPARE(problem(recording, "head -c 9000000 \"$5\"; echo first >&2; echo 'No space left' >&2; exit 1"), QString("No space left"));
        QCOMPARE(problem(recording, "exit 3"), QString("ffmpeg: exit code 3"));
        QVERIFY(problem(recording, "head -c 9000000 \"$5\"; kill -KILL $$").startsWith("ffmpeg: "));
        // Damaged, but all of it was read; and more complaints than a pipe holds.
        QCOMPARE(problem(recording, "head -c 300000 /dev/zero >&2; cat \"$5\""), QString());

        // These ffmpeg is content with.
        QCOMPARE(problem(recording, "head -c 9000000 \"$5\"; truncate -s 9000000 \"$5\""), QString("The file has changed in the meantime."));
        Sound unreadable(recording.ffmpeg("echo 'Error during demuxing' >&2"), "/proc/self/mem", 0);
        unreadable.open();
        QVERIFY(samplesOf(unreadable).empty());
        QVERIFY(!unreadable.error().isEmpty());

        Sound missing(recording.dir.filePath("nothing"), recording.path, 0);
        missing.open();
        QVERIFY(samplesOf(missing).empty());
        QVERIFY(!missing.error().isEmpty());
    }

    void soundIsStillThereWhenTheFileIsMoved() {
        Recording recording(kLong);
        Sound sound(recording.ffmpeg("cat \"$5\""), recording.path, 0);
        sound.open();
        QVERIFY(samplesOf(sound) == recording.samples);
        QVERIFY(QFile::rename(recording.path, recording.path + ".moved"));
        QVERIFY(write(recording.path, "another"));
        sound.open();
        QVERIFY(samplesOf(sound) == recording.samples);
        QVERIFY(sound.error().isEmpty());
        // Other sound at the second time belongs to other words.
        QVERIFY(QFile::resize(recording.path + ".moved", 4000000));
        sound.open();
        samplesOf(sound);
        QVERIFY(!sound.error().isEmpty());
    }

    void soundStopsAtOnce() {
        // ffmpeg says nothing, waits in the middle, or waits for the reader;
        // and is one that ignores being asked.
        for (const QByteArray script : {"sleep 60", "head -c 300000 \"$5\"; sleep 60", "cat \"$5\""}) {
            Recording recording(kLong);
            Sound sound(recording.ffmpeg("trap '' INT TERM; echo $$ > \"$0.pid\"\n" + script), recording.path, 0);
            std::atomic<bool> through{false};
            std::unique_ptr<QThread> reader(QThread::create([&] {
                sound.open();
                std::vector<qint16> samples;
                if (!script.startsWith("cat"))
                    samples = samplesOf(sound);
                through = true;
            }));
            reader->start();
            const QString pid = recording.dir.filePath("ffmpeg.pid");
            QTRY_VERIFY(read(pid).endsWith('\n'));
            const pid_t number = read(pid).trimmed().toInt();
            QVERIFY(number > 0);
            QCOMPARE(::kill(number, 0), 0);
            QTRY_COMPARE(bool(through), script.startsWith("cat"));
            sound.stop();
            QVERIFY(reader->wait(5000));
            sound.close();
            QVERIFY(::kill(number, 0) != 0);
            sound.open(); // for good
            QVERIFY(samplesOf(sound).empty());
            QCOMPARE(recording.count("runs"), 1);
        }
    }

    void soundTellsHowFarItIs() {
        const qint64 length = qint64(kLong) * 1000 / kSampleRate;
        // Right, unknown, far too short, and far too long.
        for (const qint64 claimed : {length, qint64(0), qint64(1000), length * 20}) {
            Recording recording(kLong);
            Sound sound(recording.ffmpeg("exec dd if=\"$5\" bs=64k status=none"), recording.path, claimed);
            for (int time = 0; time < 2; ++time) {
                sound.open();
                qsizetype done = 0;
                std::vector<qint16> samples;
                do {
                    samples.clear();
                    sound.read(&samples, 30 * kSampleRate);
                    done += qsizetype(samples.size());
                    const double fraction = sound.fraction(done), right = double(done) / double(kLong);
                    QVERIFY2(fraction <= 1 && std::abs(fraction - right) < 0.1,
                             qPrintable(QString("%1 instead of %2, claimed %3").arg(fraction).arg(right).arg(claimed)));
                } while (!samples.empty());
                QCOMPARE(sound.fraction(done), 1.0);
            }
        }
        // All of it is here and ffmpeg has ended, but its last words are awaited,
        // so nothing can be learned from the process anymore.
        const Recording recording(kLong);
        Sound sound(recording.ffmpeg("sleep 1 >/dev/null & exec dd if=\"$5\" bs=64k status=none"), recording.path, length);
        sound.open();
        std::vector<qint16> samples;
        sound.read(&samples, kLong);
        QCOMPARE(samples.size(), kLong);
        QCOMPARE(sound.fraction(qsizetype(kLong)), 1.0);
    }

    void downloadsAskForTheRightStreams() {
        auto arguments = [](bool transcript, bool audio, bool video) {
            JobOptions options;
            options.transcript = transcript;
            options.audio = audio;
            options.video = video;
            options.outputDirectory = "/out";
            return Job::downloadArguments(options, "100% $HOME [x]", "/work", "/work/info.json").join(' ');
        };
        // A transcript alone still needs the sound.
        for (const QString &sound : {arguments(true, false, false), arguments(false, true, false)}) {
            QVERIFY(sound.contains("-f ba/b -S lang,acodec ") && sound.contains(" -x "));
            QVERIFY(sound.contains("-o 100%% %(_|$)sHOME [x].%(ext)s"));
            QVERIFY(sound.contains("home:/out") && sound.contains("temp:/work"));
        }
        QVERIFY(arguments(true, false, true).contains("-f bv+ba/b -S lang,res:1080,vcodec,acodec "));
        QVERIFY(arguments(false, true, true).contains("--merge-output-format mkv --remux-video mkv"));
        QVERIFY(arguments(false, false, true).contains("-f bv/b "));

        JobOptions options;
        options.compatible = true;
        const auto listed = [&] { return Job::downloadArguments(options, "x", "/w", "/i").join(' '); };
        QVERIFY(listed().contains("-S lang,acodec:aac "));
        options.video = true;
        options.maxResolution = 720;
        QVERIFY(listed().contains("-S lang,vcodec:h264,res:720,acodec:aac "));
        QVERIFY(listed().contains("--remux-video mp4"));
        options.compatible = false;
        options.maxResolution = 0;
        QVERIFY(listed().contains("-S lang,res,vcodec,acodec "));
    }

    void ytDlpErrorsAreReadable() {
        QCOMPARE(ytDlpError("WARNING: old\nERROR: [youtube] abc_-1: Video unavailable\n"), QString("Video unavailable"));
        QCOMPARE(ytDlpError("ERROR: Unable to download: timed out"), QString("Unable to download: timed out"));
        QCOMPARE(ytDlpError("a\nsomething odd\n"), QString("something odd"));
    }

    void ytDlpSaysWhenToGiveUp() {
        QVERIFY(ytDlpIsStuck("ERROR: [youtube] x: Sign in to confirm you\u2019re not a bot. Use --cookies"));
        QVERIFY(ytDlpIsStuck("ERROR: [youtube] x: Unable to download API page: HTTP Error 429: Too Many Requests"));
        QVERIFY(ytDlpIsStuck("ERROR: [youtube] x: Failed to establish a new connection: [Errno 101] Network is unreachable"));
        QVERIFY(!ytDlpIsStuck("ERROR: [youtube] x: Private video. Sign in if you've been granted access"));
        QVERIFY(!ytDlpIsStuck("ERROR: [youtube] x: Sign in to confirm your age"));
        // A warning it got over is none.
        QVERIFY(!ytDlpIsStuck("WARNING: HTTP Error 429, retrying\nERROR: [youtube] x: Video unavailable"));
    }

    void ytDlpSaysWhenNobodyAnswers() {
        QVERIFY(ytDlpIsOffline("ERROR: [youtube] x: Failed to resolve 'www.youtube.com' ([Errno -3] Temporary failure in name resolution)"));
        QVERIFY(ytDlpIsOffline("ERROR: \r[download] Got error: Failed to establish a new connection: [Errno 111] Connection refused. Giving up after 10 retries"));
        QVERIFY(ytDlpIsOffline("ERROR: [youtube] x: 'Connection to www.youtube.com timed out. (connect timeout=10.0)'"));
        QVERIFY(ytDlpIsOffline("ERROR: [generic] Unable to download webpage: ConnectionResetError(104, 'Connection reset by peer')"));
        // Somebody did, and said no.
        QVERIFY(!ytDlpIsOffline("ERROR: [youtube] x: Unable to download API page: HTTP Error 429: Too Many Requests"));
        QVERIFY(!ytDlpIsOffline("ERROR: [youtube] x: Sign in to confirm you\u2019re not a bot. Use --cookies"));
        QVERIFY(!ytDlpIsOffline("ERROR: unable to write data: [Errno 28] No space left on device"));
        QVERIFY(!ytDlpIsOffline("WARNING: Connection refused. Retrying (1/3)...\nERROR: [youtube] x: Video unavailable"));
    }

    void ytDlpWaitsBetweenItsTries() {
        const QString always = ytDlpBasics().join(' ');
        QVERIFY(always.contains("--retry-sleep extractor:exp=") && always.contains("--socket-timeout "));
        const QString loading = Job::downloadArguments({}, "x", "/w", "/i").join(' ');
        QVERIFY(loading.contains("--retry-sleep http:exp="));
        // Without it, it would wait for each piece anew, and then save the rest.
        QVERIFY(loading.contains("--abort-on-unavailable-fragments"));
    }

    void ytDlpTellsWhyAPieceIsMissing() {
        const QString last = "\nERROR: fragment 14 not found, unable to continue\n", got = "ERROR: \r[download] Got error: ";
        const QString refused = got + "HTTPConnection(host='x', port=80): Failed to establish a new connection: "
                                      "[Errno 111] Connection refused. Giving up after 10 retries" + last;
        QVERIFY(ytDlpMissesAPiece(refused) && ytDlpIsOffline(refused) && ytDlpIsStuck(refused));
        QVERIFY(ytDlpError(refused).startsWith("HTTPConnection(host='x', port=80): Failed"));
        const QString missing = got + "HTTP Error 404: Not Found. Giving up after 10 retries" + last;
        QVERIFY(ytDlpMissesAPiece(missing) && !ytDlpIsOffline(missing) && !ytDlpIsStuck(missing));
        QCOMPARE(ytDlpError(missing), QString("HTTP Error 404: Not Found. Giving up after 10 retries"));
        QVERIFY(ytDlpIsStuck(got + "HTTP Error 429: Too Many Requests. Giving up after 10 retries" + last));
        // It says no more than that if there is nothing else.
        QCOMPARE(ytDlpError(last), QString("fragment 14 not found, unable to continue"));
        QVERIFY(!ytDlpMissesAPiece("ERROR: [youtube] x: Video unavailable"));
    }

    // With the real yt-dlp, and a site on this machine that lacks one of the pieces.
    void videosWithoutAPieceAreNotSaved() {
        Studio studio;
        studio.tools.ytDlp = "yt-dlp";
        QTemporaryDir site;
        QCOMPARE(QProcess::execute("ffmpeg", {"-v", "error", "-i", studio.dir.filePath("bin/sound.wav"), "-c:a", "aac",
                                              site.filePath("0.ts")}), 0);
        write(site.filePath("talk.m3u8"), "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,\n0.ts\n#EXTINF:1,\n1.ts\n#EXT-X-ENDLIST\n");
        QStringList asked;
        QTcpServer server;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                const QString path = QString(socket->readAll()).section(' ', 1, 1);
                asked << path;
                const bool there = QFile::exists(site.path() + path);
                const QByteArray body = there ? read(site.path() + path) : QByteArray();
                socket->write(QByteArray("HTTP/1.1 ") + (there ? "200 OK" : "404 Not Found") + "\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        QVERIFY(server.listen(QHostAddress::LocalHost));

        JobOptions options = studio.options();
        options.url = QString("http://127.0.0.1:%1/talk.m3u8").arg(server.serverPort());
        options.transcript = false;
        options.audio = true;
        const auto job = studio.job();
        QSignalSpy ended(job.get(), &Job::ended);
        job->start(options);
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 60000);
        QVERIFY(asked.contains("/0.ts") && asked.contains("/1.ts"));
        QCOMPARE(job->stage(), Job::Failed);
        QVERIFY2(job->failure().startsWith("A piece of this video is missing") && job->failure().contains("404"),
                 qPrintable(job->failure()));
        QVERIFY(QDir(studio.out).entryList(QDir::Files).isEmpty());
        QVERIFY(!job->isOffline() && !job->isStuck());
    }

    void browsersWithALoginAreFound() {
        const Browsers browsers;
        QVERIFY(findLogins().isEmpty());

        const QString brave = "BraveSoftware/Brave-Browser";
        browsers.chromium(brave + "/Default", browsers.login);
        browsers.chromium(brave + "/Profile 2", browsers.login, "v10", browsers.later);
        browsers.chromium(brave + "/Profile 3", browsers.login, "v11", browsers.later - 2000); // has run out
        write(Browsers::config(brave + "/Local State"), R"({"profile": {"info_cache": {"Profile 2": {"name": "Work"}}}})");
        browsers.chromium("chromium/Default", {"SAPISID", "PREF"}); // signed out
        browsers.chromium("google-chrome/Default", browsers.login);
        write(Browsers::config("microsoft-edge/Default/Cookies.txt"), "");
        browsers.firefox(Browsers::config("mozilla/firefox/a1.default-release"), browsers.login);
        browsers.firefox(Browsers::config("zen/b2.Default (release)"), browsers.login, "^userContextId=2");
        // What YouTube keeps while it is embedded in another site is no login.
        browsers.firefox(browsers.home.filePath(".librewolf/c3.default"), browsers.login, "^partitionKey=(https,example.org)");
        QDir().mkpath(Browsers::config("mozilla/firefox/broken"));
        write(Browsers::config("mozilla/firefox/broken/cookies.sqlite"), "not a database");

        QList<Login> logins = findLogins();
        QStringList found;
        for (const Login &login : std::as_const(logins))
            found << login.key + " | " + login.label() + " | " + login.cookies;
        QCOMPARE(found, (QStringList{"brave:Default | Brave · Default | brave+gnomekeyring:" + Browsers::config(brave + "/Default"),
                                     // This one needs no key from the keyring.
                                     "brave:Profile 2 | Brave · Work | brave:" + Browsers::config(brave + "/Profile 2"),
                                     "chrome | Chrome | chrome+gnomekeyring:" + Browsers::config("google-chrome/Default"),
                                     "firefox | Firefox | firefox:" + Browsers::config("mozilla/firefox/a1.default-release") + "::none",
                                     "zen | Zen | firefox:" + Browsers::config("zen/b2.Default (release)")}));
        QCOMPARE(loginNamed(logins, "Firefox").key, QString("firefox"));
        QCOMPARE(loginNamed(logins, "brave:work").key, QString("brave:Profile 2"));
        QVERIFY(!loginNamed(logins, "brave") && !loginNamed(logins, "") && !loginNamed(logins, "chromium"));

        // Older ones count in seconds. KDE's wallet yt-dlp finds by itself.
        browsers.firefox(browsers.home.filePath(".mozilla/firefox/d4.old"), browsers.login, {}, 15);
        browsers.firefox(browsers.home.filePath(".mozilla/firefox/e5.older"), browsers.login, {}, 15, browsers.later - 2000);
        qputenv("XDG_CURRENT_DESKTOP", "KDE");
        logins = findLogins();
        QCOMPARE(loginNamed(logins, "firefox:old").key, QString("firefox:d4.old"));
        QVERIFY(!loginNamed(logins, "firefox:older"));
        QCOMPARE(loginNamed(logins, "chrome").cookies, "chrome:" + Browsers::config("google-chrome/Default"));
    }

    void loginsGoOnlyToYouTube() {
        const QStringList used{"--cookies-from-browser", kLogin.cookies};
        for (const char *url : {"https://www.youtube.com/watch?v=x", "https://youtu.be/x", "https://music.youtube.com/playlist?list=x", "https://youtube.com/@x"})
            QCOMPARE(loginArguments(kLogin, url), used);
        for (const char *url : {"https://vimeo.com/1", "https://youtube.com.example.org/x", "https://notyoutube.com/x", "https://example.org/youtu.be", ""})
            QCOMPARE(loginArguments(kLogin, url), QStringList());
        QCOMPARE(loginArguments({}, "https://youtu.be/x"), QStringList());
    }

    void loginProblemsAreExplained() {
        QCOMPARE(loginProblem(kLogin, "WARNING: something else"), QString());
        // Without a login these can't be about one.
        const QString missing = "ERROR: secretstorage not available as the `secretstorage` module is not installed.";
        QCOMPARE(loginProblem({}, missing), QString());
        QVERIFY(loginProblem(kLogin, missing).contains("python-secretstorage"));
        QVERIFY(loginProblem(kLogin, "WARNING: [youtube] The provided YouTube account cookies are no longer valid.").contains("no longer accepts"));
        for (const char *output : {"WARNING: cannot decrypt v11 cookies: no key found", "ERROR: failed to read from keyring",
                                   "ERROR: could not find firefox cookies database in '/x'"})
            QCOMPARE(loginProblem(kLogin, output), QString("The login from Firefox couldn't be read."));

        const QString video = "https://youtu.be/x", gone = "ERROR: [youtube] x: Video unavailable";
        const QString age = "ERROR: [youtube] x: Sign in to confirm your age. Some users. Use --cookies-from-browser or --cookies for the "
                            "authentication. See  https://e.org  for more";
        QCOMPARE(ytDlpError(age), QString("Sign in to confirm your age. Some users."));
        QVERIFY(wantsLogin(video, age));
        QVERIFY(wantsLogin(video, "ERROR: [youtube] x: Join this channel to get access to members-only content like this video"));
        QVERIFY(wantsLogin("https://www.youtube.com/playlist?list=PL1", "ERROR: [youtube:tab] PL1: YouTube said: The playlist does not exist."));
        QVERIFY(wantsLogin("https://www.youtube.com/playlist?list=WL", ""));
        QVERIFY(wantsLogin("https://www.youtube.com/feed/subscriptions", ""));
        QVERIFY(!wantsLogin(video, gone));
        QVERIFY(!wantsLogin("https://example.org/x", age));
    }

    void loginIsChecked() {
        Studio studio;
        LoginCheck check(studio.tools.ytDlp);
        QSignalSpy changed(&check, &LoginCheck::changed);
        check.start(kLogin);
        QCOMPARE(check.state(), LoginCheck::Checking);
        QTRY_COMPARE(check.state(), LoginCheck::Good);
        QCOMPARE(changed.count(), 2);
        const QByteArray call = read(studio.dir.filePath("bin/calls"));
        QVERIFY(call.contains(" --playlist-items 0 ") && call.contains(" --cookies-from-browser firefox:/profile::none :ytfav\n"));

        studio.touch("login-error", "WARNING: cannot decrypt v11 cookies: no key found\nERROR: [youtube] Login details are needed\n");
        check.start(kLogin);
        QTRY_COMPARE(check.state(), LoginCheck::Bad);
        QCOMPARE(check.problem(), QString("The login from Firefox couldn't be read."));
        studio.touch("login-error", "ERROR: [youtube:tab] LL: Failed to resolve 'www.youtube.com'\n");
        check.start(kLogin);
        QTRY_COMPARE(check.state(), LoginCheck::Bad);
        QVERIFY(check.problem().contains("couldn't be checked: Failed to resolve"));

        // Another choice in the middle of it: only that one counts.
        studio.touch("hang-login");
        const int calls = studio.calls();
        check.start(kLogin);
        QTRY_COMPARE(studio.calls(), calls + 1);
        QVERIFY(QFile::remove(studio.dir.filePath("bin/hang-login")));
        QVERIFY(QFile::remove(studio.dir.filePath("bin/login-error")));
        check.start({"brave", "Brave", "x", "brave:/other"});
        QTRY_COMPARE(check.state(), LoginCheck::Good);
        QVERIFY(read(studio.dir.filePath("bin/calls")).endsWith("brave:/other :ytfav\n"));
        studio.touch("hang-login");
        check.start(kLogin);
        check.start({});
        QCOMPARE(check.state(), LoginCheck::None);
        QTest::qWait(300);
        QCOMPARE(check.state(), LoginCheck::None);
    }

    void stoppingLetsYtDlpClearUp() {
        // It does so at Ctrl+C alone, and has a copy of the cookies to remove.
        QTemporaryDir dir;
        Command command;
        bool ended = false;
        command.start("bash", {"-c", "trap 'rm \"$0\"; exit 1' INT; touch \"$0\"; echo; sleep 30 & wait", dir.filePath("copy")},
                      [&](bool, const QByteArray &, const QString &) { ended = true; });
        QTRY_VERIFY(QFile::exists(dir.filePath("copy")));
        command.stop();
        QTRY_VERIFY_WITH_TIMEOUT(ended, 2000);
        QVERIFY(!QFile::exists(dir.filePath("copy")));
    }

    void linksTellWhatTheyLeadTo() {
        QCOMPARE(youTubeId("https://www.youtube.com/watch?v=S9K0c4mFcq8&t=3"), QString("S9K0c4mFcq8"));
        QCOMPARE(youTubeId("https://youtu.be/-7rurBIgjgw?si=x"), QString("-7rurBIgjgw"));
        QCOMPARE(youTubeId("https://m.youtube.com/shorts/S9K0c4mFcq8"), QString("S9K0c4mFcq8"));
        // Eleven letters, but the name of a channel.
        QCOMPARE(youTubeId("https://www.youtube.com/blenderguru"), QString());
        QCOMPARE(youTubeId("https://example.org/watch?v=S9K0c4mFcq8"), QString());

        QVERIFY(isInPlaylist("https://www.youtube.com/watch?v=S9K0c4mFcq8&list=PLav47"));
        QVERIFY(isInPlaylist("https://youtu.be/S9K0c4mFcq8?list=PLav47"));
        QVERIFY(isInPlaylist("https://www.youtube.com/watch?v=S9K0c4mFcq8&list=WL"));
        QVERIFY(!isInPlaylist("https://www.youtube.com/watch?v=S9K0c4mFcq8"));
        QVERIFY(!isInPlaylist("https://www.youtube.com/playlist?list=PLav47")); // nothing but one
        QVERIFY(!isInPlaylist("https://www.youtube.com/watch?v=S9K0c4mFcq8&list=RDS9K0c4mFcq8"));
        QVERIFY(!isInPlaylist("nonsense"));
    }

    void collectionReadsAChannel() {
        Collection channel;
        QVERIFY(channel.add(listed("a", "Erstes  Video", onTab("videos"))));
        QVERIFY(!channel.add(listed("a", "Erstes Video", onTab("videos"))));
        QJsonObject live = onTab("streams"), soon = live, members = live, shorts = onTab("shorts");
        live["live_status"] = "is_live";
        soon["live_status"] = "is_upcoming";
        members["availability"] = "subscriber_only";
        shorts["duration"] = QJsonValue();
        QVERIFY(channel.add(listed("b", "Live", live)));
        QVERIFY(channel.add(listed("c", "Bald", soon)));
        QVERIFY(channel.add(listed("d", "Mitglieder", members)));
        QVERIFY(channel.add(listed("e", "Kurz", shorts)));
        QVERIFY(!channel.add("not json"));
        QJsonObject own = onTab("videos");
        own["availability"] = "private";
        QVERIFY(channel.add(listed("f", "Nur für mich", own)));
        QVERIFY(channel.add(listed("g", "[Private video]", own)));
        // The channel, not its first tab.
        QCOMPARE(channel.id, QString("@kanal"));
        QCOMPARE(channel.title, QString("Der Kanal"));
        QCOMPARE(channel.url, QString("https://www.youtube.com/@kanal"));
        QCOMPARE(channel.sections, (QStringList{"videos", "streams", "shorts"}));
        QCOMPARE(channel.videos.size(), 7);
        QCOMPARE(channel.videos[0].title, QString("Erstes Video"));
        QCOMPARE(channel.videos[0].durationMs, 60000);
        QCOMPARE(channel.videos[1].obstacle, ListedVideo::Live);
        QCOMPARE(channel.videos[2].obstacle, ListedVideo::Upcoming);
        QCOMPARE(channel.videos[3].obstacle, ListedVideo::Members);
        QCOMPARE(channel.videos[5].obstacle, ListedVideo::Private);
        QCOMPARE(channel.videos[6].obstacle, ListedVideo::Gone);
        QString anyone, withLogin;
        for (const ListedVideo &video : std::as_const(channel.videos)) {
            anyone += video.canGet(false) ? video.id : "";
            withLogin += video.canGet(true) ? video.id : "";
        }
        QCOMPARE(anyone, QString("ae"));
        QCOMPARE(withLogin, QString("adef"));
        QCOMPARE(channel.videos[4].section, 2);
        QCOMPARE(channel.videos[4].durationMs, 0);

        const Collection playlist = course({"x", "y"});
        QCOMPARE(playlist.id, QString("PL1"));
        QCOMPARE(playlist.title, QString("Kurs: Teil/1"));
        QCOMPARE(playlist.sections.size(), 1);
        Collection single; // a link to one video lists that
        QVERIFY(single.add("{\"_type\": \"video\", \"id\": \"x\", \"title\": \"X\", \"webpage_url\": \"https://e.org/x\"}"));
        // A file of this machine is none of a page's videos.
        QVERIFY(!single.add("{\"_type\": \"url\", \"id\": \"y\", \"title\": \"Y\", \"url\": \"/etc/hosts\"}"));
        QVERIFY(!single.add("{\"_type\": \"url\", \"id\": \"z\", \"title\": \"Z\", \"url\": \"file:///etc/hosts\"}"));
        QVERIFY(single.id.isEmpty() && single.videos.size() == 1);

        // A link that ended in a slash has it in all of these.
        Collection slashed;
        for (const char *tab : {"videos", "shorts"}) {
            QJsonObject on = onTab(tab);
            on["playlist_webpage_url"] = on["playlist_webpage_url"].toString() + "/";
            QVERIFY(slashed.add(listed(tab, tab, on)));
        }
        QCOMPARE(slashed.sections, (QStringList{"videos", "shorts"}));
        QCOMPARE(slashed.videos[1].section, 1);
        QCOMPARE(slashed.url, QString("https://www.youtube.com/@kanal"));
    }

    void channelsAreReadWhole() {
        const QString base = "https://www.youtube.com/@kanal";
        for (const char *all : {"", "/", "/featured", "/featured/", "?app=desktop"})
            QCOMPARE(channelTabs(base + all), QStringList{base});
        QCOMPARE(channelTabs(base + "/videos"), (QStringList{base + "/videos", base + "/streams", base + "/shorts"}));
        QCOMPARE(channelTabs(base + "/shorts/?view=0"), (QStringList{base + "/shorts", base + "/videos", base + "/streams"}));
        for (const char *channel : {"https://m.youtube.com/channel/UC1", "https://youtube.com/c/Kanal", "https://www.youtube.com/user/kanal"})
            QCOMPARE(channelTabs(QString(channel) + "/streams").value(1), QString(channel) + "/videos");
        QCOMPARE(channelTabs("https://www.youtube.com/@k%C3%A4se/videos").value(2), QString("https://www.youtube.com/@k%C3%A4se/shorts"));
        for (const char *other : {"https://www.youtube.com/watch?v=dQw4w9WgXcQ", "https://www.youtube.com/playlist?list=PL1", "https://e.org/@kanal/videos",
                                  "https://www.youtube.com/@kanal/playlists", "https://www.youtube.com/shorts/dQw4w9WgXcQ", "/home/me/@kanal/videos"})
            QVERIFY2(channelTabs(other).isEmpty(), other);

        // The tab in the link comes first and is what is ticked, even when the
        // channel has none of it.
        Studio studio;
        studio.touch("list.jsonl", listed("a", "Kurz", onTab("shorts")) + listed("b", "Lang", onTab("videos")));
        CollectionReader reader(studio.tools.ytDlp);
        const auto reads = [&](const QString &link) {
            QSignalSpy ended(&reader, &CollectionReader::ended);
            reader.startWhole(link);
            return ended.wait(5000) && reader.failure().isEmpty();
        };
        QVERIFY(reads(base + "/shorts/"));
        const QString calls = studio.dir.filePath("bin/calls");
        QVERIFY(read(calls).endsWith(QString("-- %1/shorts %1/videos %1/streams\n").arg(base).toUtf8()));
        QCOMPARE(reader.collection().sections, (QStringList{"shorts", "videos"}));
        VideoList list;
        list.grow(reader.collection());
        QCOMPARE(list.tickedPlaces(), QList<int>{0});
        QVERIFY(reads(base + "/streams"));
        QCOMPARE(reader.collection().sections, (QStringList{"streams", "shorts", "videos"}));
        list.clear();
        list.grow(reader.collection());
        QVERIFY(list.tickedPlaces().isEmpty());
        QCOMPARE(list.sections()[0].toMap()["count"].toInt(), 0);
        QVERIFY(reads(base + "/"));
        QVERIFY(read(calls).endsWith("-- https://www.youtube.com/@kanal\n"));
    }

    void channelsAreBroughtUpToDate() {
        const auto channel = [](const QStringList &videos, const QStringList &shorts = {}) {
            Collection collection;
            for (const QString &id : videos)
                collection.add(listed(id, "Video " + id, onTab("videos")));
            for (const QString &id : shorts)
                collection.add(listed(id, "Short " + id, onTab("shorts")));
            return collection;
        };
        const auto ids = [](const Collection &collection) {
            QStringList ids;
            for (const ListedVideo &video : collection.videos)
                ids << QString::number(video.section) + video.id;
            return ids.join(' ');
        };
        Collection now;
        const Collection known = channel({"a", "b", "c", "d", "e", "f"}, {"s", "t"});
        // New ones come first, and the rest stays as it was.
        QVERIFY(bringUpToDate(known, channel({"n", "a", "b"}, {"s", "t"}), 3, &now));
        QCOMPARE(ids(now), QString("0n 0a 0b 0c 0d 0e 0f 1s 1t"));
        QCOMPARE(now.id, known.id);
        QCOMPARE(now.sections, known.sections);
        // Nothing new.
        QVERIFY(bringUpToDate(known, channel({"a", "b", "c"}, {"s", "t"}), 3, &now));
        QCOMPARE(ids(now), ids(known));
        // Deleted ones go, but none that are only further down than was looked.
        QVERIFY(bringUpToDate(known, channel({"n", "b", "d"}, {"t"}), 3, &now));
        QCOMPARE(ids(now), QString("0n 0b 0d 0e 0f 1t"));
        // One from far down that is at the top now pushes nothing out.
        QVERIFY(bringUpToDate(known, channel({"f", "a", "b"}, {"s", "t"}), 3, &now));
        QCOMPARE(ids(now), QString("0f 0a 0b 0c 0d 0e 1s 1t"));
        QVERIFY(bringUpToDate(known, channel({"n", "f", "a"}, {"s", "t"}), 3, &now));
        QCOMPARE(ids(now), QString("0n 0f 0a 0b 0c 0d 0e 1s 1t"));
        QVERIFY(bringUpToDate(known, channel({"a", "f"}, {"s", "t"}), 2, &now));
        QCOMPARE(ids(now), QString("0a 0f 0b 0c 0d 0e 1s 1t"));
        QVERIFY(bringUpToDate(known, channel({"n", "o", "p", "f", "a", "b"}, {"s", "t"}), 6, &now));
        QCOMPARE(ids(now), QString("0n 0o 0p 0f 0a 0b 0c 0d 0e 1s 1t"));
        // With nothing known among them there may be more.
        QVERIFY(!bringUpToDate(known, channel({"n", "o", "p"}, {"s", "t"}), 3, &now));
        QVERIFY(!bringUpToDate(known, channel({"a", "b", "c"}, {"u", "v", "w"}), 3, &now));
        QVERIFY(!bringUpToDate(channel({"a", "b", "c"}), channel({"a", "b", "c"}, {"u", "v", "w"}), 3, &now));
        // The first of a kind it had none of.
        QVERIFY(bringUpToDate(channel({"a", "b", "c", "d"}), channel({"a", "b", "c"}, {"s"}), 3, &now));
        QCOMPARE(ids(now), QString("0a 0b 0c 0d 1s"));
        // The tab that was asked for comes first, and each video is in one.
        QVERIFY(bringUpToDate(known, channel({}, {"s", "a"}), 3, &now));
        QCOMPARE(now.sections, (QStringList{"shorts", "videos"}));
        QCOMPARE(ids(now), QString("0s"));
        // A stream is over by the time it is far down, and at the top it is as it is said.
        QJsonObject live = onTab("streams");
        live["live_status"] = "is_live";
        Collection streams, later;
        for (const char *id : {"1", "2", "3", "4"})
            streams.add(listed(id, "Live", live));
        for (const char *id : {"5", "1"})
            later.add(listed(id, "Live", live));
        QVERIFY(bringUpToDate(streams, later, 2, &now));
        QCOMPARE(now.videos.size(), 5);
        QCOMPARE(now.videos[1].obstacle, ListedVideo::Live);
        QCOMPARE(now.videos[2].obstacle, ListedVideo::None);
    }

    void knownListsAreKept() {
        QTemporaryDir dir;
        const KnownLists lists(dir.filePath("lists"));
        const QString link = "https://www.youtube.com/@Kanal";
        const Collection channel = [] {
            Collection collection;
            collection.add(listed("a", "Eins \"zwei\"", onTab("videos")));
            return collection;
        }();
        Collection found;
        QDateTime whole;
        const QDateTime now = QDateTime::currentDateTime();
        QVERIFY(!lists.read(link, &found, &whole));
        lists.write(link, channel, now);
        for (const char *same : {"https://www.youtube.com/@kanal/shorts/", "https://m.youtube.com/@KANAL"})
            QVERIFY2(lists.read(same, &found, &whole), same);
        QCOMPARE(found.videos.size(), 1);
        QCOMPARE(found.videos[0].title, channel.videos[0].title);
        QVERIFY(found.id == channel.id && found.url == channel.url && found.sections == channel.sections);
        QVERIFY(qAbs(whole.secsTo(now)) < 2);
        QCOMPARE(QFileInfo(dir.filePath("lists")).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
        for (const char *other : {"https://www.youtube.com/@kanal2", "https://www.youtube.com/channel/@kanal", "https://www.youtube.com/watch?v=dQw4w9WgXcQ"})
            QVERIFY2(!lists.read(other, &found, &whole), other);
        // Only channels are.
        lists.write("https://www.youtube.com/playlist?list=PL1", channel, now);
        QCOMPARE(QDir(dir.filePath("lists")).entryList(QDir::Files).size(), 1);
        // After a week, or with a clock that was wrong, all is read again.
        for (const int days : {-8, 2}) {
            lists.write(link, channel, now.addDays(days));
            QVERIFY(!lists.read(link, &found, &whole));
        }
        lists.write(link, channel, now.addDays(-6));
        QVERIFY(lists.read(link, &found, &whole));
        const QString path = dir.filePath("lists/") + QDir(dir.filePath("lists")).entryList(QDir::Files).first();
        const QByteArray good = read(path);
        for (const QByteArray &bad : {QByteArray(), good.left(good.size() / 2), QByteArray(good).replace("\"version\":1", "\"version\":7")}) {
            QVERIFY(write(path, bad));
            QVERIFY(!lists.read(link, &found, &whole));
        }
    }

    void readerAsksOnlyForWhatIsNew() {
        Studio studio;
        const KnownLists lists(studio.dir.filePath("lists"));
        const QString link = "https://www.youtube.com/@kanal", calls = studio.dir.filePath("bin/calls");
        const auto channel = [&](int first, int last) {
            QByteArray lines;
            for (int i = last; i >= first; --i)
                lines += listed("v" + QString::number(i), "Video", onTab("videos"));
            studio.touch("list.jsonl", lines + listed("s", "Kurz", onTab("shorts")));
        };
        CollectionReader reader(studio.tools.ytDlp);
        int grown = 0;
        connect(&reader, &CollectionReader::grew, this, [&] { ++grown; });
        const auto reads = [&](bool anew = false) {
            grown = 0;
            QSignalSpy ended(&reader, &CollectionReader::ended);
            reader.startWhole(link, {}, &lists, anew);
            return ended.wait(5000) ? int(reader.collection().videos.size()) : -1;
        };
        const auto partly = [&] { return read(calls).trimmed().split('\n').last().contains("--playlist-items 1:30 "); };
        channel(1, 100);
        QCOMPARE(reads(), 101);
        QVERIFY(!partly() && grown == 101 && studio.calls() == 1);
        channel(1, 103);
        QCOMPARE(reads(), 104);
        QVERIFY(partly() && grown == 1 && studio.calls() == 2);
        QCOMPARE(reader.collection().videos[0].id, QString("v103"));
        QCOMPARE(reader.collection().videos[102].id, QString("v1"));
        QCOMPARE(reader.collection().sections, (QStringList{"videos", "shorts"}));
        // Too many new ones to tell where the known ones begin.
        channel(1, 140);
        QCOMPARE(reads(), 141);
        QVERIFY(!partly() && studio.calls() == 4);
        QCOMPARE(reads(), 141);
        QVERIFY(partly());
        // What went missing far down is noticed only when all is read.
        channel(5, 140);
        QCOMPARE(reads(), 141);
        QCOMPARE(reads(true), 137);
        QVERIFY(!partly());
        QCOMPARE(reads(), 137);

        // A list with something missing isn't kept, but one is that lacks a tab.
        QVERIFY(QDir(studio.dir.filePath("lists")).removeRecursively());
        studio.touch("list-error", "ERROR: [youtube:tab] @kanal: Something broke\n");
        QCOMPARE(reads(), 137);
        QVERIFY(reader.failure().isEmpty());
        QCOMPARE(reads(), 137);
        QVERIFY(!partly());
        studio.touch("list-error", "ERROR: [youtube:tab] @kanal: This channel does not have a streams tab\n");
        QCOMPARE(reads(), 137);
        QCOMPARE(reads(), 137);
        QVERIFY(partly());
        // When the look at the newest fails, it isn't taken for all of it.
        QVERIFY(QFile::rename(studio.dir.filePath("bin/list.jsonl"), studio.dir.filePath("bin/away")));
        QCOMPARE(reads(), 0);
        QCOMPARE(reader.failure(), QString("No such list"));
        QVERIFY(partly());
        QVERIFY(QFile::rename(studio.dir.filePath("bin/away"), studio.dir.filePath("bin/list.jsonl")));
        // Whoever can't wait even for that gets it as it was.
        channel(1, 150);
        studio.touch("hang-list");
        QSignalSpy ended(&reader, &CollectionReader::ended);
        reader.startWhole(link, {}, &lists);
        QTRY_VERIFY(partly());
        reader.stop();
        QVERIFY(ended.wait(5000));
        QCOMPARE(reader.collection().videos.size(), 137);
        QVERIFY(reader.failure().isEmpty());
    }

    void readerTellsWhatIsMissing() {
        Studio studio;
        studio.list({"a", "b", "c"});
        CollectionReader reader(studio.tools.ytDlp);
        const auto gap = [&](const QByteArray &errors, int most = 0) {
            studio.touch("list-error", errors);
            QSignalSpy ended(&reader, &CollectionReader::ended);
            reader.start("https://www.youtube.com/playlist?list=PL1", {}, most);
            if (!ended.wait(5000) || !reader.failure().isEmpty())
                return QString("it didn't end, or failed");
            return reader.gap();
        };
        const QByteArray lacksTab = "ERROR: [youtube:tab] @kanal: This channel does not have a streams tab\n";
        const QByteArray again = "WARNING: [youtube:tab] Incomplete data received. Retrying (1/3)...\n"
                                 "WARNING: [youtube:tab] Unable to download API page: timed out. Retrying (2/3)...\n";
        QCOMPARE(gap({}), QString());
        QCOMPARE(gap(lacksTab), QString());
        QCOMPARE(gap(again), QString()); // the next try got it
        // As yt-dlp says it of a page after the first. Other tabs can still do well.
        QCOMPARE(gap("ERROR: UC1 page 21: Unable to download API page: timed out\n" + lacksTab), QString("UC1 page 21: Unable to download API page: timed out"));
        // This one doesn't even make it fail.
        QCOMPARE(gap("WARNING: [youtube:tab] Incomplete data received. Giving up after 3 retries\n"),
                 QString("Incomplete data received. Giving up after 3 retries"));
        QCOMPARE(gap("Traceback (most recent call last):\n  File \"x\", line 1\nKeyError: 'x'\n"), QString("KeyError: 'x'"));
        QVERIFY(!gap(lacksTab + "Traceback (most recent call last):\nKeyError: 'x'\n").isEmpty());
        // Whoever has as many as were asked for lacks nothing.
        QCOMPARE(gap("ERROR: UC1 page 21: Unable to download API page: timed out\n", 3), QString());
        QVERIFY(!gap("ERROR: UC1 page 21: Unable to download API page: timed out\n", 4).isEmpty());
        studio.touch("kill-list");
        for (const QByteArray &errors : {QByteArray(), lacksTab, again})
            QCOMPARE(gap(errors), QString("yt-dlp ended before it was done."));
        // Nor does who stops it.
        studio.touch("hang-list");
        reader.start("https://www.youtube.com/playlist?list=PL1");
        QTRY_COMPARE(reader.collection().videos.size(), 3);
        QSignalSpy ended(&reader, &CollectionReader::ended);
        reader.stop();
        QVERIFY(ended.wait(5000));
        QVERIFY(reader.gap().isEmpty() && reader.failure().isEmpty());
        QVERIFY(QFile::remove(studio.dir.filePath("bin/hang-list")));

        // Without any videos it is what went wrong, not that there are none.
        studio.touch("list.jsonl");
        studio.touch("list-error");
        reader.start("https://e.org");
        QVERIFY(ended.wait(5000));
        QCOMPARE(reader.failure(), QString("yt-dlp ended before it was done."));
        CollectionReader without("/nowhere/yt-dlp");
        QSignalSpy gaveUp(&without, &CollectionReader::ended);
        without.start("https://e.org");
        QTRY_COMPARE(gaveUp.count(), 1);
        QCOMPARE(without.failure(), QString("yt-dlp isn't installed."));
    }

    void incompleteListsAreNotKept() {
        Studio studio;
        const KnownLists lists(studio.dir.filePath("lists"));
        const QString link = "https://www.youtube.com/@kanal";
        const auto channel = [&](int first, int last) {
            QByteArray lines;
            for (int i = last; i >= first; --i)
                lines += listed("v" + QString::number(i), "Video", onTab("videos"));
            studio.touch("list.jsonl", lines);
        };
        CollectionReader reader(studio.tools.ytDlp);
        const auto reads = [&](bool anew = false) {
            QSignalSpy ended(&reader, &CollectionReader::ended);
            reader.startWhole(link, {}, &lists, anew);
            return ended.wait(5000) ? int(reader.collection().videos.size()) : -1;
        };
        const auto kept = [&] {
            Collection found;
            QDateTime whole;
            return lists.read(link, &found, &whole) ? int(found.videos.size()) : 0;
        };
        const QByteArray crash = "Traceback (most recent call last):\nKeyError: 'x'\n";
        // Half of a channel that isn't known yet.
        channel(60, 100);
        for (const bool killed : {true, false}) {
            studio.touch(killed ? "kill-list" : "list-error", crash);
            QCOMPARE(reads(), 41);
            QVERIFY(!reader.gap().isEmpty() && reader.failure().isEmpty());
            QCOMPARE(kept(), 0);
            QVERIFY(QFile::remove(studio.dir.filePath(killed ? "bin/kill-list" : "bin/list-error")));
        }
        channel(1, 100);
        QCOMPARE(reads(), 100);
        QVERIFY(reader.gap().isEmpty());
        QCOMPARE(kept(), 100);
        // Ten of the newest thirty are not all there is of one that is.
        channel(91, 100);
        studio.touch("kill-list");
        QCOMPARE(reads(), 10);
        QVERIFY(!reader.gap().isEmpty());
        QCOMPARE(kept(), 100);
        QCOMPARE(reads(true), 10);
        QCOMPARE(kept(), 100);
        QVERIFY(QFile::remove(studio.dir.filePath("bin/kill-list")));
        channel(1, 101);
        QCOMPARE(reads(), 101);
        QVERIFY(reader.gap().isEmpty());
        // What was given up before is no longer said of the next.
        reader.restore(reader.collection());
        QVERIFY(reader.gap().isEmpty());
    }

    void savedFilesTellWhatIsMissing() {
        QTemporaryDir dir;
        const ListedVideo a{"-a", "Neuer Titel", "https://e.org/a", 0, 0, ListedVideo::None}, b{"b", {}, "https://e.org/b", 0, 0, ListedVideo::None};
        JobOptions options;
        const auto missing = [&](const ListedVideo &video) { return SavedFiles(dir.path()).missing(options, video); };
        QVERIFY(missing(a).transcript && missing(a).wantsAnything());

        // Found by its id, whatever the title was then, and the audio beside it.
        QVERIFY(write(dir.filePath("Alter [HD] Titel [-a].md"), "text"));
        QVERIFY(!missing(a).transcript && missing(a).audio && !missing(a).video);
        QVERIFY(write(dir.filePath("Alter [HD] Titel [-a].opus"), "sound"));
        QVERIFY(!missing(a).wantsAnything());
        QVERIFY(missing(b).wantsAnything());
        // Another format alone needs only that, but all of the job.
        options.formats |= TranscriptFormat::Subtitles;
        QVERIFY(missing(a).transcript && missing(a).formats == TranscriptFormats(TranscriptFormat::Subtitles));
        options.formats = TranscriptFormat::Markdown;
        // A video without sound isn't one with it.
        options.video = true;
        QVERIFY(write(dir.filePath("Alter Titel [-a] (no sound).mkv"), "video"));
        QVERIFY(!missing(a).transcript && missing(a).video && missing(a).audio);
        QVERIFY(write(dir.filePath("Alter Titel [-a] (720p).mkv"), "video"));
        QVERIFY(!missing(a).wantsAnything());
        options.transcript = options.audio = false;
        QVERIFY(!missing(a).wantsAnything());
        QVERIFY(QFile::remove(dir.filePath("Alter Titel [-a] (no sound).mkv")));
        QVERIFY(missing(a).video && !missing(a).audio);
        // The audio isn't missed where it wasn't to stay.
        options = {};
        options.keepAudio = false;
        QVERIFY(QFile::remove(dir.filePath("Alter [HD] Titel [-a].opus")));
        QVERIFY(!missing(a).wantsAnything());

        // A site that lists other ids is told by the address in the transcript.
        QVERIFY(write(dir.filePath("B [4711].md"), "---\ntitle: \"B\"\nurl: \"https://e.org/b\"\n---\n"));
        QVERIFY(!missing(b).wantsAnything());
        QVERIFY(write(dir.filePath("B [4711] (2).md"), "again"));
        QCOMPARE(SavedFiles(dir.path()).transcripts(b), QStringList{dir.filePath("B [4711] (2).md")});

        // How many speak is in the newest transcript.
        const QByteArray two = "speakers:\n  - \"A\"\n  - \"B\"\n---\n\n- one\n- two\n- three\n";
        QCOMPARE(SavedFiles(dir.path()).speakers(b), 0);
        QVERIFY(write(dir.filePath("B [4711] (3).md"), "---\ntitle: \"B\"\n" + two));
        QCOMPARE(SavedFiles(dir.path()).speakers(b), 2);
        QVERIFY(write(dir.filePath("B [4711] (10).md"), "---\ntitle: \"B\"\n---\n\nspeakers:\n  - no\n"));
        QCOMPARE(SavedFiles(dir.path()).speakers(b), 0);

        // A list that was renamed keeps its folder.
        Collection list = course({"x"});
        QCOMPARE(SavedFiles::folderFor(dir.path(), list), dir.filePath("Kurs - Teil - 1 [PL1]"));
        QVERIFY(QDir(dir.path()).mkdir("Alter Name [PL1]"));
        QCOMPARE(SavedFiles::folderFor(dir.path(), list), dir.filePath("Alter Name [PL1]"));
        list.id.clear();
        QCOMPARE(SavedFiles::folderFor(dir.path(), list), dir.path());
    }

    void historyRemembersWhatWasMade() {
        Studio studio;
        const QString path = studio.dir.filePath("state/history.jsonl");
        History here(path), there(path);
        const auto listedAs = [](const QString &id, const QString &url) { return ListedVideo{id, {}, url, 0, 0, ListedVideo::None}; };
        const ListedVideo video = listedAs("abc123", "https://www.youtube.com/watch?v=abc123");
        QVERIFY(!here.find(video));

        JobOptions options = studio.options();
        options.keepAudio = false;
        const auto job = studio.finish(options);
        QCOMPARE(job->stage(), Job::Done);
        here.add(*job);
        // Another window learns of it, and it is for nobody else to read.
        QVERIFY(!there.find(video));
        there.refresh();
        const History::Entry *entry = there.find(video);
        QVERIFY(entry && !entry->nobodySpeaks);
        QCOMPARE(entry->kinds, Kinds(Kind::Markdown));
        QCOMPARE(entry->files.value(Kind::Markdown), studio.saved(".md"));
        QVERIFY(qAbs(entry->when.secsTo(QDateTime::currentDateTime())) < 60);
        QCOMPARE(QFileInfo(path).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
        QVERIFY(entry->covers(options, video));
        options.formats |= TranscriptFormat::Subtitles;
        QVERIFY(!entry->covers(options, video));

        // It adds up over time, and stays known when the files are gone.
        options.formats = TranscriptFormat::Subtitles;
        options.keepAudio = true;
        here.add(*studio.finish(options), "https://e.org/listed");
        QCOMPARE(here.find(video)->kinds, Kinds(Kind::Markdown | Kind::Subtitles | Kind::Sound));
        QCOMPARE(here.find(listedAs("7", "https://e.org/listed")), here.find(video));
        QCOMPARE(here.find(video)->present().size(), 3);
        QVERIFY(QFile::remove(studio.saved(".md")));
        QCOMPARE(here.find(video)->present().firstKey(), Kind::Subtitles);
        QVERIFY(here.find(video)->kinds.testFlag(Kind::Markdown));

        // One id for all the addresses of a video on YouTube, but not beyond it.
        QVERIFY(write(path, "{\"id\":\"dQw4w9WgXcQ\",\"url\":\"https://www.youtube.com/watch?v=dQw4w9WgXcQ\",\"files\":{\"md\":\"/x.md\"}}\n"));
        History other(path);
        other.refresh();
        for (const char *link : {"https://youtu.be/dQw4w9WgXcQ?t=5", "https://www.youtube.com/shorts/dQw4w9WgXcQ"})
            QVERIFY2(other.find({}, link), link);
        QVERIFY(!other.find("dQw4w9WgXcQ", "https://e.org/dQw4w9WgXcQ"));
        QVERIFY(!other.find({}, {}));

        // A line that was cut off or makes no sense spoils no other.
        QVERIFY(write(path, read(path) + "nonsense\n[1]\n{\"id\":\"cut"));
        other.refresh();
        other.add(*job);
        QVERIFY(other.find(video) && other.find({}, "https://youtu.be/dQw4w9WgXcQ"));
        History fresh(path);
        fresh.refresh();
        QVERIFY(fresh.find(video) && fresh.find({}, "https://youtu.be/dQw4w9WgXcQ"));
        // Whoever deletes it has it all forgotten.
        QVERIFY(QFile::remove(path));
        fresh.refresh();
        QVERIFY(!fresh.find(video));

        // Where nobody speaks there is nothing to make again.
        studio.transcriber.answer.transcript.segments.clear();
        fresh.add(*studio.finish(options));
        QVERIFY(fresh.find(video)->nobodySpeaks);
        QCOMPARE(fresh.find(video)->kinds, Kinds(Kind::Sound));
        QVERIFY(fresh.find(video)->covers(options, video));
        // One that failed leaves nothing.
        studio.touch("error", "ERROR: no\n");
        QVERIFY(QFile::remove(path));
        fresh.add(*studio.finish(options));
        QVERIFY(!QFile::exists(path));
    }

    void historyLearnsWhatIsThere() {
        QTemporaryDir dir;
        const QString path = dir.filePath("history.jsonl"), out = dir.filePath("out");
        QVERIFY(QDir().mkpath(out + "/sorted/Kanal [@k]/deeper"));
        const QByteArray top = "---\ntitle: \"Eins\"\nurl: \"https://e.org/1\"\n---\n";
        QVERIFY(write(out + "/Eins [1].md", top) && write(out + "/Eins [1] (2).md", top) && write(out + "/Eins [1].opus", "x"));
        QVERIFY(write(out + "/sorted/Kanal [@k]/Zwei [dQw4w9WgXcQ].srt", "x") && write(out + "/sorted/Kanal [@k]/index.md", "x"));
        QVERIFY(write(out + "/sorted/Kanal [@k]/deeper/Drei [aaaaaaaaaaa].md", "x") && write(out + "/Notes [x].pdf", "x"));
        History history(path);
        history.learnFrom(out);
        const History::Entry *one = history.find("1", "https://e.org/1");
        QVERIFY(one);
        QCOMPARE(one->kinds, Kinds(Kind::Markdown | Kind::Sound));
        QCOMPARE(one->files.value(Kind::Markdown), out + "/Eins [1] (2).md");
        QVERIFY(history.find({}, "https://youtu.be/dQw4w9WgXcQ"));
        QVERIFY(!history.find({}, "https://youtu.be/aaaaaaaaaaa"));
        QCOMPARE(lines(path), 3);
        // Once is enough, and what is known isn't written down again.
        QVERIFY(write(out + "/Vier [bbbbbbbbbbb].md", "x"));
        history.learnFrom(out);
        QCOMPARE(lines(path), 3);
        history.learn(SavedFiles(out));
        QCOMPARE(lines(path), 4);
        QVERIFY(history.find({}, "https://youtu.be/bbbbbbbbbbb"));
        History(path).learn(SavedFiles(out));
        QCOMPARE(lines(path), 4);
        history.learnFrom(dir.filePath("nowhere"));
        QCOMPARE(lines(path), 4);
    }

    void indexListsTheTranscripts() {
        QTemporaryDir dir;
        const auto transcript = [&](const QString &id, const QByteArray &title) {
            write(dir.filePath("T [" + id + "].md"),
                  "---\ntitle: \"" + title + "\"\nurl: \"https://e.org\"\npublished: 2026-12-01\nduration: \"00:01:00\"\n---\nText\n");
        };
        transcript("b", "Zwei [neu]");
        transcript("a", "Eins");
        transcript("old2", "Alt 2");
        transcript("old1", "Alt 1");
        write(dir.filePath("Nur Text [c].txt"), "Text");
        write(dir.filePath("Nur Ton [d].opus"), "sound");
        const QString previous = "- [x](<T [old2].md>)\n- [x](<T [old1].md>)\n";
        const QString index = SavedFiles(dir.path()).index(course({"a", "b", "c", "d"}), previous);
        QVERIFY2(index.startsWith("---\ntitle: \"Kurs: Teil/1\"\nchannel: \"Der Kanal\"\nurl: \"https://www.youtube.com/playlist?list=PL1\"\n"
                                  "transcripts: 5\n---\n"), qPrintable(index));
        QVERIFY2(index.endsWith("- [Eins](<T [a].md>) (2026-12-01, 00:01:00)\n"
                                "- [Zwei \\[neu\\]](<T [b].md>) (2026-12-01, 00:01:00)\n"
                                "- [Video c](<Nur Text [c].txt>) (00:01:00)\n"
                                "- [Alt 2](<T [old2].md>) (2026-12-01, 00:01:00)\n"
                                "- [Alt 1](<T [old1].md>) (2026-12-01, 00:01:00)\n"), qPrintable(index));
    }

    void whatTheListLacksKeepsItsPlace() {
        QTemporaryDir dir;
        // Someone may have renamed them, even to what a link begins and ends
        // with. The fourth begins with all of the third.
        const QStringList files{"Größe [1].md", "東京 [HD] [2].md", "a (<b>) [3].md", "a (<b>) [3].md>) c [4].md",
                                "T [5].md",     "T [6].txt",         "T [7] (2).md",   QString(200, 'x') + " [8].md"};
        for (const QString &file : files)
            QVERIFY(write(dir.filePath(file), "Text\n"));
        const auto link = [&](int number) { return "- [x \\[1\\]](<" + files[number - 1] + ">) (2026-12-01)\n"; };
        const auto links = [&](const QList<int> &numbers) {
            QString all;
            for (const int number : numbers)
                all += link(number);
            return all;
        };
        const auto order = [](const QString &text) {
            static const QRegularExpression id("\\[(\\d)\\](?: \\(2\\))?\\.\\w+>\\)(?: \\(|\\n)");
            QList<int> numbers;
            for (auto it = id.globalMatch(text); it.hasNext();)
                numbers << it.next().captured(1).toInt();
            return numbers;
        };
        const SavedFiles saved(dir.path());
        const auto after = [&](const QString &previous) { return order(saved.index(course({}), previous)); };
        const QList<int> mixed{7, 3, 4, 2, 8, 1, 6, 5}, byName{1, 5, 6, 7, 3, 4, 8, 2};
        QCOMPARE(after(links(mixed)), mixed);
        QCOMPARE(after({}), byName);
        // The first place counts, and a link that was cut off is none.
        QCOMPARE(after(links(mixed) + links(byName)), mixed);
        QCOMPARE(after(links({8, 6}) + link(2).left(20) + '\n' + link(1)), (QList<int>{8, 6, 1, 5, 7, 3, 4, 2}));
        QCOMPARE(after(QString("(<").repeated(500) + links(mixed) + QString(">)").repeated(500)), mixed);
        // What the list has comes first, wherever it was.
        QCOMPARE(order(saved.index(course({"5", "2"}), links(mixed))), (QList<int>{5, 2, 7, 3, 4, 8, 1, 6}));

        // One file for all goes by the same list.
        const auto joined = [&](const QString &index) {
            for (int i = 0; i < files.size(); ++i)
                write(dir.filePath(files[i]), QByteArray::number(i + 1) + "\n");
            write(dir.filePath("index.md"), index.toUtf8());
            QStringList paths;
            QList<int> numbers;
            if (Compilation(dir.path()).write(0, &paths).isEmpty())
                for (const QByteArray &line : read(paths.value(0)).split('\n'))
                    if (line.size() == 1 && line != "-")
                        numbers << line.toInt();
            return numbers;
        };
        QCOMPARE(joined(links(mixed)), mixed);
        QCOMPARE(joined(links(mixed) + links(byName)), mixed);
        QCOMPARE(joined(links({8, 6}) + "[[2] [1 ]\n" + link(3)).mid(0, 4), (QList<int>{8, 6, 2, 3}));
    }

    void namesAndTopsAreRead() {
        SavedName saved;
        QVERIFY(readSavedName("Alter [HD] Titel [-a].md", &saved));
        QCOMPARE(saved.id, QString("-a"));
        QVERIFY(saved.ending == "md" && saved.copy == 1 && !saved.silent);
        QVERIFY(readSavedName("T [x] (720p) (no sound) (3).MKV", &saved));
        QVERIFY(saved.id == "x" && saved.ending == "mkv" && saved.copy == 3 && saved.silent);
        for (const char *other : {"index.md", "Kurs - complete.md", "Kurs - complete, part 1 of 2.md", "notes [x] later.md", "[x]"})
            QVERIFY2(!readSavedName(other, &saved), other);

        const QString top = "---\ntitle: \"Say \\\"hi\\\": a talk\"\npublished: 2026-12-01\nspeakers:\n  - \"A\"\n  - \"B\"\n---\n";
        const FrontMatter front = readFrontMatter(top + "\n- no speaker\n");
        QCOMPARE(front.values["title"], QString("Say \"hi\": a talk"));
        QCOMPARE(front.values["published"], QString("2026-12-01"));
        QCOMPARE(front.speakers, 2);
        QCOMPARE(front.end, top.size());
        QVERIFY(readFrontMatter("Just text\n---\n").values.isEmpty());
        QVERIFY(readFrontMatter("---\ntitle: \"cut off").values.isEmpty());
    }

    void wordsAreFoundFromTheirBeginning() {
        const auto isIn = [](const QString &terms, const QString &text) { return SearchTerms(terms).isIn(text); };
        QVERIFY(SearchTerms(" \"\" ").isEmpty() && !isIn("", "anything"));
        QVERIFY(isIn("transcri", "Eine Transcription."));
        QVERIFY(!isIn("ads", "More leads!") && isIn("ads", "leads, Ads"));
        QVERIFY(isIn("rate churn", "The churn RATE") && !isIn("rate churn", "The rate"));
        // A phrase stays together, also while its last quote is still to be typed.
        QVERIFY(isIn("\"churn rate\"", "a churn rate") && !isIn("\"churn rate", "the rate of churn"));
        QVERIFY(isIn("„churn rate“ low", "low churn rate"));
        QVERIFY(isIn("don't", "I don’t") && isIn("100%", "bis 100% da"));
        QVERIFY(isIn("öl", "Mehr Öl") && !isIn("öl", "Möller"));
        // Not every language has spaces between its words.
        QVERIFY(isIn("東京", "私は東京に住んでいます"));

        const SearchTerms terms("in inner");
        QCOMPARE(terms.places("In the inner"), (QList<QPair<qsizetype, qsizetype>>{{0, 2}, {7, 12}}));
        const QString text = QString("word ").repeated(100) + "needle " + QString("word ").repeated(100);
        const QString part = SearchTerms("needle").excerpt(text, 200);
        QVERIFY2(part.startsWith("…word ") && part.endsWith("word…") && part.contains(" needle ") && part.size() <= 202, qPrintable(part));
        QCOMPARE(SearchTerms("needle").excerpt("A needle.", 200), QString("A needle."));
    }

    // isIn() rules most texts out in a quicker way than it finds words, and what
    // that misses, nobody would notice. places() goes without.
    void nothingIsRuledOutByMistake() {
        // Every character is found by all that differ from it in case only:
        // s by the long ſ, k by the sign for Kelvin.
        QHash<char32_t, QStringList> alike;
        for (char32_t c = 1; c <= 0x10ffff; ++c)
            if (!QChar::isSurrogate(c))
                alike[QChar::toCaseFolded(c)] << QString::fromUcs4(&c, 1);
        int compared = 0;
        for (const QStringList &each : std::as_const(alike)) {
            for (const QString &one : each.size() > 1 ? each : QStringList()) {
                const SearchTerms term('"' + one + '"');
                for (const QString &other : each) {
                    QVERIFY2(!term.places(other).isEmpty() && term.isIn(other), qPrintable(one + " in " + other));
                    ++compared;
                }
            }
        }
        QVERIFY(compared > 5000);

        const QStringList pieces{"Straße", "STRASSE", "straẞe", "ſimple", "Simple", "\u212aelvin", "kelvin", "TAS\u212a", "taſk", "don’t", "DON'T", "’", "'",
                                 "ΣΊΣΥΦΟΣ", "σίσυφος", "σίσυφοσ", "İstanbul", "ıstanbul", "istanbul", "Москва", "МОСКВА", "Ångström", "\u212bngström",
                                 "u\u0308ber", "Über", "中文学习", "学习", "カタカナ", "ภาษาไทย", "𐐀𐐁", "𐐨𐐩", "😀", "👍🏽", "\ufffd", QString(QChar(0xd801)),
                                 QString(QChar(0xdc00)), "ǅ", "ǆ", "ﬁne", "fine", "µm", "μm", "Ω", "\u2126", "churn", "Churn", "rate", "100%", "C++", QString(QChar(QChar::ByteOrderMark)), "\r"};
        const QStringList between{" ", " ", " ", "", "\n", "\u00a0", "-"};
        QRandomGenerator random(1);
        const auto any = [&](const QStringList &list) { return list[random.bounded(list.size())]; };
        int found = 0;
        for (int i = 0; i < 5000; ++i) {
            QString text, word = any(pieces);
            for (int j = random.bounded(12); j >= 0; --j)
                text += any(pieces) + any(between);
            if (random.bounded(2))
                word += any(between) + any(pieces);
            const SearchTerms term('"' + word.left(1 + random.bounded(int(word.size()))) + '"');
            QVERIFY2(term.isIn(text) == !term.places(text).isEmpty(), qPrintable(word + " in " + text));
            found += term.isIn(text);
        }
        QVERIFY2(found > 500 && found < 4500, qPrintable(QString::number(found)));
    }

    void passagesTellWhoAndWhen() {
        const auto told = [](const QString &body) {
            QStringList all;
            SavedTranscript transcript;
            transcript.body = body;
            for (const Passage &each : passagesIn(transcript))
                all << QString("%1|%2|%3").arg(each.speaker).arg(each.timeMs).arg(each.text);
            return all;
        };
        QCOMPARE(told("\n## Start\n\n**Ada** [00:00:05]\nEins.\nZwei.\n\n[01:00:00] Drei.\n\n**Bo**\nVier.\n\n## End\n\n[00:00:21] Fünf.\n"),
                 (QStringList{"Ada|5000|Eins. Zwei.", "Ada|3600000|Drei.", "Bo|-1|Vier.", "|21000|Fünf."}));
        QCOMPARE(told("Ohne alles.\n\n**Fett** mitten drin."), (QStringList{"|-1|Ohne alles.", "|-1|**Fett** mitten drin."}));

        const QString watch = "https://www.youtube.com/watch?v=S9K0c4mFcq8";
        QCOMPARE(linkAt(watch, 754900), watch + "&t=754s");
        QCOMPARE(linkAt("https://youtu.be/S9K0c4mFcq8", 754900), QString("https://youtu.be/S9K0c4mFcq8?t=754s"));
        QCOMPARE(linkAt(watch, -1), watch);
        QCOMPARE(linkAt(watch, 0), watch);
        QCOMPARE(linkAt("https://vimeo.com/1", 754900), QString("https://vimeo.com/1"));
        QCOMPARE(linkAt("/home/me/talk.mp4", 754900), QString());
    }

    void transcriptsAreSearched() {
        QTemporaryDir dir;
        const QString list = dir.filePath("Kanal [UC1]");
        QVERIFY(QDir().mkpath(list) && QDir().mkpath(dir.filePath("private")));
        const auto transcript = [&](const QString &path, const QByteArray &published, const QByteArray &body) {
            write(path, "---\ntitle: \"T\"\nurl: \"https://www.youtube.com/watch?v=S9K0c4mFcq8\"\npublished: " + published + "\n---\n\n" + body + '\n');
        };
        transcript(list + "/Alt [a].md", "2026-01-01", "Nur alte Leime.");
        transcript(list + "/Alt [a] (2).md", "2026-01-01", "[00:00:05] Ein Leim.\n\n[00:00:09] Zwei Leime.\n\n[00:00:12] Lack.");
        transcript(list + "/Neu [b].md", "2026-03-01", "Leim und Lack.");
        transcript(list + "/Älter [c].md", "2026-02-01", "Leim und Holz.");
        write(list + "/Nur Text [d].txt", "Leim ohne alles.\n");
        write(list + "/Neu [b].txt", "Leim Leim, aber dasselbe noch einmal.\n");
        write(list + "/Neu [b].srt", "1\n00:00:00,000 --> 00:00:01,000\nLeim\n");
        write(list + "/index.md", "- [Leim](<Neu [b].md>)\n");
        transcript(dir.filePath("Neu [b].md"), "2026-03-01", "Leim und Lack."); // the same video, on its own
        transcript(dir.filePath("private/Leim [x].md"), "2026-03-01", "Leim."); // no folder of ours

        const std::atomic<bool> go{false}, stop{true};
        const auto found = searchTranscripts(dir.path(), SearchTerms("leim"), go);
        QStringList ids;
        for (const Found &each : found)
            ids << QString("%1:%2").arg(QFileInfo(each.transcript.path).fileName()).arg(each.passages.size());
        QCOMPARE(ids, (QStringList{"Alt [a] (2).md:2", "Neu [b].md:1", "Älter [c].md:1", "Nur Text [d].txt:1"}));
        QCOMPARE(found[0].passages[1].timeMs, 9000);
        QVERIFY(found[0].transcript.body.isEmpty());
        QCOMPARE(found[3].transcript.title, QString("Nur Text"));
        QVERIFY(searchTranscripts(dir.path(), SearchTerms("leim lack"), go).size() == 1);
        QVERIFY(searchTranscripts(dir.path(), SearchTerms("published"), go).isEmpty()); // only what is said
        QVERIFY(searchTranscripts(dir.path(), SearchTerms("leim"), stop).isEmpty());
    }

    // Several are read at once, which is not to be seen in what comes out.
    void transcriptsAreSearchedAsIfOneByOne() {
        QTemporaryDir dir;
        const QList<QByteArray> bodies{"Churn rate.", "churn\nrate", "Die Churn\r\nRate.\r\n\r\nchurn", "\xff\xc3 churn \xe2\x80", "Don’t \xe2\x84\xaa churn",
                                       "**Ada** [00:00:05]\nChurn.\n\n[00:00:09] Rate, churn.", "Nichts.", "", "学习churn和"};
        QStringList folders{dir.path()}, paths;
        for (const char *name : {"A [a]", "B [b]", "C [c]"})
            folders << dir.filePath(name);
        QRandomGenerator random(1);
        for (int i = 0; i < 300; ++i) {
            const QString folder = folders[random.bounded(4)];
            QVERIFY(QDir().mkpath(folder));
            const QByteArray front = "---\npublished: 2026-01-0" + QByteArray::number(random.bounded(1, 9)) + "\n---\n\n";
            write(folder + QString("/T [%1].md").arg(random.bounded(200)),
                  (i % 20 ? "" : "\xef\xbb\xbf") + (i % 9 ? front : QByteArray()) + bodies[random.bounded(bodies.size())] + "\n\n" + bodies[random.bounded(bodies.size())]);
        }
        // Not to be read, or gone by the time it would be.
        QVERIFY(QFile::setPermissions(transcriptsIn(folders[1]).first(), {}));
        QVERIFY(QFile::link(dir.filePath("gone"), folders[2] + "/T [gone].md"));

        for (const QString &folder : std::as_const(folders))
            paths << transcriptsIn(folder);
        for (const char *text : {"churn", "churn rate", "\"churn rate\"", "k", "don't", "学习", "niemals", "\ufffd"}) {
            const SearchTerms terms(text);
            QList<std::tuple<qsizetype, QString, QString>> expected;
            QSet<QString> known;
            for (const QString &path : std::as_const(paths)) {
                SavedTranscript transcript;
                SavedName saved;
                if (!readTranscript(path, &transcript).isEmpty() || !terms.isIn(transcript.body))
                    continue;
                const QList<Passage> passages = passagesIn(transcript);
                const auto count = std::count_if(passages.begin(), passages.end(), [&](const Passage &each) { return terms.isIn(each.text); });
                QVERIFY(readSavedName(QFileInfo(path).fileName(), &saved));
                if (count == 0 || known.contains(saved.id))
                    continue;
                known << saved.id;
                expected << std::tuple(count, transcript.published, path);
            }
            std::stable_sort(expected.begin(), expected.end(), [](const auto &a, const auto &b) {
                return std::pair(std::get<0>(a), std::get<1>(a)) > std::pair(std::get<0>(b), std::get<1>(b));
            });
            QList<std::tuple<qsizetype, QString, QString>> found;
            const std::atomic<bool> go{false};
            for (const Found &each : searchTranscripts(dir.path(), terms, go))
                found << std::tuple(each.passages.size(), each.transcript.published, each.transcript.path);
            QCOMPARE(found, expected);
            QCOMPARE(found.isEmpty(), text == QByteArray("niemals"));

            // With only so many wanted, the first come with theirs and the rest
            // is counted.
            const QList<Found> all = searchTranscripts(dir.path(), terms, go);
            for (const int most : {1, 10, 100}) {
                const QList<Found> some = searchTranscripts(dir.path(), terms, go, most);
                QCOMPARE(some.size(), all.size());
                qsizetype rows = 0, held = 0;
                for (qsizetype i = 0; i < all.size(); ++i) {
                    QCOMPARE(some[i].transcript.path, all[i].transcript.path);
                    QCOMPARE(some[i].count, all[i].passages.size());
                    held += some[i].passages.size();
                    if (rows >= most)
                        continue;
                    QCOMPARE(some[i].passages.size(), all[i].passages.size());
                    for (qsizetype j = 0; j < all[i].passages.size(); ++j, ++rows)
                        QCOMPARE(some[i].passages[j].text, all[i].passages[j].text);
                }
                // No more of them than twice what was wanted, and a transcript.
                QVERIFY2(held <= 2 * most + 4, qPrintable(QString::number(held)));
            }
        }
    }

    void transcriptsBecomeOneFile() {
        QTemporaryDir dir;
        const auto transcript = [&](const QString &id, const QByteArray &body) {
            write(dir.filePath("T [" + id + "].md"), "---\ntitle: \"Video " + id.toUtf8() + "\"\nurl: \"https://e.org/" + id.toUtf8()
                      + "\"\npublished: 2026-12-01\nduration: \"00:01:00\"\n---\n\n" + body + '\n');
        };
        transcript("a", "## Start\n\n**Ada** [00:00:05]\nEins.\n\n[00:00:21] Zwei.");
        transcript("b", "Drei.");
        transcript("c", "Vier.");
        write(dir.filePath("index.md"), "---\ntitle: \"Kurs: Teil/1\"\nurl: \"https://e.org/list\"\ntranscripts: 2\n---\n\n"
                                        "- [Video b](<T [b].md>)\n- [Video a](<T [a].md>)\n");
        QStringList paths;
        const auto text = [&](int i) { return QString::fromUtf8(read(paths.value(i))); };
        const QString mark = "<!-- Omatranscribe puts these together anew each time. -->\n";
        const QString head = "---\ntitle: \"Kurs: Teil/1\"\nurl: \"https://e.org/list\"\n", details = ", 2026-12-01, 00:01:00\n\n";

        // In the order of the list, and what it doesn't have after that.
        QCOMPARE(Compilation(dir.path()).transcripts(), 3);
        QCOMPARE(Compilation(dir.path()).write(0, &paths), QString());
        QCOMPARE(paths, QStringList{dir.filePath("Kurs - Teil - 1 - complete.md")});
        QCOMPARE(text(0), head + "transcripts: 3\n---\n\n" + mark + "\n# Video b\n\nhttps://e.org/b" + details + "Drei.\n"
                              + "\n# Video a\n\nhttps://e.org/a" + details + "## Start\n\n**Ada** [00:00:05]\nEins.\n\n[00:00:21] Zwei.\n"
                              + "\n# Video c\n\nhttps://e.org/c" + details + "Vier.\n");
        QVERIFY(qAbs(Compilation(dir.path()).tokens() - Compilation::tokensIn(text(0).section(mark, 1))) < 15);
        // It is no transcript itself, now or in what is made of the folder next.
        QCOMPARE(Compilation(dir.path()).transcripts(), 3);
        QVERIFY(!SavedFiles(dir.path()).index(course({"a"}), {}).contains("complete"));
        QCOMPARE(Compilation(dir.path(), false).write(0, &paths), QString());
        QVERIFY(text(0).contains("## Start\n\n**Ada**\nEins.\n\nZwei.\n"));

        // Several take the place of the one, and what fits none goes on.
        transcript("a", (QByteArray(700, 'x') + "\n\n").repeated(12));
        const Compilation compilation(dir.path());
        QCOMPARE(compilation.files(0), 1);
        QCOMPARE(compilation.write(1000, &paths), QString());
        QCOMPARE(paths.size(), compilation.files(1000));
        QCOMPARE(paths.size(), 4);
        QCOMPARE(QFileInfo(paths[1]).fileName(), QString("Kurs - Teil - 1 - complete, part 2 of 4.md"));
        QVERIFY(text(0).startsWith(head + "part: 1 of 4\ntranscripts: 1\n") && text(0).contains("# Video b\n"));
        QVERIFY(text(1).contains("# Video a\n") && text(2).contains("# Video a (continued)\n") && text(3).contains("# Video a (continued)\n"));
        QVERIFY(text(3).contains("# Video c\n"));
        int paragraphs = 0;
        for (int i = 0; i < paths.size(); ++i) {
            QVERIFY(Compilation::tokensIn(text(i).section(mark, 1)) <= 1000);
            paragraphs += int(text(i).count(QString(700, 'x') + '\n'));
        }
        QCOMPARE(paragraphs, 12);
        QCOMPARE(QDir(dir.path()).entryList({"*complete*"}).size(), 4);

        // Someone's own file of that name stays, and so do those before it.
        QCOMPARE(compilation.write(0, &paths), QString());
        QVERIFY(write(paths[0], "Meine Notizen"));
        QVERIFY(compilation.write(0, &paths).contains("complete.md"));
        QCOMPARE(read(dir.filePath("Kurs - Teil - 1 - complete.md")), QByteArray("Meine Notizen"));
        QCOMPARE(compilation.write(1000, &paths), QString());
        QCOMPARE(QDir(dir.path()).entryList({"*complete*"}).size(), 5);
        QTemporaryDir empty;
        QCOMPARE(Compilation(empty.path()).transcripts(), 0);
    }

    void unfinishedRunsAreKept() {
        QTemporaryDir dir;
        const QString folder = dir.filePath("state/unfinished");
        UnfinishedRuns here(folder), there(folder);
        Run found;
        QString key;
        QVERIFY(!here.newest(&found, &key));

        Run run;
        run.url = "https://www.youtube.com/@kanal";
        run.playlist = true;
        run.collection.add(listed("a", "Eins \"zwei\"", {{"availability", "subscriber_only"}}));
        run.collection.add(listed("b", "Drei", onTab("shorts")));
        run.places = {1, 0};
        run.options.outputDirectory = "/some/where";
        run.options.keepAudio = false;
        run.options.model = "parakeet";
        run.options.language = "de";
        run.options.formats = TranscriptFormat::Text | TranscriptFormat::Subtitles;
        run.options.maxResolution = 720;
        run.options.login = kLogin;
        run.login = "firefox";
        run.started = QDateTime::currentDateTime();
        here.begin(run);
        // Nobody else takes on what is being worked at.
        QVERIFY(!there.newest(&found, &key));
        here.end(false);
        QVERIFY(there.newest(&found, &key));
        QCOMPARE(key, UnfinishedRuns::keyOf(run));
        QCOMPARE(found.url, run.url);
        QVERIFY(found.playlist && found.files.isEmpty());
        QCOMPARE(found.places, run.places);
        QCOMPARE(found.collection.id, run.collection.id);
        QCOMPARE(found.collection.title, run.collection.title);
        QCOMPARE(found.collection.sections, run.collection.sections);
        QCOMPARE(found.collection.videos.size(), 2);
        for (int i = 0; i < 2; ++i) {
            const ListedVideo &is = found.collection.videos[i], &was = run.collection.videos[i];
            QVERIFY(is.id == was.id && is.title == was.title && is.url == was.url && is.durationMs == was.durationMs
                    && is.section == was.section && is.obstacle == was.obstacle);
        }
        QVERIFY(!found.options.keepAudio && found.options.transcript && found.options.formats == run.options.formats);
        QVERIFY(found.options.model == "parakeet" && found.options.language == "de" && found.options.maxResolution == 720);
        QCOMPARE(found.options.outputDirectory, run.options.outputDirectory);
        // Whose login it was, but nothing to get in with.
        QCOMPARE(found.login, QString("firefox"));
        QVERIFY(!found.options.login);
        const QString path = folder + '/' + key + ".json";
        QVERIFY(!read(path).contains("/profile"));
        QCOMPARE(QFileInfo(folder).permissions() & (QFile::ReadGroup | QFile::ReadOther | QFile::ExeOther), QFile::Permissions());

        // The same list again is the same run, and its end is the end of it.
        here.begin(run);
        here.end(true);
        QVERIFY(!there.newest(&found, &key));

        // What makes no sense isn't gone on with.
        here.begin(run);
        here.end(false);
        const QByteArray good = read(path);
        for (const auto &[from, to] : QList<QPair<QByteArray, QByteArray>>{{"\"version\":1", "\"version\":9"}, {"[1,0]", "[7,-1]"}, {"}", ""}, {",1,0]", ",5,0]"}}) {
            QByteArray bad = good;
            QVERIFY2(bad.contains(from), from);
            QVERIFY(write(path, bad.replace(from, to)));
            QVERIFY2(!there.newest(&found, &key), to);
        }
        QVERIFY(write(path, good));
        QVERIFY(there.newest(&found, &key) && !there.newest(&found, &key, {key}));
        // Who found it done doesn't take away what was started since.
        const QDateTime written = QFileInfo(path).lastModified();
        QVERIFY(!there.remove(key, written.addSecs(-1)) && there.newest(&found, &key));
        QVERIFY(there.remove(key, written) && !there.newest(&found, &key));
        QVERIFY(write(path, good));
        QVERIFY(there.newest(&found, &key) && there.remove(key) && !there.newest(&found, &key));
    }

    void queueGetsEveryVideo() {
        Studio studio;
        const Collection list = course({"a", "b", "c", "d"});
        studio.list({"a", "b", "c", "d"});
        studio.touch("error-b", "ERROR: [youtube] b: Private video\n");
        const auto job = studio.job();
        Queue queue(job.get());
        QSignalSpy ended(&queue, &Queue::ended), skipped(&queue, &Queue::skippedOne);
        queue.start(studio.options(), list, {0, 1, 3});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        // One that fails doesn't keep the rest from being done.
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(queue.saved(), 2);
        QCOMPARE(queue.failed(), 1);
        QCOMPARE(queue.folder(), studio.folder());
        QVERIFY(studio.has("a", ".md") && studio.has("a", ".opus") && !studio.has("b", ".md") && !studio.has("c", ".md") && studio.has("d", ".md"));
        QCOMPARE(queue.indexPath(), studio.folder() + "/index.md");
        QCOMPARE(read(queue.indexPath()).count("\n- "), 2);

        // Again with all of them: only what is missing gets looked up at all.
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error-b")));
        const int calls = studio.calls();
        queue.start(studio.options(), list, {0, 1, 2, 3});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 10000);
        QCOMPARE(studio.calls(), calls + 4); // two look-ups, two downloads
        QCOMPARE(queue.saved(), 2);
        QCOMPARE(queue.skipped(), 2);
        QCOMPARE(skipped[0][1].toStringList().size(), 1);
        const QByteArray index = read(queue.indexPath());
        QVERIFY(index.indexOf("[a].md") < index.indexOf("[b].md") && index.indexOf("[b].md") < index.indexOf("[c].md"));

        // What was read of another folder says nothing about this one.
        const int before = studio.calls();
        queue.start(studio.options(), list, {0, 1}, std::make_shared<const SavedFiles>(studio.dir.filePath("bin")));
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 3, 10000);
        QCOMPARE(queue.skipped(), 2);
        QCOMPARE(studio.calls(), before);
        QCOMPARE(leftovers(), QStringList());
    }

    void queueStopsWhenItIsStuck() {
        Studio studio;
        const QStringList ids{"a", "b", "c", "d", "e", "f", "g"};
        const Collection list = course(ids);
        studio.list(ids);
        const auto job = studio.job();
        Queue queue(job.get());
        QSignalSpy ended(&queue, &Queue::ended);
        // Asking on would only make it worse.
        studio.touch("error", "ERROR: [youtube] a: Sign in to confirm you're not a bot\n");
        queue.start(studio.options(), list, {0, 1, 2, 3, 4, 5, 6});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.state(), Queue::Failed);
        QCOMPARE(studio.calls(), 1);
        QVERIFY(queue.failure().contains("not a bot"));
        QVERIFY(queue.indexPath().isEmpty());
        // Whatever it is, it's not about one video.
        studio.touch("error", "ERROR: [youtube] a: Something new\n");
        queue.start(studio.options(), list, {0, 1, 2, 3, 4, 5, 6});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 10000);
        QCOMPARE(queue.state(), Queue::Failed);
        QCOMPARE(queue.failed(), 5);
        QVERIFY(queue.failure().contains("Something new"));
    }

    void queueWaitsForTheNetwork() {
        Studio studio;
        const QStringList ids{"a", "b", "c"};
        const Collection list = course(ids);
        studio.list(ids);
        const QByteArray gone = "ERROR: [youtube] b: Failed to establish a new connection: [Errno 111] Connection refused\n";
        const auto job = studio.job();
        Queue queue(job.get());
        QSignalSpy ended(&queue, &Queue::ended), finished(&queue, &Queue::finishedOne);
        const auto again = [&] { return QDir(studio.folder()).removeRecursively(); };

        // It was there for the first one, so the second is tried until it's back.
        studio.touch("error-b", gone);
        queue.setPatience(50, 600000);
        queue.start(studio.options(), list, {0, 1, 2});
        QTRY_VERIFY_WITH_TIMEOUT(studio.calls() >= 5 && queue.isOffline(), 10000);
        QCOMPARE(queue.state(), Queue::Pausing);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(queue.failed(), 0);
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error-b")));
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(queue.saved(), 3);
        QCOMPARE(finished.count(), 3);
        QVERIFY(studio.has("b", ".md") && !queue.isOffline());

        // Stopping doesn't wait for it.
        QVERIFY(again());
        studio.touch("error-b", gone);
        queue.setPatience(600000, 600000);
        queue.start(studio.options(), list, {0, 1, 2});
        QTRY_VERIFY_WITH_TIMEOUT(queue.isOffline(), 10000);
        queue.cancel();
        QCOMPARE(queue.state(), Queue::Cancelled);
        QCOMPARE(ended.count(), 2);

        // Nor does it wait forever, and then says why.
        QVERIFY(again());
        queue.setPatience(1, 0);
        queue.start(studio.options(), list, {0, 1, 2});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 3, 10000);
        QCOMPARE(queue.state(), Queue::Failed);
        QCOMPARE(queue.failed(), 1);
        QVERIFY(queue.failure().contains("Connection refused") && !queue.isOffline());

        // One that alone gets no answer doesn't keep the others.
        QVERIFY(again());
        studio.touch("error-b", "ERROR: [youtube] b: The read operation timed out\n");
        queue.start(studio.options(), list, {0, 1, 2});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 4, 10000);
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(queue.saved(), 2);

        // The patience is for all of them together, not for each.
        QVERIFY(again());
        studio.touch("error-c", "ERROR: [youtube] c: The read operation timed out\n");
        const int before = studio.calls();
        queue.start(studio.options(), list, {0, 1, 2});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 5, 10000);
        QCOMPARE(queue.failed(), 2);
        QCOMPARE(studio.calls(), before + 5); // two for a, two for b, one for c
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error-c")));

        // A network that never was there, or a site that has had enough: no
        // second try.
        queue.setPatience(1, 600000);
        for (const QByteArray &error : {gone, QByteArray("ERROR: [youtube] b: HTTP Error 429: Too Many Requests\n")}) {
            const bool refused = error != gone;
            QVERIFY(again());
            QFile::remove(studio.dir.filePath("bin/error-a"));
            studio.touch(refused ? "error-b" : "error-a", error);
            const int calls = studio.calls();
            queue.start(studio.options(), list, {0, 1, 2});
            QTRY_VERIFY_WITH_TIMEOUT(!queue.running(), 10000);
            QCOMPARE(queue.state(), Queue::Failed);
            QCOMPARE(studio.calls(), calls + (refused ? 3 : 1));
        }
    }

    void queueGoesOnPastMembersVideos() {
        Studio studio;
        const QStringList ids{"a", "b", "c", "d", "e", "f"};
        Collection list;
        for (const QString &id : ids)
            list.add(listed(id, "Video " + id, id == "f" ? QJsonObject() : QJsonObject{{"availability", "subscriber_only"}}));
        studio.list(ids);
        for (const QString &id : ids.mid(0, 5))
            studio.touch("error-" + id, "ERROR: [youtube] x: Join this channel to get access to members-only content\n");
        const auto job = studio.job();
        Queue queue(job.get());
        QSignalSpy ended(&queue, &Queue::ended);
        JobOptions options = studio.options();
        options.login = kLogin;
        queue.setPace({0, 60000}, {6, 60000}); // the account's is what counts
        queue.start(options, list, {0, 1, 2, 3, 4, 5});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(queue.failed(), 5);
        QVERIFY(studio.has("f", ".md"));
    }

    void queueTakesItsTime() {
        Studio studio;
        studio.list({"a", "b", "c"});
        const auto job = studio.job();
        Queue queue(job.get());
        QSignalSpy ended(&queue, &Queue::ended);
        queue.setPace({2, 1500}, {0, 0});
        QCOMPARE(queue.leftMs(), -1);
        queue.start(studio.options(), course({"a", "b", "c"}), {0, 1, 2});
        QCOMPARE(queue.leftMs(), -1); // nobody knows yet
        QTRY_COMPARE_WITH_TIMEOUT(queue.state(), Queue::Pausing, 10000);
        QCOMPARE(queue.saved(), 2);
        QCOMPARE(studio.calls(), 4);
        QVERIFY(queue.leftMs() >= 0 && queue.leftMs() <= 5000);
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.saved(), 3);
        QCOMPARE(queue.leftMs(), -1);

        // Stopping doesn't wait for the pause to be over.
        QVERIFY(QDir(studio.folder()).removeRecursively());
        queue.setPace({1, 60000}, {0, 0});
        queue.start(studio.options(), course({"a", "b", "c"}), {0, 1, 2});
        QTRY_COMPARE_WITH_TIMEOUT(queue.state(), Queue::Pausing, 10000);
        // Two pauses are what the rest takes.
        QVERIFY(queue.leftMs() > 105000 && queue.leftMs() <= 120000);
        queue.cancel();
        QCOMPARE(queue.state(), Queue::Cancelled);
        QCOMPARE(ended.count(), 2);
        // And what is done is in the index already.
        QVERIFY(read(studio.folder() + "/index.md").contains("[a].md"));
    }

    void queueGoesOnWhereItStopped() {
        Studio studio;
        studio.list({"a", "b"});
        const auto job = studio.job();
        Queue queue(job.get());
        QSignalSpy started(&queue, &Queue::started), ended(&queue, &Queue::ended);
        queue.start(studio.options(), course({"a", "b"}), {0, 1});
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 2, 10000);
        studio.transcriber.wait = true;
        QTRY_COMPARE(job->stage(), Job::Transcribing);
        queue.cancel();
        QTRY_COMPARE(ended.count(), 1);
        QCOMPARE(queue.state(), Queue::Cancelled);
        // The audio had arrived, so it isn't fetched twice, also when YouTube
        // has another title for it by now.
        QVERIFY(studio.has("b", ".opus") && !studio.has("b", ".md"));
        studio.transcriber.wait = false;
        studio.describe({{"title", "Ein anderer Titel"}});
        const int calls = studio.calls();
        queue.start(studio.options(), course({"a", "b"}), {0, 1});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 10000);
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(studio.calls(), calls + 1);
        QVERIFY(studio.has("b", ".md"));
    }

    void queueLoadsTheNextMeanwhile() {
        Studio studio;
        const QStringList ids{"a", "b", "c", "d", "e"};
        studio.list(ids);
        studio.touch("error-c", "ERROR: [youtube] c: Private video\n");
        QVERIFY(QDir().mkpath(studio.folder()));
        for (const char *ending : {".md", ".opus"})
            QVERIFY(write(studio.folder() + "/Alt [b]" + ending, "there"));
        const auto first = studio.job(), second = studio.job();
        Queue queue(first.get(), second.get());
        QSignalSpy started(&queue, &Queue::started), ended(&queue, &Queue::ended), skipped(&queue, &Queue::skippedOne);
        QStringList finished;
        connect(&queue, &Queue::finishedOne, this, [&](int place) {
            finished << ids[place] + (queue.job()->stage() == Job::Done ? ":" + queue.job()->video().id : QString());
        });
        studio.transcriber.wait = true;
        queue.start(studio.options(), course(ids), {0, 1, 2, 3, 4});
        // Past the one that is there, and no further than one ahead. That it
        // fails is no news before its turn.
        QTRY_COMPARE_WITH_TIMEOUT(studio.calls(), 3, 10000);
        QTest::qWait(300);
        QCOMPARE(studio.calls(), 3);
        QCOMPARE(queue.job()->video().id, QString("a"));
        QCOMPARE(queue.job()->stage(), Job::Transcribing);
        QCOMPARE(started.count(), 1);
        QVERIFY(finished.isEmpty() && queue.failed() == 0 && queue.position() == 0);
        QVERIFY(queue.leftMs() == -1 && queue.running());

        studio.transcriber.wait = false;
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(finished, (QStringList{"a:a", "c", "d:d", "e:e"}));
        QCOMPARE(queue.saved(), 3);
        QCOMPARE(queue.skipped(), 1);
        QCOMPARE(queue.failed(), 1);
        QCOMPARE(studio.calls(), 7);
        for (int i = 0; i < 4; ++i)
            QCOMPARE(started[i][0].toInt(), QList<int>({0, 2, 3, 4})[i]);
        QVERIFY(studio.has("a", ".md") && studio.has("d", ".md") && studio.has("e", ".md") && !studio.has("c", ".md"));
        QVERIFY(read(queue.indexPath()).indexOf("[d].md") < read(queue.indexPath()).indexOf("[e].md"));
        QCOMPARE(leftovers(), QStringList());
    }

    void queueStopsBoth() {
        Studio studio;
        const QStringList ids{"a", "b", "c", "d"};
        studio.list(ids);
        studio.touch("hang-b");
        const auto first = studio.job(), second = studio.job();
        Queue queue(first.get(), second.get());
        QSignalSpy ended(&queue, &Queue::ended), finished(&queue, &Queue::finishedOne);
        bool early = false; // told that it's over while one still was at it
        connect(&queue, &Queue::ended, this, [&] { early |= first->running() || second->running(); });
        JobOptions options = studio.options();
        options.keepAudio = false;
        // One is at the model, the other at the download.
        studio.transcriber.wait = true;
        queue.start(options, course(ids), {0, 1, 2, 3});
        QTRY_COMPARE_WITH_TIMEOUT(studio.calls(), 4, 10000);
        QTRY_COMPARE(second->stage(), Job::Downloading);
        queue.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 3000);
        QCOMPARE(queue.state(), Queue::Cancelled);
        QVERIFY(!early && finished.isEmpty());
        // Nothing is left of either, audio that wasn't to stay included.
        QCOMPARE(QDir(studio.folder()).entryList(QDir::Files), QStringList());
        QCOMPARE(leftovers(), QStringList());
        QTest::qWait(100);
        QCOMPARE(ended.count(), 1);

        // Loaded and waiting, it ends as well, and the next run has both again.
        QVERIFY(QFile::remove(studio.dir.filePath("bin/hang-b")));
        queue.start(options, course(ids), {0, 1, 2, 3});
        QTRY_VERIFY_WITH_TIMEOUT(first->stage() == Job::Waiting || second->stage() == Job::Waiting, 10000);
        queue.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 3000);
        QVERIFY(!early);
        studio.transcriber.wait = false;
        queue.start(options, course(ids), {0, 1, 2, 3});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 3, 10000);
        QCOMPARE(queue.saved(), 4);
        QCOMPARE(leftovers(), QStringList());
    }

    void queueIsStuckOnlyWhenItsTurnComes() {
        Studio studio;
        const QStringList ids{"a", "b", "c"};
        studio.list(ids);
        studio.touch("error-b", "ERROR: [youtube] b: Sign in to confirm you're not a bot\n");
        const auto first = studio.job(), second = studio.job();
        Queue queue(first.get(), second.get());
        QSignalSpy ended(&queue, &Queue::ended);
        studio.transcriber.wait = true;
        queue.start(studio.options(), course(ids), {0, 1, 2});
        QTRY_COMPARE_WITH_TIMEOUT(second->stage(), Job::Failed, 10000);
        QCOMPARE(queue.state(), Queue::Working);
        studio.transcriber.wait = false;
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        // The one before it is done, and the one after it isn't asked for.
        QCOMPARE(queue.state(), Queue::Failed);
        QVERIFY(queue.failure().contains("not a bot"));
        QVERIFY(studio.has("a", ".md") && queue.saved() == 1);
        QCOMPARE(studio.calls(), 3);
    }

    void queueLooksAheadAtItsPace() {
        Studio studio;
        studio.list({"a", "b", "c"});
        const auto first = studio.job(), second = studio.job();
        Queue queue(first.get(), second.get());
        QSignalSpy ended(&queue, &Queue::ended);
        queue.setPace({1, 1500}, {0, 0});
        studio.transcriber.wait = true;
        QElapsedTimer clock;
        clock.start();
        queue.start(studio.options(), course({"a", "b", "c"}), {0, 1, 2});
        QTRY_COMPARE_WITH_TIMEOUT(queue.job()->stage(), Job::Transcribing, 10000);
        QCOMPARE(studio.calls(), 2);
        // The time one is at the model counts as waiting.
        QTRY_COMPARE_WITH_TIMEOUT(studio.calls(), 4, 10000);
        QVERIFY(clock.elapsed() >= 1500);
        QCOMPARE(queue.state(), Queue::Working);
        QTRY_COMPARE(second->stage(), Job::Waiting);
        studio.transcriber.wait = false;
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.saved(), 3);
        QVERIFY(clock.elapsed() >= 3000);

        // It is no way around the pace: cancelled in the pause, nobody asks on.
        QVERIFY(QDir(studio.folder()).removeRecursively());
        queue.setPace({1, 60000}, {0, 0});
        const int calls = studio.calls();
        queue.start(studio.options(), course({"a", "b", "c"}), {0, 1, 2});
        QTRY_COMPARE_WITH_TIMEOUT(queue.state(), Queue::Pausing, 10000);
        queue.cancel();
        QCOMPARE(queue.state(), Queue::Cancelled);
        QCOMPARE(studio.calls(), calls + 2);
    }

    void queueDoesSeveralAtATime() {
        Studio studio;
        const QStringList ids{"a", "b", "c", "d", "e", "f"};
        studio.list(ids);
        // Each has a model of its own.
        FakeTranscriber transcribers[4];
        std::vector<std::unique_ptr<Job>> owned;
        QList<Job *> jobs;
        for (FakeTranscriber &each : transcribers) {
            each.wait = true;
            owned.push_back(std::make_unique<Job>(&each, studio.models.get(), studio.tools));
            jobs << owned.back().get();
        }
        Queue queue(jobs, 2);
        QSignalSpy started(&queue, &Queue::started), ended(&queue, &Queue::ended);
        QStringList finished;
        connect(&queue, &Queue::finishedOne, this, [&](int place) { finished << ids[place] + ":" + queue.job()->video().id; });
        const auto release = [&](const Job *job) { transcribers[jobs.indexOf(job)].wait = false; };
        const auto busy = [&] {
            QStringList busy;
            for (const Job *each : queue.jobs())
                busy << (each->stage() == Job::Transcribing ? ids[queue.placeOf(each)] : QString("-"));
            return busy.join(' ');
        };

        // Two are at it, two more wait, and nobody asks for the one after.
        queue.start(studio.options(), course(ids), {0, 1, 2, 3, 4, 5});
        QTRY_COMPARE_WITH_TIMEOUT(busy(), QString("a b"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(studio.calls(), 8, 10000);
        QTest::qWait(300);
        QCOMPARE(studio.calls(), 8);
        QCOMPARE(started.count(), 2);
        QCOMPARE(std::count_if(jobs.begin(), jobs.end(), [](const Job *job) { return job->stage() == Job::Waiting; }), 2);
        for (const Job *each : jobs)
            QCOMPARE(queue.placeOf(each) >= 0, each->stage() == Job::Transcribing);
        QCOMPARE(queue.position(), 0);

        // The second may well be done first, and the next takes its place.
        release(queue.jobs()[1]);
        QTRY_COMPARE_WITH_TIMEOUT(busy(), QString("a c"), 10000);
        QCOMPARE(finished, QStringList{"b:b"});
        QCOMPARE(queue.job()->video().id, QString("a"));
        QCOMPARE(queue.position(), 0);
        for (FakeTranscriber &each : transcribers)
            each.wait = false;
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(queue.saved(), 6);
        QCOMPARE(studio.calls(), 12);
        finished.sort();
        QCOMPARE(finished, (QStringList{"a:a", "b:b", "c:c", "d:d", "e:e", "f:f"}));
        QCOMPARE(read(queue.indexPath()).count("\n- "), 6);
        QCOMPARE(leftovers(), QStringList());

        // All of them end when it is told to.
        QVERIFY(QDir(studio.folder()).removeRecursively());
        for (FakeTranscriber &each : transcribers)
            each.wait = true;
        queue.start(studio.options(), course(ids), {0, 1, 2, 3, 4, 5});
        QTRY_COMPARE_WITH_TIMEOUT(busy(), QString("a b"), 10000);
        queue.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 3000);
        QCOMPARE(queue.state(), Queue::Cancelled);
        for (const Job *each : jobs)
            QVERIFY(!each->running());
        QCOMPARE(leftovers(), QStringList());
    }

    void severalKeepToWhatOneDoes() {
        Studio studio;
        const QStringList ids{"a", "b", "c", "d", "e"};
        studio.list(ids);
        FakeTranscriber transcribers[4];
        std::vector<std::unique_ptr<Job>> owned;
        QList<Job *> jobs;
        for (FakeTranscriber &each : transcribers) {
            owned.push_back(std::make_unique<Job>(&each, studio.models.get(), studio.tools));
            jobs << owned.back().get();
        }
        Queue queue(jobs, 2);
        QSignalSpy ended(&queue, &Queue::ended);
        const auto again = [&] { return QDir(studio.folder()).removeRecursively(); };

        // One that the network failed is tried again no sooner than it was told.
        // The others are looked up once, in the meantime or afterwards.
        const auto asked = [&](const QString &id) { return read(studio.dir.filePath("bin/calls")).count("v=" + id.toUtf8() + '\n'); };
        studio.touch("error-c", "ERROR: [youtube] c: Failed to establish a new connection: [Errno 111] Connection refused\n");
        queue.setPatience(200, 600000);
        queue.start(studio.options(), course(ids), {0, 1, 2, 3, 4});
        QTRY_VERIFY_WITH_TIMEOUT(queue.isOffline() && queue.saved() >= 2, 10000);
        QElapsedTimer waited;
        waited.start();
        const qsizetype tries = asked("c");
        QTRY_VERIFY_WITH_TIMEOUT(asked("c") >= tries + 3, 10000);
        QVERIFY(waited.elapsed() >= 2 * 200);
        // Not while it is being read.
        QTRY_COMPARE_WITH_TIMEOUT(queue.state(), Queue::Pausing, 10000);
        QCOMPARE(queue.failed(), 0);
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error-c")));
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(queue.saved(), 5);
        for (const char *each : {"a", "b", "d", "e"})
            QCOMPARE(asked(each), 1);
        QVERIFY(!queue.isOffline());

        // A site that turns one away is asked for no more.
        QVERIFY(again());
        studio.touch("error-b", "ERROR: [youtube] b: Sign in to confirm you're not a bot\n");
        studio.touch("hang-a");
        const int before = studio.calls();
        queue.start(studio.options(), course(ids), {0, 1, 2, 3, 4});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 10000);
        QCOMPARE(queue.state(), Queue::Failed);
        QVERIFY(queue.failure().contains("not a bot"));
        QVERIFY(studio.calls() <= before + 3); // two for a, one for b
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error-b")) && QFile::remove(studio.dir.filePath("bin/hang-a")));

        // They share one pace.
        QVERIFY(QDir(studio.folder()).removeRecursively() || !QDir(studio.folder()).exists());
        queue.setPace({0, 400}, {0, 0});
        QElapsedTimer clock;
        clock.start();
        queue.start(studio.options(), course(ids), {0, 1, 2, 3, 4});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 3, 10000);
        QCOMPARE(queue.saved(), 5);
        QVERIFY(clock.elapsed() >= 4 * 400);
        QCOMPARE(leftovers(), QStringList());
    }

    void queueTakesFiles() {
        Studio studio;
        const auto job = studio.job();
        CollectionReader reader(studio.tools.ytDlp);
        Queue queue(job.get());
        QSignalSpy listed(&reader, &CollectionReader::ended), ended(&queue, &Queue::ended), skipped(&queue, &Queue::skippedOne);
        const QString first = studio.record("Teil 2.wav");
        studio.record("Teil 10.wav");
        reader.start(studio.dir.filePath("own"));
        QTRY_COMPARE(listed.count(), 1);

        // Nobody turns away who asks a disk too fast.
        queue.setPace({0, 60000}, {0, 60000});
        JobOptions options = studio.options();
        options.video = true;
        options.login = kLogin;
        queue.start(options, reader.collection(), {0, 1});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(queue.saved(), 2);
        QCOMPARE(studio.calls(), 0);
        QVERIFY(QFileInfo(queue.folder()).fileName().startsWith("own ["));
        const QByteArray index = read(queue.indexPath());
        QVERIFY(index.contains("\nfolder: \"" + studio.dir.filePath("own").toUtf8()) && !index.contains("url:"));
        QVERIFY(index.indexOf("- [Teil 2]") > 0 && index.indexOf("- [Teil 2]") < index.indexOf("- [Teil 10]"));

        // Only what is new is done, whatever the old ones are called by now.
        QVERIFY(QFile::rename(first, studio.dir.filePath("own/Umbenannt.wav")));
        studio.record("Teil 11.wav");
        reader.start(studio.dir.filePath("own"));
        QTRY_COMPARE(listed.count(), 2);
        queue.start(options, reader.collection(), {0, 1, 2});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 10000);
        QCOMPARE(queue.saved(), 1);
        QCOMPARE(queue.skipped(), 2);
        QCOMPARE(QDir(queue.folder()).entryList(QDir::Files).size(), 4);

        // Broken ones say nothing about the next.
        Collection broken;
        for (const QString name : {"a", "b", "c", "d", "e", "f"})
            broken.videos << ListedVideo{{}, name, "/nowhere/" + name, 0, 0, ListedVideo::None};
        queue.start(options, broken, {0, 1, 2, 3, 4, 5});
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 3, 10000);
        QCOMPARE(queue.state(), Queue::Done);
        QCOMPARE(queue.failed(), 6);
    }

    void readerListsFiles() {
        const Studio studio;
        const QString own = studio.dir.filePath("own"), second = studio.record("CD 2/01.wav"), tenth = studio.record("CD 10/01.wav");
        const QString loose = studio.record("z.wav"), hidden = studio.record(".secret/x.wav");
        QVERIFY(QFile::copy(second, own + "/CD 10/again.wav"));
        QVERIFY(write(own + "/broken.mp3", "nothing") && write(own + "/notes.txt", "nothing"));
        CollectionReader reader(studio.tools.ytDlp);
        QSignalSpy grew(&reader, &CollectionReader::grew), ended(&reader, &CollectionReader::ended);
        const auto files = [&] {
            QStringList paths;
            for (const ListedVideo &file : reader.collection().videos)
                paths << file.url;
            return paths;
        };
        reader.start(own);
        QVERIFY(reader.running());
        QTRY_COMPARE(ended.count(), 1);
        QVERIFY(!reader.running() && reader.failure().isEmpty());
        QCOMPARE(files(), (QStringList{own + "/broken.mp3", loose, second, tenth}));
        QCOMPARE(grew.count(), 4);
        QCOMPARE(studio.calls(), 0);
        const Collection folder = reader.collection();
        QCOMPARE(folder.title, QString("own"));
        QCOMPARE(folder.id, folderId(own));
        QCOMPARE(folder.videos[0].obstacle, ListedVideo::Silent);
        QVERIFY(!folder.videos[0].canGet(true));
        QCOMPARE(folder.videos[2].title, QString("01"));
        QCOMPARE(folder.videos[2].durationMs, 1000);
        QCOMPARE(folder.videos[2].id, contentId(second));
        // Which of the two "01" is which.
        VideoList list;
        list.grow(folder);
        QCOMPARE(list.data(list.index(0), VideoList::NoteRole).toString(), QString("No sound in it"));
        QCOMPARE(list.data(list.index(1), VideoList::NoteRole).toString(), QString());
        QCOMPARE(list.data(list.index(3), VideoList::NoteRole).toString(), QString("CD 10"));
        QCOMPARE(list.tickedPlaces(), (QList<int>{1, 2, 3}));

        reader.start(own, {}, 2);
        QTRY_COMPARE(ended.count(), 2);
        QCOMPARE(reader.collection().videos.size(), 2);
        // Those picked by hand come in that order, and make no list with a name.
        reader.startFiles({hidden, loose, own + "/CD 2"});
        QTRY_COMPARE(ended.count(), 3);
        QCOMPARE(files(), (QStringList{hidden, loose, second}));
        QVERIFY(reader.collection().id.isEmpty() && reader.collection().title.isEmpty());

        QVERIFY(QDir().mkpath(own + "/empty"));
        reader.start(own + "/empty");
        QTRY_COMPARE(ended.count(), 4);
        QVERIFY(reader.failure().contains("no audio or video"));
        reader.start(own);
        reader.stop();
        QTRY_COMPARE(ended.count(), 5);
        QVERIFY(reader.stopped() && !reader.running());
    }

    void readerNeedsNoProgramForFiles() {
        const Studio studio;
        studio.record("a.wav");
        const QByteArray before = qgetenv("PATH");
        qputenv("PATH", "/nowhere");
        CollectionReader reader(studio.tools.ytDlp);
        QSignalSpy ended(&reader, &CollectionReader::ended);
        reader.start(studio.dir.filePath("own"));
        const bool hasEnded = QTest::qWaitFor([&] { return ended.count() == 1; });
        qputenv("PATH", before);
        QVERIFY(hasEnded);
        QCOMPARE(reader.failure(), QString());
        QCOMPARE(reader.collection().videos.value(0).durationMs, 1000);

        // Getting them does, and that is said once and not for each.
        Studio without;
        without.tools.ffmpeg = "/nowhere/ffmpeg";
        const auto job = without.job();
        Queue queue(job.get());
        QSignalSpy started(&queue, &Queue::started), stuck(&queue, &Queue::ended);
        Collection files = reader.collection();
        files.videos << files.videos.first();
        queue.start(without.options(), files, {0, 1});
        QTRY_COMPARE(stuck.count(), 1);
        QCOMPARE(started.count(), 1);
        QVERIFY(queue.failure().contains("ffmpeg"));
    }

    void readerKeepsTheOrderOfFiles() {
        const Studio studio;
        const QString own = studio.dir.filePath("own");
        QStringList first;
        for (int i = 0; i < 100; ++i) {
            first << studio.record(QString("%1.wav").arg(i));
            // The same once more, further down.
            QVERIFY(QFile::copy(first.last(), own + QString("/%1 again.wav").arg(i + 100)));
        }
        // It takes longest, and is still the first.
        QVERIFY(write(first[0], read(first[0]) + QByteArray(400 << 10, '\0')));
        CollectionReader reader(studio.tools.ytDlp);
        QSignalSpy grew(&reader, &CollectionReader::grew), ended(&reader, &CollectionReader::ended);
        const auto files = [&] {
            QStringList paths;
            for (const ListedVideo &file : reader.collection().videos)
                paths << file.url;
            return paths;
        };
        reader.start(own);
        QTRY_COMPARE(ended.count(), 1);
        // The one that was changed isn't like its copy anymore.
        QCOMPARE(files(), first + QStringList{own + "/100 again.wav"});
        QCOMPARE(grew.count(), 101);
        reader.start(own, {}, 7);
        QTRY_COMPARE(ended.count(), 2);
        QCOMPARE(files(), first.first(7));

        // Stopped halfway it keeps what it has and ends once, and another can
        // begin right away.
        auto stopping = connect(&reader, &CollectionReader::grew, this, [&] {
            if (reader.collection().videos.size() == 5) {
                reader.stop();
                reader.stop();
            }
        });
        reader.start(own);
        QTRY_COMPARE(ended.count(), 3);
        disconnect(stopping);
        QVERIFY(reader.stopped() && !reader.running() && reader.failure().isEmpty());
        QCOMPARE(files(), first.first(5));
        reader.startFiles({first[8], first[9]});
        QTRY_COMPARE(ended.count(), 4);
        QCOMPARE(files(), (QStringList{first[8], first[9]}));
        QTest::qWait(50);
        QCOMPARE(ended.count(), 4);
        QCOMPARE(files().size(), 2);

        // Gone while its files are read, at any point of it.
        for (int count = 0; count < 20; ++count) {
            auto leaving = std::make_unique<CollectionReader>(studio.tools.ytDlp);
            leaving->start(own);
            QTRY_VERIFY(leaving->collection().videos.size() >= count);
            leaving.reset();
        }
    }

    void readerUsesWhatArrived() {
        Studio studio;
        CollectionReader reader(studio.tools.ytDlp);
        QSignalSpy ended(&reader, &CollectionReader::ended);
        reader.start("https://e.org");
        QTRY_COMPARE(ended.count(), 1);
        QCOMPARE(reader.failure(), QString("No such list"));

        studio.list({"a", "b", "c"});
        studio.touch("hang-list");
        reader.start("https://e.org", {}, 2); // no more than asked for
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 3000);
        QCOMPARE(reader.collection().videos.size(), 2);
        QVERIFY(reader.failure().isEmpty() && !reader.stopped());
        reader.start("https://e.org");
        QTRY_COMPARE(reader.collection().videos.size(), 3);
        QVERIFY(reader.running());
        reader.stop();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 3, 3000);
        QVERIFY(reader.failure().isEmpty() && reader.stopped());

        QVERIFY(QFile::remove(studio.dir.filePath("bin/hang-list")));
        studio.touch("list.jsonl", "{\"id\": \"PL2\", \"ie_key\": \"YoutubeTab\", \"url\": \"https://www.youtube.com/playlist?list=PL2\"}\n");
        reader.start("https://e.org");
        QTRY_COMPARE(ended.count(), 4);
        QVERIFY(reader.failure().contains("lists playlists"));
        studio.touch("list.jsonl");
        reader.start("https://e.org");
        QTRY_COMPARE(ended.count(), 5);
        QVERIFY(reader.failure().contains("no videos") && !reader.wantsLogin());

        // "Watch later" is empty for anyone else. A login that is of no use is
        // told about, whatever there is to see without it.
        const QString later = "https://www.youtube.com/playlist?list=WL";
        reader.start(later);
        QTRY_COMPARE(ended.count(), 6);
        QVERIFY(reader.wantsLogin());
        QVERIFY(!read(studio.dir.filePath("bin/calls")).contains("--cookies"));
        studio.list({"a"});
        reader.start(later, kLogin);
        QTRY_COMPARE(ended.count(), 7);
        QVERIFY(reader.failure().isEmpty() && !reader.wantsLogin());
        QVERIFY(read(studio.dir.filePath("bin/calls")).contains("--cookies-from-browser firefox:/profile::none"));
        studio.touch("warning", "WARNING: The provided YouTube account cookies are no longer valid.\n");
        reader.start(later, kLogin);
        QTRY_COMPARE(ended.count(), 8);
        QVERIFY(reader.failure().contains("no longer accepts") && !reader.wantsLogin());
    }

    void videoListIsTicked() {
        QTemporaryDir dir;
        JobOptions options;
        options.outputDirectory = dir.path();
        Collection channel;
        QJsonObject live = onTab("videos");
        live["live_status"] = "is_live";
        channel.add(listed("a", "Rust lernen", onTab("videos")));
        channel.add(listed("b", "Rust im Kernel", onTab("videos")));
        channel.add(listed("c", "Kochen", onTab("videos")));
        channel.add(listed("d", "Jetzt live", live));
        VideoList list;
        list.grow(channel);
        channel.add(listed("e", "Rust kurz", onTab("shorts")));
        list.grow(channel);
        // The first kind is ticked, without what can't be had.
        QCOMPARE(list.total(), 5);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1, 2}));
        const auto section = [&](int index, const char *key) { return list.sections()[index].toMap()[key]; };
        QCOMPARE(section(0, "ticked").toInt(), 2);
        QCOMPARE(section(0, "count").toInt(), 4);
        QCOMPARE(section(1, "ticked").toInt(), 0);
        list.toggle(3);
        QCOMPARE(list.ticked(), 3);
        list.toggle(1);
        QCOMPARE(section(0, "ticked").toInt(), 1);
        list.tickSection(1, true);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 2, 4}));

        // Choosing goes by what is shown.
        list.setFilter("rust  KERN");
        QCOMPARE(list.shown(), 1);
        list.setFilter("rust");
        QCOMPARE(list.shown(), 3);
        QCOMPARE(list.data(list.index(1), VideoList::TitleRole).toString(), QString("Rust im Kernel"));
        list.tickFirst(2);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1}));
        list.tickFirst(100);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1, 4}));
        list.setFilter("");
        list.tickFirst(0);
        QCOMPARE(list.ticked(), 0);
        list.tickFirst(100);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1, 2, 4}));

        // What is there already needs no tick, until more is wanted of it.
        QVERIFY(QDir(dir.path()).mkdir("Der Kanal [@kanal]"));
        QVERIFY(write(dir.filePath("Der Kanal [@kanal]/x [b].md"), "text") && write(dir.filePath("Der Kanal [@kanal]/x [b].opus"), "x"));
        lookFor(list, channel, options);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 2, 4}));
        QCOMPARE(list.data(list.index(1), VideoList::StateRole).toInt(), int(VideoList::There));
        options.formats |= TranscriptFormat::Text;
        lookFor(list, channel, options);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1, 2, 4}));

        // A login may open members' videos, but isn't one's membership.
        QJsonObject members = onTab("videos");
        members["availability"] = "subscriber_only";
        channel.add(listed("m", "Für Mitglieder", members));
        list.grow(channel);
        lookFor(list, channel, options);
        const auto state = [&](int place) { return list.data(list.index(place), VideoList::StateRole).toInt(); };
        list.toggle(5);
        QCOMPARE(state(5), int(VideoList::Unavailable));
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1, 2, 4}));
        options.login = kLogin;
        lookFor(list, channel, options);
        QCOMPARE(state(5), int(VideoList::Open));
        QCOMPARE(state(3), int(VideoList::Unavailable)); // still live
        QCOMPARE(list.data(list.index(5), VideoList::NoteRole).toString(), QString("Members only"));
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1, 2, 4}));
        list.toggle(5);
        QVERIFY(list.tickedPlaces().contains(5));
        options.login = {};
        lookFor(list, channel, options);
        QCOMPARE(state(5), int(VideoList::Unavailable));
        QVERIFY(!list.tickedPlaces().contains(5));

        list.setState(2, VideoList::Working);
        QCOMPARE(list.currentRow(), 2);
        list.setState(2, VideoList::Failed, "Weg");
        QVERIFY(list.tickedPlaces().contains(2)); // to try it again
        list.setState(0, VideoList::There);
        QVERIFY(!list.tickedPlaces().contains(0));
        QCOMPARE(list.currentRow(), -1);
    }

    void videoListKnowsWhatWasDoneBefore() {
        QTemporaryDir dir;
        JobOptions options;
        options.outputDirectory = dir.filePath("new");
        options.keepAudio = false;
        const QString old = dir.filePath("old");
        QVERIFY(QDir().mkpath(old));
        QVERIFY(write(old + "/B [b].md", "---\ntitle: \"B\"\nurl: \"https://www.youtube.com/watch?v=b\"\n---\n"));
        QVERIFY(write(old + "/D [d].md", "---\ntitle: \"D\"\nurl: \"https://www.youtube.com/watch?v=d\"\n---\n"));
        History history(dir.filePath("history.jsonl"));
        history.learnFrom(old);
        QVERIFY(QFile::remove(old + "/D [d].md"));

        const Collection collection = course({"a", "b", "c", "d"});
        VideoList list;
        const QAbstractItemModelTester tester(&list, QAbstractItemModelTester::FailureReportingMode::QtTest);
        list.grow(collection);
        lookFor(list, collection, options, &history);
        const auto at = [&](int row, int role) { return list.data(list.index(row), role); };
        QCOMPARE(at(1, VideoList::StateRole).toInt(), int(VideoList::Before));
        QCOMPARE(at(1, VideoList::FormatsRole).toString(), QString("MD"));
        QCOMPARE(at(1, VideoList::FileRole).toString(), old + "/B [b].md");
        QVERIFY(at(1, VideoList::NoteRole).toString().endsWith("in " + old));
        QCOMPARE(at(3, VideoList::StateRole).toInt(), int(VideoList::Before));
        QVERIFY(at(3, VideoList::FileRole).toString().isEmpty());
        QVERIFY(at(3, VideoList::NoteRole).toString().startsWith("Done before, on ") && !at(3, VideoList::NoteRole).toString().contains(old));
        QVERIFY(at(0, VideoList::FormatsRole).toString().isEmpty());

        // They aren't done again unless that is asked for.
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 2}));
        QCOMPARE(list.sections()[0].toMap()["ticked"].toInt(), 2);
        list.tickFirst(4);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 2}));
        list.tickSection(0, true);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 2}));
        list.toggle(1);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1, 2}));
        QCOMPARE(list.sections()[0].toMap()["ticked"].toInt(), 2);
        lookFor(list, collection, options, &history);
        QCOMPARE(list.tickedPlaces(), (QList<int>{0, 1, 2}));
        QCOMPARE(list.before(), 2);
        list.tickBefore();
        QCOMPARE(list.tickedPlaces(), (QList<int>{1, 3}));
        list.setState(1, VideoList::Failed, "Weg");
        lookFor(list, collection, options, &history);
        QCOMPARE(at(1, VideoList::NoteRole).toString(), QString("Weg"));
        list.setState(1, VideoList::Open);

        // They go with the finished ones.
        lookFor(list, collection, options, &history);
        list.setFinished(VideoList::Last);
        QCOMPARE(list.placeOf(1), 2);
        list.setFinished(VideoList::Hidden);
        QCOMPARE(list.rowCount(), 2);
        QCOMPARE(list.before(), 0);
        list.setFinished(VideoList::InPlace);

        // Another format wasn't done yet.
        options.formats |= TranscriptFormat::Subtitles;
        lookFor(list, collection, options, &history);
        QCOMPARE(at(1, VideoList::StateRole).toInt(), int(VideoList::Open));
        QCOMPARE(at(1, VideoList::FormatsRole).toString(), QString("MD"));
        QCOMPARE(list.tickedPlaces(), (QList<int>{1, 3}));
        options.formats = TranscriptFormat::Markdown;
        // What is in the folder is there, and known from then on.
        QVERIFY(QDir().mkpath(options.outputDirectory + "/Kurs [PL1]") && write(options.outputDirectory + "/Kurs [PL1]/A [a].md", "text"));
        lookFor(list, collection, options, &history);
        QCOMPARE(at(0, VideoList::StateRole).toInt(), int(VideoList::There));
        QCOMPARE(at(0, VideoList::FormatsRole).toString(), QString("MD"));
        QCOMPARE(VideoList::labelOf(Kind::Markdown | Kind::Subtitles | Kind::Sound | Kind::Picture | Kind::SilentPicture), QString("MD · SRT · Audio · Video"));
    }

    // Going on with a list says of thousands what is known already, and each
    // time everyone who listens looks at the whole list.
    void videoListOnlyTellsWhatChanged() {
        VideoList list;
        const QAbstractItemModelTester tester(&list, QAbstractItemModelTester::FailureReportingMode::QtTest);
        list.grow(course({"a", "b", "c", "d"}));
        list.setState(1, VideoList::There);
        list.setState(2, VideoList::Failed, "Weg");
        QSignalSpy totals(&list, &VideoList::totalsChanged), current(&list, &VideoList::currentRowChanged), data(&list, &QAbstractItemModel::dataChanged);
        const auto told = [&] {
            const bool any = !totals.isEmpty() || !current.isEmpty() || !data.isEmpty();
            totals.clear();
            current.clear();
            data.clear();
            return any;
        };
        for (const VideoList::Finished finished : {VideoList::InPlace, VideoList::Last, VideoList::Hidden}) {
            list.setFinished(finished);
            told();
            list.setState(1, VideoList::There);
            list.setState(2, VideoList::Failed, "Weg");
            QVERIFY(!told());
            QCOMPARE(list.rowCount(), finished == VideoList::Hidden ? 3 : 4);
        }
        list.setFinished(VideoList::InPlace);
        // Another reason is something new, and so is another state.
        told();
        list.setState(2, VideoList::Failed, "Privat");
        QVERIFY(told());
        QCOMPARE(list.data(list.index(2), VideoList::NoteRole).toString(), QString("Privat"));
        list.setState(1, VideoList::Working);
        QVERIFY(told());
        QCOMPARE(list.currentRow(), 1);
        list.setState(1, VideoList::There);
        QVERIFY(told());
        QCOMPARE(list.done(), 1);
        // One whose title came to be another may not be among those shown anymore.
        list.setFilter("video");
        list.setTitle(2, "Anders");
        list.setState(2, VideoList::Failed, "Privat");
        QCOMPARE(list.rowCount(), 3);
        QCOMPARE(list.placeOf(2), 3);
        list.setTitle(2, "Video c");
        list.setState(2, VideoList::Failed, "Privat");
        QCOMPARE(list.rowCount(), 4);
        QCOMPARE(list.placeOf(2), 2);
    }

    void videoListPutsFinishedOnesAside() {
        QTemporaryDir dir;
        JobOptions options;
        options.outputDirectory = dir.path();
        options.keepAudio = false;
        const Collection collection = course({"a", "b", "c", "d", "e"});
        VideoList list;
        const QAbstractItemModelTester tester(&list, QAbstractItemModelTester::FailureReportingMode::QtTest);
        const auto places = [&] {
            QList<int> places;
            for (int row = 0; row < list.rowCount(); ++row)
                places << list.placeOf(row);
            return places;
        };
        using Places = QList<int>;
        list.setFinished(VideoList::Last);
        list.grow(collection);
        QVERIFY(QDir(dir.path()).mkdir("Kurs [PL1]"));
        QVERIFY(write(dir.filePath("Kurs [PL1]/B [b].md"), "text"));
        lookFor(list, collection, options);
        QCOMPARE(places(), (Places{0, 2, 3, 4, 1}));
        // The finished ones keep the order of the list among themselves.
        QSignalSpy resets(&list, &QAbstractItemModel::modelReset);
        list.setState(3, VideoList::Working);
        QCOMPARE(places(), (Places{0, 2, 3, 4, 1}));
        list.setState(3, VideoList::There);
        QCOMPARE(places(), (Places{0, 2, 4, 1, 3}));
        list.setState(0, VideoList::There);
        QCOMPARE(places(), (Places{2, 4, 0, 1, 3}));
        list.setState(1, VideoList::Open);
        QCOMPARE(places(), (Places{1, 2, 4, 0, 3}));
        QCOMPARE(resets.count(), 0); // so the list doesn't jump
        // More that arrives goes before them.
        Collection more = collection;
        more.add(listed("f", "Video f"));
        list.grow(more);
        QCOMPARE(places(), (Places{1, 2, 4, 5, 0, 3}));

        list.setFinished(VideoList::Hidden);
        QCOMPARE(places(), (Places{1, 2, 4, 5}));
        QCOMPARE(list.total(), 6);
        list.setState(2, VideoList::There);
        QCOMPARE(places(), (Places{1, 4, 5}));
        list.setState(2, VideoList::Failed);
        QCOMPARE(places(), (Places{1, 2, 4, 5}));
        list.setFilter("a");
        QCOMPARE(list.rowCount(), 0);
        list.setFinished(VideoList::InPlace);
        QCOMPARE(places(), Places{0});
        list.setFilter({});
        QCOMPARE(places(), (Places{0, 1, 2, 3, 4, 5}));
    }

    void jobSavesAudioAndTranscript() {
        Studio studio;
        const auto job = studio.finish(studio.options());
        QVERIFY2(job->stage() == Job::Done, qPrintable(job->failure()));
        QCOMPARE(job->mediaPath(), studio.saved(".opus"));
        QCOMPARE(job->transcriptPaths(), QStringList{studio.saved(".md")});
        QCOMPARE(studio.files().size(), 2);
        const QByteArray text = read(job->transcriptPaths().value(0));
        QVERIFY(text.contains("model: test-model"));
        QVERIFY(text.contains("[00:00:00] Guten Tag. Wie geht es?"));
        // The sound reached the model as a second of 16 kHz mono, with the
        // language the video names.
        QCOMPARE(size_t(studio.transcriber.samples), size_t(kSampleRate));
        QCOMPARE(studio.transcriber.hint, QString("de"));
        QCOMPARE(studio.transcriber.model, QString("model.gguf"));
        QCOMPARE(int(studio.transcriber.searches), 1);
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
        QCOMPARE(job->transcriptPaths(), QStringList{studio.saved(" (2).md")});
        QVERIFY(QFile::exists(studio.saved(".md")));
    }

    void jobKeepsTheAudioWhenTranscribingFails() {
        Studio studio;
        studio.transcriber.answer = {{}, "out of memory", false, false};
        JobOptions options = studio.options();
        options.keepAudio = false;
        const auto job = studio.finish(options);
        QCOMPARE(job->stage(), Job::Failed);
        QVERIFY(job->failure().contains("out of memory"));
        QCOMPARE(studio.files(), QStringList{QFileInfo(studio.saved(".opus")).fileName()});
    }

    void jobLoadsAhead() {
        Studio studio;
        const auto job = studio.job();
        QSignalSpy ended(job.get(), &Job::ended);
        job->startAhead(studio.options());
        QTRY_COMPARE_WITH_TIMEOUT(job->stage(), Job::Waiting, 10000);
        QVERIFY(job->running() && ended.isEmpty());
        QCOMPARE(size_t(studio.transcriber.samples), size_t(0));
        QVERIFY(QFile::exists(studio.saved(".opus")) && !QFile::exists(studio.saved(".md")));
        job->goOn();
        QTRY_COMPARE_WITH_TIMEOUT(job->stage(), Job::Done, 10000);
        QCOMPARE(ended.count(), 1);
        QCOMPARE(job->transcriptPaths(), QStringList{studio.saved(".md")});

        // Told to go on before it is there, it doesn't wait at all.
        QVERIFY(QDir(studio.out).removeRecursively());
        QSignalSpy changed(job.get(), &Job::changed);
        bool waited = false;
        connect(job.get(), &Job::changed, this, [&] { waited |= job->stage() == Job::Waiting; });
        job->startAhead(studio.options());
        job->goOn();
        QTRY_COMPARE_WITH_TIMEOUT(job->stage(), Job::Done, 10000);
        QVERIFY(!waited);

        // Without a transcript there is nothing to wait for.
        JobOptions options = studio.options();
        options.url = "https://youtu.be/abc123";
        options.transcript = false;
        options.audio = true;
        job->startAhead(options);
        QTRY_COMPARE_WITH_TIMEOUT(job->stage(), Job::Done, 10000);

        // Given up, or failed, before anyone needed it.
        QVERIFY(QDir(studio.out).removeRecursively());
        options = studio.options();
        options.keepAudio = false;
        job->startAhead(options);
        QTRY_COMPARE_WITH_TIMEOUT(job->stage(), Job::Waiting, 10000);
        job->cancel();
        QCOMPARE(job->stage(), Job::Cancelled);
        QCOMPARE(studio.files(), QStringList());
        QCOMPARE(leftovers(), QStringList());
        studio.touch("error", "ERROR: [youtube] abc123: Private video\n");
        job->startAhead(options);
        QTRY_COMPARE(job->stage(), Job::Failed);
        job->goOn();
        QCOMPARE(job->stage(), Job::Failed);
    }

    void jobLeavesNoAudioNobodyWanted() {
        Studio studio;
        const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/omatranscribe/";
        // What a machine that was shut down left, and what another is still at.
        QVERIFY(QDir().mkpath(cache + "work-old/sound") && QDir().mkpath(cache + "work-new"));
        QVERIFY(write(cache + "work-old/sound/a.opus", "sound"));
        std::filesystem::last_write_time((cache + "work-old").toStdString(), std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * 9));
        JobOptions options = studio.options();
        options.keepAudio = false;
        studio.transcriber.wait = true;
        const auto job = studio.job();
        job->start(options);
        QTRY_COMPARE_WITH_TIMEOUT(job->stage(), Job::Transcribing, 10000);
        QVERIFY(!QDir(cache + "work-old").exists() && QDir(cache + "work-new").exists());
        QVERIFY(QDir(cache).rmdir("work-new"));
        // It never shows up among the user's files, whenever it ends.
        QCOMPARE(studio.files(), QStringList());
        job->cancel();
        QTRY_COMPARE(job->stage(), Job::Cancelled);
        QCOMPARE(job->mediaPath(), QString());
        QCOMPARE(studio.files(), QStringList());
        QCOMPARE(leftovers(), QStringList());

        // With nothing said, it's all there is.
        studio.transcriber.wait = false;
        studio.transcriber.answer = {};
        const auto silent = studio.finish(options);
        QCOMPARE(silent->stage(), Job::Done);
        QCOMPARE(silent->mediaPath(), studio.saved(".opus"));
        QCOMPARE(studio.files().size(), 1);
    }

    void jobSaysWhenNobodySpeaks() {
        Studio studio;
        studio.transcriber.answer = {};
        const auto job = studio.finish(studio.options());
        QCOMPARE(job->stage(), Job::Done);
        QCOMPARE(job->transcriptPaths(), QStringList());
        QCOMPARE(job->warnings().size(), 1);

        studio.transcriber.answer = {{"de", {{0, 1000, "Ja.", 0, {}}}, {180000}}, {}, false, false};
        QVERIFY(studio.finish(studio.options())->warnings().value(0).contains("00:03:00"));
    }

    void jobTellsSpeakersApart() {
        Studio studio;
        studio.transcriber.voices.turns = {{0, 2000, 4}, {2000, 4000, 1}};
        JobOptions options = studio.options();
        options.formats = TranscriptFormat::Markdown | TranscriptFormat::Text | TranscriptFormat::Subtitles;
        auto job = studio.finish(options);
        QVERIFY2(job->stage() == Job::Done, qPrintable(job->failure()));
        QCOMPARE(job->transcriptPaths(), (QStringList{studio.saved(".md"), studio.saved(".txt"), studio.saved(".srt")}));
        QCOMPARE(job->speakerNames(), (QStringList{"Speaker 1", "Speaker 2"}));
        QCOMPARE(speakersIn(read(studio.saved(".md"))), job->speakerNames());
        QCOMPARE(read(studio.saved(".txt")),
                 QByteArray("[00:00:00] Speaker 1: Guten Tag.\n\n[00:00:02] Speaker 2: Wie geht es?\n"));
        QVERIFY(read(studio.saved(".srt")).contains("Speaker 2: Wie geht es?"));

        // The files of one job share a number, even where only one is taken.
        QVERIFY(QFile::remove(studio.saved(".md")) && QFile::remove(studio.saved(".srt")));
        options.speakers = options.timestamps = false;
        options.model = "parakeet";
        job = studio.finish(options);
        QCOMPARE(job->transcriptPaths().value(2), studio.saved(" (2).srt"));
        QCOMPARE(read(studio.saved(" (2).txt")), QByteArray("Guten Tag. Wie geht es?\n"));
        QVERIFY(read(studio.saved(" (2).md")).contains("model: fast-model"));
        QCOMPARE(studio.transcriber.model, QString("fast.gguf"));
        QCOMPARE(int(studio.transcriber.searches), 1);
    }

    void jobKeepsTheTextWithoutSpeakers() {
        Studio studio;
        studio.transcriber.voices.error = "out of memory";
        const auto job = studio.finish(studio.options());
        QCOMPARE(job->stage(), Job::Done);
        QVERIFY(job->warnings().value(0).contains("out of memory"));
        QVERIFY(read(studio.saved(".md")).contains("[00:00:00] Guten Tag. Wie geht es?"));
    }

    void jobStopsWhileFindingSpeakers() {
        Studio studio;
        studio.transcriber.waitForVoices = true;
        const auto job = studio.job();
        job->start(studio.options());
        QTRY_COMPARE(job->stage(), Job::FindingSpeakers);
        QTRY_COMPARE(job->progress(), 0.5);
        job->cancel();
        QTRY_COMPARE(job->stage(), Job::Cancelled);
        QCOMPARE(job->transcriptPaths(), QStringList());
        QVERIFY(!QFile::exists(studio.saved(".md")));
    }

    void jobMakesNoHalfTranscript() {
        Studio studio;
        Recording recording(size_t(600) * kSampleRate);
        auto job = jobOn(studio, recording, "head -c 9000000 \"$5\"; echo 'Disk on fire' >&2; exit 1");
        job->start(studio.options());
        QTRY_VERIFY_WITH_TIMEOUT(!job->running(), 10000);
        QCOMPARE(job->stage(), Job::Failed);
        QCOMPARE(job->failure(), QString("Reading the sound failed: Disk on fire"));
        QCOMPARE(int(studio.transcriber.searches), 0);
        QVERIFY(!QFile::exists(studio.saved(".md")));

        // What can't be read at all doesn't bother the model.
        studio.transcriber.model.clear();
        job = jobOn(studio, recording, "echo 'Permission denied' >&2; exit 1");
        job->start(studio.options());
        QTRY_VERIFY_WITH_TIMEOUT(!job->running(), 10000);
        QCOMPARE(job->failure(), QString("Reading the sound failed: Permission denied"));
        QCOMPARE(studio.transcriber.model, QString());
    }

    void jobReadsLongSoundAgainForTheSpeakers() {
        Studio studio;
        studio.transcriber.voices.turns = {{0, 2000, 1}, {2000, 4000, 2}};
        Recording recording(size_t(600) * kSampleRate);
        auto job = jobOn(studio, recording, "cat \"$5\"");
        job->start(studio.options());
        QTRY_VERIFY_WITH_TIMEOUT(!job->running(), 10000);
        QCOMPARE(job->stage(), Job::Done);
        QCOMPARE(size_t(studio.transcriber.samples), recording.samples.size());
        QCOMPARE(size_t(studio.transcriber.samplesForVoices), recording.samples.size());
        QCOMPARE(job->transcript().segments.last().speaker, 2);
        QCOMPARE(recording.count("runs"), 2);

        // If that fails, the text is worth having all the same.
        job = jobOn(studio, recording, "head -c 9000000 \"$5\"; (( $(wc -l < \"$0.runs\") == 3 )) && tail -c +9000001 \"$5\"");
        job->start(studio.options());
        QTRY_VERIFY_WITH_TIMEOUT(!job->running(), 10000);
        QCOMPARE(job->stage(), Job::Done);
        QCOMPARE(job->warnings(), (QStringList{"The speakers couldn't be told apart: ffmpeg: exit code 1"}));
        QCOMPARE(job->transcript().segments.last().speaker, 0);
        QVERIFY(QFile::exists(studio.saved(" (2).md")));
    }

    void jobStopsWhileReadingTheSound() {
        for (const QByteArray script : {"sleep 60", "head -c 300000 \"$5\"; sleep 60"}) {
            Studio studio;
            Recording recording(size_t(600) * kSampleRate);
            auto job = jobOn(studio, recording, "echo $$ > \"$0.pid\"\n" + script);
            job->start(studio.options());
            QTRY_COMPARE_WITH_TIMEOUT(job->stage(), script.startsWith("sleep") ? Job::Preparing : Job::Transcribing, 10000);
            const QString pid = recording.dir.filePath("ffmpeg.pid");
            QTRY_VERIFY(read(pid).endsWith('\n'));
            job->cancel();
            QTRY_VERIFY_WITH_TIMEOUT(!job->running(), 5000);
            QCOMPARE(job->stage(), Job::Cancelled);
            QVERIFY(::kill(read(pid).trimmed().toInt(), 0) != 0);
            // And one that is just dropped.
            job->start(studio.options());
            QTRY_COMPARE_WITH_TIMEOUT(recording.count("runs"), 2, 10000);
            job.reset();
        }
    }

    void jobNamesTheModelThatKnowsTheLanguage() {
        Studio studio;
        studio.transcriber.answer = {{}, "unsupported", false, true};
        const auto job = studio.finish(studio.options());
        QCOMPARE(job->stage(), Job::Failed);
        QVERIFY(job->failure().contains("(de)") && job->failure().contains("Whisper"));
        JobOptions options = studio.options();
        options.model = "nonsense";
        QVERIFY(studio.finish(options)->failure().contains("nonsense"));
    }

    void jobFetchesTheModelsItLacks() {
        Studio studio;
        QTemporaryDir empty;
        const QByteArray hash = QCryptographicHash::hash("voices", QCryptographicHash::Sha256).toHex();
        QVERIFY(QDir(empty.path()).mkpath("models") && write(empty.filePath("models/model.gguf"), "model"));
        studio.models = std::make_unique<ModelStore>(
            QList<ModelFile>{{"whisper", "test-model", "model.gguf", {}, 5, {}},
                             {"speakers", "voices", "voices.gguf", QUrl::fromLocalFile(studio.dir.filePath("models/voices.gguf")), 6, hash}},
            empty.filePath("models"));
        JobOptions options = studio.options();
        QCOMPARE(studio.models->missing(options.models()), QStringList{"speakers"});
        QVERIFY2(studio.finish(options)->stage() == Job::Done, "with a download");
        QVERIFY(studio.models->isPresent("speakers"));
    }

    void jobPutsAnotherResolutionBesideTheFirst() {
        Studio studio;
        // Real pictures, since the file itself says what resolution it has.
        for (const char *size : {"64x36", "128x72"}) {
            QCOMPARE(QProcess::execute("ffmpeg", {"-v", "error", "-y", "-f", "lavfi", "-i", QString("color=s=%1:d=0.2").arg(size),
                                                  "-c:v", "ffv1", "-f", "matroska", studio.dir.filePath(size)}), 0);
        }
        JobOptions options = studio.options();
        options.transcript = options.audio = false;
        options.video = true;
        const auto get = [&](const char *size, int width, int height) {
            QFile::remove(studio.dir.filePath("bin/sound.wav"));
            QFile::copy(studio.dir.filePath(size), studio.dir.filePath("bin/sound.wav"));
            studio.describe({{"width", width}, {"height", height}});
            return QFileInfo(studio.finish(options)->mediaPath()).fileName();
        };
        const QString first = QFileInfo(studio.saved(" (no sound).mkv")).fileName();
        const QString second = QFileInfo(studio.saved(" (no sound) (72p).mkv")).fileName();
        QCOMPARE(get("64x36", 64, 36), first);
        QCOMPARE(get("128x72", 128, 72), second);
        QCOMPARE(studio.files().size(), 2);
        const int calls = studio.calls();
        QCOMPARE(get("64x36", 64, 36), first);
        QCOMPARE(get("128x72", 128, 72), second);
        QCOMPARE(studio.calls(), calls + 2); // looked up, not downloaded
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
        QVERIFY(studio.finish(studio.options())->isCollection());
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

    void jobReadsAFileAndLeavesIt() {
        Studio studio;
        // Nothing here is to be fetched.
        studio.tools.ytDlp = "/nowhere/yt-dlp";
        const QString path = studio.record("100% \"gut\" #1? ä.wav");
        const QByteArray before = read(path);
        const QDateTime changed = QFileInfo(path).lastModified();
        // The worst that can be asked for: only the transcript is to stay.
        JobOptions options = studio.options();
        options.url = QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded);
        options.transcript = false;
        options.keepAudio = false;
        options.video = true;
        options.login = kLogin;
        auto job = studio.finish(options);
        QVERIFY2(job->stage() == Job::Done, qPrintable(job->failure()));
        const QString name = "100% gut #1 ä [" + contentId(path) + ']';
        QCOMPARE(studio.files(), QStringList{name + ".md"});
        QCOMPARE(job->mediaPath(), QString());
        QCOMPARE(job->warnings(), QStringList());
        QCOMPARE(read(path), before);
        QCOMPARE(QFileInfo(path).lastModified(), changed);
        QCOMPARE(QDir(studio.dir.filePath("own")).entryList(QDir::Files).size(), 1);
        const QString text = QString::fromUtf8(read(job->transcriptPaths().value(0)));
        QVERIFY(text.contains("title: \"100% \\\"gut\\\" #1? ä\"\nfile: \"/"));
        QVERIFY(!text.contains("url:"));
        QVERIFY(text.contains("Guten Tag. Wie geht es?"));
        QCOMPARE(size_t(studio.transcriber.samples), size_t(kSampleRate));
        QCOMPARE(studio.transcriber.hint, QString()); // it is for the model to hear

        // Saving next to it, and stopping, do it no harm either.
        options.outputDirectory = studio.dir.filePath("own");
        QCOMPARE(studio.finish(options)->stage(), Job::Done);
        studio.transcriber.wait = true;
        job = studio.job();
        job->start(options);
        QTRY_COMPARE(job->stage(), Job::Transcribing);
        job->cancel();
        QTRY_COMPARE(job->stage(), Job::Cancelled);
        QCOMPARE(read(path), before);

        options.url = studio.dir.filePath("own/missing.wav");
        QVERIFY(studio.finish(options)->failure().contains("There is no file "));
        options.url = studio.dir.filePath("own");
        QVERIFY(studio.finish(options)->isCollection());
        QImage picture(8, 8, QImage::Format_RGB32);
        picture.fill(Qt::red);
        options.url = studio.dir.filePath("own/picture.png");
        QVERIFY(picture.save(options.url));
        QCOMPARE(studio.finish(options)->failure(), QString("There is no sound in this file."));
        options.url = studio.dir.filePath("own/broken.mp3");
        QVERIFY(write(options.url, "nothing"));
        QVERIFY(studio.finish(options)->failure().startsWith("This file can't be read as audio or video. "));
        QCOMPARE(leftovers(), QStringList());
    }

    void jobUsesTheLogin() {
        Studio studio;
        JobOptions options = studio.options();
        options.login = kLogin;
        QCOMPARE(studio.finish(options)->stage(), Job::Done);
        const QByteArray calls = read(studio.dir.filePath("bin/calls"));
        QCOMPARE(calls.count("--cookies-from-browser firefox:/profile::none "), 2);
        // Another site has no business with it.
        options.url = "https://example.org/abc123";
        QCOMPARE(studio.finish(options)->stage(), Job::Done);
        QCOMPARE(read(studio.dir.filePath("bin/calls")).count("--cookies-from-browser"), 2);

        // yt-dlp would go on without it, which isn't what was asked for.
        QVERIFY(QDir(studio.out).removeRecursively());
        options.url = "https://youtu.be/abc123";
        studio.touch("warning", "WARNING: [youtube] The provided YouTube account cookies are no longer valid. They have\n");
        auto job = studio.finish(options);
        QCOMPARE(job->stage(), Job::Failed);
        QVERIFY(job->failure().contains("no longer accepts the login from Firefox"));
        QVERIFY(job->isStuck() && !job->wantsLogin());
        QCOMPARE(studio.files(), QStringList());

        // And without one it says where one could help.
        QVERIFY(QFile::remove(studio.dir.filePath("bin/warning")));
        studio.touch("error", "ERROR: [youtube] abc123: Sign in to confirm your age. Use --cookies-from-browser\n");
        job = studio.finish(studio.options());
        QCOMPARE(job->failure(), QString("Sign in to confirm your age."));
        QVERIFY(job->wantsLogin() && !job->isStuck());
        QVERIFY(!studio.finish(options)->wantsLogin());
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

    void modelsAreDownloadedAndVerified() {
        QTemporaryDir dir;
        const auto file = [&](const char *key, const QByteArray &contents) {
            write(dir.filePath(key), contents);
            return ModelFile{key, key, QString(key) + ".gguf", QUrl::fromLocalFile(dir.filePath(key)), contents.size(),
                             QCryptographicHash::hash(contents, QCryptographicHash::Sha256).toHex()};
        };
        QList<ModelFile> files{file("a", "a very small speech model"), file("b", "another"), file("c", "not asked for")};

        ModelStore store(files, dir.filePath("models"));
        QCOMPARE(store.missing({"a", "b"}), (QStringList{"a", "b"}));
        QCOMPARE(store.bytes({"a", "b"}), 32);
        QSignalSpy finished(&store, &ModelStore::finished);
        store.download({"a", "b"});
        QCOMPARE(store.downloading(), QString("a"));
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(store.isPresent("a") && store.isPresent("b") && !store.isPresent("c"));
        QCOMPARE(read(store.path("a")), QByteArray("a very small speech model"));
        QCOMPARE(store.downloading(), QString());
        // Nothing left to do is done, too.
        store.download({"a"});
        QCOMPARE(finished.count(), 2);

        QVERIFY(store.remove("a"));
        QVERIFY(!store.isPresent("a") && store.isPresent("b"));
        QVERIFY(store.remove("a") && !store.remove("nonsense"));
        QVERIFY(!store.isPresent("nonsense"));

        files[0].sha256 = "0000";
        ModelStore wrong(files, dir.filePath("other"));
        QSignalSpy failed(&wrong, &ModelStore::failed);
        wrong.download({"a", "b"});
        QTRY_COMPARE(failed.count(), 1);
        QVERIFY(!wrong.isPresent("a") && !wrong.isPresent("b"));
        QCOMPARE(QDir(dir.filePath("other")).entryList(QDir::Files), QStringList());

        // Two at once would write into the same file.
        QLockFile other(dir.filePath("other/.lock"));
        QVERIFY(other.tryLock());
        wrong.download({"b"});
        QCOMPARE(failed.count(), 2);
        QVERIFY(failed.last().first().toString().contains("Another"));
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
        ModelStore store({{"m", "m", "m.gguf", QUrl(QString("http://127.0.0.1:%1/m").arg(server.serverPort())), model.size(),
                           QCryptographicHash::hash(model, QCryptographicHash::Sha256).toHex()}},
                         dir.path());
        QSignalSpy finished(&store, &ModelStore::finished);
        store.download({"m"});
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(asked.toLower().contains("range: bytes=6-"));
        QCOMPARE(read(store.path("m")), model);
    }

    void knownModelsArePinned() {
        for (const ModelFile &model : ModelStore::known()) {
            QVERIFY(model.size > 0);
            QCOMPARE(model.sha256.size(), 64);
            // A revision rather than a branch, whose file may change.
            QVERIFY(QRegularExpression("/resolve/[0-9a-f]{40}/").match(model.url.toString()).hasMatch());
        }
    }

    void engineReportsABrokenModel() {
        // Loads the real library, so it also shows that the headers fit it.
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("broken.gguf"), "not a model"));
        EngineTranscriber engine;
        const std::atomic<bool> cancel{false};
        Sound sound("ffmpeg", dir.filePath("broken.gguf"), 0);
        const auto result = engine.run(dir.filePath("broken.gguf"), sound, "de", cancel, [](qsizetype) {});
        QVERIFY(!result.error.isEmpty());
        QVERIFY(!result.cancelled);
        const auto voices = engine.findSpeakers(dir.filePath("broken.gguf"), sound, cancel, [](qsizetype) {});
        QVERIFY(!voices.error.isEmpty() && !voices.cancelled);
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

    void likingsAreRemembered() {
        Studio studio;
        const QString settings = studio.dir.filePath("settings.ini");
        {
            Backend backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
            QCOMPARE(backend.model(), QString("whisper"));
            QVERIFY(backend.speakers() && backend.markdown() && !backend.text() && !backend.subtitles() && backend.timestamps());
            QCOMPARE(backend.maxResolution(), 1080);
            backend.setMarkdown(false);
            QVERIFY(!backend.canStart()); // a transcript in no format
            backend.setSubtitles(true);
            QVERIFY(backend.canStart());
            backend.setModel("parakeet");
            backend.setSpeakers(false);
            backend.setTimestamps(false);
            backend.setMaxResolution(0);
            backend.setCompatible(true);
            backend.setKeepAudio(false);
            backend.setTranscript(false);
            backend.list()->setFinished(VideoList::Last);
            backend.setLanguage("de");
        }
        Backend backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
        QCOMPARE(backend.model(), QString("parakeet"));
        QVERIFY(!backend.keepAudio());
        QCOMPARE(backend.list()->finished(), VideoList::Last);
        // The next video may be in another language.
        QCOMPARE(backend.language(), QString());
        QVERIFY(!backend.speakers() && !backend.markdown() && backend.subtitles() && !backend.timestamps() && backend.compatible());
        QCOMPARE(backend.maxResolution(), 0);
        QVERIFY(backend.transcript()); // what to make of a link starts afresh

        QVERIFY(write(settings, "[General]\nmodel=speakers\nfinishedVideos=7\n"));
        QCOMPARE(Backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings).model(), QString("whisper"));
    }

    void backendTellsWhenTheLoginIsLost() {
        Studio studio;
        const Browsers browsers;
        browsers.firefox(Browsers::config("mozilla/firefox/a1.default"), browsers.login);
        studio.list({"a", "b"});
        Backend backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, studio.dir.filePath("settings.ini"));
        backend.setSpeakers(false);
        backend.setLogin("firefox");
        QCOMPARE(backend.login(), QString()); // not looked for yet
        backend.findLogins();
        backend.setLogin("firefox");
        QCOMPARE(backend.login(), QString("firefox"));
        QTRY_COMPARE(backend.loginState(), QString("Good"));

        // The videos anyone can see are there, and can be had without it.
        studio.touch("warning", "WARNING: The provided YouTube account cookies are no longer valid.\n");
        const QString link = "https://www.youtube.com/watch?v=S9K0c4mFcq8&list=PL1";
        backend.start(link, true);
        QTRY_COMPARE(backend.stage(), QString("Failed"));
        QVERIFY(!backend.running() && backend.failure().contains("no longer accepts"));
        QCOMPARE(backend.list()->ticked(), 2);
        backend.setLogin("");
        studio.transcriber.wait = true;
        backend.start(link, true);
        QTRY_COMPARE(backend.stage(), QString("Transcribing"));
        QVERIFY(backend.failure().isEmpty());
        studio.transcriber.wait = false;
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);

        // Signed out in the browser since it was chosen.
        QVERIFY(QFile::remove(studio.dir.filePath("bin/warning")));
        backend.setLogin("firefox");
        QVERIFY(QDir(Browsers::config("mozilla")).removeRecursively());
        QTRY_COMPARE(backend.loginState(), QString("Good"));
        const int calls = studio.calls();
        QSignalSpy problem(&backend, &Backend::problem);
        backend.start("https://youtu.be/a");
        QCOMPARE(problem.count(), 1);
        QVERIFY(!backend.running() && backend.login().isEmpty());
        QCOMPARE(studio.calls(), calls);
    }

    void theMainVoiceIsNamedInAllOfAList() {
        Studio studio;
        studio.list({"a", "b", "c", "d"});
        const QString much(60, 'x');
        studio.transcriber.answer = {{"de", {{0, 3000, much + '.', 0, {}}, {3000, 4000, "Ja.", 0, {}}}, {}}, {}, false, false};
        studio.transcriber.voices.turns = {{0, 3000, 1}, {3000, 4000, 2}};
        QVERIFY(write(studio.dir.filePath("settings.ini"), "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nkeepAudio=false\nformats=5\n"));
        Backend window(&studio.transcriber, studio.models.get(), nullptr, studio.tools, studio.dir.filePath("settings.ini"));
        QSignalSpy named(&window, &Backend::namedInAll);
        window.start("https://www.youtube.com/playlist?list=PL1");
        QTRY_COMPARE_WITH_TIMEOUT(window.stage(), QString("Listed"), 10000);
        window.start("https://www.youtube.com/playlist?list=PL1");
        QTRY_COMPARE_WITH_TIMEOUT(window.stage(), QString("Done"), 15000);
        QCOMPARE(window.list()->withSpeakers(), (QList<int>{0, 1, 2, 3}));
        QVERIFY(window.voices().isEmpty());

        window.showVoices(1);
        QCOMPARE(window.voices().size(), 2);
        QCOMPARE(window.voicesTitle(), window.list()->titleAt(1));
        QCOMPARE(window.voices()[0].toMap()["sample"].toString(), much + '.');
        QCOMPARE(window.mainName(), QString()); // "Speaker 1" is no name
        window.nameVoice(1, "Bo");
        QCOMPARE(window.mainName(), QString()); // and says little
        window.nameVoice(0, "Ada");
        QCOMPARE(window.mainName(), QString("Ada"));
        const auto file = [&](const char *id, const char *ending) {
            return QString("%1/Ein 100% gutes Gespräch [%2]%3").arg(studio.folder(), QString(id), QString(ending));
        };
        // Someone named the main voice of another already.
        window.showVoices(2);
        window.nameVoice(0, "Cy");
        window.showVoices(1);
        window.nameInAll();
        QVERIFY(window.namingAll());
        QTRY_COMPARE(named.count(), 1);
        QCOMPARE(named[0][0].toInt(), 2);
        QVERIFY(!window.namingAll());
        QCOMPARE(speakersIn(read(file("a", ".md"))), (QStringList{"Ada", "Speaker 2"}));
        QCOMPARE(speakersIn(read(file("b", ".md"))), (QStringList{"Ada", "Bo"}));
        QCOMPARE(speakersIn(read(file("c", ".md"))), (QStringList{"Cy", "Speaker 2"}));
        QVERIFY(read(file("d", ".srt")).contains("Ada: xxx"));

        // Two who become one leave nobody to tell apart, also when that was read
        // just before.
        const Brake brake(file("d", ".md"));
        if (brake.works()) {
            window.setTimestamps(false);
            QTRY_VERIFY(brake.holds());
        }
        window.nameVoice(1, "Ada");
        QCOMPARE(window.list()->withSpeakers(), (QList<int>{0, 2, 3}));
        brake.release();
        QSignalSpy compared(&window, &Backend::historyChanged);
        QVERIFY(!brake.works() || compared.wait());
        QCOMPARE(window.list()->withSpeakers(), (QList<int>{0, 2, 3}));
    }

    void backendGoesOnAfterARestart() {
        Studio studio;
        studio.list({"a", "b", "c"});
        const QString link = "https://www.youtube.com/playlist?list=PL1", settings = studio.dir.filePath("settings.ini");
        QVERIFY(write(settings, "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nformats=1\n"));
        {
            Backend before(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
            before.start(link);
            QTRY_COMPARE_WITH_TIMEOUT(before.stage(), QString("Listed"), 10000);
            before.list()->toggle(2);
            connect(before.list(), &QAbstractItemModel::dataChanged, this, [&] { studio.transcriber.wait = studio.has("a", ".md"); });
            before.start(link);
            QTRY_VERIFY_WITH_TIMEOUT(studio.has("a", ".md") && before.stage() == "Transcribing", 10000);
            // One at the same machine doesn't offer what this one is at.
            Backend beside(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
            QTest::qWait(50);
            QVERIFY(beside.unfinished().isEmpty());
        }
        studio.transcriber.wait = false;
        // Settings of today don't change what the list was started with.
        QVERIFY(write(settings, "[General]\noutputDirectory=/nowhere\nformats=7\n"));
        const int calls = studio.calls();
        Backend after(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
        QTRY_COMPARE(after.unfinished()["count"].toInt(), 2);
        QCOMPARE(after.unfinished()["done"].toInt(), 1);
        QCOMPARE(after.unfinished()["title"].toString(), QString("Kurs: Teil/1"));
        QVERIFY(!after.unfinished()["files"].toBool() && after.unfinished()["login"].toString().isEmpty());
        QSignalSpy taken(&after, &Backend::taken);
        after.resume();
        QCOMPARE(taken[0][0].toString(), link);
        QTRY_COMPARE_WITH_TIMEOUT(after.stage(), QString("Done"), 10000);
        QVERIFY(studio.has("b", ".md") && !studio.has("b", ".srt") && !studio.has("c", ".md"));
        // The list wasn't asked for again, and the first video neither.
        QVERIFY(studio.calls() <= calls + 2);
        QVERIFY(after.unfinished().isEmpty());
        QCOMPARE(after.list()->total(), 3);
        QCOMPARE(after.list()->done(), 2);
        Backend later(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
        QTest::qWait(50);
        QVERIFY(later.unfinished().isEmpty());
    }

    void backendTellsWhenTheNetworkIsGone() {
        Studio studio;
        studio.list({"a", "b"});
        studio.touch("error-b", "ERROR: [youtube] b: Failed to resolve 'www.youtube.com'\n");
        const QString link = "https://www.youtube.com/playlist?list=PL1", settings = studio.dir.filePath("settings.ini");
        QVERIFY(write(settings, "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nformats=1\n"));
        Backend backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
        backend.start(link);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Listed"), 10000);
        backend.start(link);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Offline"), 10000);
        QVERIFY(backend.running() && backend.failure().isEmpty());
        backend.cancel();
        QCOMPARE(backend.stage(), QString("Cancelled"));
        // It is offered again later.
        QTRY_COMPARE(backend.unfinished()["done"].toInt(), 1);
        QCOMPARE(backend.unfinished()["count"].toInt(), 2);
    }

    void backendReadsTheFolderOnceToGoOn() {
        Studio studio;
        studio.list({"a", "b", "c", "d"});
        const QString link = "https://www.youtube.com/playlist?list=PL1", settings = studio.dir.filePath("settings.ini");
        QVERIFY(write(settings, "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nformats=1\nkeepAudio=false\n"));
        {
            Backend before(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
            before.start(link);
            QTRY_COMPARE_WITH_TIMEOUT(before.stage(), QString("Listed"), 10000);
            // What came into the folder since the list was read counts as well.
            QVERIFY(QDir().mkpath(studio.folder()) && write(studio.folder() + "/Video a [a].md", "text"));
            connect(before.list(), &QAbstractItemModel::dataChanged, this, [&] { studio.transcriber.wait = studio.has("b", ".md"); });
            before.start(link);
            QTRY_VERIFY_WITH_TIMEOUT(studio.has("b", ".md") && before.stage() == "Transcribing", 10000);
            QVERIFY(!studio.has("a", ".md"));
        }
        studio.transcriber.wait = false;
        Backend after(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
        QTRY_COMPARE(after.unfinished()["done"].toInt(), 2);
        // And so does what came since the window offered to go on.
        const QString c = studio.folder() + "/Video c [c].md";
        QVERIFY(write(c, "text"));
        const int watch = inotify_init1(IN_NONBLOCK);
        QVERIFY(watch >= 0 && inotify_add_watch(watch, QFile::encodeName(c).constData(), IN_OPEN | IN_CLOSE) >= 0);
        // At its end the list is read again, so this looks before that.
        studio.transcriber.wait = true;
        after.resume();
        QTRY_COMPARE_WITH_TIMEOUT(after.stage(), QString("Transcribing"), 10000);
        // Being watched itself, the file has no name in there.
        inotify_event events[64];
        const ssize_t size = ::read(watch, events, sizeof events);
        ::close(watch);
        int opened = 0;
        for (ssize_t i = 0; i < size / ssize_t(sizeof *events); ++i)
            opened += bool(events[i].mask & IN_OPEN);
        QCOMPARE(opened, 1);
        studio.transcriber.wait = false;
        QTRY_COMPARE_WITH_TIMEOUT(after.stage(), QString("Done"), 10000);
        QVERIFY(!studio.has("c", ".md") && studio.has("d", ".md"));
        QCOMPARE(after.listProgress()["skipped"].toInt(), 3);
        QCOMPARE(after.list()->done(), 4);
    }

    void backendRemembersWhatWasDone() {
        Studio studio;
        studio.list({"a", "b", "c"});
        const QString link = "https://www.youtube.com/playlist?list=PL1", settings = studio.dir.filePath("settings.ini");
        const QString moved = studio.dir.filePath("moved");
        QVERIFY(write(settings, "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nformats=1\nkeepAudio=false\n"));
        const auto state = [](Backend &backend, int row) { return backend.list()->data(backend.list()->index(row), VideoList::StateRole).toInt(); };
        {
            // Two of three, and then the app is gone.
            Backend first(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
            first.start(link);
            QTRY_COMPARE_WITH_TIMEOUT(first.stage(), QString("Listed"), 10000);
            connect(first.list(), &QAbstractItemModel::dataChanged, this, [&] { studio.transcriber.wait = studio.has("b", ".md"); });
            first.start(link);
            QTRY_VERIFY_WITH_TIMEOUT(studio.has("b", ".md") && first.stage() == "Transcribing", 10000);
            QCOMPARE(first.list()->data(first.list()->index(0), VideoList::FormatsRole).toString(), QString("MD"));
        }
        studio.transcriber.wait = false;
        // What someone took out of the folder isn't made again to go on.
        QVERIFY(QDir().rename(studio.folder(), moved));
        Backend after(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
        QTRY_COMPARE(after.unfinished()["count"].toInt(), 3);
        QCOMPARE(after.unfinished()["done"].toInt(), 2);
        after.resume();
        QTRY_VERIFY_WITH_TIMEOUT(!after.running() && after.stage() == "Done", 10000);
        QVERIFY(!studio.has("a", ".md") && !studio.has("b", ".md") && studio.has("c", ".md"));
        QVERIFY(after.unfinished().isEmpty());
        QCOMPARE(state(after, 0), int(VideoList::Before));
        QCOMPARE(state(after, 2), int(VideoList::There));

        // The same with the list read anew, but whoever ticks one gets it.
        after.reload();
        QTRY_COMPARE_WITH_TIMEOUT(after.stage(), QString("Listed"), 10000);
        QCOMPARE(state(after, 1), int(VideoList::Before));
        QCOMPARE(after.list()->ticked(), 0);
        after.list()->toggle(1);
        after.start(link);
        QTRY_VERIFY_WITH_TIMEOUT(!after.running() && after.stage() == "Done", 10000);
        QVERIFY(!studio.has("a", ".md") && studio.has("b", ".md"));

        // A link to one of them tells, whatever way it is written.
        const QVariantMap a = after.doneBefore(" https://www.youtube.com/watch?v=a ");
        QCOMPARE(a["formats"].toString(), QString("MD"));
        QVERIFY(!a["day"].toString().isEmpty() && a["folder"].toString().isEmpty());
        QCOMPARE(after.doneBefore("https://www.youtube.com/watch?v=b")["folder"].toString(), studio.folder());
        QVERIFY(after.doneBefore("https://www.youtube.com/watch?v=z").isEmpty() && after.doneBefore("").isEmpty() && after.doneBefore(link).isEmpty());
        // A file is known by what is in it.
        const QString own = studio.record("talk.wav");
        QVERIFY(after.doneBefore(own).isEmpty());
        QSignalSpy history(&after, &Backend::historyChanged);
        after.start(own);
        QTRY_VERIFY_WITH_TIMEOUT(!after.running() && after.stage() == "Done", 10000);
        QVERIFY(history.count() > 0 && after.isCurrent(own) && !after.isCurrent(link));
        QVERIFY(QFile::rename(own, studio.dir.filePath("other.wav")));
        QCOMPARE(after.doneBefore(studio.dir.filePath("other.wav"))["formats"].toString(), QString("MD"));

        // Another folder doesn't make it forget.
        FakePicker picker;
        picker.answer = studio.dir.filePath("elsewhere");
        Backend later(&studio.transcriber, studio.models.get(), &picker, studio.tools, settings);
        later.chooseFolder();
        later.start(link);
        QTRY_COMPARE_WITH_TIMEOUT(later.stage(), QString("Listed"), 10000);
        QCOMPARE(state(later, 1), int(VideoList::Before));
        QCOMPARE(later.list()->ticked(), 0);
        OpenedUrls opened;
        later.openVideo(1);
        QCOMPARE(opened.urls.size(), 1);
        QVERIFY(QUrl(opened.urls.first()).toLocalFile().startsWith(studio.folder()));
        later.openVideo(0); // whose file is gone
        QCOMPARE(opened.urls.size(), 1);
    }

    void historiesOfTwoThreadsBecomeOne() {
        const QTemporaryDir dir;
        const QString path = dir.filePath("state/history.jsonl"), folder = dir.filePath("a"), other = dir.filePath("b");
        const auto knows = [](const History &history, const QString &id) { return history.find({}, "https://www.youtube.com/watch?v=" + id) != nullptr; };
        QVERIFY(transcribed(folder, "a") && transcribed(other, "b"));
        History window(path);
        window.learnFrom(folder);
        const int before = window.revision();

        // Both went on, and so did another window.
        History beside = window;
        QVERIFY(transcribed(folder, "c"));
        window.learn(SavedFiles(folder));
        beside.learnFrom(other);
        QVERIFY(transcribed(folder, "d"));
        History(path).learn(SavedFiles(folder));
        QVERIFY(!knows(window, "b") && !knows(beside, "d"));
        window.takeOver(std::move(beside));
        for (const char *id : {"a", "b", "c", "d"})
            QVERIFY2(knows(window, id), id);
        QVERIFY(window.revision() > before);

        // One that is behind takes nothing back.
        beside = window;
        QVERIFY(transcribed(folder, "e"));
        window.learn(SavedFiles(folder));
        window.takeOver(std::move(beside));
        QVERIFY(knows(window, "e"));
        // Forgotten is forgotten.
        beside = window;
        QVERIFY(QFile::remove(path));
        window.takeOver(std::move(beside));
        QVERIFY(!knows(window, "a"));

        // A folder that wasn't read to its end is still to be looked through.
        std::atomic<bool> cancel{true};
        window.learnFrom(folder, &cancel);
        QVERIFY(!knows(window, "a") && !QFile::exists(path));
        cancel = false;
        window.learnFrom(folder, &cancel);
        QVERIFY(knows(window, "a"));

        // All at once, each with its own.
        QStringList ids;
        std::vector<std::thread> threads;
        for (int thread = 0; thread < 3; ++thread) {
            const QString own = dir.filePath(QString("own%1").arg(thread));
            for (int i = 0; i < 40; ++i) {
                ids << QString("t%1-%2").arg(thread).arg(i);
                QVERIFY(transcribed(QString("%1/%2").arg(own).arg(i % 4), ids.last()));
            }
            threads.emplace_back([history = window, own]() mutable { history.learnFrom(own); });
        }
        for (int i = 0; i < 20; ++i) {
            QVERIFY(transcribed(dir.filePath("w"), QString("w%1").arg(i)));
            window.learn(SavedFiles(dir.filePath("w")));
        }
        for (std::thread &each : threads)
            each.join();
        window.refresh();
        for (const QString &id : std::as_const(ids))
            QVERIFY2(knows(window, id), qPrintable(id));
        QVERIFY(knows(window, "w0") && knows(window, "w19") && knows(window, "a"));
    }

    void whatIsDoneWhileItLearnsIsKept() {
        Studio studio;
        const QString link = "https://www.youtube.com/playlist?list=PL1", settings = studio.dir.filePath("settings.ini");
        QVERIFY(write(settings, "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nkeepAudio=false\n"));
        QVERIFY(transcribed(studio.folder(), "a"));
        // One that is elsewhere by now.
        QVERIFY(transcribed(studio.out + "/more", "b"));
        const Brake brake(studio.out + "/more/Video b [b].md");
        if (!brake.works())
            QSKIP("no leases here");
        Backend backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
        QTRY_VERIFY(brake.holds());
        const auto known = [&](const QString &id) { return !backend.doneBefore("https://www.youtube.com/watch?v=" + id).isEmpty(); };
        QVERIFY(!known("b"));

        // A video gets done meanwhile, and another window has one too.
        backend.start("https://youtu.be/abc123");
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        QVERIFY(known("abc123"));
        QVERIFY(transcribed(studio.dir.filePath("beside"), "z"));
        History(studio.dir.filePath("history.jsonl")).learn(SavedFiles(studio.dir.filePath("beside")));

        // A list is loading until it is known what was done of it.
        studio.list({"a", "b", "c"});
        backend.start(link);
        QTRY_COMPARE(backend.list()->total(), 3);
        QTest::qWait(400);
        QCOMPARE(backend.stage(), QString("Listing"));
        QVERIFY(backend.running());
        const int calls = studio.calls();
        backend.start(link);
        QCOMPARE(backend.stage(), QString("Listing"));
        QCOMPARE(studio.calls(), calls);

        brake.release();
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QVERIFY(!backend.running());
        QCOMPARE(backend.list()->tickedPlaces(), QList<int>{2});
        QCOMPARE(backend.listFolder(), studio.folder());
        for (const char *id : {"a", "b", "abc123", "z"})
            QVERIFY2(known(id), id);
    }

    void aStartWaitsForTheFolder() {
        Window w;
        QVERIFY(w.window);
        Studio &studio = w.studio;
        Backend &backend = w.backend;
        // The first was done before as SRT, and is gone.
        QVERIFY(write(studio.dir.filePath("history.jsonl"),
                      "{\"when\":\"2026-12-01T12:00:00\",\"url\":\"https://www.youtube.com/watch?v=a\",\"files\":{\"srt\":\"/gone/a.srt\"}}\n"));
        QVERIFY(transcribed(studio.folder(), "x"));
        w.picker.answer = studio.out;
        backend.chooseFolder();
        backend.setKeepAudio(false);
        studio.list({"a", "b"});
        auto *start = w.find("startButton"), *url = w.find("urlField"), *box = w.find("subtitlesBox");
        url->setProperty("text", "https://www.youtube.com/playlist?list=PL1");
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Listed"), 10000);
        QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{0, 1}));

        const Brake brake(studio.folder() + "/Video x [x].md");
        if (!brake.works())
            QSKIP("no leases here");
        backend.setMarkdown(false);
        box->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Space);
        QVERIFY(backend.subtitles());
        // Nothing moves for the moment that this mostly takes.
        QVERIFY(!backend.running() && box->hasActiveFocus());
        QCOMPARE(backend.stage(), QString("Listed"));
        QVERIFY(start->isVisible() && start->isEnabled() && !w.find("listLoading")->isVisible());
        const int calls = studio.calls();
        w.click(start);
        QVERIFY(backend.running());
        QTRY_VERIFY(brake.holds());
        QTRY_COMPARE(backend.stage(), QString("Listing"));
        QTRY_VERIFY(w.find("listLoading")->isVisible());
        QVERIFY(!start->isVisible());
        QCOMPARE(studio.calls(), calls);

        // The click still counts, and for what is left with the choices of then.
        w.picker.answer = studio.dir.filePath("elsewhere");
        backend.chooseFolder();
        brake.release();
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        QCOMPARE(w.text("summary"), QString("1 saved"));
        QVERIFY(studio.has("b", ".srt") && !studio.has("a", ".srt"));
        QVERIFY(!QFile::exists(studio.dir.filePath("elsewhere")));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void halfAListSaysSoWhileItsFolderIsRead() {
        Window w;
        QVERIFY(w.window);
        Studio &studio = w.studio;
        Backend &backend = w.backend;
        QVERIFY(transcribed(studio.folder(), "a"));
        w.picker.answer = studio.out;
        backend.chooseFolder();
        // Once the history knows the folder, it is the list that reads it.
        QTRY_VERIFY(!backend.doneBefore("https://www.youtube.com/watch?v=a").isEmpty());
        const Brake brake(studio.folder() + "/Video a [a].md");
        if (!brake.works())
            QSKIP("no leases here");
        studio.list({"a", "b"});
        studio.touch("list-error", "ERROR: PL1 page 21: Unable to download API page: timed out\n");
        auto *hint = w.find("listIncomplete");
        w.find("urlField")->setProperty("text", "https://www.youtube.com/playlist?list=PL1");
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(brake.holds(), 10000);
        QTRY_VERIFY(backend.listIncomplete());
        QTRY_VERIFY(hint->isVisible());
        // Whoever doesn't wait for the folder has half a list all the same.
        backend.cancel();
        QCOMPARE(backend.stage(), QString("Listed"));
        QVERIFY(hint->isVisible());
        brake.release();

        // It goes with the next try, and doesn't come back with another list.
        QVERIFY(QFile::remove(studio.dir.filePath("bin/list-error")));
        backend.reload();
        QVERIFY(!hint->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Listed"), 10000);
        QVERIFY(!hint->isVisible());
        backend.take({studio.record("one.wav"), studio.record("two.wav")});
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Listed"), 10000);
        QVERIFY(backend.listOfFiles() && !hint->isVisible());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void whatWasReadForSomethingElseIsForgotten_data() {
        QTest::addColumn<QString>("what");
        for (const char *what : {"choice", "folder", "video", "list", "reload", "stop", "stopped start"})
            QTest::newRow(what) << what;
    }

    void whatWasReadForSomethingElseIsForgotten() {
        QFETCH(QString, what);
        Studio studio;
        FakePicker picker;
        picker.answer = studio.dir.filePath("elsewhere");
        const QString link = "https://www.youtube.com/playlist?list=PL1", settings = studio.dir.filePath("settings.ini");
        QVERIFY(write(settings, "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nkeepAudio=false\n"));
        QVERIFY(transcribed(studio.folder(), "a") && transcribed(picker.answer + "/Kurs [PL1]", "b"));
        studio.list({"a", "b", "c"});
        Backend backend(&studio.transcriber, studio.models.get(), &picker, studio.tools, settings);
        backend.start(link);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Listed"), 10000);
        QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{1, 2}));

        // As SRT there would be three to get.
        const Brake brake(studio.folder() + "/Video a [a].md");
        if (!brake.works())
            QSKIP("no leases here");
        bool three = false;
        connect(backend.list(), &VideoList::totalsChanged, this, [&] { three |= backend.list()->ticked() == 3; });
        backend.setMarkdown(false);
        backend.setSubtitles(true);
        QTRY_VERIFY(brake.holds());
        const int calls = studio.calls();
        if (what == "choice") {
            backend.setSubtitles(false);
            backend.setMarkdown(true);
        } else if (what == "folder") {
            backend.setSubtitles(false);
            backend.setMarkdown(true);
            backend.chooseFolder();
        } else if (what == "video") {
            backend.start("https://www.youtube.com/watch?v=c");
            QVERIFY(!backend.listed());
        } else if (what == "list") {
            backend.take({studio.record("one.wav"), studio.record("two.wav")});
            QVERIFY(backend.listOfFiles());
        } else if (what == "reload") {
            backend.setSubtitles(false);
            backend.setMarkdown(true);
            studio.list({"c"});
            backend.reload();
        } else {
            if (what == "stopped start")
                backend.start(link);
            QTRY_VERIFY(backend.running());
            backend.cancel();
            QVERIFY(!backend.running());
            QCOMPARE(backend.stage(), QString("Listed"));
        }
        brake.release();
        QTest::qWait(100);
        QTRY_VERIFY_WITH_TIMEOUT(!backend.running(), 10000);
        if (what == "choice") {
            QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{1, 2}));
        } else if (what == "folder") {
            QTRY_COMPARE(backend.listFolder(), picker.answer + "/Kurs [PL1]");
            // The first was done before, in the other folder.
            QCOMPARE(backend.list()->tickedPlaces(), QList<int>{2});
        } else if (what == "video") {
            QCOMPARE(backend.stage(), QString("Done"));
            QVERIFY(!backend.listed() && backend.listFolder().isEmpty());
            QCOMPARE(backend.list()->total(), 0);
        } else if (what == "list") {
            QCOMPARE(backend.stage(), QString("Listed"));
            QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{0, 1}));
            QCOMPARE(backend.listFolder(), studio.out);
        } else if (what == "reload") {
            QCOMPARE(backend.stage(), QString("Listed"));
            QCOMPARE(backend.list()->tickedPlaces(), QList<int>{0});
        } else {
            QCOMPARE(studio.calls(), calls);
            QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{1, 2}));
            // It is looked at before anything of it starts.
            backend.setSubtitles(false);
            backend.setMarkdown(true);
            backend.start(link);
            QVERIFY(backend.running());
            QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
            QCOMPARE(backend.listProgress()["saved"].toInt(), 2);
        }
        QVERIFY(!three);
    }

    void aWindowClosesWhileItReads_data() {
        QTest::addColumn<QString>("what");
        for (const char *what : {"learning", "comparing", "seeking"})
            QTest::newRow(what) << what;
    }

    void aWindowClosesWhileItReads() {
        QFETCH(QString, what);
        Studio studio;
        const QString link = "https://www.youtube.com/playlist?list=PL1", settings = studio.dir.filePath("settings.ini");
        QVERIFY(write(settings, "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nkeepAudio=false\n"));
        QVERIFY(transcribed(studio.folder(), "a") && transcribed(studio.folder(), "b"));
        studio.list({"a", "b", "c"});
        const auto window = [&] { return std::make_unique<Backend>(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings); };
        std::unique_ptr<Backend> backend;
        if (what != "learning") {
            backend = window();
            backend->start(link);
            QTRY_COMPARE_WITH_TIMEOUT(backend->stage(), QString("Listed"), 10000);
        }
        if (what == "seeking") {
            Run run;
            run.url = link;
            run.collection = course({"a", "b", "c"});
            run.places = {0, 1, 2};
            run.options.outputDirectory = studio.out;
            UnfinishedRuns(studio.dir.filePath("unfinished")).begin(run);
        }
        const Brake brake(studio.folder() + "/Video a [a].md");
        if (!brake.works())
            QSKIP("no leases here");
        if (what == "comparing")
            backend->setSpeakers(false);
        else
            backend = window();
        QTRY_VERIFY(brake.holds());
        // It waits for the thread, which goes no further than it has to.
        std::thread later([&] { QThread::msleep(50); brake.release(); });
        backend.reset();
        later.join();

        backend = window();
        QTRY_VERIFY(!backend->doneBefore("https://www.youtube.com/watch?v=b").isEmpty());
        QVERIFY(!backend->doneBefore("https://www.youtube.com/watch?v=a").isEmpty());
    }

    void goingOnWaitsForTheFolder() {
        Studio studio;
        const QString link = "https://www.youtube.com/playlist?list=PL1", settings = studio.dir.filePath("settings.ini");
        QVERIFY(write(settings, "[General]\noutputDirectory=" + studio.out.toUtf8() + "\nkeepAudio=false\n"));
        QVERIFY(transcribed(studio.folder(), "a"));
        Run run;
        run.url = link;
        run.collection = course({"a", "b", "c"});
        run.places = {0, 1};
        run.options.outputDirectory = studio.out;
        run.options.keepAudio = false;
        run.started = QDateTime::currentDateTime().addSecs(-60);
        studio.list({"a", "b", "c"});
        UnfinishedRuns(studio.dir.filePath("unfinished")).begin(run);
        Backend backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, settings);
        QTRY_COMPARE(backend.unfinished()["done"].toInt(), 1);

        Brake brake(studio.folder() + "/Video a [a].md");
        if (!brake.works())
            QSKIP("no leases here");
        backend.resume();
        QVERIFY(backend.running());
        QTRY_VERIFY(brake.holds());
        QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{0, 1}));
        // Stopped before it began, there is still as much to go on with.
        backend.cancel();
        QVERIFY(!backend.running());
        QCOMPARE(backend.unfinished()["count"].toInt(), 2);
        backend.resume();
        QVERIFY(backend.running());
        QCOMPARE(studio.calls(), 0);
        brake.release();
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        QCOMPARE(backend.listProgress()["count"].toInt(), 2);
        QCOMPARE(backend.listProgress()["skipped"].toInt(), 1);
        QVERIFY(studio.has("b", ".md") && !studio.has("a", ".md") && !studio.has("c", ".md"));
        QVERIFY(backend.unfinished().isEmpty());
        QTest::qWait(50);
        QVERIFY(backend.unfinished().isEmpty());
    }

    void modelsAreManaged() {
        Studio studio;
        Backend backend(&studio.transcriber, studio.models.get(), nullptr, studio.tools, studio.dir.filePath("settings.ini"));
        QSignalSpy changed(&backend, &Backend::modelsChanged);
        QCOMPARE(backend.models().size(), 3);
        QVERIFY(backend.models()[1].toMap()["present"].toBool());
        backend.removeModel("parakeet");
        QVERIFY(!backend.models()[1].toMap()["present"].toBool());
        QVERIFY(changed.count() > 0);
        // Its address is empty here, so getting it back fails, and says so.
        QSignalSpy problem(&backend, &Backend::problem);
        backend.downloadModel("parakeet");
        QTRY_COMPARE(problem.count(), 1);
        QVERIFY(!backend.models()[1].toMap()["downloading"].toBool());
    }

    void commandLineIsToldFromTheWindow() {
        QVERIFY(!isCommandLine({}));
        QVERIFY(!isCommandLine({"open"}));
        QVERIFY(!isCommandLine({"https://youtu.be/abc"}));
        QVERIFY(isCommandLine({"get", "https://youtu.be/abc"}));
        QVERIFY(isCommandLine({"speakers", "talk.md"}));
        QVERIFY(isCommandLine({"list", "https://youtu.be/abc"}));
        QVERIFY(isCommandLine({"models"}));
        QVERIFY(isCommandLine({"browsers"}));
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
        for (const QStringList &wrong : {QStringList{"--nonsense"}, {"--format", "md,doc"}, {"--format", ""}, {"--model", "speakers"},
                                         {"--max-resolution", "high"}})
            QCOMPARE(run(QStringList{"get", "youtu.be/abc123"} + wrong), 2);

        const QStringList audio{"get", "youtu.be/abc123", "--no-transcript", "--audio", "--output-dir", studio.out};
        process.readAllStandardOutput();
        QCOMPARE(run(audio), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()), studio.saved(".opus") + '\n');
        QCOMPARE(run(audio + QStringList{"--json"}), 0);
        const QJsonObject result = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        QCOMPARE(result.value("ok").toBool(), true);
        QCOMPARE(result.value("media").toString(), studio.saved(".opus"));
        QCOMPARE(result.value("transcripts").toObject().size(), 0);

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

    void commandLineTakesLists() {
        Studio studio;
        studio.list({"a", "b", "c"});
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("PATH", studio.dir.filePath("bin") + ':' + environment.value("PATH"));
        environment.insert("XDG_CACHE_HOME", studio.dir.filePath("cache"));
        process.setProcessEnvironment(environment);
        const QString link = "https://www.youtube.com/playlist?list=PL1";
        const auto run = [&](const QStringList &arguments) {
            if (process.isOpen()) {
                process.readAllStandardOutput();
                process.readAllStandardError();
            }
            process.start(OMATRANSCRIBE_BINARY, arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        const auto object = [&] { return QJsonDocument::fromJson(process.readAllStandardOutput()).object(); };

        QCOMPARE(run({"list", link}), 0);
        QVERIFY(process.readAllStandardOutput().startsWith("1\t00:01:00\thttps://www.youtube.com/watch?v=a\tVideo a\n2\t"));
        QCOMPARE(run({"list", link, "--items", "2-", "--json"}), 0);
        const QJsonObject listing = object();
        QCOMPARE(listing.value("title").toString(), QString("Kurs: Teil/1"));
        QCOMPARE(listing.value("videos").toArray().size(), 2);
        QCOMPARE(listing.value("videos").toArray()[0].toObject().value("number").toInt(), 2);
        for (const QStringList &wrong : {QStringList{"list"}, {"list", "nonsense"}, {"list", link, "--items", "0"}, {"get", link, "--items", "3-1"},
                                         {"get", link, link, "--all"}, {"get", link, "--items", "a"}, {"get", link, "--all", "--at-once", "5"},
                                         {"get", link, "--all", "--at-once", "two"}, {"get", link, "--all", "--faster"}})
            QCOMPARE(run(wrong), 2);

        const QStringList sound{"--no-transcript", "--audio", "--output-dir", studio.out};
        // A whole channel is never fetched by accident.
        QCOMPARE(run(QStringList{"get", link} + sound), 1);
        QVERIFY(process.readAllStandardError().contains("--items"));
        QCOMPARE(run(QStringList{"get", link, "--items", "7"} + sound), 1);
        QVERIFY(process.readAllStandardError().contains("only 3 videos"));

        QCOMPARE(run(QStringList{"get", link, "--items", "1,3"} + sound), 0);
        QCOMPARE(process.readAllStandardOutput().count(".opus\n"), 2);
        QVERIFY(studio.has("a", ".opus") && !studio.has("b", ".opus") && studio.has("c", ".opus"));
        studio.touch("error-b", "ERROR: [youtube] b: Private video\n");
        QCOMPARE(run(QStringList{"get", link, "--all", "--json"} + sound), 1);
        const QJsonObject result = object();
        QVERIFY(!result.value("ok").toBool(true));
        QCOMPARE(result.value("folder").toString(), studio.folder());
        const QJsonArray videos = result.value("videos").toArray();
        QCOMPARE(videos.size(), 3);
        QCOMPARE(videos[0].toObject().value("status").toString(), QString("present"));
        QVERIFY(videos[0].toObject().value("media").toString().endsWith("[a].opus"));
        QCOMPARE(videos[1].toObject().value("status").toString(), QString("failed"));
        QCOMPARE(videos[1].toObject().value("error").toString(), QString("Private video"));
        QCOMPARE(videos[1].toObject().value("title").toString(), QString("Video b"));

        // Two at a time come to the same.
        QVERIFY(QDir(studio.folder()).removeRecursively());
        QCOMPARE(run(QStringList{"get", link, "--items", "1,3", "--again", "--at-once", "2"} + sound), 0);
        QCOMPARE(process.readAllStandardOutput().count(".opus\n"), 2);
        QVERIFY(studio.has("a", ".opus") && studio.has("c", ".opus"));

        // What was done before is left out, wherever it is now, unless it is
        // asked for again or in another format.
        QCOMPARE(run({"list", link, "--json"}), 0);
        const QJsonArray all = object().value("videos").toArray();
        QCOMPARE(all[0].toObject().value("done").toArray(), QJsonArray{"audio"});
        QCOMPARE(all[1].toObject().value("done").toArray(), QJsonArray());
        QVERIFY(QDir().rename(studio.folder(), studio.dir.filePath("moved")));
        QCOMPARE(run(QStringList{"get", link, "--items", "1,3", "--json"} + sound), 0);
        QVERIFY(process.readAllStandardError().contains("Left out 2 that were done before"));
        const QJsonObject before = object().value("videos").toArray()[0].toObject();
        QCOMPARE(before.value("status").toString(), QString("done_before"));
        QVERIFY(before.value("ok").toBool() && before.value("media").isNull());
        QVERIFY(!studio.has("a", ".opus"));
        QCOMPARE(run(QStringList{"get", link, "--items", "1", "--video"} + sound), 0);
        QVERIFY(studio.has("a", ".mkv"));
        QCOMPARE(run(QStringList{"get", link, "--items", "1,3", "--again"} + sound), 0);
        QVERIFY(studio.has("a", ".opus") && studio.has("c", ".opus"));
        QCOMPARE(run(QStringList{"get", "https://youtu.be/a", "--again"} + sound), 2);

        // Several links are no list, and go where a single one would.
        QCOMPARE(run(QStringList{"get", "https://youtu.be/a", "https://youtu.be/c", "https://youtu.be/a"} + sound), 0);
        QCOMPARE(process.readAllStandardOutput().count(".opus\n"), 2);
        QCOMPARE(studio.files().size(), 2);

        // Ctrl+C in the middle of one keeps what is done.
        QVERIFY(QDir(studio.folder()).removeRecursively());
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error-b")));
        studio.touch("hang");
        const int calls = studio.calls();
        process.start(OMATRANSCRIBE_BINARY, QStringList{"get", link, "--all"} + sound);
        QTRY_COMPARE_WITH_TIMEOUT(studio.calls(), calls + 3, 10000);
        ::kill(pid_t(process.processId()), SIGINT);
        QVERIFY(process.waitForFinished(5000));
        QCOMPARE(process.exitCode(), 1);
        QVERIFY(process.readAllStandardError().contains("Stopped"));
        QCOMPARE(QDir(studio.dir.filePath("cache/omatranscribe")).entryList({"work-*"}, QDir::Dirs), QStringList());
    }

    void commandLineTellsOfHalfAList() {
        Studio studio;
        studio.list({"a", "b", "c"});
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("PATH", studio.dir.filePath("bin") + ':' + environment.value("PATH"));
        environment.insert("XDG_CACHE_HOME", studio.dir.filePath("cache"));
        environment.insert("XDG_STATE_HOME", studio.dir.filePath("state"));
        process.setProcessEnvironment(environment);
        const QString link = "https://www.youtube.com/playlist?list=PL1";
        const QStringList sound{"--no-transcript", "--audio", "--output-dir", studio.out};
        const auto run = [&](const QStringList &arguments) {
            if (process.isOpen()) {
                process.readAllStandardOutput();
                process.readAllStandardError();
            }
            process.start(OMATRANSCRIBE_BINARY, arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        const auto object = [&] { return QJsonDocument::fromJson(process.readAllStandardOutput()).object(); };

        // Half a list is told about, and what was found of it is still good.
        studio.touch("list-error", "ERROR: PL1 page 21: Unable to download API page: timed out\n");
        const QString missing = "The list is incomplete: PL1 page 21: Unable to download API page: timed out";
        QCOMPARE(run({"list", link}), 1);
        QCOMPARE(process.readAllStandardOutput().count('\n'), 3);
        QVERIFY(process.readAllStandardError().contains("Failed: " + missing.toUtf8()));
        QCOMPARE(run({"list", link, "--json"}), 1);
        QJsonObject half = object();
        QVERIFY(!half.value("ok").toBool(true) && half.value("incomplete").toBool());
        QCOMPARE(half.value("error").toString(), missing);
        QCOMPARE(half.value("videos").toArray().size(), 3);
        QCOMPARE(run({"list", link, "--items", "1-3", "--json"}), 0);
        QVERIFY(!object().value("incomplete").toBool(true));
        QCOMPARE(run(QStringList{"get", link, "--all", "--json"} + sound), 1);
        half = object();
        QVERIFY(!half.value("ok").toBool(true) && half.value("incomplete").toBool());
        QCOMPARE(half.value("error").toString(), missing);
        QCOMPARE(half.value("videos").toArray().size(), 3);
        QVERIFY(studio.has("a", ".opus") && studio.has("b", ".opus") && studio.has("c", ".opus"));
        QVERIFY(process.readAllStandardError().contains("Going on with the 3 videos"));
        // One that wasn't found may be in the other half.
        QCOMPARE(run(QStringList{"get", link, "--items", "7"} + sound), 1);
        QVERIFY(process.readAllStandardError().contains("Failed: " + missing.toUtf8()));
        QVERIFY(QFile::remove(studio.dir.filePath("bin/list-error")));
        QCOMPARE(run(QStringList{"get", link, "--all", "--json"} + sound), 0);
        QVERIFY(!object().value("incomplete").toBool(true));
        // Where there is nothing, another try finds nothing either.
        QVERIFY(QDir().mkpath(studio.dir.filePath("empty")));
        for (const QStringList &arguments : {QStringList{"list"}, QStringList{"get", "--all"}}) {
            QCOMPARE(run(arguments + QStringList{studio.dir.filePath("empty"), "--json"}), 1);
            const QJsonObject nothing = object();
            QVERIFY(!nothing.value("error").toString().isEmpty() && !nothing.value("incomplete").toBool(true));
        }
    }

    void commandLineRemembersChannels() {
        Studio studio;
        const auto channel = [&](int first, int last) {
            QByteArray lines;
            for (int i = last; i >= first; --i)
                lines += listed("v" + QString::number(i), "Video " + QString::number(i), onTab("videos"));
            studio.touch("list.jsonl", lines + listed("s", "Kurz", onTab("shorts")));
        };
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("PATH", studio.dir.filePath("bin") + ':' + environment.value("PATH"));
        environment.insert("XDG_CACHE_HOME", studio.dir.filePath("cache"));
        environment.insert("XDG_STATE_HOME", studio.dir.filePath("state"));
        process.setProcessEnvironment(environment);
        const QString link = "https://www.youtube.com/@kanal", calls = studio.dir.filePath("bin/calls"), lists = studio.dir.filePath("cache/omatranscribe/lists");
        QByteArray output, errors;
        const auto run = [&](const QStringList &arguments) {
            process.start(OMATRANSCRIBE_BINARY, arguments);
            const bool ended = process.waitForFinished(15000);
            output = process.readAllStandardOutput();
            errors = process.readAllStandardError();
            return ended ? process.exitCode() : -1;
        };
        const auto partly = [&] { return read(calls).trimmed().split('\n').last().contains("--playlist-items 1:30 "); };

        channel(1, 100);
        QCOMPARE(run({"list", link, "--json"}), 0);
        QVERIFY(!partly());
        const QByteArray whole = output;
        QCOMPARE(QJsonDocument::fromJson(whole).object().value("videos").toArray().size(), 101);
        // The same to the letter, whether it was remembered or not.
        QCOMPARE(run({"list", link + "/", "--json"}), 0);
        QVERIFY(partly());
        QCOMPARE(output, whole);
        channel(1, 102);
        QCOMPARE(run({"list", link}), 0);
        QVERIFY(partly());
        QCOMPARE(output.count('\n'), 103);
        QVERIFY(output.startsWith("1\t00:01:00\thttps://www.youtube.com/watch?v=v102\tVideo 102\n") && output.contains("\n103\t"));
        // What is gone from further down shows when all is read.
        channel(11, 102);
        QCOMPARE(run({"list", link}), 0);
        QCOMPARE(output.count('\n'), 103);
        // Until then a number still means the same video to all commands.
        channel(11, 80);
        studio.touch("list.jsonl", listed("v102", "Video", onTab("videos")) + listed("v101", "Video", onTab("videos")) + read(studio.dir.filePath("bin/list.jsonl")));
        QCOMPARE(run({"list", link}), 0);
        const QByteArray numbered = output.split('\n').value(39);
        QVERIFY2(numbered.startsWith("40\t"), numbered);
        QCOMPARE(run({"list", link, "--items", "40"}), 0);
        QVERIFY(partly());
        QCOMPARE(output, numbered + '\n');
        channel(11, 102);
        QCOMPARE(run({"list", link, "--reload", "--items", "1-2"}), 0);
        QCOMPARE(output.count('\n'), 2);
        QCOMPARE(run({"list", link}), 0);
        QVERIFY(partly());
        QCOMPARE(output.count('\n'), 93);
        channel(1, 102);
        QCOMPARE(run({"list", link, "--reload"}), 0);
        QCOMPARE(output.count('\n'), 103);
        channel(11, 102);
        QCOMPARE(run({"list", link, "--reload"}), 0);
        QVERIFY(!partly());
        QCOMPARE(output.count('\n'), 93);
        QCOMPARE(run({"list", link}), 0);
        QVERIFY(partly());
        QCOMPARE(output.count('\n'), 93);

        // One tab is that tab alone, and the first few need no more than those.
        for (const QStringList &other : {QStringList{"list", link + "/shorts"}, {"list", link + "/featured"}, {"list", link, "--items", "1-5"}, {"list", "https://www.youtube.com/playlist?list=PL1"}}) {
            QCOMPARE(run(other), 0);
            QVERIFY(!partly());
            QVERIFY(read(calls).endsWith("-- " + other[1].toUtf8() + '\n'));
        }
        QCOMPARE(QDir(lists).entryList(QDir::Files).size(), 1);

        // As far as --items goes is not all of a channel, unless there is no more.
        QVERIFY(QDir(lists).removeRecursively());
        QCOMPARE(run({"list", link, "--items", "1-40"}), 0);
        QVERIFY(!partly() && !QFile::exists(lists));
        QCOMPARE(output.count('\n'), 40);
        QCOMPARE(run({"list", link, "--items", "1-500"}), 0);
        QCOMPARE(output.count('\n'), 93);
        QCOMPARE(run({"list", link}), 0);
        QVERIFY(partly());
        QCOMPARE(output.count('\n'), 93);

        // Nor is half of one remembered, or taken for what is left of it.
        studio.touch("kill-list");
        channel(95, 102);
        QCOMPARE(run({"list", link}), 1);
        QVERIFY(errors.contains("The list is incomplete"));
        QVERIFY(QFile::remove(studio.dir.filePath("bin/kill-list")));
        channel(11, 102);
        QCOMPARE(run({"list", link}), 0);
        QVERIFY(partly());
        QCOMPARE(output.count('\n'), 93);

        // Ctrl+C while it looks for what is new shows nothing.
        studio.touch("hang-list");
        const int before = studio.calls();
        process.start(OMATRANSCRIBE_BINARY, {"list", link});
        QTRY_COMPARE_WITH_TIMEOUT(studio.calls(), before + 1, 10000);
        ::kill(pid_t(process.processId()), SIGINT);
        QVERIFY(process.waitForFinished(5000));
        QCOMPARE(process.exitCode(), 1);
        QVERIFY(process.readAllStandardOutput().isEmpty() && process.readAllStandardError().contains("Stopped"));
        QVERIFY(QFile::remove(studio.dir.filePath("bin/hang-list")));

        const QStringList sound{"--no-transcript", "--audio", "--output-dir", studio.out};
        QCOMPARE(run(QStringList{"get", link, "--items", "92-"} + sound), 0);
        QVERIFY(read(calls).contains("--playlist-items 1:30 -- " + link.toUtf8() + "\n--ignore-config"));
        QCOMPARE(output.count(".opus\n"), 2);
        const int listed = int(read(calls).count("--playlist-items 1:30 "));
        QCOMPARE(run(QStringList{"get", link, "--items", "92-", "--reload"} + sound), 0);
        QCOMPARE(int(read(calls).count("--playlist-items 1:30 ")), listed);
        QCOMPARE(run(QStringList{"get", "https://youtu.be/v50", "--reload"} + sound), 2);
    }

    void commandLineTakesFiles() {
        Studio studio;
        const QString own = studio.dir.filePath("own"), one = studio.record("1.wav");
        QVERIFY(write(own + "/broken.mp3", "nothing"));
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        // No model is here, so nothing may get as far as needing one.
        environment.insert("XDG_DATA_HOME", studio.dir.filePath("data"));
        environment.insert("XDG_CACHE_HOME", studio.dir.filePath("cache"));
        environment.insert("PATH", studio.dir.filePath("bin") + ':' + environment.value("PATH"));
        process.setProcessEnvironment(environment);
        process.setWorkingDirectory(own);
        const auto run = [&](const QStringList &arguments) {
            if (process.isOpen()) {
                process.readAllStandardOutput();
                process.readAllStandardError();
            }
            process.start(OMATRANSCRIBE_BINARY, arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        const auto object = [&] { return QJsonDocument::fromJson(process.readAllStandardOutput()).object(); };
        const QStringList to{"--output-dir", studio.out, "--json"};

        QCOMPARE(run({"list", "."}), 0);
        const QString listing = QString::fromUtf8(process.readAllStandardOutput());
        QVERIFY2(listing.startsWith("1\t00:00:01\t/") && listing.contains("/own/1.wav\t1\n2\t-\t"), qPrintable(listing));
        QVERIFY(listing.endsWith("broken (no sound in it)\n"));
        QCOMPARE(run({"get", "1.wav", "--no-transcript", "--audio"}), 2);
        QCOMPARE(run(QStringList{"get", "."} + to), 1);
        QVERIFY(process.readAllStandardError().contains("--items"));
        QCOMPARE(run(QStringList{"get", "missing.wav"} + to), 1);
        QVERIFY(object().value("error").toString().contains("no file of that name"));
        QCOMPARE(run(QStringList{"get", "broken.mp3"} + to), 1);
        QVERIFY(object().value("error").toString().contains("can't be read"));

        // What is there is known by what is in the file, in both ways to ask.
        const QString name = "Old name [" + contentId(one) + "].md";
        const QString folder = studio.out + "/own [" + folderId(QFileInfo(one).canonicalPath()) + ']';
        QVERIFY(QDir().mkpath(folder) && write(studio.out + '/' + name, "text") && write(folder + '/' + name, "text"));
        QCOMPARE(run(QStringList{"get", ".", "--all"} + to), 0);
        QJsonArray files = object().value("videos").toArray();
        QCOMPARE(files.size(), 2);
        QCOMPARE(files[0].toObject().value("status").toString(), QString("unavailable"));
        QCOMPARE(files[1].toObject().value("status").toString(), QString("present"));
        QCOMPARE(files[1].toObject().value("transcripts").toObject().value("md").toString(), folder + '/' + name);
        QCOMPARE(run(QStringList{"get", "1.wav", "broken.mp3", one} + to), 1);
        files = object().value("videos").toArray();
        QCOMPARE(files.size(), 2);
        QCOMPARE(files[0].toObject().value("status").toString(), QString("present"));
        QVERIFY(files[0].toObject().value("file").toString().endsWith("/own/1.wav") && files[0].toObject().value("url").isNull());
        QCOMPARE(files[1].toObject().value("status").toString(), QString("failed"));
        QVERIFY(files[1].toObject().value("file").toString().endsWith("/own/broken.mp3"));
    }

    void commandLineReadsTheHistoryWhenNeeded() {
        Studio studio;
        studio.list({"a", "b", "c"});
        const QString link = "https://www.youtube.com/playlist?list=PL1";
        const QString home = studio.dir.filePath("home"), history = home + "/.local/state/omatranscribe/history.jsonl";
        const QString folder = home + "/Downloads/Omatranscribe/Kanal [@k]";
        QVERIFY(QDir().mkpath(folder) && write(folder + "/Video a [a].md", "---\nurl: \"https://www.youtube.com/watch?v=a\"\n---\n"));
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("PATH", studio.dir.filePath("bin") + ':' + environment.value("PATH"));
        environment.insert("HOME", home);
        process.setProcessEnvironment(environment);
        const auto run = [&](const QStringList &arguments) {
            process.start(OMATRANSCRIBE_BINARY, arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };

        // The plain list doesn't say what was done, so it doesn't look for it.
        QCOMPARE(run({"list", link}), 0);
        QCOMPARE(process.readAllStandardOutput().count('\n'), 3);
        QVERIFY(!QFile::exists(history));
        // Single links are fetched whatever was done before, and only add to it.
        QCOMPARE(run({"get", "https://youtu.be/b", "https://youtu.be/c", "--no-transcript", "--audio"}), 0);
        QCOMPARE(process.readAllStandardOutput().count(".opus\n"), 2);
        QCOMPARE(lines(history), 2);
        QVERIFY(!read(history).contains("looked_through"));
        // The first that does say it still finds what is in the folder, also in one further down.
        QCOMPARE(run({"list", link, "--json"}), 0);
        const QJsonArray videos = QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("videos").toArray();
        QCOMPARE(videos.size(), 3);
        QCOMPARE(videos[0].toObject().value("done").toArray(), QJsonArray{"md"});
        QCOMPARE(videos[1].toObject().value("done").toArray(), QJsonArray{"audio"});
        QVERIFY(read(history).contains("looked_through"));
    }

    void commandLineUsesALogin() {
        Studio studio;
        const Browsers browsers;
        const QString config = browsers.home.filePath("config");
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("PATH", studio.dir.filePath("bin") + ':' + environment.value("PATH"));
        environment.insert("XDG_CACHE_HOME", studio.dir.filePath("cache"));
        environment.insert("XDG_CONFIG_HOME", config);
        process.setProcessEnvironment(environment);
        QByteArray output, errors;
        const auto run = [&](const QStringList &arguments) {
            process.start(OMATRANSCRIBE_BINARY, arguments);
            const bool ended = process.waitForFinished(15000);
            output = process.readAllStandardOutput();
            errors = process.readAllStandardError();
            return ended ? process.exitCode() : -1;
        };
        const QStringList sound{"get", "youtu.be/abc123", "--no-transcript", "--audio", "--output-dir", studio.out};

        QCOMPARE(run({"browsers"}), 0);
        QVERIFY(output.isEmpty() && errors.contains("No browser"));
        QCOMPARE(run(sound + QStringList{"--browser", "firefox"}), 2);
        QVERIFY(errors.contains("no browser here is signed in"));

        browsers.firefox(config + "/mozilla/firefox/a1.default", browsers.login);
        browsers.firefox(config + "/zen/b2.Work", browsers.login);
        QCOMPARE(run({"browsers"}), 0);
        QCOMPARE(output, QByteArray("firefox\tFirefox\tdefault\nzen\tZen\tWork\n"));
        QCOMPARE(run({"browsers", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).array()[1].toObject().value("name").toString(), QString("zen"));
        QCOMPARE(run({"browsers", "firefox"}), 2);
        QCOMPARE(run(sound + QStringList{"--browser", "brave"}), 2);
        QVERIFY(errors.contains("\"firefox\", \"zen\""));

        QCOMPARE(run(sound + QStringList{"--browser", "zen"}), 0);
        const QByteArray cookies = "--cookies-from-browser firefox:" + config.toUtf8() + "/zen/b2.Work::none";
        QCOMPARE(read(studio.dir.filePath("bin/calls")).count(cookies), 2);
        QCOMPARE(run({"list", "https://www.youtube.com/playlist?list=WL"}), 1);
        QVERIFY(errors.contains("--browser NAME"));
        QJsonObject members{{"availability", "subscriber_only"}};
        studio.touch("list.jsonl", listed("a", "A") + listed("m", "M", members));
        const auto unavailable = [&] {
            return QJsonDocument::fromJson(output).object().value("videos").toArray()[1].toObject().value("unavailable").toString();
        };
        QCOMPARE(run({"list", "https://www.youtube.com/playlist?list=PL1", "--json"}), 0);
        QCOMPARE(unavailable(), QString("Members only"));
        QCOMPARE(run({"list", "https://www.youtube.com/playlist?list=PL1", "--json", "--browser", "zen"}), 0);
        QCOMPARE(unavailable(), QString());
        QCOMPARE(read(studio.dir.filePath("bin/calls")).count(cookies), 3);
    }

    void commandLineSearchesAndJoins() {
        QTemporaryDir dir;
        const QString list = dir.filePath("Kanal [UC1]");
        QVERIFY(QDir().mkpath(list));
        write(list + "/Eins [a].md", "---\ntitle: \"Eins\"\nchannel: \"Kanal\"\nurl: \"https://www.youtube.com/watch?v=S9K0c4mFcq8\"\npublished: 2026-12-01\n---\n\n"
                                     "**Ada** [00:12:34]\nDie Churn Rate sinkt.\n\n[00:13:00] Rate mal, was Churn ist.\n");
        write(list + "/Zwei [b].txt", "Ohne Zeiten: churn rate.\n");
        QProcess process;
        const auto run = [&](const QStringList &arguments) {
            if (process.isOpen()) {
                process.readAllStandardOutput();
                process.readAllStandardError();
            }
            process.start(OMATRANSCRIBE_BINARY, arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        const auto object = [&] { return QJsonDocument::fromJson(process.readAllStandardOutput()).object(); };
        for (const QStringList &wrong : {QStringList{"search"}, {"search", ""}, {"search", "x", "--limit", "0"}, {"search", "x", "--in", dir.filePath("none")},
                                         {"search", "x", "--nonsense"}, {"join"}, {"join", dir.filePath("none")}, {"join", list, "--max-tokens", "10"},
                                         {"join", list, list}})
            QCOMPARE(run(wrong), 2);

        QCOMPARE(run({"search", "churn", "rate", "--in", dir.path()}), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()),
                 "https://www.youtube.com/watch?v=S9K0c4mFcq8&t=754s\t00:12:34\tEins\tDie Churn Rate sinkt.\n"
                 "https://www.youtube.com/watch?v=S9K0c4mFcq8&t=780s\t00:13:00\tEins\tRate mal, was Churn ist.\n"
                     + list + "/Zwei [b].txt\t-\tZwei\tOhne Zeiten: churn rate.\n");
        QCOMPARE(run({"search", "churn", "rate", "--in", dir.path(), "--limit", "1"}), 0);
        QCOMPARE(process.readAllStandardOutput().count('\n'), 1);
        QVERIFY(process.readAllStandardError().contains("1 of 3"));
        // A phrase the shell took the quotes off.
        QCOMPARE(run({"search", "churn rate", "--in", list, "--json"}), 0);
        const QJsonObject found = object();
        QCOMPARE(found["passages"].toInt(), 2);
        const QJsonObject first = found["transcripts"][0].toObject(), passage = first["passages"][0].toObject();
        QCOMPARE(first["transcript"].toString(), list + "/Eins [a].md");
        QCOMPARE(passage["seconds"].toInt(), 754);
        QCOMPARE(passage["speaker"].toString(), QString("Ada"));
        QCOMPARE(passage["link"].toString(), QString("https://www.youtube.com/watch?v=S9K0c4mFcq8&t=754s"));
        QVERIFY(found["transcripts"][1]["url"].isNull() && found["transcripts"][1]["passages"][0]["seconds"].isNull());
        QCOMPARE(run({"search", "niemals", "--in", list}), 0);
        QVERIFY(process.readAllStandardOutput().isEmpty() && process.readAllStandardError().contains("Nobody"));

        QCOMPARE(run({"join", list}), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()), list + "/Kanal - complete.md\n");
        QVERIFY(process.readAllStandardError().startsWith("2 transcripts, about "));
        QVERIFY(read(list + "/Kanal - complete.md").contains("[00:12:34]"));
        QCOMPARE(run({"join", list, "--no-timestamps", "--json", "--max-tokens", "1000"}), 0);
        const QJsonObject joined = object();
        QVERIFY(joined["ok"].toBool() && joined["transcripts"].toInt() == 2 && joined["files"].toArray().size() == 1);
        QVERIFY(!read(list + "/Kanal - complete.md").contains("[00:12:34]"));
        QCOMPARE(run({"join", dir.path()}), 1);
        QVERIFY(process.readAllStandardError().contains("no transcripts"));
    }

    void commandLineNamesSpeakers() {
        QTemporaryDir dir;
        const Transcript transcript{"", {{0, 2000, "Eins.", 1, {}}, {2000, 4000, "Zwei.", 2, {}}, {4000, 6000, "Drei.", 3, {}}}, {}};
        const QString markdown = dir.filePath("t.md"), subtitles = dir.filePath("t.srt");
        const QByteArray original = spoken(transcript, TranscriptFormat::Markdown, true).toUtf8();
        QVERIFY(write(markdown, original) && write(subtitles, spoken(transcript, TranscriptFormat::Subtitles).toUtf8()));
        QProcess process;
        auto run = [&](const QStringList &arguments) {
            process.start(OMATRANSCRIBE_BINARY, QStringList{"speakers"} + arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        QCOMPARE(run({markdown}), 0);
        QCOMPARE(process.readAllStandardOutput(), QByteArray("A\nB\nC\n"));
        QCOMPARE(run({}), 2);
        QCOMPARE(run({subtitles}), 2);
        QCOMPARE(run({dir.filePath("t.pdf")}), 2);
        QCOMPARE(run({markdown, "--name", "A"}), 2);
        QCOMPARE(run({dir.filePath("none.md")}), 1);
        // A name that isn't there changes nothing at all.
        QCOMPARE(run({markdown, subtitles, "--name", "A=Ada", "--name", "X=Bo"}), 1);
        QVERIFY(process.readAllStandardError().contains("\"X\""));
        QCOMPARE(read(markdown), original);

        QCOMPARE(run({markdown, subtitles, "--name", "A=Ada", "--name", "C=B"}), 0);
        QCOMPARE(run({markdown}), 0);
        QCOMPARE(process.readAllStandardOutput(), QByteArray("Ada\nB\n"));
        QVERIFY(read(subtitles).contains("Ada: Eins.") && !read(subtitles).contains("C: "));

        // The main voice of many, with the files that belong together.
        const QString long1 = dir.filePath("1.md"), long2 = dir.filePath("2.md"), srt2 = dir.filePath("2.srt");
        const Transcript talk{"", {{0, 2000, QString(50, 'x'), 1, {}}, {2000, 4000, "Zwei.", 2, {}}}, {}};
        const TranscriptStyle style{"m", {"Speaker 1", "Speaker 2"}, true};
        for (const QString &path : {long1, long2})
            QVERIFY(write(path, render(TranscriptFormat::Markdown, {}, talk, style).toUtf8()));
        QVERIFY(write(srt2, render(TranscriptFormat::Subtitles, {}, talk, style).toUtf8()));
        QCOMPARE(run({srt2, markdown, long1, long2, "--main", "Ada"}), 0);
        QCOMPARE(process.readAllStandardOutput(), (long1 + '\n' + long2 + '\n' + srt2 + '\n').toUtf8());
        QVERIFY(read(srt2).contains("Ada: xxx") && read(long1).contains("**Ada**"));
        QCOMPARE(run({long1, "--main", " "}), 2);
        QCOMPARE(run({long1, "--main", "Bo", "--name", "Ada=Bo"}), 2);
        QCOMPARE(run({dir.filePath("none.md"), "--main", "Ada"}), 1);
    }

    void commandLineInstallsItsSkill() {
        QTemporaryDir home;
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("HOME", home.path());
        process.setProcessEnvironment(environment);
        auto run = [&](const QStringList &arguments) {
            process.start(OMATRANSCRIBE_BINARY, QStringList{"skill"} + arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        QCOMPARE(run({}), 0);
        const QByteArray text = process.readAllStandardOutput();
        QVERIFY(text.startsWith("---\nname: omatranscribe\n"));
        QCOMPARE(run({"remove"}), 2);

        const QString file = home.filePath(".agents/skills/omatranscribe/SKILL.md"), link = home.filePath(".claude/skills/omatranscribe");
        QCOMPARE(run({"install"}), 0);
        QCOMPARE(read(file), text);
        QVERIFY(!QFileInfo::exists(home.filePath(".claude"))); // someone without Claude Code
        // With it, linked there, and once more after an update.
        QVERIFY(QDir(home.path()).mkdir(".claude") && write(file, "old"));
        for (int time = 0; time < 2; ++time) {
            QCOMPARE(run({"install"}), 0);
            QCOMPARE(process.readAllStandardOutput(), (file + '\n' + link + '\n').toUtf8());
            QCOMPARE(read(link + "/SKILL.md"), text);
        }
        // Another skill of that name isn't replaced.
        QVERIFY(QFile::remove(link) && QDir(home.path()).mkpath(".claude/skills/omatranscribe"));
        QCOMPARE(run({"install"}), 1);
        QVERIFY(process.readAllStandardError().contains("left alone"));

        // What it tells agents to type exists.
        QProcess help;
        help.start(OMATRANSCRIBE_BINARY, {"--help"});
        QVERIFY(help.waitForFinished(15000));
        const QByteArray usage = help.readAllStandardOutput();
        static const QRegularExpression option("--[a-z][a-z-]+");
        for (auto it = option.globalMatch(QString::fromUtf8(text)); it.hasNext();) {
            const QByteArray name = it.next().captured().toUtf8();
            QVERIFY2(usage.contains(name) || name == "--help", name.constData());
        }
    }

    void commandLineManagesModels() {
        QTemporaryDir dir;
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_DATA_HOME", dir.path());
        process.setProcessEnvironment(environment);
        auto run = [&](const QStringList &arguments) {
            process.start(OMATRANSCRIBE_BINARY, QStringList{"models"} + arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        QCOMPARE(run({}), 0);
        const QByteArray list = process.readAllStandardOutput();
        QCOMPARE(list.count('\n'), 3);
        QCOMPARE(list.count("missing"), 3);
        QVERIFY(QDir(dir.path()).mkpath("omatranscribe/models"));
        const QString part = dir.filePath("omatranscribe/models/parakeet-ultra-Q8_0.gguf.part");
        QVERIFY(write(part, "half"));
        QCOMPARE(run({"remove", "parakeet"}), 0);
        QVERIFY(!QFile::exists(part));
        QCOMPARE(run({"remove"}), 2);
        QCOMPARE(run({"download", "nonsense"}), 2);
        QCOMPARE(run({"paint", "whisper"}), 2);
    }

    void commandLineKeepsModelsWhereItIsTold() {
        const QTemporaryDir dir;
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_DATA_HOME", dir.filePath("data"));
        environment.remove("OMATRANSCRIBE_MODELS");
        const auto run = [&](const QStringList &arguments) {
            process.setProcessEnvironment(environment);
            process.start(OMATRANSCRIBE_BINARY, arguments);
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        // A file of the right size counts as the model.
        QVERIFY(QDir(dir.path()).mkpath("named"));
        QFile model(dir.filePath("named/parakeet-ultra-Q8_0.gguf"));
        QVERIFY(model.open(QIODevice::WriteOnly) && model.resize(ModelStore(ModelStore::known(), dir.path()).model("parakeet").size));
        model.close();

        QCOMPARE(run({"models"}), 0);
        QCOMPARE(process.readAllStandardOutput().count("missing"), 3);
        for (const QStringList &arguments : {QStringList{"models", "--models-dir", dir.filePath("named")},
                                             {"--models-dir=" + dir.filePath("named"), "models"}}) {
            QCOMPARE(run(arguments), 0);
            QCOMPARE(process.readAllStandardOutput().count("installed"), 1);
        }
        environment.insert("OMATRANSCRIBE_MODELS", dir.filePath("named"));
        QCOMPARE(run({"models"}), 0);
        QCOMPARE(process.readAllStandardOutput().count("installed"), 1);
        // The option goes before the variable.
        QCOMPARE(run({"models", "--models-dir", dir.filePath("other")}), 0);
        QCOMPARE(process.readAllStandardOutput().count("missing"), 3);
        QCOMPARE(run({"models", "remove", "parakeet"}), 0);
        QVERIFY(!model.exists());
        QCOMPARE(run({"models", "--models-dir"}), 2);
    }

    void commandLineReportsProgressForPrograms() {
        Studio studio;
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("PATH", studio.dir.filePath("bin") + ':' + environment.value("PATH"));
        environment.insert("XDG_CACHE_HOME", studio.dir.filePath("cache"));
        environment.insert("XDG_STATE_HOME", studio.dir.filePath("state"));
        // No model is here, so nothing may get as far as needing one.
        environment.insert("XDG_DATA_HOME", studio.dir.filePath("data"));
        process.setProcessEnvironment(environment);
        const auto run = [&](const QStringList &arguments) {
            if (process.isOpen()) {
                process.readAllStandardOutput();
                process.readAllStandardError();
            }
            process.start(OMATRANSCRIBE_BINARY, arguments + QStringList{"--progress", "json"});
            return process.waitForFinished(15000) ? process.exitCode() : -1;
        };
        // Every line on stderr is an event; none at all if one of them isn't.
        QList<QJsonObject> events;
        const auto read = [&] {
            events.clear();
            for (const QByteArray &line : process.readAllStandardError().split('\n')) {
                if (line.isEmpty())
                    continue;
                const QJsonDocument event = QJsonDocument::fromJson(line);
                if (!event.isObject()) {
                    qWarning() << "not an event:" << line;
                    events.clear();
                    return;
                }
                events << event.object();
            }
        };
        const auto of = [&](const char *name, const char *key) {
            QStringList values;
            for (const QJsonObject &event : std::as_const(events))
                if (event.value("event").toString() == name)
                    values << event.value(key).toVariant().toString();
            return values;
        };
        const QStringList sound{"--no-transcript", "--audio", "--output-dir", studio.out};

        QCOMPARE(run(QStringList{"get", "youtu.be/abc123"} + sound), 0);
        read();
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()), studio.saved(".opus") + '\n');
        // How many of a stage there are depends on the time it takes.
        QStringList stages = of("stage", "stage");
        stages.removeDuplicates();
        QCOMPARE(stages, (QStringList{"looking", "downloading"}));
        QCOMPARE(of("stage", "index").count("1"), of("stage", "stage").size());
        QCOMPARE(of("stage", "total").count("1"), of("stage", "stage").size());
        QCOMPARE(of("video", "status"), QStringList{"saved"});
        QCOMPARE(events.last().value("files").toArray(), QJsonArray{studio.saved(".opus")});
        QVERIFY(events.last().value("error").isNull());
        QVERIFY(events.first().value("progress").isNull() && events.first().value("id").isNull());

        studio.list({"a", "b", "c"});
        const QString link = "https://www.youtube.com/playlist?list=PL1";
        QCOMPARE(run({"list", link}), 0);
        read();
        QCOMPARE(of("listing", "count").last(), QString("3"));
        QCOMPARE(process.readAllStandardOutput().count('\n'), 3);

        studio.touch("error-b", "ERROR: [youtube] b: Private video\n");
        QCOMPARE(run(QStringList{"get", link, "--all", "--json"} + sound), 1);
        read();
        QVERIFY(QJsonDocument::fromJson(process.readAllStandardOutput()).isObject());
        QCOMPARE(of("video", "status"), (QStringList{"saved", "failed", "saved"}));
        QCOMPARE(of("video", "index"), (QStringList{"1", "2", "3"}));
        QCOMPARE(of("video", "total"), (QStringList{"3", "3", "3"}));
        QCOMPARE(of("video", "error").at(1), QString("Private video"));
        QVERIFY(of("stage", "id").contains("c") && !of("stage", "id").contains(""));
        QVERIFY(of("note", "message").contains("Saved 2, 0 were already there, 1 failed"));

        // There, or done before and moved since.
        QCOMPARE(run(QStringList{"get", link, "--items", "1,3"} + sound), 0);
        read();
        QCOMPARE(of("video", "status"), (QStringList{"present", "present"}));
        QCOMPARE(of("video", "total"), (QStringList{"2", "2"}));
        QVERIFY(QDir().rename(studio.folder(), studio.dir.filePath("moved")));
        QCOMPARE(run(QStringList{"get", link, "--items", "3"} + sound), 0);
        read();
        QCOMPARE(of("video", "status"), QStringList{"done_before"});

        // What ends the run, and mistakes in the command.
        QCOMPARE(run(QStringList{"get", link, "--items", "7"} + sound), 1);
        read();
        QCOMPARE(of("error", "message"), QStringList{"The list has only 3 videos."});
        QCOMPARE(run({"get"}), 2);
        read();
        QCOMPARE(of("error", "message"), QStringList{"get takes a link or a file"});
        QCOMPARE(run({"speakers", "talk.md"}), 2);
        process.start(OMATRANSCRIBE_BINARY, {"models", "--progress", "xml"});
        QVERIFY(process.waitForFinished(15000));
        QCOMPARE(process.exitCode(), 2);

        // Ctrl+C ends it in order.
        QVERIFY(QFile::remove(studio.dir.filePath("bin/list.jsonl")));
        QVERIFY(QFile::remove(studio.saved(".opus")));
        studio.touch("hang");
        const int calls = studio.calls();
        process.start(OMATRANSCRIBE_BINARY, QStringList{"get", "youtu.be/abc123", "--progress=json"} + sound);
        QTRY_COMPARE_WITH_TIMEOUT(studio.calls(), calls + 2, 10000);
        ::kill(pid_t(process.processId()), SIGTERM);
        QVERIFY(process.waitForFinished(5000));
        QCOMPARE(process.exitCode(), 1);
        read();
        QCOMPARE(of("video", "error"), QStringList{"Stopped"});
        QCOMPARE(of("error", "message"), QStringList{"Stopped"});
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

    void themeKeepsTextReadable() {
        // Light paper with a yellow and a red made for blocks of color, and a
        // dark theme with colors that need nothing.
        const auto luminance = [](const QColor &color) {
            const auto linear = [](double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); };
            return .2126 * linear(color.redF()) + .7152 * linear(color.greenF()) + .0722 * linear(color.blueF());
        };
        const auto contrast = [&](const QColor &a, const QColor &b) {
            const double one = luminance(a), other = luminance(b);
            return (std::max(one, other) + .05) / (std::min(one, other) + .05);
        };
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("light/theme") && QDir(dir.path()).mkpath("dark/theme"));
        QVERIFY(write(dir.filePath("light/theme/colors.toml"),
                      "background = \"#eff1f5\"\nforeground = \"#4c4f69\"\nlighter_background = \"#dce0e8\"\n"
                      "light_foreground = \"#5c5f77\"\naccent = \"#1e66f5\"\nred = \"#d20f39\"\nyellow = \"#df8e1d\"\n"));
        QVERIFY(write(dir.filePath("dark/theme/colors.toml"),
                      "background = \"#101010\"\nforeground = \"#eeeeee\"\naccent = \"#88ccff\"\nred = \"#ff9999\"\n"));
        const Theme light(dir.filePath("light")), dark(dir.filePath("dark"));
        const QColor card = light.colors().value("lighter_background").value<QColor>();
        QVERIFY(contrast(light.colors().value("yellow").value<QColor>(), card) < 3);
        for (const QColor &text : {light.quietText(), light.accentText(), light.failureText(), light.warningText()})
            QVERIFY2(contrast(text, card) >= 4.4 && contrast(text, light.background()) >= 4.4, qPrintable(text.name()));
        // It stays a yellow, no more changed than it takes.
        QVERIFY(light.warningText().red() > light.warningText().blue() + 30);
        QCOMPARE(dark.accentText(), dark.accent());
        QCOMPARE(dark.failureText(), QColor("#ff9999"));
        QCOMPARE(dark.quietText(), dark.foreground()); // which that theme doesn't name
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
        const Browsers browsers;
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
        studio.transcriber.voices.turns = {{0, 2000, 1}, {2000, 4000, 2}};
        click(find("textBox"));
        QVERIFY(backend.text() && find("timestampsBox")->isEnabled());
        QVERIFY(find("modelChoice")->isVisible() && !find("resolutionChoice")->isVisible());
        QCOMPARE(find("modelChoice")->property("displayText").toString(), QString("Whisper turbo"));
        // The languages are those of the model.
        auto *language = find("languageChoice");
        QCOMPARE(language->property("count").toInt(), 101);
        QCOMPARE(language->property("displayText").toString(), QString("Automatic language"));
        backend.setLanguage("de");
        QCOMPARE(language->property("displayText").toString(), QString("Deutsch"));
        backend.setModel("parakeet");
        QCOMPARE(language->property("count").toInt(), 26);
        QCOMPARE(language->property("displayText").toString(), QString("Deutsch"));
        backend.setModel("whisper");
        backend.setLanguage("ja");
        backend.setModel("parakeet");
        QCOMPARE(language->property("displayText").toString(), QString("Automatic language"));
        backend.setModel("whisper");
        backend.setLanguage("fr");
        url->forceActiveFocus();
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

        QCOMPARE(studio.transcriber.hint, QString("fr"));
        backend.setLanguage({});

        studio.transcriber.wait = false;
        QTRY_COMPARE(backend.stage(), QString("Done"));
        QTRY_VERIFY(find("openButton")->isVisible());
        QCOMPARE(find("jobTitle")->property("text").toString(), QString("Ein 100% gutes Gespräch"));
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(QGuiApplication::clipboard()->text().contains("Guten Tag."));
        QCOMPARE(find("notice")->property("text").toString(), QString("Copied"));

        // Naming a speaker changes the files, and the same name twice makes one.
        QTRY_VERIFY(find("voiceName1") && find("voiceName1")->isVisible());
        auto *second = find("voiceName1");
        QCOMPARE(second->property("text").toString(), QString("Speaker 2"));
        second->forceActiveFocus();
        for (const char letter : QByteArray("Bo"))
            QTest::keyClick(window, letter);
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(read(studio.saved(".md")).contains("**Bo** [00:00:02]"));
        QVERIFY(read(studio.saved(".txt")).contains("] Bo: Wie geht es?"));
        QCOMPARE(find("voiceName1"), second); // still there to type in
        QCOMPARE(second->property("text").toString(), QString("Bo"));
        second->setProperty("text", "Speaker 1");
        QMetaObject::invokeMethod(second, "editingFinished");
        QVERIFY(read(studio.saved(".txt")).contains("Speaker 1: Guten Tag. Wie geht es?"));
        second->setProperty("text", "");
        QMetaObject::invokeMethod(second, "editingFinished");
        QCOMPARE(second->property("text").toString(), QString("Speaker 2"));

        // The models and what they take, from the end of their list or by key.
        auto *models = window->findChild<QObject *>("modelsDialog");
        auto *modelChoice = find("modelChoice");
        modelChoice->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(modelChoice->property("popup").value<QObject *>()->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_End);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(models->property("opened").toBool());
        QCOMPARE(modelChoice->property("currentIndex").toInt(), 0);
        QCOMPARE(backend.model(), QString("whisper"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!models->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(models->property("opened").toBool());
        auto *remove = item(models->property("contentItem").value<QQuickItem *>(), "model-parakeet");
        QVERIFY(remove);
        QCOMPARE(remove->property("text").toString(), QString("Remove"));
        click(remove);
        QVERIFY(!studio.models->isPresent("parakeet"));
        QCOMPARE(remove->property("text").toString(), QString("Download"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!models->property("visible").toBool());

        // A mistake is explained in the window.
        url->setProperty("text", "nonsense");
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(find("failure")->isVisible());
        QVERIFY(find("failure")->property("text").toString().contains("isn't a link"));

        // Browsers are looked for only when their list is opened.
        auto *logins = find("loginChoice"), *loginNote = find("loginNote");
        auto *loginList = logins->property("popup").value<QObject *>();
        browsers.firefox(Browsers::config("mozilla/firefox/a1.default"), browsers.login);
        QVERIFY(backend.logins().isEmpty() && !loginNote->isVisible());
        QCOMPARE(logins->property("displayText").toString(), QString("Without a login"));
        QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
        QTRY_VERIFY(loginList->property("opened").toBool());
        QCOMPARE(logins->property("count").toInt(), 2);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(backend.login(), QString("firefox"));
        QCOMPARE(logins->property("displayText").toString(), QString("Firefox"));
        QCOMPARE(loginNote->property("text").toString(), QString("Checking the login"));
        QTRY_COMPARE(backend.loginState(), QString("Good"));
        QVERIFY(loginNote->isVisible() && loginNote->property("text").toString().startsWith("Signed in."));
        QTRY_VERIFY(!loginList->property("visible").toBool());
        // Choosing it again checks it again.
        studio.touch("login-error", "ERROR: secretstorage not available\n");
        backend.setLogin("firefox");
        QTRY_COMPARE(backend.loginState(), QString("Bad"));
        QVERIFY(loginNote->property("text").toString().contains("python-secretstorage"));
        // One that was signed out since is no choice any more.
        QVERIFY(QDir(browsers.home.path()).removeRecursively());
        QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
        QTRY_VERIFY(loginList->property("opened").toBool());
        QCOMPARE(backend.login(), QString());
        QCOMPARE(logins->property("displayText").toString(), QString("Without a login"));
        QCOMPARE(loginNote->property("text").toString(), QString("No browser is signed in to YouTube."));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!loginList->property("visible").toBool());
        // What only a login opens says so.
        studio.touch("error", "ERROR: [youtube] abc123: Sign in to confirm your age\n");
        url->setProperty("text", "https://youtu.be/abc123");
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(find("failure")->property("text").toString(),
                     QString("Sign in to confirm your age. It may work with a login: choose a browser that is signed in to YouTube."));
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error")));

        // A playlist shows its videos first, all ticked.
        studio.list({"a", "b", "c"});
        studio.touch("error-b", "ERROR: [youtube] b: Private video\n");
        url->setProperty("text", "https://www.youtube.com/watch?v=S9K0c4mFcq8&list=PL1");
        QVERIFY(find("playlistBox")->isVisible()); // one of its videos, or all?
        url->setProperty("text", "https://www.youtube.com/playlist?list=PL1");
        QVERIFY(!find("playlistBox")->isVisible());
        QCOMPARE(start->property("text").toString(), QString("Start"));
        url->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QTRY_VERIFY(find("listCard")->isVisible());
        QVERIFY(!find("job")->isVisible());
        QCOMPARE(find("listTitle")->property("text").toString(), QString("Kurs: Teil/1"));
        QCOMPARE(find("folder")->property("text").toString(), Backend::shortPath(studio.folder()));
        QCOMPARE(start->property("text").toString(), QString("Start 3 videos"));
        QTRY_VERIFY(find("video2"));
        click(find("video2"));
        QCOMPARE(start->property("text").toString(), QString("Start 2 videos"));
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        for (const char letter : QByteArray("o c"))
            QTest::keyClick(window, letter);
        QTRY_COMPARE(backend.list()->shown(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(backend.list()->shown(), 3);
        // Another link has nothing to do with it, and the list waits.
        url->setProperty("text", "https://youtu.be/other");
        QCOMPARE(start->property("text").toString(), QString("Start"));
        url->setProperty("text", "https://www.youtube.com/playlist?list=PL1");

        // Finished videos make room, and stay in reach.
        studio.transcriber.answer.transcript.segments[0].text = QString(50, 'x') + '.';
        studio.transcriber.wait = true;
        backend.list()->setFinished(VideoList::Hidden);
        click(start);
        QTRY_COMPARE(backend.stage(), QString("Transcribing"));
        QTRY_VERIFY(find("totalText")->isVisible() && find("totalProgress")->isVisible());
        QCOMPARE(find("totalText")->property("text").toString(), QString("Video 1 of 2"));
        QCOMPARE(find("totalLeft")->property("text").toString(), QString("0%")); // nobody knows yet
        QCOMPARE(find("stageText")->property("text").toString(), QString("Transcribing"));
        studio.transcriber.wait = false;
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        QCOMPARE(backend.list()->shown(), 2);
        QVERIFY(!find("noVideos")->isVisible());
        backend.list()->setFilter("nothing");
        QTRY_VERIFY(find("noVideos")->isVisible());
        backend.list()->setFilter({});
        auto *finished = find("finishedChoice");
        QCOMPARE(finished->property("displayText").toString(), QString("Finished: hidden"));
        finished->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(backend.list()->finished(), VideoList::Last);
        QCOMPARE(backend.list()->placeOf(2), 0);

        // Who speaks in one of them.
        window->setHeight(1200);
        QTRY_COMPARE(window->contentItem()->height(), 1200);
        auto *voices = window->findChild<QObject *>("voicesDialog");
        QTRY_VERIFY(find("speakersOf2") && find("speakersOf2")->isVisible());
        QVERIFY(!find("speakersOf0")->isVisible());
        click(find("speakersOf2"));
        QTRY_VERIFY(voices->property("opened").toBool());
        auto *inDialog = voices->property("contentItem").value<QQuickItem *>();
        QCOMPARE(item(inDialog, "voiceName0")->property("text").toString(), QString("Speaker 1"));
        backend.nameVoice(0, "Ada & Bo");
        QVERIFY(!item(inDialog, "nameInAllButton")->isVisible()); // there is no other
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!voices->property("visible").toBool());
        QVERIFY(!find("voicesHint")->isVisible());
        backend.list()->setFinished(VideoList::InPlace);
        studio.transcriber.answer.transcript.segments[0].text = "Guten Tag.";

        QCOMPARE(find("summary")->property("text").toString(), QString("1 saved · 1 didn't work"));
        QCOMPARE(find("openButton")->property("text").toString(), QString("Open overview"));
        QVERIFY(!find("copyButton")->isVisible() && !find("voicesHint")->isVisible());
        QVERIFY(studio.has("a", ".txt"));
        // What failed is ticked for another try, and Stop goes by the pause too.
        QCOMPARE(backend.list()->tickedPlaces(), QList<int>{1});
        QVERIFY(QFile::remove(studio.dir.filePath("bin/error-b")));
        studio.transcriber.wait = true;
        click(start);
        QTRY_COMPARE(backend.stage(), QString("Transcribing"));
        QVERIFY(!find("totalText")->isVisible()); // one is no list to get through
        QCOMPARE(backend.list()->currentRow(), 1);
        backend.cancel();
        QTRY_COMPARE(backend.stage(), QString("Cancelled"));
        studio.transcriber.wait = false;
        QCOMPARE(backend.list()->tickedPlaces(), QList<int>{1});
        // Its audio had arrived, so without a transcript nothing is left to do.
        backend.setTranscript(false);
        backend.setAudio(true);
        QTRY_COMPARE(backend.list()->ticked(), 0);
        QVERIFY(!start->isEnabled());
        backend.setTranscript(true);
        QTRY_COMPARE(backend.list()->tickedPlaces(), QList<int>{1});

        // Loading it again shows what is new, and says so when it broke off.
        studio.list({"new", "a", "b", "c"});
        studio.touch("list-error", "ERROR: PL1 page 21: Unable to download API page: timed out\n");
        QVERIFY(!find("listIncomplete")->isVisible());
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QTRY_VERIFY(find("listIncomplete")->isVisible());
        QCOMPARE(backend.list()->total(), 4);
        QVERIFY(QFile::remove(studio.dir.filePath("bin/list-error")));
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QVERIFY(!find("listIncomplete")->isVisible());
        QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{0, 2, 3}));
        QVERIFY(find("reloadButton")->isVisible() && backend.voices().isEmpty());
        studio.list({"a", "b", "c"});

        // A list that takes long can be cut short, which asks nothing.
        studio.touch("hang-list");
        url->setProperty("text", "https://www.youtube.com/@kanal");
        url->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.stage(), QString("Listing"));
        QTRY_COMPARE(backend.list()->total(), 3);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Listed"), 3000);
        QVERIFY(start->isEnabled());

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, Qt::Key_F1);
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void windowTakesFiles() {
        Window w;
        QVERIFY(w.window);
        Studio &studio = w.studio;
        Backend &backend = w.backend;
        w.picker.answer = studio.out;
        backend.chooseFolder();
        const QString one = studio.record("100% #1? ä.wav"), two = studio.record("sub/two.wav"), broken = studio.dir.filePath("own/broken.mp3");
        QVERIFY(write(broken, "nothing"));
        auto *start = w.find("startButton"), *url = w.find("urlField");
        QVERIFY(w.find("filesHint")->isVisible() && w.find("transcriptBox")->isVisible() && w.find("loginChoice")->isVisible());

        // One goes into the field, and leaves nothing but the transcript to choose.
        w.picker.files = {one};
        backend.setTranscript(false);
        backend.setAudio(false);
        w.click(w.find("filesButton"));
        QCOMPARE(url->property("text").toString(), shortPath(one));
        QVERIFY(!w.find("transcriptBox")->isVisible() && !w.find("loginChoice")->isVisible());
        QVERIFY(w.find("markdownBox")->isVisible() && w.find("modelChoice")->isVisible());
        QVERIFY(w.text("resultText").contains("Your own files stay"));
        QVERIFY(start->isEnabled());
        backend.setMarkdown(false);
        QVERIFY(!start->isEnabled());
        backend.setMarkdown(true);
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        QCOMPARE(w.text("jobTitle"), QString("100% #1? ä"));
        QCOMPARE(backend.transcriptPaths().size(), 1);
        QCOMPARE(studio.files().size(), 1);
        url->setProperty("text", "https://youtu.be/abc123");
        QVERIFY(w.find("transcriptBox")->isVisible() && !start->isEnabled());
        backend.setTranscript(true);

        // Several are listed at once, by key as well, and the field is out of it.
        w.picker.files = {two, one, broken};
        QTest::keyClick(w.window, Qt::Key_L, Qt::ControlModifier);
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QCOMPARE(url->property("text").toString(), QString());
        QCOMPARE(w.text("listTitle"), QString("Chosen files"));
        QCOMPARE(w.text("startButton"), QString("Start 1 file")); // one is there, one is broken
        QCOMPARE(backend.list()->tickedPlaces(), QList<int>{0});
        QCOMPARE(w.find("folder")->property("text").toString(), shortPath(studio.out));
        QTest::keyClick(w.window, Qt::Key_R, Qt::ControlModifier);
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QCOMPARE(backend.list()->total(), 3);
        studio.transcriber.wait = true;
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE(backend.stage(), QString("Transcribing"));
        // Nothing gets in between.
        bool hinted = false;
        QCOMPARE(w.drop({QUrl::fromLocalFile(one)}, &hinted), Qt::IgnoreAction);
        QVERIFY(!hinted && url->property("text").toString().isEmpty());
        studio.transcriber.wait = false;
        QTRY_COMPARE(backend.stage(), QString("Done"));
        QCOMPARE(studio.files().size(), 2);

        // Dropped ones are never moved, whatever the file manager proposes.
        QCOMPARE(w.drop({QUrl::fromLocalFile(one)}, &hinted), Qt::CopyAction);
        QVERIFY(hinted && !w.find("dropHint")->isVisible());
        QCOMPARE(url->property("text").toString(), shortPath(one));
        QCOMPARE(w.text("startButton"), QString("Start"));
        QCOMPARE(w.drop({QUrl("https://youtu.be/abc123")}), Qt::CopyAction);
        QCOMPARE(url->property("text").toString(), QString("https://youtu.be/abc123"));
        QCOMPARE(w.drop({}), Qt::IgnoreAction);

        // A folder is a list with a name, and gets a folder of its own.
        QCOMPARE(w.drop({QUrl::fromLocalFile(studio.dir.filePath("own"))}), Qt::CopyAction);
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QCOMPARE(w.text("listTitle"), QString("own"));
        // Both were done before, one by one, and are here for the asking.
        QCOMPARE(w.text("startButton"), QString("Start 0 files"));
        QVERIFY(!start->isEnabled());
        auto *tick = w.find("tickChoice");
        QCOMPARE(tick->property("count").toInt(), 7);
        QVERIFY(QMetaObject::invokeMethod(tick, "activated", Q_ARG(int, 6)));
        QCOMPARE(w.text("startButton"), QString("Start 2 files"));
        QVERIFY(w.text("folder").contains("/own ["));
        backend.setLogin("nobody"); // is of no matter here
        w.click(start);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        QCOMPARE(w.text("summary"), QString("2 saved"));
        QVERIFY(w.find("openButton")->isVisible());
        QVERIFY(QFile::exists(one) && QFile::exists(two));
        QCOMPARE(studio.calls(), 0);

        // Files copied in a file manager and pasted.
        QGuiApplication::clipboard()->setText(one + '\n' + two);
        url->setProperty("text", "");
        url->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_V, Qt::ControlModifier);
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QCOMPARE(backend.list()->total(), 2);
        QCOMPARE(url->property("text").toString(), QString());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void windowTellsWhatWasDoneBefore() {
        Window w;
        QVERIFY(w.window);
        Studio &studio = w.studio;
        Backend &backend = w.backend;
        w.picker.answer = studio.out;
        backend.chooseFolder();
        backend.setKeepAudio(false);
        auto *url = w.find("urlField"), *before = w.find("before"), *start = w.find("startButton");
        const QString link = "https://www.youtube.com/watch?v=abc123";
        url->setProperty("text", link);
        QVERIFY(!before->isVisible());
        url->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        // What came of it is shown already.
        QVERIFY(!before->isVisible());
        url->setProperty("text", "https://www.youtube.com/watch?v=other");
        QVERIFY(!before->isVisible());
        backend.start(studio.record("eins.wav"));
        QTRY_VERIFY_WITH_TIMEOUT(!backend.running(), 10000);
        url->setProperty("text", link + ' ');
        QTRY_VERIFY(before->isVisible());
        QVERIFY2(w.text("beforeText").startsWith("Done before, on ") && w.text("beforeText").endsWith(" (MD), in " + shortPath(studio.out)),
                 qPrintable(w.text("beforeText")));
        {
            OpenedUrls opened;
            w.click(w.find("beforeButton"));
            QCOMPARE(opened.urls, QStringList{QUrl::fromLocalFile(studio.saved(".md")).toString()});
        }
        QVERIFY(start->isEnabled()); // it can be done again

        // In a list it isn't ticked, and says in which formats it was saved. All
        // of a channel is there to choose from, also with a link to one tab.
        const QJsonObject videos = onTab("videos"), shorts = onTab("shorts");
        studio.touch("list.jsonl", listed("abc123", "Alt", videos) + listed("new", "Neu", videos) + listed("s", "Kurz", shorts));
        url->setProperty("text", "https://www.youtube.com/@kanal/videos/");
        url->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Listed"), 10000);
        QVERIFY(read(studio.dir.filePath("bin/calls")).endsWith("/@kanal/videos https://www.youtube.com/@kanal/streams https://www.youtube.com/@kanal/shorts\n"));
        QVERIFY(!before->isVisible());
        QTRY_VERIFY(w.find("section-shorts") && w.find("section-shorts")->isVisible());
        QCOMPARE(w.text("section-videos"), QString("Videos · 2"));
        QCOMPARE(w.text("section-shorts"), QString("Shorts · 1"));
        QCOMPARE(backend.list()->tickedPlaces(), QList<int>{1});
        QTRY_VERIFY(w.find("formatsOf0") && w.find("formatsOf0")->isVisible());
        QCOMPARE(w.text("formatsOf0"), QString("MD"));
        QVERIFY(!w.find("formatsOf1")->isVisible() && !w.find("fileOf1")->isVisible());
        {
            OpenedUrls opened;
            w.click(w.find("fileOf0"));
            QCOMPARE(opened.urls.size(), 1);
            QCOMPARE(backend.list()->tickedPlaces(), QList<int>{1});
        }
        w.click(w.find("section-shorts"));
        QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{1, 2}));
        // A click on the row itself has it done again.
        w.click(w.find("video0"));
        QCOMPARE(backend.list()->tickedPlaces(), (QList<int>{0, 1, 2}));
        // Only Reload asks the site for all of it again.
        const auto asked = [&] { return read(studio.dir.filePath("bin/calls")).trimmed().split('\n').last(); };
        QTest::keyClick(w.window, Qt::Key_R, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!backend.running(), 10000);
        QVERIFY(asked().contains("--lazy-playlist") && !asked().contains("--playlist-items"));
        backend.start("https://www.youtube.com/@kanal");
        QCOMPARE(backend.stage(), QString("Listing"));
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Listed"), 10000);
        QVERIFY(asked().contains("--lazy-playlist") && asked().contains("--playlist-items 1:30 "));
        QCOMPARE(backend.list()->total(), 3);
        // As soon as it is started it is no longer done, whatever was before.
        backend.start("https://www.youtube.com/@kanal");
        QCOMPARE(backend.stage(), QString("LookingUp"));
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        QVERIFY(!backend.running());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void windowGoesOnWithAList() {
        Window w;
        QVERIFY(w.window);
        Studio &studio = w.studio;
        Backend &backend = w.backend;
        w.picker.answer = studio.out;
        backend.chooseFolder();
        auto *card = w.find("unfinished"), *url = w.find("urlField");
        QVERIFY(!card->isVisible());

        // Files that were stopped at are offered once their list is out of the way.
        const QStringList own{studio.record("eins.wav"), studio.record("zwei.wav")};
        w.picker.files = own;
        w.click(w.find("filesButton"));
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        studio.transcriber.wait = true;
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Transcribing"), 10000);
        // Escape closes what is open first, and only then stops the work.
        QTest::keyClick(w.window, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
        auto *search = w.window->findChild<QObject *>("searchDialog");
        QTRY_VERIFY(search->property("opened").toBool());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!search->property("visible").toBool());
        QCOMPARE(backend.stage(), QString("Transcribing"));
        backend.cancel();
        QTRY_COMPARE(backend.stage(), QString("Cancelled"));
        QVERIFY(!card->isVisible() && w.find("listCard")->isVisible());
        studio.transcriber.wait = false;
        const auto another = [&] {
            url->setProperty("text", "https://youtu.be/abc123");
            url->forceActiveFocus();
            QTest::keyClick(w.window, Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        };
        another();
        QTRY_VERIFY(card->isVisible());
        QCOMPARE(w.text("unfinishedText"), QString("Not finished: 0 of 2 files are done"));
        QVERIFY(!w.find("unfinishedLogin")->isVisible());

        // Enter goes on with it, but not in place of a link that is there.
        url->forceActiveFocus();
        backend.setTranscript(false);
        backend.setAudio(false);
        QTest::keyClick(w.window, Qt::Key_Return);
        QVERIFY(!backend.running());
        backend.setTranscript(true);
        url->setProperty("text", " ");
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Done"), 10000);
        QCOMPARE(w.text("summary"), QString("2 saved"));
        QCOMPARE(w.text("listTitle"), QString("Chosen files"));
        QCOMPARE(url->property("text").toString(), QString());
        QVERIFY(!card->isVisible() && backend.unfinished().isEmpty());

        // Thrown away, it stays away.
        const QStringList more{studio.record("drei.wav"), studio.record("vier.wav")};
        studio.transcriber.wait = true;
        backend.take(more);
        QTRY_COMPARE(backend.stage(), QString("Listed"));
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(backend.stage(), QString("Transcribing"), 10000);
        backend.cancel();
        QTRY_COMPARE(backend.stage(), QString("Cancelled"));
        studio.transcriber.wait = false;
        another();
        QTRY_VERIFY(card->isVisible());
        w.click(w.find("dismissButton"));
        QTRY_VERIFY(!card->isVisible());
        QVERIFY(QDir(studio.dir.filePath("unfinished")).entryList({"*.json"}, QDir::Files).isEmpty());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void windowSearchesTranscripts() {
        Window w;
        QVERIFY(w.window);
        w.picker.answer = w.studio.out;
        w.backend.chooseFolder();
        OpenedUrls opened;
        const QString list = w.studio.out + "/Kanal [UC1]";
        QVERIFY(QDir().mkpath(list));
        write(list + "/Eins [a].md", "---\ntitle: \"Eins & <b>\"\nurl: \"https://www.youtube.com/watch?v=S9K0c4mFcq8\"\npublished: 2026-12-01\n---\n\n"
                                     "**Ada** [00:12:34]\nDas Öl <i>trocknet</i> & hält.\n\n[00:13:00] Mehr Öl.\n");
        write(list + "/Zwei [b].md", "---\ntitle: \"Zwei\"\nfile: \"/own/zwei.mp4\"\n---\n\nEin Ölfleck.\n");

        w.click(w.find("searchButton"));
        auto *dialog = w.window->findChild<QObject *>("searchDialog");
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *inside = dialog->property("contentItem").value<QQuickItem *>();
        const auto status = [&] { return item(inside, "searchStatus")->property("text").toString(); };
        QVERIFY(status().startsWith("Finds the paragraphs"));
        QVERIFY(item(inside, "searchField")->hasActiveFocus());
        w.backend.search()->setText("öl");
        QTRY_COMPARE(status(), QString("3 passages · 2 transcripts"));
        const auto row = [&](int i, int role) { return w.backend.search()->data(w.backend.search()->index(i), role).toString(); };
        QCOMPARE(row(0, TranscriptSearch::TitleRole), QString("Eins & <b>"));
        QCOMPARE(row(0, TranscriptSearch::SpeakerRole), QString("Ada"));
        QCOMPARE(row(0, TranscriptSearch::PassageRole), QString("Das <b>Öl</b> &lt;i&gt;trocknet&lt;/i&gt; &amp; hält."));
        QCOMPARE(row(1, TranscriptSearch::TitleRole), QString());
        QCOMPARE(row(1, TranscriptSearch::TimeRole), QString("00:13:00"));
        QCOMPARE(row(2, TranscriptSearch::PublishedRole), QString());

        // By mouse and by key it leads to the video at that point, and to the
        // transcript where there is no video.
        QTRY_VERIFY(item(inside, "passage0"));
        w.click(item(inside, "passage0"));
        QCOMPARE(opened.urls, QStringList{"https://www.youtube.com/watch?v=S9K0c4mFcq8&t=754s"});
        w.click(item(inside, "transcriptOf0"));
        QCOMPARE(opened.urls.last(), QUrl::fromLocalFile(list + "/Eins [a].md").toString());
        item(inside, "searchField")->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Return);
        QTest::keyClick(w.window, Qt::Key_Down);
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(opened.urls.last(), QString("https://www.youtube.com/watch?v=S9K0c4mFcq8&t=780s"));
        QTest::keyClick(w.window, Qt::Key_Down);
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(opened.urls.last(), QUrl::fromLocalFile(list + "/Zwei [b].md").toString());
        QVERIFY(!item(inside, "transcriptOf2")->isVisible());
        for (int i = 0; i < 3; ++i)
            QTest::keyClick(w.window, Qt::Key_Up);
        QVERIFY(item(inside, "searchField")->hasActiveFocus());

        w.backend.search()->setText("nichts davon");
        QTRY_COMPARE(status(), QString("Nobody says that."));
        // What has come since is found when it is opened again.
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        write(list + "/Drei [c].md", "---\ntitle: \"Drei\"\n---\n\nHier fehlt nichts davon.\n");
        QTest::keyClick(w.window, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(status(), QString("1 passages · 1 transcripts").replace("passages", "passage").replace("transcripts", "transcript"));
        w.backend.search()->setText("n");
        QTRY_VERIFY(status().startsWith("Finds the paragraphs"));
        QTRY_COMPARE(w.backend.search()->rowCount(), 0);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void windowMakesOneFile() {
        Window w;
        QVERIFY(w.window);
        Studio &studio = w.studio;
        studio.list({"a", "b"});
        w.picker.answer = studio.out;
        w.backend.chooseFolder();
        OpenedUrls opened;
        auto *url = w.find("urlField");
        url->setProperty("text", "https://www.youtube.com/playlist?list=PL1");
        url->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(w.backend.stage(), QString("Listed"), 10000);
        QVERIFY(!w.find("joinButton")->isVisible()); // there is nothing yet
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(w.backend.stage(), QString("Done"), 10000);
        QVERIFY(w.find("joinButton")->isVisible());

        QTest::keyClick(w.window, Qt::Key_J, Qt::ControlModifier);
        auto *dialog = w.window->findChild<QObject *>("joinDialog");
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *inside = dialog->property("contentItem").value<QQuickItem *>();
        const auto text = [&](const char *name) { return item(inside, name)->property("text").toString(); };
        QTRY_COMPARE(text("joinStatus"), QString("2 transcripts"));
        QCOMPARE(w.backend.joiner()->choices().size(), 1);
        QVERIFY(item(inside, "joinChoice")->property("displayText").toString().startsWith("One file, about "));
        w.click(item(inside, "joinTimestamps"));
        QTRY_VERIFY(!w.backend.joiner()->busy());
        w.click(item(inside, "joinSave"));
        const QString name = "Kurs - Teil - 1 - complete.md";
        QTRY_COMPARE(text("joinStatus"), "Saved as 1 file:\n" + name);
        const QByteArray saved = read(studio.folder() + '/' + name);
        QVERIFY(saved.count("Guten Tag.") == 2 && !saved.contains("[00:00:00]"));
        QCOMPARE(text("joinSave"), QString("Open folder"));
        w.click(item(inside, "joinSave"));
        QCOMPARE(opened.urls, QStringList{QUrl::fromLocalFile(studio.folder()).toString()});
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // Where someone's own file is in the way, it says so in here.
        QVERIFY(write(studio.folder() + '/' + name, "Meine"));
        w.click(w.find("joinButton"));
        QTRY_COMPARE(text("joinStatus"), QString("2 transcripts"));
        w.click(item(inside, "joinSave"));
        QTRY_VERIFY(text("joinStatus").contains(name) && text("joinStatus").startsWith("Saving failed"));
        QCOMPARE(read(studio.folder() + '/' + name), QByteArray("Meine"));
        // It isn't taken for a video's file.
        QCOMPARE(w.backend.list()->done(), 2);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }
};

QTEST_MAIN(OmatranscribeTests)
#include "omatranscribe_tests.moc"
