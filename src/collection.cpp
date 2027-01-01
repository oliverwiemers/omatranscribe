#include "collection.h"

#include <QCollator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>

#include "knownlists.h"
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
    // A page must not pass a file of this machine off as one of its videos.
    if (isLocal(video.url))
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
            static const QRegularExpression tab("(/(videos|streams|shorts|featured))?/*(\\?.*)?$");
            url.remove(tab);
        }
        if (title.isEmpty())
            title = id;
    }
    // It ends like the link that was given, so maybe with a slash.
    const QString section = QUrl(text("playlist_webpage_url")).path().section('/', -1, -1, QString::SectionSkipEmpty);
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

QJsonObject toJson(const Collection &collection) {
    QJsonArray videos;
    for (const ListedVideo &video : collection.videos)
        videos << QJsonArray{video.id, video.title, video.url, video.durationMs, video.section, int(video.obstacle)};
    return {{"id", collection.id},
            {"title", collection.title},
            {"channel", collection.channel},
            {"url", collection.url},
            {"sections", QJsonArray::fromStringList(collection.sections)},
            {"videos", videos}};
}

bool fromJson(const QJsonObject &from, Collection *collection) {
    *collection = {};
    collection->id = from.value("id").toString();
    collection->title = from.value("title").toString();
    collection->channel = from.value("channel").toString();
    collection->url = from.value("url").toString();
    for (const QJsonValue &section : from.value("sections").toArray())
        collection->sections << section.toString();
    for (const QJsonValue &each : from.value("videos").toArray()) {
        const QJsonArray video = each.toArray();
        // A file someone changed must not lead out of the lists.
        const int section = video.at(4).toInt(), obstacle = video.at(5).toInt();
        if (section < 0 || section >= collection->sections.size() || obstacle < 0 || obstacle > ListedVideo::Silent)
            return false;
        collection->videos << ListedVideo{video.at(0).toString(), video.at(1).toString(), video.at(2).toString(),
                                          qint64(video.at(3).toDouble()), section, ListedVideo::Obstacle(obstacle)};
    }
    return true;
}

namespace {

// How many of the known ones a look at the newest has covered. Those that are
// in both come in the same order, but for a few that were moved to the top, so
// it goes by the most that do. None is taken to be so far apart from the one
// before that it would need more deleted in between than were looked at.
qsizetype reach(const QList<ListedVideo> &top, const QList<ListedVideo> &known, int most) {
    QHash<QString, qsizetype> placeOf;
    for (qsizetype i = 0; i < known.size(); ++i)
        placeOf[known[i].id] = i;
    struct Row {
        qsizetype end;
        int length;
    };
    QList<Row> rows;
    Row best{-1, 0};
    for (const ListedVideo &video : top) {
        const qsizetype place = placeOf.value(video.id, -1);
        if (place < 0)
            continue;
        Row row{place, place < most ? 1 : 0};
        for (const Row &before : std::as_const(rows))
            if (before.end < place && place - before.end <= most)
                row.length = std::max(row.length, before.length + 1);
        if (row.length == 0)
            continue;
        rows << row;
        if (row.length > best.length || (row.length == best.length && row.end < best.end))
            best = row;
    }
    return best.end + 1;
}

} // namespace

bool bringUpToDate(const Collection &known, const Collection &newest, int most, Collection *now) {
    *now = newest;
    now->videos.clear();
    QHash<QString, QString> sectionOf;
    for (const ListedVideo &video : known.videos) {
        const QString section = known.sections[video.section];
        sectionOf[video.id] = section;
        if (!now->sections.contains(section))
            now->sections << section;
    }
    for (int section = 0; section < now->sections.size(); ++section) {
        const auto of = [&](const Collection &collection) {
            QList<ListedVideo> videos;
            for (const ListedVideo &video : collection.videos)
                if (collection.sections[video.section] == now->sections[section])
                    videos << video;
            return videos;
        };
        const QList<ListedVideo> top = of(newest);
        QList<ListedVideo> rest = of(known);
        QSet<QString> ids;
        for (const ListedVideo &video : top)
            ids << video.id;
        const auto isNew = std::count_if(top.begin(), top.end(), [&](const ListedVideo &video) { return !sectionOf.contains(video.id); });
        if (top.size() < most) {
            // That is all of them.
            rest.clear();
        } else if (isNew == top.size()) {
            return false;
        } else {
            // One that is missing between two that are there was deleted.
            rest.remove(0, reach(top, rest, most));
        }
        rest.removeIf([&](const ListedVideo &video) { return ids.contains(video.id); });
        for (ListedVideo video : top + rest) {
            // It is in one section only, as when all is read.
            if (sectionOf.value(video.id, now->sections[section]) != now->sections[section])
                continue;
            // By now it is over, or out.
            if (!ids.contains(video.id) && (video.obstacle == ListedVideo::Live || video.obstacle == ListedVideo::Upcoming))
                video.obstacle = ListedVideo::None;
            video.section = section;
            now->videos << video;
        }
    }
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

namespace {

QRegularExpressionMatch matchChannel(const QString &url) {
    static const QRegularExpression channel("^(/@[^/]+|/(?:channel|c|user)/[^/]+)(?:/(videos|streams|shorts|featured))?/*$");
    return channel.match(isYouTube(url) ? QUrl(url).path(QUrl::FullyEncoded) : QString());
}

// How many of each tab tell what is new: as many as YouTube gives at a time.
constexpr int kNewest = 30;

} // namespace

QString channelOf(const QString &url) { return matchChannel(url).captured(1); }

QStringList channelTabs(const QString &url) {
    const QRegularExpressionMatch match = matchChannel(url);
    if (!match.hasMatch())
        return {};
    const QUrl link(url);
    const QString base = link.scheme() + "://" + link.authority() + match.captured(1), named = match.captured(2);
    // "featured" is what a browser says for the channel's front page.
    if (named.isEmpty() || named == "featured")
        return {base};
    QStringList tabs{base + '/' + named};
    for (const char *tab : {"videos", "streams", "shorts"})
        if (named != QLatin1String(tab))
            tabs << base + '/' + QLatin1String(tab);
    return tabs;
}

CollectionReader::CollectionReader(const QString &ytDlp, QObject *parent) : QObject(parent), m_ytDlp(ytDlp) {
    // Whatever the processor has: mostly they wait for the disk.
    m_pool.setMaxThreadCount(12);
}

CollectionReader::~CollectionReader() {
    if (m_abandoned)
        *m_abandoned = true;
    m_pool.clear();
}

void CollectionReader::begin(int most) {
    m_collection = {};
    m_failure.clear();
    m_gap.clear();
    m_most = most;
    m_tabs.clear();
    m_lists = nullptr;
    m_before.reset();
    m_abandoned.reset();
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
            m_begun = m_taken = 0;
            m_abandoned = std::make_shared<std::atomic<bool>>(false);
            return readFiles();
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

// Several at once, for a disk that has to fetch them first. They are taken in
// their order all the same, so that of two that are alike the same one stays.
void CollectionReader::readFiles() {
    const auto wanted = [this] { return m_most > 0 ? m_most - m_collection.videos.size() : m_files.size(); };
    while (wanted() > 0 && m_ready.contains(m_taken)) {
        if (m_collection.add(m_ready.take(m_taken++)))
            emit grew();
        if (m_stopped)
            return; // stop() sees to the end
    }
    if (wanted() <= 0 || m_taken == m_files.size())
        return endFiles();
    // Enough that no thread has to wait for this one.
    const qsizetype most = std::min<qsizetype>(wanted(), 4 * m_pool.maxThreadCount());
    for (; m_begun < m_files.size() && m_begun - m_taken < most; ++m_begun)
        m_pool.start([this, place = m_begun, path = m_files[m_begun], abandoned = m_abandoned] {
            const Probe file = readFile(path, *abandoned);
            if (*abandoned)
                return;
            QMetaObject::invokeMethod(
                this,
                [this, place, file, abandoned] {
                    if (*abandoned)
                        return;
                    // Known by now, so this doesn't load anything.
                    if (!canReadFiles())
                        return endFiles(tr("%1 isn't installed.").arg("ffmpeg"));
                    m_ready.insert(place, file);
                    readFiles();
                },
                Qt::QueuedConnection);
        });
}

void CollectionReader::endFiles(const QString &failure) {
    if (m_abandoned)
        *m_abandoned = true;
    m_pool.clear();
    m_ready.clear();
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
    read({url}, login);
}

void CollectionReader::startWhole(const QString &url, const Login &login, const KnownLists *lists, bool anew, int most) {
    const QStringList tabs = channelTabs(url);
    if (tabs.isEmpty())
        return start(url, login, most);
    if (running())
        return;
    begin(most);
    m_tabs = tabs;
    m_login = login;
    m_lists = lists;
    m_before = std::make_unique<Collection>();
    // The very newest are in the same places in both, and there sooner like this.
    const bool fewest = most > 0 && most <= kNewest;
    if (anew || fewest || !lists || !lists->read(url, m_before.get(), &m_whole))
        m_before.reset();
    readAll();
}

void CollectionReader::readAll() {
    m_collection = {};
    // The first kind is what is meant, also when the channel has none of it.
    if (m_tabs.size() > 1)
        m_collection.sections << m_tabs.first().section('/', -1);
    if (!m_before)
        m_whole = QDateTime::currentDateTime();
    read(m_tabs, m_login);
}

// The exit code alone doesn't tell: yt-dlp also fails for a tab that a channel
// doesn't have, which hides nothing, and only warns when YouTube keeps sending
// half a page, after which it leaves out the rest of the tab. What it tried
// again with success is no gap.
QString CollectionReader::gapIn(bool ok, const QString &errors) const {
    bool lacksTab = false;
    for (const QString &line : errors.split('\n')) {
        if (line.startsWith("ERROR: ") && line.contains("does not have a"))
            lacksTab = true;
        else if (line.startsWith("ERROR: "))
            return ytDlpError(line);
        else if (line.contains("Incomplete data received. Giving up"))
            return line.section("] ", -1);
    }
    if (m_command.wasKilled())
        return tr("yt-dlp ended before it was done.");
    if (ok || (lacksTab && !errors.contains("Traceback (most recent call last)")))
        return {};
    const QString last = ytDlpError(errors);
    return lacksTab || last.isEmpty() ? tr("yt-dlp ended before it was done.") : last;
}

bool CollectionReader::keep() {
    if (!m_gap.isEmpty())
        return false;
    if (m_before) {
        Collection now;
        if (!bringUpToDate(*m_before, m_collection, kNewest, &now))
            return false;
        m_collection = now;
    }
    // As many as were asked for may not be all.
    if (m_lists && (m_before || !hasEnough()))
        m_lists->write(m_tabs.first(), m_collection, m_whole);
    return true;
}

void CollectionReader::read(const QStringList &urls, const Login &login) {
    m_gap.clear();
    const QString url = urls.first();
    QStringList arguments = ytDlpBasics() + loginArguments(login, url) + QStringList{"--yes-playlist", "--flat-playlist", "--lazy-playlist", "-j"};
    if (m_before)
        arguments << "--playlist-items" << QString("1:%1").arg(kNewest);
    m_command.start(
        m_ytDlp, arguments + QStringList{"--"} + urls,
        [this, url, login](bool ok, const QByteArray &, const QString &errors) {
            // Stopped by whoever asked, or here because that was enough.
            if (!m_stopped && !hasEnough())
                m_gap = gapIn(ok, errors);
            const bool isGood = !m_stopped && loginProblem(login, errors).isEmpty();
            if (m_before && !isGood)
                m_collection = *m_before;
            const bool some = !m_collection.videos.isEmpty();
            if (some && isGood && !m_tabs.isEmpty() && !keep() && m_before) {
                m_before.reset();
                return readAll();
            }
            if (m_before && some)
                emit grew();
            m_before.reset();
            if (m_stopped)
                m_failure = m_collection.videos.isEmpty() ? tr("Stopped") : QString();
            else if (const QString problem = loginProblem(login, errors); !problem.isEmpty())
                m_failure = problem;
            // What did arrive can be used, whatever is missing.
            else if (!m_collection.videos.isEmpty())
                m_failure.clear();
            else if (m_onlyLists)
                m_failure = tr("This page lists playlists. Paste the link of one of them.");
            else if (errors.contains("ERROR: "))
                m_failure = ytDlpError(errors);
            else if (!m_gap.isEmpty())
                m_failure = m_gap;
            else
                m_failure = tr("There are no videos on this page.");
            m_wantsLogin = !m_failure.isEmpty() && !m_stopped && !login && ::wantsLogin(url, errors);
            emit ended();
        },
        [this](const QByteArray &line) {
            if (hasEnough())
                return;
            // The "Playlists" tab of a channel.
            if (line.contains("\"ie_key\": \"YoutubeTab\""))
                m_onlyLists = true;
            else if (m_collection.add(line) && !m_before)
                emit grew();
            if (hasEnough())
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
    // Without waiting for the threads, which may be held up by a slow disk.
    if (m_readingFiles && m_abandoned && !m_abandoned->exchange(true))
        QTimer::singleShot(0, this, [this] { endFiles(); });
}
