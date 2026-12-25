#include "unfinished.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace {

constexpr int kVersion = 1;

QJsonObject written(const Run &run) {
    const JobOptions &options = run.options;
    QJsonArray videos, places;
    for (const ListedVideo &video : run.collection.videos)
        videos << QJsonArray{video.id, video.title, video.url, video.durationMs, video.section, int(video.obstacle)};
    for (const int place : run.places)
        places << place;
    return {{"version", kVersion},
            {"started", run.started.toString(Qt::ISODate)},
            {"url", run.url},
            {"playlist", run.playlist},
            {"files", QJsonArray::fromStringList(run.files)},
            {"login", run.login},
            {"places", places},
            {"list", QJsonObject{{"id", run.collection.id},
                                 {"title", run.collection.title},
                                 {"channel", run.collection.channel},
                                 {"url", run.collection.url},
                                 {"sections", QJsonArray::fromStringList(run.collection.sections)},
                                 {"videos", videos}}},
            {"options", QJsonObject{{"transcript", options.transcript},
                                    {"audio", options.audio},
                                    {"video", options.video},
                                    {"keepAudio", options.keepAudio},
                                    {"outputDirectory", options.outputDirectory},
                                    {"language", options.language},
                                    {"model", options.model},
                                    {"speakers", options.speakers},
                                    {"formats", options.formats.toInt()},
                                    {"timestamps", options.timestamps},
                                    {"maxResolution", options.maxResolution},
                                    {"compatible", options.compatible}}}};
}

QStringList strings(const QJsonValue &value) {
    QStringList list;
    for (const QJsonValue &each : value.toArray())
        list << each.toString();
    return list;
}

bool read(const QString &path, Run *run) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    if (root.value("version").toInt() != kVersion)
        return false;
    *run = {};
    run->url = root.value("url").toString();
    run->playlist = root.value("playlist").toBool();
    run->files = strings(root.value("files"));
    run->login = root.value("login").toString();
    run->started = QDateTime::fromString(root.value("started").toString(), Qt::ISODate);

    const QJsonObject list = root.value("list").toObject(), from = root.value("options").toObject();
    run->collection.id = list.value("id").toString();
    run->collection.title = list.value("title").toString();
    run->collection.channel = list.value("channel").toString();
    run->collection.url = list.value("url").toString();
    run->collection.sections = strings(list.value("sections"));
    for (const QJsonValue &each : list.value("videos").toArray()) {
        const QJsonArray video = each.toArray();
        // A file someone changed must not lead out of the lists.
        const int section = video.at(4).toInt(), obstacle = video.at(5).toInt();
        if (section < 0 || section >= run->collection.sections.size() || obstacle < 0 || obstacle > ListedVideo::Silent)
            return false;
        run->collection.videos << ListedVideo{video.at(0).toString(), video.at(1).toString(), video.at(2).toString(),
                                              qint64(video.at(3).toDouble()), section, ListedVideo::Obstacle(obstacle)};
    }
    for (const QJsonValue &each : root.value("places").toArray())
        if (const int place = each.toInt(-1); place >= 0 && place < run->collection.videos.size())
            run->places << place;

    JobOptions &options = run->options;
    options.transcript = from.value("transcript").toBool(options.transcript);
    options.audio = from.value("audio").toBool(options.audio);
    options.video = from.value("video").toBool(options.video);
    options.keepAudio = from.value("keepAudio").toBool(options.keepAudio);
    options.outputDirectory = from.value("outputDirectory").toString();
    options.language = from.value("language").toString();
    options.model = from.value("model").toString(options.model);
    options.speakers = from.value("speakers").toBool(options.speakers);
    options.formats = TranscriptFormats::fromInt(from.value("formats").toInt(options.formats.toInt()) & 7);
    options.timestamps = from.value("timestamps").toBool(options.timestamps);
    options.maxResolution = from.value("maxResolution").toInt(options.maxResolution);
    options.compatible = from.value("compatible").toBool(options.compatible);
    return !run->places.isEmpty() && options.wantsAnything();
}

} // namespace

UnfinishedRuns::UnfinishedRuns(const QString &folder)
    : m_folder(folder.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + "/omatranscribe/unfinished" : folder) {}

QString UnfinishedRuns::keyOf(const Run &run) {
    const QString what = run.url + '\n' + run.files.join('\n') + '\n' + run.options.outputDirectory;
    return QString::fromLatin1(QCryptographicHash::hash(what.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

void UnfinishedRuns::begin(const Run &run) {
    m_current = keyOf(run);
    // It says what someone watches or records, so it is for their eyes only.
    if (!QDir().mkpath(m_folder) || !QFile::setPermissions(m_folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
        return;
    m_lock = std::make_unique<QLockFile>(path(m_current) + ".lock");
    m_lock->setStaleLockTime(0); // it is held for hours, and given up only by who is gone
    // Another window at the same list will do as well.
    m_lock->tryLock(0);
    // Without the file there is only nothing to go on with later.
    QSaveFile file(path(m_current));
    const QByteArray bytes = QJsonDocument(written(run)).toJson(QJsonDocument::Compact);
    if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size())
        file.commit();
}

void UnfinishedRuns::end(bool finished) {
    if (finished && !m_current.isEmpty())
        QFile::remove(path(m_current));
    m_current.clear();
    m_lock.reset();
}

bool UnfinishedRuns::newest(Run *run, QString *key) const {
    for (const QFileInfo &file : QDir(m_folder).entryInfoList({"*.json"}, QDir::Files, QDir::Time)) {
        QLockFile lock(file.filePath() + ".lock");
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0) || !read(file.filePath(), run))
            continue;
        *key = file.completeBaseName();
        return true;
    }
    return false;
}

bool UnfinishedRuns::remove(const QString &key) { return !key.isEmpty() && QFile::remove(path(key)); }
