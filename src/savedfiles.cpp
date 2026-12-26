#include "savedfiles.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

#include "localfiles.h"
#include "speakernames.h"

namespace {

const QStringList kPictures{"mkv", "mp4", "webm"}, kSounds{"opus", "m4a", "mp3", "ogg", "aac", "flac", "wav"};

} // namespace

Kinds kindOf(const SavedName &saved) {
    for (const TranscriptFormat format : kTranscriptFormats)
        if (saved.ending == fileEnding(format))
            return Kind(int(format));
    return kSounds.contains(saved.ending)  ? Kinds(Kind::Sound)
        : !kPictures.contains(saved.ending) ? Kinds()
        : saved.silent                      ? Kind::SilentPicture
                                            : Kind::Picture;
}

bool readSavedName(const QString &name, SavedName *saved) {
    static const QRegularExpression pattern("^(?:.* )?\\[([^\\[\\]]+)\\]((?: \\([^()]*\\))*)\\.(\\w+)$"), copy("\\((\\d+)\\)$");
    const QRegularExpressionMatch match = pattern.match(name);
    if (!match.hasMatch())
        return false;
    const QString marks = match.captured(2);
    const QRegularExpressionMatch number = copy.match(marks);
    *saved = {match.captured(1), match.captured(3).toLower(), number.hasMatch() ? number.captured(1).toInt() : 1, marks.contains("(no sound)")};
    return true;
}

FrontMatter readFrontMatter(const QString &text) {
    FrontMatter front;
    if (!text.startsWith("---\n"))
        return front;
    QString key;
    for (qsizetype from = 4, to; (to = text.indexOf('\n', from)) >= 0; from = to + 1) {
        const QString line = text.mid(from, to - from).trimmed();
        if (line == "---") {
            front.end = to + 1;
            return front;
        }
        if (line.startsWith("- ")) {
            front.speakers += key == "speakers:";
            continue;
        }
        key = line;
        const QString value = line.section(": ", 1);
        const QJsonArray parsed = QJsonDocument::fromJson('[' + value.toUtf8() + ']').array();
        front.values[line.section(": ", 0, 0)] = parsed.size() == 1 && parsed[0].isString() ? parsed[0].toString() : value;
    }
    return {};
}

SavedFiles::SavedFiles(const QString &folder, const std::atomic<bool> *cancel) : m_folder(folder) {
    for (const QString &name : QDir(folder).entryList(QDir::Files, QDir::Name)) {
        if (cancel && *cancel)
            return;
        SavedName saved;
        if (!readSavedName(name, &saved))
            continue;
        const QString id = saved.id;
        m_files[id] << File{name, saved.ending, saved.copy, kindOf(saved)};
        QFile file(QDir(folder).filePath(name));
        if (saved.ending != "md" || !file.open(QIODevice::ReadOnly))
            continue;
        // There may be thousands, and what counts is at the top of each.
        QByteArray top = file.read(1 << 12);
        if (top.startsWith("---\n") && !top.contains("\n---\n"))
            top += file.read(1 << 16);
        const FrontMatter front = readFrontMatter(QString::fromUtf8(top));
        const QHash<QString, QString> &values = front.values;
        if (values.contains("url")) {
            m_idsByUrl[values["url"]] = id;
            m_urls[id] = values["url"];
        }
        if (values.contains("title") && saved.copy > m_details.value(id).copy)
            m_details[id] = {values["title"], values["published"], values["duration"], front.speakers, saved.copy};
    }
}

std::shared_ptr<const SavedFiles> SavedFiles::in(const QString &folder, const std::shared_ptr<const SavedFiles> &justRead) {
    return justRead && justRead->m_folder == folder ? justRead : std::make_shared<const SavedFiles>(folder);
}

QString SavedFiles::idOf(const ListedVideo &video) const {
    const QString id = fileId(video.id);
    return m_files.contains(id) ? id : m_idsByUrl.value(video.url);
}

QString SavedFiles::transcript(const QString &id, TranscriptFormat format) const {
    const File *newest = nullptr;
    const QList<File> files = m_files.value(id);
    for (const File &file : files)
        if (file.ending == fileEnding(format) && (!newest || file.copy > newest->copy))
            newest = &file;
    return newest ? QDir(m_folder).filePath(newest->name) : QString();
}

QStringList SavedFiles::transcripts(const ListedVideo &video) const {
    QStringList paths;
    for (const TranscriptFormat format : kTranscriptFormats)
        if (const QString path = transcript(idOf(video), format); !path.isEmpty())
            paths << path;
    return paths;
}

QString SavedFiles::media(const ListedVideo &video) const {
    const QList<File> files = m_files.value(idOf(video));
    for (const QStringList &endings : {kPictures, kSounds})
        for (const File &file : files)
            if (endings.contains(file.ending))
                return QDir(m_folder).filePath(file.name);
    return {};
}

Kinds SavedFiles::kinds(const QString &id) const {
    Kinds kinds;
    for (const File &file : m_files.value(id))
        kinds |= file.kind;
    return kinds;
}

QMap<Kind, QString> SavedFiles::files(const QString &id) const {
    QMap<Kind, QString> paths;
    QMap<Kind, int> copies;
    for (const File &file : m_files.value(id)) {
        const auto kind = Kind(file.kind.toInt());
        if (!file.kind || file.copy <= copies.value(kind))
            continue;
        copies[kind] = file.copy;
        paths[kind] = QDir(m_folder).filePath(file.name);
    }
    return paths;
}

JobOptions leftOf(const JobOptions &wanted, Kinds there, const ListedVideo &video) {
    const JobOptions options = isLocal(video.url) ? wanted.forFile() : wanted;
    JobOptions left = options;
    if (options.transcript) {
        for (const TranscriptFormat format : kTranscriptFormats)
            if (there.testFlag(Kind(int(format))))
                left.formats.setFlag(format, false);
        // While one is missing, the job looks after the audio and video itself.
        if (left.formats)
            return left;
        left.transcript = false;
    }
    // A video without sound isn't one with it.
    const Kind media = !options.video ? Kind::Sound : options.wantsSound() ? Kind::Picture : Kind::SilentPicture;
    const bool stays = !options.discardsAudio() && !there.testFlag(media);
    left.audio = stays && options.wantsSound();
    left.video = stays && options.video;
    return left;
}

QString SavedFiles::folderFor(const QString &parent, const Collection &collection) {
    if (collection.id.isEmpty())
        return parent;
    const QDir folder(parent);
    const QString mark = '[' + fileId(collection.id) + ']';
    for (const QString &name : folder.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
        if (name.endsWith(mark))
            return folder.filePath(name);
    return folder.filePath(fileBaseName(collection.title, collection.id));
}

QString SavedFiles::index(const Collection &collection, const QString &previous) const {
    struct Line {
        QString file, title, published, duration;
        qsizetype place; // in the previous one, or its end
    };
    QList<Line> lines;
    QSet<QString> listed;
    const auto add = [&](const QString &id, const QString &title, qint64 durationMs) {
        QString file;
        for (const TranscriptFormat format : kTranscriptFormats)
            if (file.isEmpty())
                file = transcript(id, format).section('/', -1);
        if (file.isEmpty() || listed.contains(id))
            return;
        listed << id;
        const Details details = m_details.value(id);
        QString name = details.title.isEmpty() ? title : details.title;
        if (name.isEmpty())
            name = file.section(" [", 0, -2);
        lines << Line{file, name.isEmpty() ? id : name, details.published,
                      details.duration.isEmpty() && durationMs > 0 ? timestamp(durationMs) : details.duration, previous.size()};
    };
    for (const ListedVideo &video : collection.videos)
        add(idOf(video), video.title, video.durationMs);

    const qsizetype known = lines.size();
    for (auto it = m_files.begin(); it != m_files.end(); ++it)
        add(it.key(), {}, 0);

    // There may be thousands, and to search all of the previous one each time two
    // are compared takes seconds then, or minutes. So it is read once, for the
    // first link to each.
    QHash<QStringView, qsizetype> sought; // the lines by their files
    qsizetype longest = 0;
    for (qsizetype i = known; i < lines.size(); ++i) {
        sought.insert(lines[i].file, i);
        longest = std::max(longest, lines[i].file.size());
    }
    for (qsizetype at = 0; !sought.isEmpty() && (at = previous.indexOf("(<", at)) >= 0; ++at) {
        const QStringView link = QStringView(previous).mid(at + 2, longest + 2);
        // A name can have a ">)" in it, so the first isn't always its end.
        for (qsizetype end = 0; (end = link.indexOf(QLatin1String(">)"), end)) >= 0; ++end) {
            if (const auto line = sought.constFind(link.left(end)); line != sought.constEnd()) {
                lines[*line].place = at;
                sought.erase(line);
            }
        }
    }
    std::sort(lines.begin() + known, lines.end(),
              [](const Line &a, const Line &b) { return std::pair(a.place, a.file) < std::pair(b.place, b.file); });

    QString out = "---\ntitle: " + quoted(collection.title) + '\n';
    if (!collection.channel.isEmpty() && collection.channel != collection.title)
        out += "channel: " + quoted(collection.channel) + '\n';
    out += (isLocal(collection.url) ? "folder: " + quoted(shortPath(collection.url)) : "url: " + quoted(collection.url)) + "\ntranscripts: " + QString::number(lines.size())
        + "\n---\n\n<!-- Omatranscribe writes this list anew each time. -->\n\n";
    static const QRegularExpression markup("([\\\\\\[\\]*_`<])");
    for (Line &line : lines) {
        QStringList notes{line.published, line.duration};
        notes.removeAll({});
        out += "- [" + line.title.replace(markup, "\\\\1") + "](<" + line.file + ">)"
            + (notes.isEmpty() ? "" : " (" + notes.join(", ") + ')') + '\n';
    }
    return out;
}
