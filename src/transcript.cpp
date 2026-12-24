#include "transcript.h"

#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTextBoundaryFinder>
#include <algorithm>

namespace {

int loudest(const QMap<int, qint64> &shares) {
    int best = 0;
    for (auto it = shares.begin(); it != shares.end(); ++it)
        if (best == 0 || it.value() > shares.value(best))
            best = it.key();
    return best;
}

// Who is heard the longest between two moments, or else right beside them.
int speakerAt(const QList<SpeakerTurn> &turns, qint64 startMs, qint64 endMs) {
    constexpr qint64 nearby = 1000;
    QMap<int, qint64> shares;
    int closest = 0;
    qint64 distance = nearby + 1;
    for (const SpeakerTurn &turn : turns) {
        const qint64 overlap = std::min(endMs, turn.endMs) - std::max(startMs, turn.startMs);
        if (overlap > 0) {
            shares[turn.speaker] += overlap;
        } else if (-overlap < distance) {
            distance = -overlap;
            closest = turn.speaker;
        }
    }
    return shares.isEmpty() ? closest : loudest(shares);
}

// Words and voices are timed by two models that don't agree to the tenth of a
// second, so taking each word's own speaker cuts sentences in the wrong place
// and leaves turns of a single word. A sentence belongs to one speaker, unless
// two clearly take turns in it, which is also what text without any
// punctuation looks like.
QList<int> speakersInSentence(const QList<Word> &words, const QList<SpeakerTurn> &turns) {
    constexpr qsizetype enoughWords = 5;
    constexpr qint64 enoughMs = 1500;

    QList<int> heard;
    for (const Word &word : words)
        heard << speakerAt(turns, word.startMs, word.endMs);

    QList<int> result(words.size(), 0);
    QSet<int> clear;
    for (qsizetype from = 0, to; from < words.size(); from = to) {
        for (to = from + 1; to < words.size() && heard[to] == heard[from]; ++to) { }
        if (heard[from] == 0 || to - from < enoughWords || words[to - 1].endMs - words[from].startMs < enoughMs)
            continue;
        clear << heard[from];
        std::fill(result.begin() + from, result.begin() + to, heard[from]);
    }
    if (clear.size() < 2)
        return QList<int>(words.size(), speakerAt(turns, words.first().startMs, words.last().endMs));
    // The unclear words in between go with those before them.
    int previous = *std::find_if(result.begin(), result.end(), [](int speaker) { return speaker != 0; });
    for (int &speaker : result)
        previous = speaker = speaker ? speaker : previous;
    return result;
}

Segment joined(const QList<Word> &words, int speaker = 0) {
    QString text;
    for (const Word &word : words)
        text += word.text;
    return {words.first().startMs, words.last().endMs, text.trimmed(), speaker, words};
}

} // namespace

bool endsSentence(const QString &text) {
    static const QString marks = QStringLiteral(".!?…。！？");
    // A closing quote or bracket may follow the mark.
    static const QString closers = QStringLiteral("\"'”“»«’)] ");
    // "14. Mai", "z. B." and "Dr. Meier" go on.
    static const QRegularExpression abbreviation("(?:^|[\\s(.])(?:\\d{1,2}|\\p{L}|Dr|Prof|Mr|Mrs|Ms|St|Nr|bzw|ca|vgl)\\.$");
    qsizetype last = text.size() - 1;
    while (last >= 0 && closers.contains(text[last]))
        --last;
    if (last < 0 || !marks.contains(text[last]))
        return false;
    return text[last] != '.' || !abbreviation.match(text.left(last + 1).right(8)).hasMatch();
}

QList<Word> wordsOf(const Segment &segment) {
    if (!segment.words.isEmpty())
        return segment.words;
    // Where a line may break is where a word ends, in scripts without spaces too.
    const QString text = segment.text.simplified();
    QTextBoundaryFinder finder(QTextBoundaryFinder::Line, text);
    auto when = [&](qsizetype position) {
        return segment.startMs + (segment.endMs - segment.startMs) * position / std::max<qsizetype>(1, text.size());
    };
    QList<Word> words;
    for (qsizetype from = 0, to; (to = finder.toNextBoundary()) > 0; from = to)
        words << Word{when(from), when(to), text.mid(from, to - from)};
    return words;
}

QList<Segment> sentences(const QList<Word> &words) {
    constexpr qint64 pauseMs = 1500;
    QList<Segment> result;
    QList<Word> sentence;
    auto finish = [&] {
        if (!sentence.isEmpty())
            result << joined(sentence);
        sentence.clear();
    };
    QString text;
    for (const Word &word : words) {
        if (!sentence.isEmpty() && word.startMs - sentence.last().endMs > pauseMs)
            finish();
        if (sentence.isEmpty())
            text.clear();
        sentence << word;
        text += word.text;
        if (endsSentence(text))
            finish();
    }
    finish();
    return result;
}

Transcript withSpeakers(const Transcript &transcript, const QList<SpeakerTurn> &turns) {
    QList<Word> words;
    for (const Segment &segment : transcript.segments) {
        if (!words.isEmpty() && !words.last().text.endsWith(' '))
            words.last().text += ' ';
        words += wordsOf(segment);
    }

    Transcript result = transcript;
    result.segments.clear();
    int previous = 0;
    for (const Segment &sentence : sentences(words)) {
        const QList<int> speakers = speakersInSentence(sentence.words, turns);
        for (qsizetype from = 0, to; from < speakers.size(); from = to) {
            for (to = from + 1; to < speakers.size() && speakers[to] == speakers[from]; ++to) { }
            // Words nobody was heard saying go to who talked last.
            previous = speakers[from] ? speakers[from] : previous;
            result.segments << joined(sentence.words.mid(from, to - from), previous);
        }
    }

    // Numbered as they appear. Whoever talks before the first known voice is
    // taken for that voice.
    QHash<int, int> numbers;
    for (const Segment &segment : std::as_const(result.segments))
        if (segment.speaker && !numbers.contains(segment.speaker))
            numbers.insert(segment.speaker, int(numbers.size()) + 1);
    if (numbers.size() < 2)
        return transcript;
    for (Segment &segment : result.segments)
        segment.speaker = numbers.value(segment.speaker, 1);
    return result;
}

QList<SpeakerSummary> summarizeSpeakers(const Transcript &transcript) {
    constexpr qsizetype telling = 40;
    QList<SpeakerSummary> speakers;
    for (const Segment &segment : transcript.segments) {
        if (segment.speaker < 1)
            continue;
        if (speakers.size() < segment.speaker)
            speakers.resize(segment.speaker);
        SpeakerSummary &speaker = speakers[segment.speaker - 1];
        speaker.talkMs += segment.endMs - segment.startMs;
        // The first sentence long enough to know someone by, or else the longest.
        if (speaker.sample.size() < telling && segment.text.size() > speaker.sample.size())
            speaker.sample = segment.text;
    }
    return speakers;
}
