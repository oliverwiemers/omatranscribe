#pragma once

#include <QHash>
#include <QStringList>

#include "collection.h"
#include "job.h"

// What the name of a saved file tells.
struct SavedName {
    QString id, ending;
    int copy = 1;        // 2 for "… (2).md"
    bool silent = false; // a video saved without its sound
};
// False for a file that isn't named like one.
bool readSavedName(const QString &name, SavedName *saved);

// The simple values at the top of a Markdown transcript, and how many speakers
// it lists. The text may go on after that, or end anywhere.
struct FrontMatter {
    QHash<QString, QString> values;
    int speakers = 0;
    qsizetype end = 0; // where the rest begins
};
FrontMatter readFrontMatter(const QString &text);

// What earlier runs left in a folder, by the video it is from. The folder is
// all that is kept: whoever deletes a file gets it made again.
class SavedFiles {
public:
    explicit SavedFiles(const QString &folder);

    // The newest of each format, Markdown first.
    QStringList transcripts(const ListedVideo &video) const;
    // How many speakers the Markdown transcript lists.
    int speakers(const ListedVideo &video) const { return m_details.value(idOf(video)).speakers; }
    // The video file, or else the audio.
    QString media(const ListedVideo &video) const;
    // The options to get what is still missing; they want nothing when all is there.
    JobOptions missing(const JobOptions &wanted, const ListedVideo &video) const;

    // The folder for a list, inside the one picked: the one it had before, also
    // if the list was renamed since.
    static QString folderFor(const QString &parent, const Collection &collection);

    // A Markdown list of every transcript in the folder, in the collection's
    // order. What isn't in it anymore follows as it was in the previous one.
    QString index(const Collection &collection, const QString &previous) const;

private:
    struct File {
        QString name;
        QString ending;
        int copy = 1;
        bool silent = false;
    };
    struct Details {
        QString title, published, duration;
        int speakers = 0;
        int copy = 0; // of the file they are from
    };

    QString idOf(const ListedVideo &video) const;
    QString transcript(const QString &id, TranscriptFormat format) const;
    bool hasMedia(const QString &id, const JobOptions &options) const;

    QString m_folder;
    QHash<QString, QList<File>> m_files;  // by the id in their names
    QHash<QString, Details> m_details;    // from the Markdown transcripts
    QHash<QString, QString> m_idsByUrl;   // some sites list other ids than their videos have
};
