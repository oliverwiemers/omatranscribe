#include "collection.h"

#include <QCollator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>

#include "localfiles.h"
#include "ytdlp.h"

bool Collection::add(const QByteArray &json) {
    const QJsonObject entry = QJsonDocument::fromJson(json).object();
    const auto text = [&](const char *key) { return entry.value(QLatin1String(key)).toString().simplified(); };

    ListedVideo video;
    video.id = text("id");
    video.url = text("webpage_url");
    if (video.url.isEmpty())
        video.url = text("url");
    // A playlist can hold a video twice, which is no reason to get it twice.
    if (video.id.isEmpty() || video.url.isEmpty() || m_known.contains(video.id) || m_known.contains(video.url))
        return false;
    m_known << video.id << video.url;

    if (videos.isEmpty()) {
        id = text("playlist_id");
        title = text("playlist_title");
        channel = text("playlist_channel");
        if (channel.isEmpty())
            channel = text("playlist_uploader");
        url = text("playlist_webpage_url");
        // A channel comes as one list for each of its tabs, all with its own id
        // and named "Channel - Videos" and so on.
        if (const QString channelId = text("playlist_channel_id"); !id.isEmpty() && id == channelId) {
            if (const QString handle = text("playlist_uploader_id"); !handle.isEmpty())
                id = handle;
            title = channel;
            static const QRegularExpression tab("/(videos|streams|shorts|featured)$");
            url.remove(tab);
        }
        if (title.isEmpty())
            title = id;
    }
    const QString section = text("playlist_webpage_url").section('/', -1);
    video.section = int(sections.indexOf(section));
    if (video.section < 0) {
        video.section = int(sections.size());
        sections << section;
    }

    video.title = text("title");
    video.durationMs = qint64(entry.value("duration").toDouble() * 1000);
    const QString live = text("live_status"), availability = text("availability");
    if (live == "is_live")
        video.obstacle = ListedVideo::Live;
    else if (live == "is_upcoming")
        video.obstacle = ListedVideo::Upcoming;
    else if (availability == "subscriber_only" || availability == "premium_only")
        video.obstacle = ListedVideo::Members;
    else if (video.title == "[Private video]" || video.title == "[Deleted video]")
        video.obstacle = ListedVideo::Gone;
    else if (availability == "private")
        video.obstacle = ListedVideo::Private;
    videos << video;
    return true;
}

bool Collection::add(const Probe &file) {
    const VideoInfo &info = file.video;
    // A copy has the same id. One that can't be read has none, and is shown.
    if (m_known.contains(info.url) || (!info.id.isEmpty() && m_known.contains(info.id)))
        return false;
    m_known << info.url << info.id;
    if (sections.isEmpty())
        sections << QString();
    videos << ListedVideo{info.id, info.title, info.url, info.durationMs, 0,
                          file.problem == Probe::None ? ListedVideo::None : ListedVideo::Silent};
    return true;
}

bool isInPlaylist(const QString &url) {
    const QUrl link(url);
    const QString list = QUrlQuery(link).queryItemValue("list");
    // The mixes YouTube makes up ("RD…") aren't lists yt-dlp can read.
    return !list.isEmpty() && !list.startsWith("RD") && !youTubeId(url).isEmpty();
}

bool isYouTube(const QString &url) {
    static const QRegularExpression host("^(?:(?:[\\w-]+\\.)?youtube(?:-nocookie)?\\.com|youtu\\.be)$");
    return host.match(QUrl(url).host()).hasMatch();
}

QString youTubeId(const QString &url) {
    static const QRegularExpression id("^[\\w-]{11}$"), path("^/(?:shorts|live|embed|v)/([\\w-]{11})$"), shortPath("^/([\\w-]{11})$");
    const QUrl link(url);
    if (link.host() == "youtu.be")
        return shortPath.match(link.path()).captured(1);
    if (!isYouTube(url))
        return {};
    const QString named = QUrlQuery(link).queryItemValue("v");
    return id.match(named).hasMatch() ? named : path.match(link.path()).captured(1);
}

CollectionReader::CollectionReader(const QString &ytDlp, const QString &ffprobe, QObject *parent)
    : QObject(parent), m_ytDlp(ytDlp), m_ffprobe(ffprobe) {}

void CollectionReader::begin(int most) {
    m_collection = {};
    m_failure.clear();
    m_most = most;
    m_onlyLists = m_stopped = m_wantsLogin = false;
}

void CollectionReader::startFiles(const QStringList &paths, int most) {
    if (running())
        return;
    begin(most);
    m_paths = paths;
    m_files.clear();
    m_readingFiles = true;
    // A folder on its own is a list with a name, like a playlist.
    if (paths.size() == 1 && QFileInfo(paths.first()).isDir()) {
        m_collection.id = folderId(paths.first());
        m_collection.title = QFileInfo(paths.first()).fileName();
        m_collection.url = paths.first();
    }
    QTimer::singleShot(0, this, &CollectionReader::walk);
}

// A few at a time, because someone may well drop their whole home folder.
void CollectionReader::walk() {
    QElapsedTimer time;
    time.start();
    while (!m_stopped && time.elapsed() < 20) {
        if (m_folder && m_folder->hasNext()) {
            const QString path = m_folder->next();
            if (looksLikeMedia(path))
                m_inFolder << path;
        } else if (m_folder) {
            // "Part 2" comes before "Part 10", and what is in one folder stays
            // together.
            QCollator order;
            order.setNumericMode(true);
            std::sort(m_inFolder.begin(), m_inFolder.end(), [&](const QString &a, const QString &b) {
                const int folders = order.compare(a.section('/', 0, -2), b.section('/', 0, -2));
                return (folders ? folders : order.compare(a, b)) < 0;
            });
            m_files << m_inFolder;
            m_folder.reset();
        } else if (m_paths.isEmpty()) {
            return QStandardPaths::findExecutable(m_ffprobe).isEmpty() ? endFiles(tr("%1 isn't installed.").arg("ffmpeg")) : nextFile();
        } else if (const QString path = m_paths.takeFirst(); QFileInfo(path).isDir()) {
            m_inFolder.clear();
            m_folder = std::make_unique<QDirIterator>(path, QDir::Files, QDirIterator::Subdirectories);
        } else {
            m_files << path;
        }
    }
    if (m_stopped)
        return endFiles();
    QTimer::singleShot(0, this, &CollectionReader::walk);
}

void CollectionReader::nextFile() {
    if (m_stopped || m_files.isEmpty() || (m_most > 0 && m_collection.videos.size() >= m_most))
        return endFiles();
    const QString path = m_files.takeFirst();
    m_command.start(m_ffprobe, ffprobeArguments(path), [this, path](bool, const QByteArray &output, const QString &) {
        if (!m_stopped && m_collection.add(readFileProbe(output, path)))
            emit grew();
        nextFile();
    });
}

void CollectionReader::endFiles(const QString &failure) {
    m_folder.reset();
    m_readingFiles = false;
    m_failure = !failure.isEmpty()                 ? failure
        : !m_collection.videos.isEmpty()           ? QString()
        : m_stopped                                ? tr("Stopped")
                                                   : tr("There are no audio or video files in this folder.");
    emit ended();
}

void CollectionReader::start(const QString &url, const Login &login, int most) {
    if (isLocal(url))
        return startFiles({url}, most);
    if (running())
        return;
    begin(most);
    const QStringList arguments = ytDlpBasics() + loginArguments(login, url)
        + QStringList{"--yes-playlist", "--flat-playlist", "--lazy-playlist", "-j", "--", url};
    m_command.start(
        m_ytDlp, arguments,
        [this, url, login](bool, const QByteArray &, const QString &errors) {
            if (m_stopped)
                m_failure = m_collection.videos.isEmpty() ? tr("Stopped") : QString();
            else if (const QString problem = loginProblem(login, errors); !problem.isEmpty())
                m_failure = problem;
            // One tab of a channel can fail and the others not.
            else if (!m_collection.videos.isEmpty())
                m_failure.clear();
            else if (m_onlyLists)
                m_failure = tr("This page lists playlists. Paste the link of one of them.");
            else if (errors.contains("ERROR: "))
                m_failure = ytDlpError(errors);
            else
                m_failure = tr("There are no videos on this page.");
            m_wantsLogin = !m_failure.isEmpty() && !m_stopped && !login && ::wantsLogin(url, errors);
            emit ended();
        },
        [this](const QByteArray &line) {
            if (m_most > 0 && m_collection.videos.size() >= m_most)
                return;
            // The "Playlists" tab of a channel.
            if (line.contains("\"ie_key\": \"YoutubeTab\""))
                m_onlyLists = true;
            else if (m_collection.add(line))
                emit grew();
            if (m_most > 0 && m_collection.videos.size() >= m_most)
                m_command.stop();
        });
}

void CollectionReader::restore(const Collection &collection) {
    if (running())
        return;
    begin(0);
    m_collection = collection;
    emit grew();
}

void CollectionReader::stop() {
    m_stopped = true;
    m_command.stop();
}
