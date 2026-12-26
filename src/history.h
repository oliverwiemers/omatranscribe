#pragma once

#include <QDateTime>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QStringList>

#include "collection.h"
#include "job.h"
#include "savedfiles.h"

// What was made of which video or file, and in which formats, wherever that is
// now. A folder only tells what is still in it; this knows it also after someone
// moved it, deleted it, or picked another folder.
//
// It is one file with one line of JSON for each time something was saved, which
// every window and command adds to.
//
// Each thread needs one of its own. A copy costs nothing until either changes,
// so work beside the window gets that, and the window takes it over afterwards.
class History {
public:
    struct Entry {
        QDateTime when; // the last time
        Kinds kinds;
        bool nobodySpeaks = false; // so there was no transcript to save
        QMap<Kind, QString> files; // where they were put

        // Whether all that is wanted was done.
        bool covers(const JobOptions &wanted, const ListedVideo &video) const;
        // Those that are still there, transcripts first.
        QMap<Kind, QString> present() const;
    };

    explicit History(const QString &file = {});

    // Takes in what was added since, by others too.
    void refresh();
    // Goes on with a copy of this one that has read and learned more meanwhile,
    // and takes in what either doesn't know of.
    void takeOver(History &&copy);
    // Nothing when nothing was ever made of it.
    const Entry *find(const QString &id, const QString &url) const;
    const Entry *find(const ListedVideo &video) const { return find(video.id, video.url); }

    // Takes note of what a job saved. The address a list has for the video may
    // be another than the site gives it.
    void add(const Job &job, const QString &listedUrl = {});
    // Takes note of what is in a folder and isn't known yet.
    void learn(const SavedFiles &files);
    // The same for a folder that lists are saved to, and two levels of those in
    // it; only once. Told to cancel, it hasn't looked through it yet.
    void learnFrom(const QString &folder, const std::atomic<bool> *cancel = nullptr);

    // Goes up when something was added.
    int revision() const { return m_revision; }

private:
    static QString keyOf(const QString &id, const QString &url);
    void read(const QByteArray &line);
    void append(const QByteArray &lines);

    QString m_path;
    qint64 m_read = 0; // how far
    bool m_cutOff = false; // the last line there has no end
    int m_revision = 0;
    QHash<QString, Entry> m_entries;
    QHash<QString, QString> m_otherKeys;
    QSet<QString> m_folders; // that were looked through
};

// "md", "txt", "srt", "audio", "video" or "silent video".
QString kindName(Kind kind);
