#include "history.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <algorithm>

#include "localfiles.h"

QString kindName(Kind kind) {
    switch (kind) {
    case Kind::Markdown:
        return "md";
    case Kind::Text:
        return "txt";
    case Kind::Subtitles:
        return "srt";
    case Kind::Sound:
        return "audio";
    case Kind::Picture:
        return "video";
    case Kind::SilentPicture:
        return "silent video";
    }
    return {};
}

bool History::Entry::covers(const JobOptions &wanted, const ListedVideo &video) const {
    const Kinds had = nobodySpeaks ? kinds | Kind::Markdown | Kind::Text | Kind::Subtitles : kinds;
    return !leftOf(wanted, had, video).wantsAnything();
}

QMap<Kind, QString> History::Entry::present() const {
    QMap<Kind, QString> there;
    for (auto it = files.begin(); it != files.end(); ++it)
        if (QFileInfo::exists(it.value()))
            there.insert(it.key(), it.value());
    return there;
}

// Not in the settings: those are few, and some people share or publish them,
// while this grows, and says what someone watches.
History::History(const QString &file)
    : m_path(file.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + "/omatranscribe/history.jsonl" : file) {}

QString History::keyOf(const QString &id, const QString &url) {
    // A video on YouTube has several addresses and one id. An id of one's own
    // file goes by what is in it. On other sites two may have the same.
    if (isLocal(url) || url.isEmpty())
        return id;
    const QString video = youTubeId(url);
    return video.isEmpty() ? url : video;
}

const History::Entry *History::find(const QString &id, const QString &url) const {
    const QString key = keyOf(id, url);
    const auto entry = key.isEmpty() ? m_entries.end() : m_entries.constFind(m_otherKeys.value(key, key));
    return entry == m_entries.end() ? nullptr : &*entry;
}

void History::refresh() {
    QFile file(m_path);
    const bool there = file.open(QIODevice::ReadOnly);
    // Someone deleted it, to have it all forgotten.
    if (!there || file.size() < m_read) {
        m_revision += !m_entries.isEmpty();
        m_entries.clear();
        m_otherKeys.clear();
        m_folders.clear();
        m_read = 0;
        m_cutOff = false;
    }
    if (!there || !file.seek(m_read))
        return;
    const QByteArray added = file.readAll();
    const qsizetype end = added.lastIndexOf('\n') + 1;
    m_cutOff = end < added.size();
    if (end == 0)
        return;
    m_read += end;
    for (qsizetype from = 0, to; from < end; from = to + 1) {
        to = added.indexOf('\n', from);
        read(added.mid(from, to - from));
    }
    ++m_revision;
}

void History::takeOver(History &&copy) {
    // Whatever either has added is in the file, so the one that is further on in
    // that lacks nothing but what comes after.
    const int revision = std::max(m_revision, copy.m_revision) + 1;
    if (copy.m_read > m_read)
        *this = std::move(copy);
    m_revision = revision;
    refresh();
}

void History::read(const QByteArray &line) {
    const QJsonObject from = QJsonDocument::fromJson(line).object();
    if (const QString folder = from.value("looked_through").toString(); !folder.isEmpty())
        m_folders << folder;
    const QString key = keyOf(from.value("id").toString(), from.value("url").toString());
    if (key.isEmpty())
        return;
    if (const QString other = from.value("listed_url").toString(); !other.isEmpty())
        m_otherKeys[keyOf({}, other)] = key;
    Entry &entry = m_entries[key];
    if (const QDateTime when = QDateTime::fromString(from.value("when").toString(), Qt::ISODate); !entry.when.isValid() || when > entry.when)
        entry.when = when;
    entry.nobodySpeaks = entry.nobodySpeaks || from.value("nobody_speaks").toBool();
    const QJsonObject files = from.value("files").toObject();
    for (const Kind kind : kKinds) {
        if (const QString path = files.value(kindName(kind)).toString(); !path.isEmpty()) {
            entry.kinds |= kind;
            entry.files[kind] = path;
        }
    }
}

namespace {

QByteArray written(const QDateTime &when, const QString &id, const QString &url, const QString &title, const QMap<Kind, QString> &files,
                   QJsonObject line = {}) {
    QJsonObject paths;
    for (auto it = files.begin(); it != files.end(); ++it)
        paths.insert(kindName(it.key()), it.value());
    line.insert("when", when.toString(Qt::ISODate));
    line.insert("id", id);
    line.insert("files", paths);
    if (!url.isEmpty())
        line.insert("url", url);
    if (!title.isEmpty())
        line.insert("title", title);
    return QJsonDocument(line).toJson(QJsonDocument::Compact) + '\n';
}

} // namespace

void History::append(const QByteArray &lines) {
    if (lines.isEmpty() || !QDir().mkpath(QFileInfo(m_path).path()))
        return;
    QFile file(m_path);
    // In one piece, so that what two write at once doesn't get mixed up. If it
    // can't be written, there is only nothing to remember.
    if (file.open(QIODevice::Append | QIODevice::Unbuffered, QFile::ReadOwner | QFile::WriteOwner))
        file.write(m_cutOff ? '\n' + lines : lines);
    file.close();
    refresh();
}

void History::add(const Job &job, const QString &listedUrl) {
    if (job.stage() != Job::Done)
        return;
    QMap<Kind, QString> files;
    for (const QString &path : job.transcriptPaths() + QStringList{job.mediaPath()}) {
        SavedName saved;
        if (readSavedName(QFileInfo(path).fileName(), &saved) && kindOf(saved))
            files.insert(Kind(kindOf(saved).toInt()), path);
    }
    const bool nobodySpeaks = job.options().transcript && job.transcript().segments.isEmpty();
    if (files.isEmpty() && !nobodySpeaks)
        return;
    QJsonObject line;
    if (nobodySpeaks)
        line.insert("nobody_speaks", true);
    const VideoInfo &video = job.video();
    if (!listedUrl.isEmpty() && keyOf(video.id, listedUrl) != keyOf(video.id, video.url))
        line.insert("listed_url", listedUrl);
    refresh();
    append(written(QDateTime::currentDateTime(), video.id, video.url, video.title, files, line));
}

void History::learn(const SavedFiles &files) {
    refresh();
    QByteArray lines;
    for (const QString &id : files.ids()) {
        const Kinds kinds = files.kinds(id);
        const Entry *known = find(id, files.url(id));
        if (!kinds || (known && !(kinds & ~known->kinds)))
            continue;
        const QMap<Kind, QString> paths = files.files(id);
        QDateTime when;
        for (const QString &path : paths)
            when = std::max(when, QFileInfo(path).lastModified());
        lines += written(when, id, files.url(id), files.title(id), paths);
    }
    append(lines);
}

void History::learnFrom(const QString &folder, const std::atomic<bool> *cancel) {
    refresh();
    if (m_folders.contains(folder) || !QDir(folder).exists())
        return;
    // A list has a folder in there, and someone may sort those into others.
    QStringList level{folder};
    for (int depth = 0; depth < 3; ++depth) {
        QStringList below;
        for (const QString &each : std::as_const(level)) {
            const SavedFiles files(each, cancel);
            // Some of a folder may be its older files, so it is all or nothing.
            if (cancel && *cancel)
                return;
            learn(files);
            for (const QFileInfo &inside : QDir(each).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks))
                below << inside.filePath();
        }
        level = below;
    }
    append(QJsonDocument(QJsonObject{{"looked_through", folder}}).toJson(QJsonDocument::Compact) + '\n');
}
