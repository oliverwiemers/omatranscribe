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

// The simple values in the front matter of a transcript, and how many speakers
// it lists.
QHash<QString, QString> frontMatter(const QString &path, int *speakers) {
    QHash<QString, QString> values;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.readLine() != "---\n")
        return values;
    *speakers = 0;
    QString key;
    for (int line = 0; line < 100 && !file.atEnd(); ++line) {
        const QString text = QString::fromUtf8(file.readLine()).trimmed();
        if (text == "---")
            return values;
        if (text.startsWith("- ")) {
            *speakers += key == "speakers:";
            continue;
        }
        key = text;
        const QString value = text.section(": ", 1);
        const QJsonArray parsed = QJsonDocument::fromJson('[' + value.toUtf8() + ']').array();
        values[text.section(": ", 0, 0)] = parsed.size() == 1 && parsed[0].isString() ? parsed[0].toString() : value;
    }
    return {};
}

} // namespace

SavedFiles::SavedFiles(const QString &folder) : m_folder(folder) {
    static const QRegularExpression pattern("^(?:.* )?\\[([^\\[\\]]+)\\]((?: \\([^()]*\\))*)\\.(\\w+)$"), copy("\\((\\d+)\\)$");
    for (const QString &name : QDir(folder).entryList(QDir::Files, QDir::Name)) {
        const QRegularExpressionMatch match = pattern.match(name);
        if (!match.hasMatch())
            continue;
        const QString id = match.captured(1), marks = match.captured(2);
        const QRegularExpressionMatch number = copy.match(marks);
        const File file{name, match.captured(3).toLower(), number.hasMatch() ? number.captured(1).toInt() : 1,
                        marks.contains("(no sound)")};
        m_files[id] << file;
        if (file.ending != "md")
            continue;
        int speakers = 0;
        const QHash<QString, QString> values = frontMatter(QDir(folder).filePath(name), &speakers);
        if (values.contains("url"))
            m_idsByUrl[values["url"]] = id;
        if (values.contains("title") && file.copy > m_details.value(id).copy)
            m_details[id] = {values["title"], values["published"], values["duration"], speakers, file.copy};
    }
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

bool SavedFiles::hasMedia(const QString &id, const JobOptions &options) const {
    const QList<File> files = m_files.value(id);
    return std::any_of(files.begin(), files.end(), [&](const File &file) {
        return options.video ? kPictures.contains(file.ending) && (file.silent != options.wantsSound())
                             : kSounds.contains(file.ending);
    });
}

JobOptions SavedFiles::missing(const JobOptions &wanted, const ListedVideo &video) const {
    const JobOptions options = isLocal(video.url) ? wanted.forFile() : wanted;
    const QString id = idOf(video);
    JobOptions left = options;
    if (options.transcript) {
        for (const TranscriptFormat format : kTranscriptFormats)
            if (!transcript(id, format).isEmpty())
                left.formats.setFlag(format, false);
        // While one is missing, the job looks after the audio and video itself.
        if (left.formats)
            return left;
        left.transcript = false;
    }
    const bool stays = !options.discardsAudio() && !hasMedia(id, options);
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
                      details.duration.isEmpty() && durationMs > 0 ? timestamp(durationMs) : details.duration};
    };
    for (const ListedVideo &video : collection.videos)
        add(idOf(video), video.title, video.durationMs);

    const qsizetype known = lines.size();
    for (auto it = m_files.begin(); it != m_files.end(); ++it)
        add(it.key(), {}, 0);
    std::sort(lines.begin() + known, lines.end(), [&](const Line &a, const Line &b) {
        const auto place = [&](const Line &line) {
            const qsizetype at = previous.indexOf("(<" + line.file + ">)");
            return at < 0 ? previous.size() : at;
        };
        return std::pair(place(a), a.file) < std::pair(place(b), b.file);
    });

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
