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
    QString url;
    QString published; // ISO date, empty when unknown
    QString language;  // short code of the spoken language, empty when unknown
    qint64 durationMs = 0;
    int resolution = 0; // of the picture that was asked for, like 1080; 0 without one
    QList<Chapter> chapters;
};

// What yt-dlp says about a link.
struct Probe {
    enum Problem { None, Unreadable, Collection, Live };
    Problem problem = Unreadable;
    VideoInfo video;
};

Probe readProbe(const QByteArray &json);

// The link in what was typed or pasted, or nothing when it isn't one.
QString normalizedUrl(const QString &text);

// "Title [id]", safe as a file name.
QString fileBaseName(const QString &title, const QString &id);
// The id as it is in there.
QString fileId(const QString &id);
