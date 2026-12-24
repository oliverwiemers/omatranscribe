#include "render.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <cmath>

#include "localfiles.h"

namespace {

struct Paragraph {
    QString chapter; // the heading before it, when one starts here
    int speaker = 0; // whom it introduces, or 0 when the same one goes on
    qint64 startMs = 0;
    QString text;
};

QList<Paragraph> paragraphs(const QList<Chapter> &chapters, const QList<Segment> &segments) {
    // A paragraph ends with a sentence once it is long enough, or sooner when
    // the speaker pauses. One without any punctuation still ends somewhere.
    constexpr int comfortable = 400, longest = 1000, afterPause = 120;
    constexpr qint64 pauseMs = 2000;

    QList<Paragraph> result;
    qsizetype chapter = 0;
    int speaker = 0;
    qint64 previousEnd = 0;
    for (const Segment &segment : segments) {
        const QString text = segment.text.simplified();
        if (text.isEmpty())
            continue;

        // A segment belongs to the chapter most of it is in. Chapters nobody
        // speaks in get no heading.
        const qint64 middle = (segment.startMs + segment.endMs) / 2;
        QString heading;
        while (chapter < chapters.size() && chapters[chapter].startMs <= middle)
            heading = chapters[chapter++].title;

        // Each chapter names its first speaker again, so it reads on its own.
        const bool introduced = segment.speaker != 0 && (segment.speaker != speaker || !heading.isEmpty());
        const QString before = result.isEmpty() ? QString() : result.last().text;
        const bool ends = result.isEmpty() || introduced || !heading.isEmpty() || before.size() >= longest
            || (endsSentence(before)
                && (before.size() >= comfortable
                    || (before.size() >= afterPause && segment.startMs - previousEnd >= pauseMs)));
        if (ends)
            result << Paragraph{heading, introduced ? segment.speaker : 0, segment.startMs, text};
        else
            result.last().text += ' ' + text;
        speaker = segment.speaker;
        previousEnd = segment.endMs;
    }
    return result;
}

QString markdown(const VideoInfo &video, const Transcript &transcript, const TranscriptStyle &style) {
    QString out = "---\ntitle: " + quoted(video.title) + '\n';
    if (!video.channel.isEmpty())
        out += "channel: " + quoted(video.channel) + '\n';
    out += (isLocal(video.url) ? "file: " + quoted(shortPath(video.url)) : "url: " + quoted(video.url)) + '\n';
    if (!video.published.isEmpty())
        out += "published: " + video.published + '\n';
    if (video.durationMs > 0)
        out += "duration: \"" + timestamp(video.durationMs) + "\"\n";
    if (!transcript.language.isEmpty())
        out += "language: " + transcript.language + '\n';
    out += "model: " + style.model + '\n';
    if (!style.speakers.isEmpty()) {
        out += "speakers:\n";
        for (const QString &name : style.speakers)
            out += "  - " + quoted(name) + '\n';
    }
    out += "---\n";

    for (const Paragraph &paragraph : paragraphs(video.chapters, transcript.segments)) {
        const QString time = style.timestamps ? '[' + timestamp(paragraph.startMs) + ']' : QString();
        if (!paragraph.chapter.isEmpty())
            out += "\n## " + paragraph.chapter + '\n';
        out += '\n';
        if (paragraph.speaker)
            out += "**" + style.speakers.value(paragraph.speaker - 1) + "**" + (time.isEmpty() ? "" : ' ' + time) + '\n';
        else if (!time.isEmpty())
            out += time + ' ';
        out += paragraph.text + '\n';
    }
    return out;
}

QString plainText(const VideoInfo &video, const Transcript &transcript, const TranscriptStyle &style) {
    QString out;
    for (const Paragraph &paragraph : paragraphs(video.chapters, transcript.segments)) {
        if (!out.isEmpty())
            out += '\n';
        // Without markup, an empty line more is what sets a heading apart.
        if (!paragraph.chapter.isEmpty())
            out += (out.isEmpty() ? "" : "\n") + paragraph.chapter + "\n\n";
        if (style.timestamps)
            out += '[' + timestamp(paragraph.startMs) + "] ";
        if (paragraph.speaker)
            out += style.speakers.value(paragraph.speaker - 1) + ": ";
        out += paragraph.text + '\n';
    }
    return out;
}

struct Cue {
    qint64 startMs = 0;
    qint64 endMs = 0;
    int speaker = 0;
    QString text;
};

// Two lines of 42 characters for up to seven seconds is what reads comfortably.
constexpr int kLine = 42;

QList<Cue> cues(const QList<Segment> &segments) {
    constexpr int longest = 2 * kLine;
    constexpr double longestMs = 7000;
    constexpr qint64 shortestMs = 1000;

    QList<Cue> result;
    for (const Segment &segment : segments) {
        const QString text = segment.text.simplified();
        if (text.isEmpty())
            continue;
        // Parts of about one length, so none is left with a lone last word.
        const int parts = std::max({1, int(std::ceil(double(text.size()) / longest)),
                                    int(std::ceil(double(segment.endMs - segment.startMs) / longestMs))});
        const qsizetype enough = (text.size() + parts - 1) / parts;
        Cue cue{segment.startMs, segment.startMs, segment.speaker, {}};
        for (const Word &word : wordsOf(segment)) {
            if (!cue.text.isEmpty()
                && (cue.text.trimmed().size() >= enough || (cue.text + word.text).trimmed().size() > longest)) {
                result << cue;
                cue = {word.startMs, word.startMs, segment.speaker, {}};
            }
            cue.text += word.text;
            cue.endMs = word.endMs;
        }
        if (!cue.text.trimmed().isEmpty())
            result << cue;
    }

    // A short word stays long enough to be read, and none runs into the next.
    for (qsizetype i = 1; i < result.size(); ++i)
        result[i].startMs = std::max(result[i].startMs, result[i - 1].startMs + 1);
    for (qsizetype i = 0; i < result.size(); ++i) {
        Cue &cue = result[i];
        cue.text = cue.text.simplified();
        cue.endMs = std::max(cue.endMs, cue.startMs + shortestMs);
        if (i + 1 < result.size())
            cue.endMs = std::min(cue.endMs, result[i + 1].startMs);
    }
    return result;
}

// In two lines when it is too long for one, broken nearest to the middle.
QString wrapped(const QString &text) {
    if (text.size() <= kLine)
        return text;
    qsizetype best = -1;
    for (qsizetype space = text.indexOf(' '); space >= 0; space = text.indexOf(' ', space + 1))
        if (best < 0 || std::abs(2 * space - text.size()) < std::abs(2 * best - text.size()))
            best = space;
    return best < 0 ? text : text.left(best) + '\n' + text.mid(best + 1);
}

QString subtitles(const Transcript &transcript, const TranscriptStyle &style) {
    auto time = [](qint64 ms) { return timestamp(ms) + QString(",%1").arg(ms % 1000, 3, 10, QChar('0')); };
    QString out;
    int number = 0, speaker = 0;
    for (const Cue &cue : cues(transcript.segments)) {
        QString text = cue.text;
        if (cue.speaker && cue.speaker != speaker)
            text.prepend(style.speakers.value(cue.speaker - 1) + ": ");
        speaker = cue.speaker;
        out += (number ? "\n" : "") + QString::number(number + 1) + '\n' + time(cue.startMs) + " --> " + time(cue.endMs)
            + '\n' + wrapped(text) + '\n';
        ++number;
    }
    return out;
}

} // namespace

QString fileEnding(TranscriptFormat format) {
    return format == TranscriptFormat::Markdown ? "md" : format == TranscriptFormat::Text ? "txt" : "srt";
}

QString quoted(const QString &text) {
    // A JSON string is a valid YAML string, whatever it holds.
    const QString array = QString::fromUtf8(QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact));
    return array.mid(1, array.size() - 2);
}

QString timestamp(qint64 ms) {
    const qint64 seconds = ms / 1000;
    return QString("%1:%2:%3")
        .arg(seconds / 3600, 2, 10, QChar('0'))
        .arg(seconds / 60 % 60, 2, 10, QChar('0'))
        .arg(seconds % 60, 2, 10, QChar('0'));
}

QString render(TranscriptFormat format, const VideoInfo &video, const Transcript &transcript, const TranscriptStyle &style) {
    switch (format) {
    case TranscriptFormat::Markdown:
        return markdown(video, transcript, style);
    case TranscriptFormat::Text:
        return plainText(video, transcript, style);
    case TranscriptFormat::Subtitles:
        return subtitles(transcript, style);
    }
    return {};
}
