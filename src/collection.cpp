#include "collection.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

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

CollectionReader::CollectionReader(const QString &ytDlp, QObject *parent) : QObject(parent), m_ytDlp(ytDlp) {}

void CollectionReader::start(const QString &url, const Login &login, int most) {
    if (running())
        return;
    m_collection = {};
    m_failure.clear();
    m_most = most;
    m_onlyLists = m_stopped = m_wantsLogin = false;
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

void CollectionReader::stop() {
    m_stopped = true;
    m_command.stop();
}
