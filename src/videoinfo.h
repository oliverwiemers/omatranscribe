#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

struct Chapter {
    qint64 startMs = 0;
    QString title;
};

struct VideoInfo {
    QString id;
    QString title;
    QString channel;
    QString url; // or the path of a file of one's own
    QString published; // ISO date, empty when unknown
    QString language;  // short code of the spoken language, empty when unknown
    qint64 durationMs = 0;
    int resolution = 0; // of the picture that was asked for, like 1080; 0 without one
    QList<Chapter> chapters;
};

// What yt-dlp says about a link, or ffprobe about a file.
struct Probe {
    enum Problem { None, Unreadable, Collection, Live, Silent };
    Problem problem = Unreadable;
    VideoInfo video;
    bool inPieces = false; // comes as many small files, not as one or two
};

Probe readProbe(const QByteArray &json);

// The link in what was typed or pasted, or nothing when it isn't one.
QString normalizedUrl(const QString &text);

// A title that is safe as part of a file name, and leaves room for the rest.
QString fileTitle(const QString &title);
// "Title [id]", safe as a file name.
QString fileBaseName(const QString &title, const QString &id);
// The id as it is in there.
QString fileId(const QString &id);
