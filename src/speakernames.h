#pragma once

#include <QHash>
#include <QStringList>

#include "render.h"

// Speakers are named in the finished files rather than in data kept beside
// them, so it works on any transcript, at any time, and whatever else someone
// changed in it stays.

// The format a file's name says it has; false when it is none of them.
bool formatOf(const QString &path, TranscriptFormat *format);

// The speakers a Markdown transcript lists.
QStringList speakersIn(const QString &markdown);

// A name as the files can hold it: on one line, without what they mark names with.
QString cleanName(const QString &name);

// The text with speakers renamed, each from its key to its value. Two who end
// up with one name become one, and their turns run together. The names it came
// across are added to found.
QString renameSpeakers(const QString &text, TranscriptFormat format, const QHash<QString, QString> &names,
                       QSet<QString> *found = nullptr);

// The speakers of one job's transcripts, to be named one by one. Every change
// starts from the text as it was, so a merge can be taken back.
class SpeakerNames {
public:
    SpeakerNames() = default;
    SpeakerNames(const QStringList &paths, const QStringList &names);

    const QStringList &names() const { return m_names; }
    // An empty name brings the first one back. Returns what went wrong, or nothing.
    QString rename(int index, const QString &name);

private:
    struct File {
        QString path;
        QString base;    // names in it are those in m_base
        QString written; // names in it are those in m_names
    };
    QList<File> m_files;
    QStringList m_defaults, m_base, m_names;
};

// Reads and replaces a whole text file; both return what went wrong, or nothing.
QString readText(const QString &path, QString *text);
QString writeText(const QString &path, const QString &text);
