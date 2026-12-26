#include "library.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

#include "collection.h"
#include "localfiles.h"
#include "render.h"
#include "savedfiles.h"
#include "speakernames.h"

namespace {

const QString kGap = QStringLiteral("\n\n");
// Tells the files of a Compilation from any others.
const QString kMark = QStringLiteral("<!-- Omatranscribe puts these together anew each time. -->");

qint64 milliseconds(const QString &time) {
    qint64 seconds = 0;
    for (const QString &part : time.split(':'))
        seconds = seconds * 60 + part.toInt();
    return seconds * 1000;
}

QString idIn(const QString &path) {
    SavedName saved;
    return readSavedName(QFileInfo(path).fileName(), &saved) ? saved.id : QString();
}

// Each character without its case, and still in its place. What Qt finds
// without regard to case is always found in this, and rarely anything else: an
// emoji stands for any other.
QString folded(QString text) {
    // Asking for each character of all transcripts would take longer than the search.
    static const std::vector<char16_t> without = [] {
        std::vector<char16_t> all(0x10000);
        for (char32_t c = 0; c < all.size(); ++c)
            all[c] = QChar::isSurrogate(c) ? QChar::ReplacementCharacter : QChar::toCaseFolded(c);
        all[u'’'] = u'\'';
        return all;
    }();
    for (QChar &c : text)
        c = without[c.unicode()];
    return text;
}

// Does the work for each number below count, a few at a time and in no order.
// It is back when all of it is done, or soon after it is cancelled.
void inParallel(qsizetype count, const std::atomic<bool> &cancel, const std::function<void(qsizetype)> &work) {
    // Enough for thousands of files, and there may be a transcription beside this.
    constexpr int most = 8;
    std::atomic<qsizetype> next{0};
    const auto run = [&] {
        for (qsizetype i; !cancel && (i = next++) < count;)
            work(i);
    };
    std::vector<std::unique_ptr<QThread>> others;
    for (qsizetype i = 1; i < std::min<qsizetype>({most, QThread::idealThreadCount(), count}); ++i) {
        others.emplace_back(QThread::create(run));
        others.back()->start();
    }
    run();
    for (const auto &each : others)
        each->wait();
}

// The paragraphs of a transcript that have the words, and nothing in one that
// can't be read.
Found searchedIn(const QString &path, const SearchTerms &terms) {
    Found found;
    if (!readTranscript(path, &found.transcript).isEmpty() || !terms.isIn(found.transcript.body))
        return {};
    for (const Passage &passage : passagesIn(found.transcript))
        if (terms.isIn(passage.text))
            found.passages << passage;
    found.transcript.body.clear();
    found.count = found.passages.size();
    return found;
}

} // namespace

QStringList transcriptsIn(const QString &folder) {
    QMap<QString, QPair<SavedName, QString>> newest; // by id
    const QDir dir(folder);
    for (const QString &name : dir.entryList({"*.md", "*.txt"}, QDir::Files, QDir::Name)) {
        SavedName saved;
        if (!readSavedName(name, &saved))
            continue;
        const auto known = newest.constFind(saved.id);
        const auto rank = [](const SavedName &each) { return std::pair(each.ending == "md", each.copy); };
        if (known == newest.constEnd() || rank(known->first) < rank(saved))
            newest[saved.id] = {saved, name};
    }
    QStringList paths;
    for (const auto &each : std::as_const(newest))
        paths << dir.filePath(each.second);
    paths.sort(Qt::CaseInsensitive);
    return paths;
}

QString readTranscript(const QString &path, SavedTranscript *transcript) {
    QString text;
    if (const QString problem = readText(path, &text); !problem.isEmpty())
        return problem;
    const FrontMatter front = readFrontMatter(text);
    *transcript = {path, front.values.value("title"), front.values.value("channel"), front.values.value("url"),
                   front.values.value("published"), front.values.value("duration"), text.mid(front.end)};
    if (transcript->url.isEmpty())
        transcript->url = localPath(front.values.value("file"));
    if (transcript->title.isEmpty())
        transcript->title = QFileInfo(path).fileName().section(" [", 0, -2);
    return {};
}

QList<Passage> passagesIn(const SavedTranscript &transcript) {
    static const QRegularExpression label("^\\*\\*([^*\\n]+)\\*\\*(?: \\[([\\d:]+)\\])?\\n"), time("^\\[([\\d:]+)\\] ");
    QList<Passage> passages;
    QString speaker;
    for (const QString &block : transcript.body.split(kGap)) {
        QString said = block.trimmed();
        if (said.startsWith("## ")) {
            speaker.clear();
            continue;
        }
        QRegularExpressionMatch match = label.match(said);
        QString at = match.captured(2);
        if (match.hasMatch()) {
            speaker = match.captured(1);
        } else {
            match = time.match(said);
            at = match.captured(1);
        }
        said = said.mid(match.capturedLength()).simplified();
        if (!said.isEmpty())
            passages << Passage{speaker, at.isEmpty() ? -1 : milliseconds(at), said};
    }
    return passages;
}

SearchTerms::SearchTerms(const QString &text) {
    static const QRegularExpression term("[\"“”„]([^\"“”„]+)[\"“”„]?|([^\\s\"“”„]+)");
    for (auto it = term.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        if (const QString found = (match.captured(1) + match.captured(2)).simplified().replace(u'’', u'\''); !found.isEmpty()) {
            m_terms << found;
            m_folded << folded(found);
        }
    }
}

qsizetype SearchTerms::find(const QString &text, const QString &term, qsizetype from) {
    // Some languages write their words without spaces between them.
    const auto runsOn = [](QChar c) {
        switch (c.script()) {
        case QChar::Script_Han:
        case QChar::Script_Hiragana:
        case QChar::Script_Katakana:
        case QChar::Script_Thai:
        case QChar::Script_Lao:
        case QChar::Script_Khmer:
        case QChar::Script_Myanmar:
            return true;
        default:
            return false;
        }
    };
    for (qsizetype at = from; (at = text.indexOf(term, at, Qt::CaseInsensitive)) >= 0; ++at)
        if (at == 0 || !term[0].isLetterOrNumber() || !text[at - 1].isLetterOrNumber() || runsOn(term[0]) || runsOn(text[at - 1]))
            return at;
    return -1;
}

bool SearchTerms::isIn(const QString &text) const {
    // Most texts don't have them, and it takes Qt several times as long to tell.
    const QString rough = folded(text);
    if (isEmpty() || !std::all_of(m_folded.begin(), m_folded.end(), [&](const QString &term) { return rough.contains(term); }))
        return false;
    const QString plain = QString(text).replace(u'’', u'\'');
    return std::all_of(m_terms.begin(), m_terms.end(), [&](const QString &term) { return find(plain, term, 0) >= 0; });
}

QList<QPair<qsizetype, qsizetype>> SearchTerms::places(const QString &text) const {
    const QString plain = QString(text).replace(u'’', u'\'');
    QList<QPair<qsizetype, qsizetype>> all, apart;
    for (const QString &term : m_terms)
        for (qsizetype at = 0; (at = find(plain, term, at)) >= 0; at += term.size())
            all << qMakePair(at, at + term.size());
    std::sort(all.begin(), all.end());
    for (const auto &each : std::as_const(all)) {
        if (!apart.isEmpty() && each.first <= apart.last().second)
            apart.last().second = std::max(apart.last().second, each.second);
        else
            apart << each;
    }
    return apart;
}

QString SearchTerms::excerpt(const QString &text, int size) const {
    constexpr qsizetype before = 50;
    const auto found = places(text);
    qsizetype from = found.isEmpty() ? 0 : found.first().first - before;
    // Whole words, and no more left out than makes a difference.
    from = from < 20 ? 0 : text.lastIndexOf(' ', from) + 1;
    qsizetype to = from + size + 20 >= text.size() ? text.size() : text.lastIndexOf(' ', from + size);
    if (to <= from)
        to = std::min(text.size(), from + size);
    return (from > 0 ? "…" : "") + text.mid(from, to - from) + (to < text.size() ? "…" : "");
}

QList<Found> searchTranscripts(const QString &folder, const SearchTerms &terms, const std::atomic<bool> &cancel,
                               qsizetype most) {
    if (terms.isEmpty())
        return {};
    // The folders of lists are named like files, and there is nothing below
    // them. Whoever saves right into their home folder isn't kept waiting.
    QStringList folders{folder};
    for (const QFileInfo &each : QDir(folder).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
        if (each.fileName().endsWith(']'))
            folders << each.filePath();

    QList<QStringList> listed(folders.size());
    inParallel(folders.size(), cancel, [&, to = listed.data()](qsizetype i) { to[i] = transcriptsIn(folders.at(i)); });
    QStringList paths;
    for (const QStringList &each : std::as_const(listed))
        paths << each;

    std::vector<Found> all(paths.size());
    std::atomic<qsizetype> kept{0};
    inParallel(paths.size(), cancel, [&](qsizetype i) {
        all[i] = searchedIn(paths.at(i), terms);
        if ((kept += all[i].count) > most)
            all[i].passages = {};
    });
    if (cancel)
        return {};

    QList<Found> found;
    QSet<QString> known; // a video can be in several lists
    for (Found &each : all) {
        if (each.count == 0 || known.contains(idIn(each.transcript.path)))
            continue;
        known << idIn(each.transcript.path);
        found << std::move(each);
    }
    std::stable_sort(found.begin(), found.end(), [](const Found &a, const Found &b) {
        return std::pair(a.count, a.transcript.published) > std::pair(b.count, b.transcript.published);
    });
    // Those that come first are read once more if theirs weren't kept. By now
    // they may have changed, or be gone.
    qsizetype first = 0;
    for (qsizetype rows = 0; first < found.size() && rows < most; ++first)
        rows += found[first].count;
    inParallel(first, cancel, [&, each = found.data()](qsizetype i) {
        if (each[i].passages.isEmpty())
            each[i] = searchedIn(each[i].transcript.path, terms);
    });
    found.removeIf([](const Found &each) { return each.count == 0; });
    return found;
}

QString linkAt(const QString &url, qint64 timeMs) {
    if (isLocal(url))
        return {};
    if (timeMs < 1000 || youTubeId(url).isEmpty())
        return url;
    return url + (url.contains('?') ? '&' : '?') + QString("t=%1s").arg(timeMs / 1000);
}

qint64 Compilation::tokensIn(const QString &text) {
    // English and German take about four bytes of UTF-8 a token, other scripts
    // are near that, and models differ by a quarter.
    qint64 bytes = 0;
    for (const QChar c : text)
        bytes += c.unicode() < 0x80 ? 1 : c.unicode() < 0x800 || c.isSurrogate() ? 2 : 3;
    return (2 * bytes + 6) / 7;
}

Compilation::Compilation(const QString &folder, bool timestamps) : m_folder(folder), m_timestamps(timestamps) {
    QString index;
    const QString indexPath = QDir(folder).filePath("index.md");
    if (QFile::exists(indexPath))
        readText(indexPath, &index);
    const QHash<QString, QString> values = readFrontMatter(index).values;
    static const QRegularExpression mark("\\s*\\[[^\\[\\]]*\\]$");
    m_title = values.value("title", QFileInfo(QDir(folder).absolutePath()).fileName().remove(mark));
    m_url = values.value("url", values.value("folder"));

    // In the order of the list, and then those it doesn't have. There may be
    // thousands, so the list is read once and not for each of them. No id has a
    // bracket in it.
    const QStringView list(index);
    QHash<QStringView, qsizetype> places; // the first of each that is in brackets
    for (qsizetype at = 0, open = -1; at < list.size(); ++at) {
        if (list[at] == '[') {
            open = at;
        } else if (list[at] == ']' && open >= 0) {
            if (const QStringView id = list.mid(open + 1, at - open - 1); !places.contains(id))
                places.insert(id, open);
            open = -1;
        }
    }
    QStringList paths = transcriptsIn(folder);
    QHash<QString, qsizetype> order;
    for (const QString &path : std::as_const(paths))
        order[path] = places.value(idIn(path), index.size());
    std::stable_sort(paths.begin(), paths.end(), [&](const QString &a, const QString &b) { return order[a] < order[b]; });
    for (const QString &path : std::as_const(paths)) {
        SavedTranscript transcript;
        if (!readTranscript(path, &transcript).isEmpty())
            continue;
        Source source{path, tokensIn(topOf(transcript, false)), {}};
        for (const QString &paragraph : paragraphsOf(transcript))
            source.paragraphs << tokensIn(paragraph) + 1;
        m_sources << source;
    }
}

qint64 Compilation::tokens() const {
    qint64 all = 0;
    for (const Source &source : m_sources) {
        all += source.top;
        for (const qint64 each : source.paragraphs)
            all += each;
    }
    return all;
}

QString Compilation::topOf(const SavedTranscript &transcript, bool goesOn) {
    QString top = "\n# " + transcript.title + (goesOn ? " (continued)" : "") + "\n\n";
    QStringList details{transcript.published, transcript.duration};
    details.removeAll({});
    if (!transcript.url.isEmpty())
        details.prepend(isLocal(transcript.url) ? shortPath(transcript.url) : transcript.url);
    return details.isEmpty() ? top : top + details.join(", ") + "\n\n";
}

QStringList Compilation::paragraphsOf(const SavedTranscript &transcript) const {
    static const QRegularExpression afterName("^(\\*\\*[^*\\n]+\\*\\*) \\[[\\d:]+\\]\\n"), atStart("^\\[[\\d:]+\\] ");
    QStringList paragraphs;
    for (const QString &block : transcript.body.split(kGap)) {
        QString text = block.trimmed();
        if (!m_timestamps)
            text.replace(afterName, "\\1\n").remove(atStart);
        if (!text.isEmpty())
            paragraphs << text;
    }
    return paragraphs;
}

QList<QList<Compilation::Piece>> Compilation::split(qint64 most) const {
    QList<QList<Piece>> files;
    qint64 room = 0; // in the last file
    for (int i = 0; i < m_sources.size(); ++i) {
        const Source &source = m_sources[i];
        qint64 size = source.top;
        for (const qint64 each : source.paragraphs)
            size += each;
        if (files.isEmpty() || (most > 0 && size > room)) {
            files << QList<Piece>();
            room = most;
        }
        if (most <= 0 || size <= room) {
            files.last() << Piece{i, 0, source.paragraphs.size()};
            room -= size;
            continue;
        }
        // Too long for any, so it goes on in the next. A paragraph stays whole.
        qsizetype from = 0;
        while (from < source.paragraphs.size()) {
            if (!files.last().isEmpty()) {
                files << QList<Piece>();
                room = most;
            }
            qsizetype to = from;
            for (room -= source.top; to < source.paragraphs.size() && (to == from || source.paragraphs[to] <= room); ++to)
                room -= source.paragraphs[to];
            files.last() << Piece{i, from, to};
            from = to;
        }
    }
    return files;
}

QString Compilation::write(qint64 most, QStringList *paths) const {
    static const QRegularExpression named(" - complete(, part \\d+ of \\d+)?\\.md$");
    const QDir folder(m_folder);
    const auto isOurs = [&](const QString &name) {
        QFile file(folder.filePath(name));
        return named.match(name).hasMatch() && file.open(QIODevice::ReadOnly) && file.read(1 << 12).contains(kMark.toUtf8());
    };
    QStringList before;
    for (const QString &name : folder.entryList({"*.md"}, QDir::Files))
        if (isOurs(name))
            before << name;

    const QList<QList<Piece>> files = split(most);
    const QString title = fileTitle(m_title), digits = QString::number(files.size());
    paths->clear();
    for (qsizetype i = 0; i < files.size(); ++i) {
        const QString part = files.size() > 1 ? QString("%1 of %2").arg(i + 1, digits.size(), 10, QChar('0')).arg(digits) : QString();
        const QString name = (title.isEmpty() ? QString("Transcripts") : title) + " - complete" + (part.isEmpty() ? "" : ", part " + part) + ".md";
        if (folder.exists(name) && !before.contains(name))
            return Compilation::tr("There is another file named %1.").arg(name);
        QSaveFile file(folder.filePath(name));
        file.setDirectWriteFallback(false);
        if (!file.open(QIODevice::WriteOnly))
            return file.errorString();
        QString top = "---\ntitle: " + quoted(m_title) + '\n';
        if (!m_url.isEmpty())
            top += (localPath(m_url).isEmpty() ? "url: " : "folder: ") + quoted(m_url) + '\n';
        if (!part.isEmpty())
            top += "part: " + part + '\n';
        file.write((top + "transcripts: " + QString::number(files[i].size()) + "\n---\n\n" + kMark + '\n').toUtf8());
        for (const Piece &piece : files[i]) {
            SavedTranscript transcript;
            if (const QString problem = readTranscript(m_sources[piece.source].path, &transcript); !problem.isEmpty())
                return problem;
            const qsizetype all = m_sources[piece.source].paragraphs.size();
            // One that grew since it was measured is still taken as a whole.
            const QStringList paragraphs = paragraphsOf(transcript).mid(piece.from, piece.to == all ? -1 : piece.to - piece.from);
            file.write((topOf(transcript, piece.from > 0) + paragraphs.join(kGap) + '\n').toUtf8());
        }
        if (!file.commit())
            return file.errorString();
        *paths << file.fileName();
        before.removeOne(name);
    }
    // Those of another time, when there were more of them or another name.
    for (const QString &name : std::as_const(before))
        QFile::remove(folder.filePath(name));
    return {};
}
