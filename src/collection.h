#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>

#include "command.h"
#include "logins.h"

// A video as a playlist or a channel lists it, before it was looked up itself.
struct ListedVideo {
    // Private is one's own or shared with someone, Gone is private or deleted
    // for whoever asked.
    enum Obstacle { None, Live, Upcoming, Gone, Private, Members };

    QString id;
    QString title; // some sites list none
    QString url;
    qint64 durationMs = 0; // 0 when the list doesn't say, as with Shorts
    int section = 0;       // into Collection::sections
    Obstacle obstacle = None;

    // Whether it can be had, or with a login at least tried.
    bool canGet(bool withLogin) const { return obstacle == None || (withLogin && (obstacle == Private || obstacle == Members)); }
};

// A playlist, or everything on a channel. Without an id it is just some links.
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

private:
    QSet<QString> m_known;
};

// Whether the link is to a video as part of a playlist, so it can mean either.
bool isInPlaylist(const QString &url);

bool isYouTube(const QString &url);
// The id in a link to a YouTube video, or nothing.
QString youTubeId(const QString &url);

// Reads a list with yt-dlp. A big channel takes a minute, so the videos arrive
// a few at a time and can be used as they do.
class CollectionReader : public QObject {
    Q_OBJECT

public:
    explicit CollectionReader(const QString &ytDlp, QObject *parent = nullptr);

    // At most the first this many, or all with 0.
    void start(const QString &url, const Login &login = {}, int most = 0);
    // Keeps what has arrived, and ends.
    void stop();

    bool running() const { return m_command.running(); }
    const Collection &collection() const { return m_collection; }
    // Empty when there are videos, and the login was of use.
    QString failure() const { return m_failure; }
    bool wantsLogin() const { return m_wantsLogin; }
    bool stopped() const { return m_stopped; }

signals:
    void grew();
    void ended();

private:
    QString m_ytDlp;
    int m_most = 0;
    bool m_onlyLists = false, m_stopped = false, m_wantsLogin = false;
    Collection m_collection;
    QString m_failure;
    Command m_command;
};
