#pragma once

#include <QCoreApplication>
#include <QList>
#include <QStringList>
#include <atomic>
#include <limits>

// The transcripts in a folder taken together: to search them, and to put them
// into one file for someone who takes few.

// The transcript of each video in the folder, by name: the newest there is, and
// Markdown rather than plain text. Subtitles aren't made to be read.
QStringList transcriptsIn(const QString &folder);

// A transcript as read back from its file.
struct SavedTranscript {
    QString path;
    QString title, channel;
    QString url; // or the path of a file of one's own; plain text has neither
    QString published, duration;
    QString body; // without the front matter
};
// Returns what went wrong, or nothing.
QString readTranscript(const QString &path, SavedTranscript *transcript);

// A paragraph, with who says it and when.
struct Passage {
    QString speaker; // empty when nobody is named
    qint64 timeMs = -1; // -1 in a transcript without timestamps
    QString text;
};
QList<Passage> passagesIn(const SavedTranscript &transcript);

// What to look for: words, in any order but in one paragraph, and "words in
// quotes" exactly like that. Each is found from its beginning, so "transcri"
// finds "transcription", but "ads" doesn't find "leads".
class SearchTerms {
public:
    explicit SearchTerms(const QString &text = {});
    bool isEmpty() const { return m_terms.isEmpty(); }
    bool isIn(const QString &text) const;
    // Where they are, as the first character and the one after the last.
    QList<QPair<qsizetype, qsizetype>> places(const QString &text) const;
    // The text from shortly before the first of them on, not much longer than that.
    QString excerpt(const QString &text, int size) const;

private:
    static qsizetype find(const QString &text, const QString &term, qsizetype from);
    QStringList m_terms, m_folded;
};

struct Found {
    SavedTranscript transcript; // without its body
    QList<Passage> passages; // or none, when others come first and are enough
    qsizetype count = 0; // of all there are
};
// Goes through the folder and those in it. What says it most often comes first,
// and the newest of those that do so equally often. A common word is in most
// paragraphs of all transcripts, so only the first that have that many
// passages between them are sure to come with theirs.
QList<Found> searchTranscripts(const QString &folder, const SearchTerms &terms, const std::atomic<bool> &cancel,
                               qsizetype most = std::numeric_limits<qsizetype>::max());

// The link that starts a video at that time, where the site is known to have
// one, or else the plain link. Nothing for a file of one's own.
QString linkAt(const QString &url, qint64 timeMs);

// All transcripts of a folder in as few files as fit a limit, because services
// that take documents often take only some. It writes them anew each time.
class Compilation {
    Q_DECLARE_TR_FUNCTIONS(Compilation)

public:
    // Reads them all, to know how big they are.
    explicit Compilation(const QString &folder, bool timestamps = true);

    int transcripts() const { return int(m_sources.size()); }
    qint64 tokens() const;
    // How many files it takes with at most so many tokens in each; 0 for one.
    int files(qint64 most) const { return int(split(most).size()); }
    // Returns what went wrong, or nothing.
    QString write(qint64 most, QStringList *paths) const;

    // Roughly, and rather too many than too few.
    static qint64 tokensIn(const QString &text);

private:
    struct Source {
        QString path;
        qint64 top = 0; // tokens in what comes before the first paragraph
        QList<qint64> paragraphs; // and in each of those
    };
    // Some of the paragraphs of a transcript, which are all unless it is too
    // long for any file.
    struct Piece {
        int source;
        qsizetype from, to;
    };
    QList<QList<Piece>> split(qint64 most) const;
    QStringList paragraphsOf(const SavedTranscript &transcript) const;
    static QString topOf(const SavedTranscript &transcript, bool goesOn);

    QString m_folder, m_title, m_url;
    bool m_timestamps;
    QList<Source> m_sources;
};
