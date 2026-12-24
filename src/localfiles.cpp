#include "localfiles.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

QString localPath(const QString &text) {
    const QString path = text.trimmed();
    if (path.startsWith("file:/"))
        return QDir::cleanPath(QUrl(path).toLocalFile());
    if (path == "~" || path.startsWith("~/"))
        return QDir::cleanPath(QDir::homePath() + path.mid(1));
    return path.startsWith('/') ? QDir::cleanPath(path) : QString();
}

QString sourceIn(const QString &argument) {
    if (const QString path = localPath(argument); !path.isEmpty())
        return path;
    if (!argument.isEmpty() && QFileInfo::exists(argument))
        return QDir::cleanPath(QFileInfo(argument).absoluteFilePath());
    return normalizedUrl(argument);
}

QString shortPath(const QString &path) {
    const QString home = QDir::homePath();
    return path == home || path.startsWith(home + '/') ? '~' + path.mid(home.size()) : path;
}

namespace {

QString shortHash(const QCryptographicHash &hash) { return QString::fromLatin1(hash.result().toHex().left(10)); }

} // namespace

QString contentId(const QString &path) {
    QFile file(path);
    if (QFileInfo(path).isDir() || !file.open(QIODevice::ReadOnly))
        return {};
    // Pieces from all over it: a film would take seconds to read as a whole,
    // and the tracks of one recording can begin and end in the same silence.
    constexpr qint64 piece = 1 << 16;
    constexpr int pieces = 16;
    const qint64 size = file.size();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArray::number(size) + '\n');
    if (size <= piece * pieces) {
        hash.addData(file.readAll());
    } else {
        for (int i = 0; i < pieces; ++i) {
            file.seek((size - piece) / (pieces - 1) * i);
            hash.addData(file.read(piece));
        }
    }
    return shortHash(hash);
}

QString folderId(const QString &path) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(path.toUtf8());
    return shortHash(hash);
}

bool looksLikeMedia(const QString &path) {
    // Not "ts": a folder with those is more likely one of source code.
    static const QStringList endings{"3gp", "aac", "ac3", "aif", "aiff", "amr", "avi",  "caf",  "flac", "flv", "m2ts", "m4a",  "m4b", "m4v",
                                     "mka", "mkv", "mov", "mp3", "mp4",  "mpeg", "mpg", "mts", "oga",  "ogg",  "ogv", "opus", "wav",  "webm", "wma", "wmv"};
    return endings.contains(QFileInfo(path).suffix().toLower());
}

QStringList ffprobeArguments(const QString &path) {
    return {"-v", "error", "-show_entries", "format=duration:stream=codec_type:chapter=start_time:chapter_tags=title", "-of", "json", path};
}

Probe readFileProbe(const QByteArray &json, const QString &path) {
    Probe probe;
    VideoInfo &file = probe.video;
    file.id = contentId(path);
    file.title = QFileInfo(path).completeBaseName().simplified();
    if (file.title.isEmpty())
        file.title = QFileInfo(path).fileName();
    file.url = path;

    const QJsonObject root = QJsonDocument::fromJson(json).object();
    const QJsonArray streams = root.value("streams").toArray();
    if (streams.isEmpty() || file.id.isEmpty())
        return probe;
    probe.problem = Probe::Silent;
    for (const QJsonValue &stream : streams)
        if (stream.toObject().value("codec_type") == "audio")
            probe.problem = Probe::None;
    file.durationMs = qint64(root.value("format").toObject().value("duration").toString().toDouble() * 1000);
    for (const QJsonValue &value : root.value("chapters").toArray()) {
        const QJsonObject chapter = value.toObject();
        const QString title = chapter.value("tags").toObject().value("title").toString().simplified();
        if (!title.isEmpty())
            file.chapters << Chapter{qint64(chapter.value("start_time").toString().toDouble() * 1000), title};
    }
    return probe;
}
