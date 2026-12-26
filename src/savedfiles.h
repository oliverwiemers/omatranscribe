#pragma once

#include <QHash>
#include <QMap>
#include <QStringList>
#include <atomic>
#include <memory>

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

// What there can be of a video. The transcripts have the values of their formats.
enum class Kind { Markdown = 1, Text = 2, Subtitles = 4, Sound = 8, Picture = 16, SilentPicture = 32 };
Q_DECLARE_FLAGS(Kinds, Kind)
Q_DECLARE_OPERATORS_FOR_FLAGS(Kinds)
inline const QList<Kind> kKinds{Kind::Markdown, Kind::Text, Kind::Subtitles, Kind::Sound, Kind::Picture, Kind::SilentPicture};

// None for what the app doesn't make.
Kinds kindOf(const SavedName &name);

// The options to get what is still missing when these are there; they want
// nothing when that is all.
JobOptions leftOf(const JobOptions &wanted, Kinds there, const ListedVideo &video);

// The simple values at the top of a Markdown transcript, and how many speakers
// it lists. The text may go on after that, or end anywhere.
struct FrontMatter {
    QHash<QString, QString> values;
    int speakers = 0;
    qsizetype end = 0; // where the rest begins
};
FrontMatter readFrontMatter(const QString &text);

// What earlier runs left in a folder, by the video it is from. What was done
// before and is elsewhere or gone by now is up to History.
class SavedFiles {
public:
    // Reads the top of every transcript in it, which takes seconds when there
    // are thousands. Told to cancel, it stops, and then has only some of them.
    explicit SavedFiles(const QString &folder, const std::atomic<bool> *cancel = nullptr);
    // What is in the folder now, which takes a while with thousands of files. So
    // whoever has read it just before, for the same click, can hand that on; it
    // is taken if it is of this folder.
    static std::shared_ptr<const SavedFiles> in(const QString &folder, const std::shared_ptr<const SavedFiles> &justRead);

    // The newest of each format, Markdown first.
    QStringList transcripts(const ListedVideo &video) const;
    // How many speakers the Markdown transcript lists.
    int speakers(const ListedVideo &video) const { return m_details.value(idOf(video)).speakers; }
    // The video file, or else the audio.
    QString media(const ListedVideo &video) const;
    Kinds kinds(const ListedVideo &video) const { return kinds(idOf(video)); }
    // The options to get what is still missing; they want nothing when all is there.
    JobOptions missing(const JobOptions &wanted, const ListedVideo &video) const { return leftOf(wanted, kinds(video), video); }

    // Everything in here, by the ids in the names; the newest file of each kind.
    QStringList ids() const { return m_files.keys(); }
    Kinds kinds(const QString &id) const;
    QMap<Kind, QString> files(const QString &id) const;
    // Only a Markdown transcript tells these, and the address only of a video.
    QString title(const QString &id) const { return m_details.value(id).title; }
    QString url(const QString &id) const { return m_urls.value(id); }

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
        Kinds kind;
    };
    struct Details {
        QString title, published, duration;
        int speakers = 0;
        int copy = 0; // of the file they are from
    };

    QString idOf(const ListedVideo &video) const;
    QString transcript(const QString &id, TranscriptFormat format) const;

    QString m_folder;
    QHash<QString, QList<File>> m_files;  // by the id in their names
    QHash<QString, Details> m_details;    // from the Markdown transcripts
    QHash<QString, QString> m_urls;       // from there too
    QHash<QString, QString> m_idsByUrl;   // some sites list other ids than their videos have
};
