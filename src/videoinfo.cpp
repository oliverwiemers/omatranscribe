#include "videoinfo.h"

#include <QDate>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>

Probe readProbe(const QByteArray &json) {
    Probe probe;
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    if (root.isEmpty())
        return probe;
    if (root.value("_type").toString("video") != "video") {
        probe.problem = Probe::Collection;
        return probe;
    }

    VideoInfo &video = probe.video;
    video.id = root.value("id").toString();
    video.title = root.value("title").toString().simplified();
    video.channel = root.value("channel").toString(root.value("uploader").toString()).simplified();
    video.url = root.value("webpage_url").toString();
    video.durationMs = qint64(root.value("duration").toDouble() * 1000);
    // A phone's upright video is 1080 wide, not 1080 high.
    video.resolution = std::min(root.value("width").toInt(), root.value("height").toInt());
    // "de-DE" and "de" are one language to the speech models.
    video.language = root.value("language").toString().section('-', 0, 0).toLower();
    if (const QDate date = QDate::fromString(root.value("upload_date").toString(), "yyyyMMdd"); date.isValid())
        video.published = date.toString(Qt::ISODate);
    for (const QJsonValue &value : root.value("chapters").toArray()) {
        const QJsonObject chapter = value.toObject();
        video.chapters << Chapter{qint64(chapter.value("start_time").toDouble() * 1000),
                                  chapter.value("title").toString().simplified()};
    }

    const QString live = root.value("live_status").toString();
    if (video.id.isEmpty())
        probe.problem = Probe::Unreadable;
    else if (live == "is_live" || live == "is_upcoming")
        probe.problem = Probe::Live;
    else
        probe.problem = Probe::None;
    return probe;
}

QString normalizedUrl(const QString &text) {
    static const QRegularExpression space("\\s"), bare("^[\\w-]+(\\.[\\w-]+)+/");
    QString link = text.trimmed();
    if (link.isEmpty() || link.contains(space))
        return {};
    // "youtu.be/…", as browsers show and people type it.
    if (!link.contains("://") && bare.match(link).hasMatch())
        link.prepend("https://");
    const QUrl url(link, QUrl::StrictMode);
    const bool web = url.scheme() == "https" || url.scheme() == "http";
    return url.isValid() && web && url.host().contains('.') ? link : QString();
}

QString fileBaseName(const VideoInfo &video) {
    // Only the slash is forbidden on Linux, but transcripts get synced and
    // sent to systems that refuse more.
    auto safe = [](QString text) {
        static const QRegularExpression separators("\\s*[/\\\\:|]\\s*"), dropped("[*?\"<>\\x{0}-\\x{1f}\\x{7f}]");
        text.replace(separators, " - ").remove(dropped);
        text = text.simplified();
        while (text.startsWith('.') || text.startsWith('-') || text.startsWith(' '))
            text.remove(0, 1);
        return text;
    };

    // File names hold 255 bytes; this leaves room for the id and an ending.
    QString title = safe(video.title);
    while (title.toUtf8().size() > 160)
        title.chop(title.back().isLowSurrogate() ? 2 : 1);
    QString id = safe(video.id).left(40);
    return title.trimmed().isEmpty() ? QString("[%1]").arg(id) : QString("%1 [%2]").arg(title.trimmed(), id);
}
