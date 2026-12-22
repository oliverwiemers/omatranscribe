#include "markdown.h"

#include <QJsonArray>
#include <QJsonDocument>

namespace {

// A JSON string is a valid YAML string, whatever the title holds.
QString quoted(const QString &text) {
    const QString array = QString::fromUtf8(QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact));
    return array.mid(1, array.size() - 2);
}

bool endsSentence(const QString &text) {
    static const QString marks = QStringLiteral(".!?…。！？");
    // A closing quote or bracket may follow the mark.
    static const QString closers = QStringLiteral("\"'”“»«’)]");
    qsizetype last = text.size() - 1;
    while (last >= 0 && closers.contains(text[last]))
        --last;
    return last >= 0 && marks.contains(text[last]);
}

} // namespace

QString timestamp(qint64 ms) {
    const qint64 seconds = ms / 1000;
    return QString("%1:%2:%3")
        .arg(seconds / 3600, 2, 10, QChar('0'))
        .arg(seconds / 60 % 60, 2, 10, QChar('0'))
        .arg(seconds % 60, 2, 10, QChar('0'));
}

QString renderMarkdown(const VideoInfo &video, const Transcript &transcript, const QString &model) {
    QStringList out{"---"};
    out << "title: " + quoted(video.title);
    if (!video.channel.isEmpty())
        out << "channel: " + quoted(video.channel);
    out << "url: " + quoted(video.url);
    if (!video.published.isEmpty())
        out << "published: " + video.published;
    if (video.durationMs > 0)
        out << QString("duration: \"%1\"").arg(timestamp(video.durationMs));
    if (!transcript.language.isEmpty())
        out << "language: " + transcript.language;
    out << "model: " + model << "---" << "";

    // A paragraph ends with a sentence once it is long enough, or sooner when
    // the speaker pauses. One without any punctuation still ends somewhere.
    constexpr int comfortable = 400, longest = 1000, afterPause = 120;
    constexpr qint64 pauseMs = 2000;
    QString paragraph;
    qint64 paragraphStart = 0, previousEnd = 0;
    auto finish = [&] {
        if (!paragraph.isEmpty())
            out << QString("[%1] %2").arg(timestamp(paragraphStart), paragraph) << "";
        paragraph.clear();
    };

    qsizetype chapter = 0;
    for (const Segment &segment : transcript.segments) {
        const QString text = segment.text.simplified();
        if (text.isEmpty())
            continue;

        // A segment belongs to the chapter most of it is in. Chapters nobody
        // speaks in get no heading.
        const qint64 middle = (segment.startMs + segment.endMs) / 2;
        QString heading;
        while (chapter < video.chapters.size() && video.chapters[chapter].startMs <= middle)
            heading = video.chapters[chapter++].title;
        if (!heading.isEmpty()) {
            finish();
            out << "## " + heading << "";
        } else if (endsSentence(paragraph)
                   && (paragraph.size() >= comfortable
                       || (paragraph.size() >= afterPause && segment.startMs - previousEnd >= pauseMs))) {
            finish();
        } else if (paragraph.size() >= longest) {
            finish();
        }

        if (paragraph.isEmpty())
            paragraphStart = segment.startMs;
        else
            paragraph += ' ';
        paragraph += text;
        previousEnd = segment.endMs;
    }
    finish();
    while (out.last().isEmpty())
        out.removeLast();
    return out.join('\n') + '\n';
}
