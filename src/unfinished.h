#pragma once

#include <QDateTime>
#include <QLockFile>
#include <memory>

#include "collection.h"
#include "job.h"

// A list as it was started, to go on with when the app was closed, the machine
// was shut down or the site had enough. What of it is done isn't in here: the
// folder tells that.
struct Run {
    QString url; // that led to it, or nothing for chosen files
    bool playlist = false; // it was meant, by a link to one of its videos
    QStringList files;
    Collection collection;
    QList<int> places;
    JobOptions options; // without the login, which is only named
    QString login;
    QDateTime started;
};

// Keeps those that didn't get to their end, one file for each list.
class UnfinishedRuns {
public:
    explicit UnfinishedRuns(const QString &folder = {});

    // Takes note of a run and holds on to it, so that another window doesn't
    // offer it as well.
    void begin(const Run &run);
    // It got to its end, or stopped before that.
    void end(bool finished);
    // The newest that no window is at; false when there is none.
    bool newest(Run *run, QString *key) const;
    bool remove(const QString &key);

    static QString keyOf(const Run &run);

private:
    QString path(const QString &key) const { return m_folder + '/' + key + ".json"; }

    QString m_folder, m_current;
    std::unique_ptr<QLockFile> m_lock;
};
