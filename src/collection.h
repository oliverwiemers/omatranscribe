#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QDirIterator>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <atomic>
#include <memory>

#include "command.h"
#include "logins.h"
#include "videoinfo.h"

// A video as a playlist or a channel lists it, before it was looked up itself,
// or a file of one's own.
struct ListedVideo {
    // Private is one's own or shared with someone, Gone is private or deleted
    // for whoever asked, Silent is a file without sound.
    enum Obstacle { None, Live, Upcoming, Gone, Private, Members, Silent };

    QString id;
    QString title; // some sites list none
    QString url;           // or the path of the file
    qint64 durationMs = 0; // 0 when the list doesn't say, as with Shorts
    int section = 0;       // into Collection::sections
    Obstacle obstacle = None;

    // Whether it can be had, or with a login at least tried.
    bool canGet(bool withLogin) const { return obstacle == None || (withLogin && (obstacle == Private || obstacle == Members)); }
};

// A playlist, everything on a channel, or a folder. Without an id it is just
// some links or files.
struct Collection {
    QString id;
    QString title;
    QString channel;
    QString url;
    // What a channel splits its videos into: "videos", "streams" and "shorts";
    // one, of any name, for the rest.
    QStringList sections;
    QList<ListedVideo> videos;

    // Takes one line of yt-dlp's list; false when it has no new video in it.
    bool add(const QByteArray &json);
    // Takes what readFile() made of a file; false when it has the same already.
    bool add(const Probe &file);

private:
    QSet<QString> m_known;
};

// For keeping one in a file; false when that makes no sense.
QJsonObject toJson(const Collection &collection);
bool fromJson(const QJsonObject &from, Collection *collection);

// Brings a channel up to date with a look at the newest so many of each of its
// sections. False when there may be more new ones than that.
bool bringUpToDate(const Collection &known, const Collection &newest, int most, Collection *now);

// Whether the link is to a video as part of a playlist, so it can mean either.
bool isInPlaylist(const QString &url);

bool isYouTube(const QString &url);
// The id in a link to a YouTube video, or nothing.
QString youTubeId(const QString &url);
// "/@name" or "/channel/ID" in a link to a YouTube channel, or nothing.
QString channelOf(const QString &url);
// The links to all tabs of a channel, beginning with the one this link names; a
// single one if it names none, which yt-dlp takes as all. Nothing if it isn't a
// link to a YouTube channel.
QStringList channelTabs(const QString &url);

// Reads a list with yt-dlp, or files by itself. A big channel takes a minute,
// so the videos arrive a few at a time and can be used as they do.
class KnownLists;
class CollectionReader : public QObject {
    Q_OBJECT

public:
    explicit CollectionReader(const QString &ytDlp, QObject *parent = nullptr);
    ~CollectionReader() override;

    // At most the first this many, or all with 0. The url may be the path of a
    // folder, for all sound and video in it and in the folders it holds.
    void start(const QString &url, const Login &login = {}, int most = 0);
    // Also the other tabs of a channel, when the link is to one of them. One
    // that is known is only asked for what is new, unless it is to be read anew;
    // stopped at that, it is as it was. With most, one that isn't known is read
    // only that far; one that is comes whole, so that each video has the same
    // place whatever was asked for.
    void startWhole(const QString &url, const Login &login = {}, const KnownLists *lists = nullptr, bool anew = false, int most = 0);
    // Files, and what is in the folders among them.
    void startFiles(const QStringList &paths, int most = 0);
    // Has one that was read before, as if it had just arrived.
    void restore(const Collection &collection);
    // Keeps what has arrived, and ends.
    void stop();

    bool running() const { return m_command.running() || m_readingFiles; }
    const Collection &collection() const { return m_collection; }
    // Empty when there are videos, and the login was of use.
    QString failure() const { return m_failure; }
    // Why there may be more than what arrived, although nobody stopped it; empty
    // when that is all that was asked for.
    QString gap() const { return m_gap; }
    bool wantsLogin() const { return m_wantsLogin; }
    bool stopped() const { return m_stopped; }

signals:
    void grew();
    void ended();

private:
    void begin(int most);
    void read(const QStringList &urls, const Login &login);
    void readAll();
    // What was read is all there is; false when something is missing from it.
    bool keep();
    QString gapIn(bool ok, const QString &errors) const;
    // A look at the newest goes by itself only as far as it should.
    bool hasEnough() const { return m_most > 0 && !m_before && m_collection.videos.size() >= m_most; }
    void walk();
    void readFiles();
    void endFiles(const QString &failure = {});

    QString m_ytDlp;
    // The paths to look at, the folder it is in and what that has, and the files.
    QStringList m_paths, m_inFolder, m_files;
    std::unique_ptr<QDirIterator> m_folder;
    bool m_readingFiles = false;
    // How many files were given to a thread, and how many of them were taken
    // back in their order; those that are done before their turn wait here.
    qsizetype m_begun = 0, m_taken = 0;
    QHash<qsizetype, Probe> m_ready;
    // For the threads that read these files: what they find is of no use anymore.
    std::shared_ptr<std::atomic<bool>> m_abandoned;
    int m_most = 0;
    bool m_onlyLists = false, m_stopped = false, m_wantsLogin = false;
    Collection m_collection;
    // For a channel: its tabs, where it is kept, and what it was like while
    // only its newest videos are looked at.
    QStringList m_tabs;
    Login m_login;
    const KnownLists *m_lists = nullptr;
    std::unique_ptr<Collection> m_before;
    QDateTime m_whole;
    QString m_failure, m_gap;
    Command m_command;
    // Last, so that it is gone first: its threads report to all of the above.
    QThreadPool m_pool;
};
